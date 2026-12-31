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
    size_t header_len;
    uint64_t sum = 0;
    ogs2_err err;

    if (!data || !save)
        return OGS2_ERR_INVAL;
    memset(save, 0, sizeof(*save));
    if (size < SAVE5_HDR_BASE)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "LILITH LocalData", 16) != 0)
        return OGS2_ERR_FORMAT;
    count = ogs2_rd32(data + 0x20);
    if (count == 0 || count > OGS5_SAVE_MAX_SEG)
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
    if (!save || !save->plain || index >= save->seg_count ||
        save->seg_count > OGS5_SAVE_MAX_SEG)
        return NULL;
    for (i = 0; i < index; i++) {
        if (save->seg_sizes[i] > save->plain_len - off)
            return NULL;
        off += save->seg_sizes[i];
    }
    if (save->seg_sizes[index] > save->plain_len - off)
        return NULL;
    if (out_len)
        *out_len = save->seg_sizes[index];
    return save->plain + off;
}

ogs2_err ogs5_save_build(const ogs5_save *save, uint8_t key,
                         uint8_t **out_data, size_t *out_size)
{
    uint8_t *payload = NULL, *out;
    size_t payload_len = 0;
    uint64_t sum = 0;
    ogs2_err err;

    if (!save || !save->header || !save->plain || !out_data || !out_size)
        return OGS2_ERR_INVAL;
    if (!save->seg_count || save->seg_count > OGS5_SAVE_MAX_SEG ||
        save->header_len != SAVE5_HDR_BASE + save->seg_count * 4 + SAVE5_META ||
        memcmp(save->header, "LILITH LocalData", 16) != 0)
        return OGS2_ERR_FORMAT;
    for (uint32_t index = 0; index < save->seg_count; index++)
        sum += save->seg_sizes[index];
    if (sum != save->plain_len || sum > UINT32_MAX)
        return OGS2_ERR_FORMAT;
    err = compress_encrypt(save->plain, save->plain_len, key,
                           &payload, &payload_len);
    if (err != OGS2_OK)
        return err;
    if (payload_len > UINT32_MAX || payload_len > SIZE_MAX - save->header_len) {
        free(payload);
        return OGS2_ERR_RANGE;
    }
    out = (uint8_t *)malloc(save->header_len + payload_len);
    if (!out) {
        free(payload);
        return OGS2_ERR_NOMEM;
    }
    memcpy(out, save->header, save->header_len);
    wr32(out + 0x20, save->seg_count);
    for (uint32_t index = 0; index < save->seg_count; index++)
        wr32(out + SAVE5_HDR_BASE + index * 4, save->seg_sizes[index]);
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

/* SysEnv.dat / SysMsgFlag.dat（无压缩，格式见 ogs_gswin5.h）。 */
void ogs5_sysenv_defaults(ogs5_sysenv *env)
{
    /* FUN_0040d1bd 默认配置（索引=(偏移-0xdc)/4，未列=0） */
    static const int32_t def[OGS5_SYSENV_CONFIG] = {
        1, 1, 1, 0, 1, 2, 2, 18, 168, 1,   /* 0..9 */
        0, 1, 0, 60, 0, 0, 1, 1, 0, 0,     /* 10..19 */
        0, 1, 1, 1, 1, 1, 0, 0, 0, -21,    /* 20..29 */
        0, -7, 0, 1, 1, 3, 0, -1, -1, 1,   /* 30..39 */
        0, 1, 1, 0, 0, 0, 0                 /* 40..46 */
    };
    if (!env)
        return;
    memset(env, 0, sizeof(*env));
    memcpy(env->header, "LILITH SysData", 15);
    wr32(env->header + 0x20, OGS5_SYSENV_CONFIG);
    wr32(env->header + 0x24, OGS5_SYSENV_FONTS);
    memcpy(env->config, def, sizeof(def));
    /* 字体名默认 5 个（FUN_0040dedf）字符串不在伪C，清零待壳层填 */
}

ogs2_err ogs5_sysenv_parse(const uint8_t *data, size_t size,
                           ogs5_sysenv *env, int *defaulted)
{
    int i;
    if (!env)
        return OGS2_ERR_INVAL;
    ogs5_sysenv_defaults(env);
    if (defaulted)
        *defaulted = 1;
    if (!data || size < 0x40 ||
        ogs2_rd32(data + 0x20) != OGS5_SYSENV_CONFIG)
        return OGS2_OK; /* 原版：项数不符用默认，不报错 */
    if (size < OGS5_SYSENV_SIZE)
        return OGS2_ERR_TRUNCATED;
    memcpy(env->header, data, 0x40);
    for (i = 0; i < OGS5_SYSENV_CONFIG; i++)
        env->config[i] = (int32_t)ogs2_rd32(data + 0x40 + i * 4);
    memcpy(env->fonts, data + 0x40 + OGS5_SYSENV_CONFIG * 4,
           OGS5_SYSENV_FONTS);
    if (defaulted)
        *defaulted = 0;
    return OGS2_OK;
}

ogs2_err ogs5_sysenv_build(const ogs5_sysenv *env, uint8_t *out,
                           size_t cap, size_t *out_size)
{
    int i;
    if (!env || !out_size)
        return OGS2_ERR_INVAL;
    *out_size = OGS5_SYSENV_SIZE;
    if (!out || cap < OGS5_SYSENV_SIZE)
        return OGS2_ERR_RANGE;
    memcpy(out, env->header, 0x40);
    memset(out, 0, 32);
    memcpy(out, "LILITH SysData", 15);
    wr32(out + 0x20, OGS5_SYSENV_CONFIG);
    wr32(out + 0x24, OGS5_SYSENV_FONTS);
    for (i = 0; i < OGS5_SYSENV_CONFIG; i++)
        wr32(out + 0x40 + i * 4, (uint32_t)env->config[i]);
    memcpy(out + 0x40 + OGS5_SYSENV_CONFIG * 4, env->fonts,
           OGS5_SYSENV_FONTS);
    return OGS2_OK;
}

ogs2_err ogs5_msgflag_parse(const uint8_t *data, size_t size,
                            ogs5_msgflag_entry *entries, uint32_t cap,
                            uint32_t *out_count)
{
    uint32_t count, i;
    size_t off, bits_off;
    if (!data || !out_count || (cap && !entries))
        return OGS2_ERR_INVAL;
    if (size < 0x18)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "MsgReadFlag", 11) != 0)
        return OGS2_ERR_FORMAT;
    count = ogs2_rd32(data + 0x10);
    if (count > cap)
        return OGS2_ERR_RANGE;
    off = 0x18;
    if (count > (size - off) / 36)
        return OGS2_ERR_TRUNCATED;
    bits_off = off + (size_t)count * 36;
    for (i = 0; i < count; i++) {
        const uint8_t *rec = data + off + (size_t)i * 36;
        memcpy(entries[i].name, rec, 32);
        entries[i].name[32] = 0;
        entries[i].bits_len = ogs2_rd32(rec + 32);
        if (entries[i].bits_len > size - bits_off)
            return OGS2_ERR_TRUNCATED;
        entries[i].bits = data + bits_off;
        bits_off += entries[i].bits_len;
    }
    *out_count = count;
    return OGS2_OK;
}

ogs2_err ogs5_msgflag_build(const ogs5_msgflag_entry *entries,
                            uint32_t count, uint8_t *out, size_t cap,
                            size_t *out_size)
{
    uint32_t i;
    size_t need, off;
    uint64_t total = 0x18 + (uint64_t)count * 36;
    if (!out_size || (count && !entries))
        return OGS2_ERR_INVAL;
    for (i = 0; i < count; i++)
        total += entries[i].bits_len;
    if (total > SIZE_MAX)
        return OGS2_ERR_RANGE;
    need = (size_t)total;
    *out_size = need;
    if (!out || cap < need)
        return OGS2_ERR_RANGE;
    memset(out, 0, need);
    memcpy(out, "MsgReadFlag", 11);
    wr32(out + 0x10, count);
    off = 0x18 + (size_t)count * 36;
    for (i = 0; i < count; i++) {
        uint8_t *rec = out + 0x18 + (size_t)i * 36;
        size_t nl = 0;
        while (nl < 32 && entries[i].name[nl])
            nl++;
        memcpy(rec, entries[i].name, nl);
        wr32(rec + 32, entries[i].bits_len);
        if (entries[i].bits_len) {
            if (!entries[i].bits)
                return OGS2_ERR_INVAL;
            memcpy(out + off, entries[i].bits, entries[i].bits_len);
            off += entries[i].bits_len;
        }
    }
    return OGS2_OK;
}
