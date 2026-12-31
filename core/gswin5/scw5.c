#include "ogs_gswin5.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "../src/common/ogs2_endian.h"

/* Scw5.x 加载与指令解码。格式见 ogs_gswin5.h，出处 yami gswin5
   scw5.py disasm_scw。 */

#define SCW5_HEADER 0x1C8u
#define SCW5_COMP_FLAG 0xFFFFFFFFu

ogs2_err ogs5_scw_load(const uint8_t *data, size_t size, ogs5_scw *scw)
{
    uint32_t cflag, raw_sz, comp_sz, t1c, t2c, t3c, opc_sz, s1_sz, s2_sz;
    uint64_t need;
    ogs2_err err;

    if (!data || !scw)
        return OGS2_ERR_INVAL;
    memset(scw, 0, sizeof(*scw));
    if (size < SCW5_HEADER)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "Scw5.x", 6) != 0)
        return OGS2_ERR_FORMAT;
    cflag = ogs2_rd32(data + 0x14);
    raw_sz = ogs2_rd32(data + 0x18);
    comp_sz = ogs2_rd32(data + 0x1C);
    t1c = ogs2_rd32(data + 0x24);
    t2c = ogs2_rd32(data + 0x28);
    t3c = ogs2_rd32(data + 0x2C);
    opc_sz = ogs2_rd32(data + 0x30);
    s1_sz = ogs2_rd32(data + 0x34);
    s2_sz = ogs2_rd32(data + 0x38);
    if (t1c > 1000000u || t2c > 1000000u || t3c > 100000u)
        return OGS2_ERR_RANGE;
    need = ((uint64_t)t1c + t2c + t3c) * 8 + opc_sz + s1_sz + s2_sz;
    if (need != raw_sz)
        return OGS2_ERR_FORMAT;

    scw->raw = (uint8_t *)malloc(raw_sz ? raw_sz : 1);
    if (!scw->raw)
        return OGS2_ERR_NOMEM;
    if (cflag == SCW5_COMP_FLAG) {
        uint8_t *tmp;
        size_t out_len = 0;
        if ((size_t)comp_sz > size - SCW5_HEADER) {
            free(scw->raw);
            memset(scw, 0, sizeof(*scw));
            return OGS2_ERR_TRUNCATED;
        }
        tmp = (uint8_t *)malloc(comp_sz ? comp_sz : 1);
        if (!tmp) {
            free(scw->raw);
            memset(scw, 0, sizeof(*scw));
            return OGS2_ERR_NOMEM;
        }
        memcpy(tmp, data + SCW5_HEADER, comp_sz);
        ogs2_xor_inplace(tmp, comp_sz); /* 先 XOR 再 LZSS */
        err = ogs2_lzss_decompress(tmp, comp_sz, scw->raw, raw_sz, &out_len);
        free(tmp);
        if (err != OGS2_OK || out_len != raw_sz) {
            free(scw->raw);
            memset(scw, 0, sizeof(*scw));
            return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
        }
    } else {
        if ((size_t)raw_sz > size - SCW5_HEADER) {
            free(scw->raw);
            memset(scw, 0, sizeof(*scw));
            return OGS2_ERR_TRUNCATED;
        }
        memcpy(scw->raw, data + SCW5_HEADER, raw_sz);
        ogs2_xor_inplace(scw->raw, raw_sz);
    }

    scw->raw_size = raw_sz;
    scw->inst_count = t1c;
    scw->str_count = t2c;
    scw->label_count = t3c;
    scw->inst_table = scw->raw;
    scw->str_table = scw->inst_table + (size_t)t1c * 8;
    scw->label_table = scw->str_table + (size_t)t2c * 8;
    scw->opc = scw->label_table + (size_t)t3c * 8;
    scw->opc_size = opc_sz;
    scw->str1 = scw->opc + opc_sz;
    scw->str1_size = s1_sz;
    scw->str2 = scw->str1 + s1_sz;
    scw->str2_size = s2_sz;
    memcpy(scw->desc, data + 0xC8, 0x100);
    scw->desc[0x100] = 0;
    return OGS2_OK;
}

void ogs5_scw_free(ogs5_scw *scw)
{
    if (!scw)
        return;
    free(scw->raw);
    memset(scw, 0, sizeof(*scw));
}

const char *ogs5_scw_str(const ogs5_scw *scw, uint32_t index)
{
    uint32_t off, len;
    if (!scw || index >= scw->str_count)
        return NULL;
    off = ogs2_rd32(scw->str_table + (size_t)index * 8);
    len = ogs2_rd32(scw->str_table + (size_t)index * 8 + 4);
    if ((size_t)off >= scw->str1_size || len == 0 ||
        len > scw->str1_size - off)
        return NULL;
    if (scw->str1[off + len - 1] != 0)
        return NULL; /* 长度含 NUL */
    return (const char *)(scw->str1 + off);
}

int ogs5_scw_label(const ogs5_scw *scw, const char *name)
{
    uint32_t i;
    if (!scw || !name)
        return -1;
    for (i = 0; i < scw->label_count; i++) {
        uint32_t so = ogs2_rd32(scw->label_table + (size_t)i * 8);
        uint32_t io = ogs2_rd32(scw->label_table + (size_t)i * 8 + 4);
        uint32_t j;
        if ((size_t)so >= scw->str2_size ||
            !memchr(scw->str2 + so, 0, scw->str2_size - so))
            continue;
        if (strcmp((const char *)(scw->str2 + so), name) != 0)
            continue;
        for (j = 0; j < scw->inst_count; j++)
            if (ogs2_rd32(scw->inst_table + (size_t)j * 8) == io)
                return (int)j;
        return io == scw->opc_size ? (int)scw->inst_count : -1;
    }
    return -1;
}

ogs2_err ogs5_scw_inst(const ogs5_scw *scw, uint32_t index, ogs5_inst *inst)
{
    uint32_t off, sz, pos;
    const uint8_t *ins;
    int is_ctrl;

    if (!scw || !inst)
        return OGS2_ERR_INVAL;
    if (index >= scw->inst_count)
        return OGS2_ERR_RANGE;
    off = ogs2_rd32(scw->inst_table + (size_t)index * 8);
    sz = ogs2_rd32(scw->inst_table + (size_t)index * 8 + 4);
    if (sz < 24 || off > scw->opc_size || sz > scw->opc_size - off)
        return OGS2_ERR_FORMAT;
    ins = scw->opc + off;
    memset(inst, 0, sizeof(*inst));
    inst->opcode = ogs2_rd16(ins);
    inst->index = index;
    if (ogs2_rd16(ins + 2) != sz)
        return OGS2_ERR_FORMAT;
    inst->hdr_extra[0] = ogs2_rd32(ins + 8);
    inst->hdr_extra[1] = ogs2_rd32(ins + 12);
    inst->hdr_extra[2] = ogs2_rd32(ins + 16);
    inst->hdr_extra[3] = ogs2_rd32(ins + 20);

    is_ctrl = inst->opcode == 0x01BF || inst->opcode == 0x01C0 ||
              inst->opcode == 0x01C1; /* IF/ELIF/ELSE */
    pos = 24;
    if (is_ctrl) {
        int k;
        if (sz < 24 + 16)
            return OGS2_ERR_FORMAT;
        for (k = 0; k < 4; k++)
            inst->ctrl[k] = (int32_t)ogs2_rd32(ins + 24 + k * 4);
        pos += 16;
    }
    while (pos < sz) {
        uint16_t tag, cnt;
        int a;
        if (pos + 4 > sz)
            return OGS2_ERR_FORMAT;
        tag = ogs2_rd16(ins + pos);
        cnt = ogs2_rd16(ins + pos + 2);
        pos += 4;
        if (inst->arg_count >= OGS5_MAX_ARGS)
            return OGS2_ERR_RANGE;
        a = inst->arg_count++;
        if (tag == 0xFFF0 && cnt == 0) {
            inst->arg_omitted[a] = 1;
            continue;
        }
        if (tag != 0xFF00)
            return OGS2_ERR_FORMAT;
        if (cnt > OGS5_MAX_TOKENS)
            return OGS2_ERR_RANGE;
        if (pos + (uint32_t)cnt * 8 > sz)
            return OGS2_ERR_FORMAT;
        inst->arg_tok_count[a] = cnt;
        {
            int t;
            for (t = 0; t < cnt; t++) {
                inst->args[a][t].kind = ogs2_rd32(ins + pos + t * 8);
                inst->args[a][t].val =
                    (int32_t)ogs2_rd32(ins + pos + t * 8 + 4);
            }
        }
        pos += (uint32_t)cnt * 8;
    }
    return OGS2_OK;
}
