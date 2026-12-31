#include "ogs2_scw.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"
#include "ogs2_lzss.h"

/* SCW 3.0.0.3：
   头 0xC8：magic "SCW for GswSys"(14)，压缩标志 u32@0x14（0xFFFFFFFF=压缩），
   压缩大小 u32@0x18，原始大小 u32@0x1C，0x20 起 8 个 u32：
   ?、?、指令数、字符串数、标签数、代码大小、字符串区大小、标签名区大小。
   载荷紧跟头：压缩时 XOR+LZSS。解压后依次是
   指令表/字符串表/标签表（每项 16 字节）、代码、字符串区、标签名区。
   每条指令：opcode u32 + 总长 u32 + 头共 24 字节 + 参数体。 */
#define OGS2_SCW_HEADER_SIZE 0xC8u
#define OGS2_SCW_INSTR_HEADER 24u
#define OGS2_SCW_TABLE_ENTRY 16u
static const char ogs2_scw_magic[] = "SCW for GswSys"; /* 14 字节 */

static int ogs2_add_size(size_t a, size_t b, size_t *out)
{
    if (b > (size_t)-1 - a)
        return 0;
    *out = a + b;
    return 1;
}

static int ogs2_mul_size(size_t a, size_t b, size_t *out)
{
    if (a != 0 && b > (size_t)-1 / a)
        return 0;
    *out = a * b;
    return 1;
}

ogs2_err ogs2_scw_load(const uint8_t *data, size_t size, ogs2_scw *scw)
{
    uint32_t comp_flag, comp_size, raw_size;
    uint32_t instr_count, string_count, label_count;
    uint32_t code_size, strings_size, label_names_size;
    size_t tables_size, total, off, i;
    uint8_t *raw = NULL;
    ogs2_err err;

    if (!data || !scw)
        return OGS2_ERR_INVAL;
    memset(scw, 0, sizeof(*scw));
    if (size < OGS2_SCW_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, ogs2_scw_magic, 14) != 0)
        return OGS2_ERR_FORMAT;

    comp_flag = ogs2_rd32(data + 0x14);
    comp_size = ogs2_rd32(data + 0x18);
    raw_size = ogs2_rd32(data + 0x1C);
    instr_count = ogs2_rd32(data + 0x28);
    string_count = ogs2_rd32(data + 0x2C);
    label_count = ogs2_rd32(data + 0x30);
    code_size = ogs2_rd32(data + 0x34);
    strings_size = ogs2_rd32(data + 0x38);
    label_names_size = ogs2_rd32(data + 0x3C);

    if (!ogs2_add_size(instr_count, string_count, &total) ||
        !ogs2_add_size(total, label_count, &total) ||
        !ogs2_mul_size(total, OGS2_SCW_TABLE_ENTRY, &tables_size) ||
        !ogs2_add_size(tables_size, code_size, &total) ||
        !ogs2_add_size(total, strings_size, &total) ||
        !ogs2_add_size(total, label_names_size, &total))
        return OGS2_ERR_RANGE;
    if (total != raw_size)
        return OGS2_ERR_FORMAT;

    raw = (uint8_t *)malloc(raw_size ? raw_size : 1);
    if (!raw)
        return OGS2_ERR_NOMEM;

    if (comp_flag == 0xFFFFFFFFu) {
        uint8_t *comp;
        size_t out_len = 0;
        if ((size_t)comp_size > size - OGS2_SCW_HEADER_SIZE) {
            err = OGS2_ERR_TRUNCATED;
            goto fail;
        }
        comp = (uint8_t *)malloc(comp_size ? comp_size : 1);
        if (!comp) {
            err = OGS2_ERR_NOMEM;
            goto fail;
        }
        memcpy(comp, data + OGS2_SCW_HEADER_SIZE, comp_size);
        ogs2_xor_inplace(comp, comp_size);
        err = ogs2_lzss_decompress(comp, comp_size, raw, raw_size, &out_len);
        free(comp);
        if (err != OGS2_OK)
            goto fail;
        if (out_len != raw_size) {
            err = OGS2_ERR_FORMAT;
            goto fail;
        }
    } else if (comp_flag == 0) {
        if ((size_t)raw_size > size - OGS2_SCW_HEADER_SIZE) {
            err = OGS2_ERR_TRUNCATED;
            goto fail;
        }
        memcpy(raw, data + OGS2_SCW_HEADER_SIZE, raw_size);
    } else {
        err = OGS2_ERR_FORMAT;
        goto fail;
    }

    scw->raw = raw;
    scw->raw_size = raw_size;
    scw->instr_count = instr_count;
    scw->string_count = string_count;
    scw->label_count = label_count;
    off = 0;
    scw->instr_table = raw + off;
    off += (size_t)instr_count * OGS2_SCW_TABLE_ENTRY;
    scw->string_table = raw + off;
    off += (size_t)string_count * OGS2_SCW_TABLE_ENTRY;
    scw->label_table = raw + off;
    off += (size_t)label_count * OGS2_SCW_TABLE_ENTRY;
    scw->code = raw + off;
    scw->code_size = code_size;
    off += code_size;
    scw->strings = raw + off;
    scw->strings_size = strings_size;
    off += strings_size;
    scw->label_names = raw + off;
    scw->label_names_size = label_names_size;

    /* 指令偏移单调递增、落在代码区内，长度字段与跨度一致。 */
    for (i = 0; i < instr_count; i++) {
        uint32_t start = ogs2_rd32(scw->instr_table + i * OGS2_SCW_TABLE_ENTRY);
        uint32_t end = (i + 1 < instr_count)
            ? ogs2_rd32(scw->instr_table + (i + 1) * OGS2_SCW_TABLE_ENTRY)
            : code_size;
        if (start > code_size || end < start || end > code_size ||
            end - start < OGS2_SCW_INSTR_HEADER ||
            ogs2_rd32(scw->code + start + 4) != end - start) {
            err = OGS2_ERR_FORMAT;
            goto fail;
        }
    }
    /* 字符串范围落在字符串区内。 */
    for (i = 0; i < string_count; i++) {
        const uint8_t *e = scw->string_table + i * OGS2_SCW_TABLE_ENTRY;
        uint32_t str_off = ogs2_rd32(e);
        uint32_t str_len = ogs2_rd32(e + 8);
        if ((size_t)str_off > strings_size ||
            (size_t)str_len > strings_size - str_off) {
            err = OGS2_ERR_RANGE;
            goto fail;
        }
    }
    /* 标签名在标签名区内以 NUL 结尾，目标偏移落在代码区内。 */
    for (i = 0; i < label_count; i++) {
        const uint8_t *e = scw->label_table + i * OGS2_SCW_TABLE_ENTRY;
        uint32_t name_off = ogs2_rd32(e);
        uint32_t instr_off = ogs2_rd32(e + 4);
        if ((size_t)name_off >= label_names_size ||
            instr_off >= code_size ||
            memchr(scw->label_names + name_off, 0,
                   label_names_size - name_off) == NULL) {
            err = OGS2_ERR_RANGE;
            goto fail;
        }
    }

    return OGS2_OK;

fail:
    free(raw);
    memset(scw, 0, sizeof(*scw));
    return err;
}

void ogs2_scw_free(ogs2_scw *scw)
{
    if (!scw)
        return;
    free(scw->raw);
    memset(scw, 0, sizeof(*scw));
}

ogs2_err ogs2_scw_instr_at(const ogs2_scw *scw, uint32_t index,
                           ogs2_instr *instr)
{
    uint32_t start, end;
    if (!scw || !scw->raw || !instr)
        return OGS2_ERR_INVAL;
    if (index >= scw->instr_count)
        return OGS2_ERR_RANGE;
    start = ogs2_rd32(scw->instr_table + (size_t)index * OGS2_SCW_TABLE_ENTRY);
    end = (index + 1 < scw->instr_count)
        ? ogs2_rd32(scw->instr_table +
                    (size_t)(index + 1) * OGS2_SCW_TABLE_ENTRY)
        : (uint32_t)scw->code_size;
    instr->opcode = ogs2_rd32(scw->code + start);
    instr->offset = start;
    instr->body = scw->code + start + OGS2_SCW_INSTR_HEADER;
    instr->body_len = (end - start) - OGS2_SCW_INSTR_HEADER;
    return OGS2_OK;
}

ogs2_err ogs2_scw_string_at(const ogs2_scw *scw, uint32_t index,
                            const uint8_t **ptr, size_t *len)
{
    const uint8_t *e;
    size_t str_len;
    if (!scw || !scw->raw || !ptr || !len)
        return OGS2_ERR_INVAL;
    if (index >= scw->string_count)
        return OGS2_ERR_RANGE;
    e = scw->string_table + (size_t)index * OGS2_SCW_TABLE_ENTRY;
    *ptr = scw->strings + ogs2_rd32(e);
    str_len = ogs2_rd32(e + 8);
    while (str_len > 0 && (*ptr)[str_len - 1] == 0)
        str_len--;
    *len = str_len;
    return OGS2_OK;
}

ogs2_err ogs2_scw_label_at(const ogs2_scw *scw, uint32_t index,
                           const uint8_t **name, size_t *name_len,
                           uint32_t *instr_offset)
{
    const uint8_t *e;
    if (!scw || !scw->raw || !name || !name_len || !instr_offset)
        return OGS2_ERR_INVAL;
    if (index >= scw->label_count)
        return OGS2_ERR_RANGE;
    e = scw->label_table + (size_t)index * OGS2_SCW_TABLE_ENTRY;
    *name = scw->label_names + ogs2_rd32(e);
    *name_len = strlen((const char *)*name);
    *instr_offset = ogs2_rd32(e + 4);
    return OGS2_OK;
}

const char *ogs2_opcode_name(uint32_t opcode)
{
    switch (opcode) {
    case 2: return "END";
    case 75: return "ONKEY";
    case 76: return "CLR_FLAG";
    case 77: return "TIMER_RST";
    case 78: return "WAIT";
    case 82: return "SKIP_SET";
    case 83: return "BTN_EN";
    case 85: return "AUTO_SET";
    case 87: return "TITLE_RET";
    case 88: return "WAIT_ALT";
    case 89: return "PAUSE";
    case 91: return "FILL";
    case 96: return "SET";
    case 103: case 104: return "MSG";
    case 118: return "BG";
    case 119: return "SPRITE";
    case 120: return "MASK";
    case 126: return "EFFECT";
    case 128: return "BG_FADE";
    case 129: return "EFFECT2";
    case 131: return "CHARA";
    case 132: return "WIN_HIDE";
    case 137: return "JUMP_SCR";
    case 138: return "CALL_SCR";
    case 139: return "RET_SCR";
    case 140: return "GOTO";
    case 141: return "GOTO_IF";
    case 143: return "GOSUB";
    case 144: return "RETSUB";
    case 146: return "SEL_START";
    case 147: return "SEL_END";
    case 148: return "SEL_ITEM";
    case 151: return "WIN_CLR";
    case 152: return "IF";
    case 153: return "ELSE";
    case 154: return "ELIF";
    case 155: return "ENDIF";
    case 156: return "BGM_STOP";
    case 157: return "BGM_PLAY";
    case 158: return "SE_STOP";
    case 159: return "SE_WAIT";
    case 160: return "SE_PLAY";
    case 161: return "VOICE_STOP";
    case 162: return "VOICE_WAIT";
    case 163: return "VOICE_PLAY";
    case 168: return "SE_PAN_FADE";
    case 169: return "SE_VOL_FADE";
    case 170: return "BGM_PAN_FADE";
    case 171: return "BGM_VOL_FADE";
    case 180: return "VOICE_FADE";
    case 181: return "VOICE_FADE";
    case 172: return "MENU_INIT";
    case 173: return "MENU_FREE";
    case 174: return "MENU_RUN";
    case 175: return "MENU_BG";
    case 177: return "MENU_BTN";
    case 186: return "MOVIE";
    case 208: return "TITLE_A";
    case 210: return "TITLE_B";
    case 212: return "BOOK_SEL";
    case 244: return "ANIM";
    case 245: return "THUMB";
    default: return NULL;
    }
}
