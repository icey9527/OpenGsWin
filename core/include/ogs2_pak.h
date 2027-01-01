#ifndef OGS2_PAK_H
#define OGS2_PAK_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 资源包只读视图，双格式兼容：
   1) 原版 GswSys PACK 2.0（条目零拷贝指向 data）
   2) 重打包 OGS2 PACK 1.0（tools/repack.py 生成，逐条目 deflate/store，
      随机访问只解用到的条目；解压结果放单条目缓存，entry.data 有效期
      到下一次 entry_at/find 为止，调用方须立即用完或复制）
   data 由调用方持有，pak 只持有索引与解压缓存。 */
/* 文件后端随机读：成功返回 1 并填满 len 字节。低内存平台
   （PSV：GRP.pak 约 300MB > 可用内存）用它按条目读文件，
   不整包进内存；条目数据进单条目缓存，契约同重打包格式。 */
typedef int (*ogs2_pak_read_at)(void *user, size_t off,
                                uint8_t *buf, size_t len);

typedef struct ogs2_pak {
    const uint8_t *data; /* 内存后端；文件后端为 NULL */
    ogs2_pak_read_at read_at;
    void *read_user;
    size_t size;
    uint32_t count;
    uint32_t data_off;
    uint8_t *index; /* 原版 count*0x28 / 重打包 count*0x30 */
    int repacked;   /* 0=原版 1=OGS2 PACK 1.0 */
    uint8_t *cache; /* 单条目缓存（重打包解压 / 文件后端条目字节） */
    size_t cache_cap;
    uint32_t cache_index; /* UINT32_MAX=空 */
    uint8_t *comp_cache; /* 文件后端+重打包：压缩字节暂存 */
    size_t comp_cap;
    uint32_t *name_hash; /* 名字哈希索引（0=空槽，否则条目号+1） */
} ogs2_pak;

typedef struct ogs2_pak_entry {
    char name[33];       /* 条目名，不带扩展名 */
    const uint8_t *data; /* 原版指向 pak 内部；重打包指向解压缓存 */
    size_t size;
} ogs2_pak_entry;

ogs2_err ogs2_pak_open(const uint8_t *data, size_t size, ogs2_pak *pak);
/* 文件后端打开：只读头+索引，条目按需 read_at。read_at/user
   由调用方持有，pak 存活期间保持有效。 */
ogs2_err ogs2_pak_open_file(ogs2_pak_read_at read_at, void *user,
                            size_t size, ogs2_pak *pak);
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
