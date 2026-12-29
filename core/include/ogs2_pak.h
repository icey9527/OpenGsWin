#ifndef OGS2_PAK_H
#define OGS2_PAK_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GswSys PACK 2.0 只读视图。data 由调用方持有，pak 只持有解压后的索引。 */
typedef struct ogs2_pak {
    const uint8_t *data;
    size_t size;
    uint32_t count;
    uint32_t data_off;
    uint8_t *index; /* count * 0x28 字节，ogs2_pak_close 释放 */
} ogs2_pak;

typedef struct ogs2_pak_entry {
    char name[33];       /* 条目名，不带扩展名 */
    const uint8_t *data; /* 指向 pak->data 内部 */
    size_t size;
} ogs2_pak_entry;

ogs2_err ogs2_pak_open(const uint8_t *data, size_t size, ogs2_pak *pak);
void ogs2_pak_close(ogs2_pak *pak);
/* index 越界返回 OGS2_ERR_RANGE。 */
ogs2_err ogs2_pak_entry_at(const ogs2_pak *pak, uint32_t index,
                           ogs2_pak_entry *entry);
/* 按名查找（ASCII 大小写不敏感），找不到返回 OGS2_ERR_RANGE。 */
ogs2_err ogs2_pak_find(const ogs2_pak *pak, const char *name,
                       ogs2_pak_entry *entry);
/* 多包覆盖查找：paks 按优先级从高到低排列（如 chs.pak 在原版 pak 之前），
   先找到的条目胜出，原版资源不改动。资源来源优先级由壳层决定：
   数据目录（Documents/game/）> app bundle 内置 game/。 */
ogs2_err ogs2_pak_set_find(const ogs2_pak *const *paks, size_t pak_count,
                           const char *name, ogs2_pak_entry *entry);

#ifdef __cplusplus
}
#endif

#endif
