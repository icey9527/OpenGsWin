#ifndef OGS2_SCW_H
#define OGS2_SCW_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SCW 3.0.0.3 脚本。raw 为解压后数据，内部指针都指向 raw。 */
typedef struct ogs2_scw {
    uint8_t *raw;
    size_t raw_size;
    uint32_t instr_count;
    uint32_t string_count;
    uint32_t label_count;
    const uint8_t *instr_table;  /* instr_count * 16，首 u32 为指令偏移 */
    const uint8_t *string_table; /* string_count * 16：偏移、?、长度、? */
    const uint8_t *label_table;  /* label_count * 16：名偏移、指令偏移、?、? */
    const uint8_t *code;
    size_t code_size;
    const uint8_t *strings;
    size_t strings_size;
    const uint8_t *label_names;
    size_t label_names_size;
} ogs2_scw;

typedef struct ogs2_instr {
    uint32_t opcode;
    uint32_t offset;      /* 在 code 中的偏移，标签跳转用 */
    const uint8_t *body;  /* 24 字节指令头之后的参数体 */
    size_t body_len;
} ogs2_instr;

ogs2_err ogs2_scw_load(const uint8_t *data, size_t size, ogs2_scw *scw);
void ogs2_scw_free(ogs2_scw *scw);
/* index 越界返回 OGS2_ERR_RANGE。 */
ogs2_err ogs2_scw_instr_at(const ogs2_scw *scw, uint32_t index,
                           ogs2_instr *instr);
/* 字符串为原始字节（CP932/CP936/UTF-8），不保证 NUL 结尾，用 len。 */
ogs2_err ogs2_scw_string_at(const ogs2_scw *scw, uint32_t index,
                            const uint8_t **ptr, size_t *len);
/* 标签名原始字节；instr_offset 为目标指令在 code 中的偏移。 */
ogs2_err ogs2_scw_label_at(const ogs2_scw *scw, uint32_t index,
                           const uint8_t **name, size_t *name_len,
                           uint32_t *instr_offset);
/* 已命名 opcode 的助记名，未命名返回 NULL。 */
const char *ogs2_opcode_name(uint32_t opcode);

#ifdef __cplusplus
}
#endif

#endif
