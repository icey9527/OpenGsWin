#include "ogs_gswin5.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "../src/common/ogs2_endian.h"

/* GsWin5 存档读写。逆向出处 LILITH.EXE（Ghidra 伪 C）：
   存档 FUN_004242e0 -> FUN_00424719 收集 8 段 -> FUN_0040d63c 写
   data%03d.sav；读档 FUN_004249dd -> FUN_0040dc11。
   SysFlag 写 FUN_0040d4e6 / 读 FUN_0040d380。
   压缩 CGsLZSS::FUN_00430bb0 与包/脚本同一经典 LZSS
   （窗口 0x1000、初位 0xFEE、flag LSB、match 3..18），
   之后多一层加密 FUN_00430940：buf[i] ^= (i & 0xFF) & key，
   key = rand() & 0xFF，存文件头 0x28。读档先同式解密再解压。
   真实 PC 档验证：8 个 data*.sav + SysFlag.dat 解密解压恰好
   消费全部载荷、输出恰为头内原始大小，重压逐字节一致。 */

#define SAVE5_MAX_SEG 16u
#define SAVE5_HDR_BASE 0x40u   /* magic32+count+0+key+raw+comp+保留 */
#define SAVE5_META 0x1C0u      /* 段表后 0x40+0x80*3（标志/时间/标题） */
#define SYSFLAG_HDR 0x40u

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void ogs5_save_crypt(uint8_t *buf, size_t len, uint8_t key)
{
    size_t i;
    if (!buf)
        return;
    for (i = 0; i < len; i++)
        buf[i] ^= (uint8_t)((i & 0xFFu) & key);
}

static ogs2_err decrypt_decompress(const uint8_t *payload, size_t comp_len,
                                   uint8_t key, size_t raw_len,
                                   uint8_t **out_plain)
{
    uint8_t *comp, *plain;
    size_t out_len = 0;
    ogs2_err err;

    comp = (uint8_t *)malloc(comp_len ? comp_len : 1);
    plain = (uint8_t *)malloc(raw_len ? raw_len : 1);
    if (!comp || !plain) {
        free(comp);
        free(plain);
        return OGS2_ERR_NOMEM;
    }
    memcpy(comp, payload, comp_len);
    ogs5_save_crypt(comp, comp_len, key);
    err = ogs2_lzss_decompress(comp, comp_len, plain, raw_len, &out_len);
    free(comp);
    if (err != OGS2_OK || out_len != raw_len) {
        free(plain);
        return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
    }
    *out_plain = plain;
    return OGS2_OK;
}

static ogs2_err compress_encrypt(const uint8_t *plain, size_t raw_len,
                                 uint8_t key, uint8_t **out_payload,
                                 size_t *out_len)
{
    size_t need = 0, written = 0;
    uint8_t *comp;
    ogs2_err err;

    err = ogs2_lzss_compress(plain, raw_len, NULL, 0, &need);
    if (err != OGS2_OK)
        return err;
    comp = (uint8_t *)malloc(need ? need : 1);
    if (!comp)
        return OGS2_ERR_NOMEM;
    err = ogs2_lzss_compress(plain, raw_len, comp, need, &written);
    if (err != OGS2_OK) {
        free(comp);
        return err;
    }
    ogs5_save_crypt(comp, written, key);
    *out_payload = comp;
    *out_len = written;
    return OGS2_OK;
}

ogs2_err ogs5_save_parse(const uint8_t *data, size_t size, ogs5_save *save)
{
    uint32_t count, raw_len, comp_len, i;
    size_t header_len, sum = 0;
    ogs2_err err;

    if (!data || !save)
        return OGS2_ERR_INVAL;
    memset(save, 0, sizeof(*save));
    if (size < SAVE5_HDR_BASE)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "LILITH LocalData", 16) != 0)
        return OGS2_ERR_FORMAT;
    count = ogs2_rd32(data + 0x20);
    if (count == 0 || count > SAVE5_MAX_SEG)
        return OGS2_ERR_FORMAT;
    header_len = SAVE5_HDR_BASE + (size_t)count * 4 + SAVE5_META;
    if (size < header_len)
        return OGS2_ERR_TRUNCATED;
    save->key = data[0x28];
    raw_len = ogs2_rd32(data + 0x2C);
    comp_len = ogs2_rd32(data + 0x30);
    if ((size_t)comp_len != size - header_len)
        return OGS2_ERR_FORMAT;
    save->seg_count = count;
    for (i = 0; i < count; i++) {
        save->seg_sizes[i] = ogs2_rd32(data + SAVE5_HDR_BASE + i * 4);
        sum += save->seg_sizes[i];
        if (sum > raw_len)
            return OGS2_ERR_FORMAT;
    }
    if (sum != raw_len)
        return OGS2_ERR_FORMAT;
    save->header = (uint8_t *)malloc(header_len);
    if (!save->header)
        return OGS2_ERR_NOMEM;
    memcpy(save->header, data, header_len);
    save->header_len = header_len;
    err = decrypt_decompress(data + header_len, comp_len, save->key,
                             raw_len, &save->plain);
    if (err != OGS2_OK) {
        ogs5_save_free(save);
        return err;
    }
    save->plain_len = raw_len;
    return OGS2_OK;
}

const uint8_t *ogs5_save_segment(const ogs5_save *save, uint32_t index,
                                 size_t *out_len)
{
    size_t off = 0;
    uint32_t i;
    if (!save || !save->plain || index >= save->seg_count)
        return NULL;
    for (i = 0; i < index; i++)
        off += save->seg_sizes[i];
    if (out_len)
        *out_len = save->seg_sizes[index];
    return save->plain + off;
}

ogs2_err ogs5_save_build(const ogs5_save *save, uint8_t key,
                         uint8_t **out_data, size_t *out_size)
{
    uint8_t *payload = NULL, *out;
    size_t payload_len = 0;
    ogs2_err err;

    if (!save || !save->header || !save->plain || !out_data || !out_size)
        return OGS2_ERR_INVAL;
    err = compress_encrypt(save->plain, save->plain_len, key,
                           &payload, &payload_len);
    if (err != OGS2_OK)
        return err;
    out = (uint8_t *)malloc(save->header_len + payload_len);
    if (!out) {
        free(payload);
        return OGS2_ERR_NOMEM;
    }
    memcpy(out, save->header, save->header_len);
    memset(out + 0x28, 0, 4);
    out[0x28] = key;
    wr32(out + 0x2C, (uint32_t)save->plain_len);
    wr32(out + 0x30, (uint32_t)payload_len);
    memcpy(out + save->header_len, payload, payload_len);
    free(payload);
    *out_data = out;
    *out_size = save->header_len + payload_len;
    return OGS2_OK;
}

void ogs5_save_free(ogs5_save *save)
{
    if (!save)
        return;
    free(save->header);
    free(save->plain);
    memset(save, 0, sizeof(*save));
}

ogs2_err ogs5_sysflag_parse(const uint8_t *data, size_t size,
                            uint8_t **out_plain, size_t *out_len,
                            uint8_t header_out[0x40])
{
    uint32_t raw_len, comp_len, hdr_len;
    if (!data || !out_plain || !out_len)
        return OGS2_ERR_INVAL;
    if (size < SYSFLAG_HDR)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "LILITH SysData", 14) != 0)
        return OGS2_ERR_FORMAT;
    raw_len = ogs2_rd32(data + 0x2C);
    comp_len = ogs2_rd32(data + 0x30);
    hdr_len = ogs2_rd32(data + 0x34);
    if (hdr_len < SYSFLAG_HDR || (size_t)hdr_len > size ||
        (size_t)comp_len != size - hdr_len)
        return OGS2_ERR_FORMAT;
    if (header_out)
        memcpy(header_out, data, SYSFLAG_HDR);
    *out_len = raw_len;
    return decrypt_decompress(data + hdr_len, comp_len, data[0x28],
                              raw_len, out_plain);
}

ogs2_err ogs5_sysflag_build(const uint8_t header[0x40],
                            const uint8_t *plain, size_t plain_len,
                            uint8_t key, uint8_t **out_data,
                            size_t *out_size)
{
    uint8_t *payload = NULL, *out;
    size_t payload_len = 0;
    ogs2_err err;

    if (!header || !plain || !out_data || !out_size)
        return OGS2_ERR_INVAL;
    err = compress_encrypt(plain, plain_len, key, &payload, &payload_len);
    if (err != OGS2_OK)
        return err;
    out = (uint8_t *)malloc(SYSFLAG_HDR + payload_len);
    if (!out) {
        free(payload);
        return OGS2_ERR_NOMEM;
    }
    memcpy(out, header, SYSFLAG_HDR);
    memset(out + 0x28, 0, 4);
    out[0x28] = key;
    wr32(out + 0x2C, (uint32_t)plain_len);
    wr32(out + 0x30, (uint32_t)payload_len);
    wr32(out + 0x34, SYSFLAG_HDR);
    memcpy(out + SYSFLAG_HDR, payload, payload_len);
    free(payload);
    *out_data = out;
    *out_size = SYSFLAG_HDR + payload_len;
    return OGS2_OK;
}
