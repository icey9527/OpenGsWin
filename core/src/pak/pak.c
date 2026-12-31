#include "ogs2_pak.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"
#include "ogs2_lzss.h"
#include "ogs2_inflate.h"

/* GswSys PACK 2.0：
   头 0x1C：magic(15) + ?(1) + 索引压缩大小 u32@0x10 + 条目数 u32@0x14
            + 数据区偏移 u32@0x18
   索引紧跟头：压缩长为 0 时直存，否则 XOR+LZSS；每条 0x28：名字 0x20 + 相对偏移 u32 + 大小 u32
   条目数据在 data_off + 相对偏移 处。 */
#define OGS2_PAK_HEADER_SIZE 0x1Cu
#define OGS2_PAK_ENTRY_SIZE 0x28u
#define OGS2_PAK_NAME_SIZE 0x20u
static const char ogs2_pak_magic[] = "GswSys PACK 2.0"; /* 15 字节 */
/* 重打包格式：头 0x1C 同布局，magic "OGS2 PACK 1.0"，索引明文紧跟头，
   每条 0x30：名字 0x20 + 相对偏移 + 压缩大小 + 原始大小 + method
   (0=store 1=deflate)；data_off 指向数据区。 */
static const char ogs2_repack_magic[] = "OGS2 PACK 1.0";
#define OGS2_REPACK_ENTRY_SIZE 0x30u

static ogs2_err repack_open(const uint8_t *data, size_t size, ogs2_pak *pak)
{
    uint32_t count = ogs2_rd32(data + 0x14);
    uint32_t data_off = ogs2_rd32(data + 0x18);
    size_t index_size = (size_t)count * OGS2_REPACK_ENTRY_SIZE;
    uint32_t i;
    if (index_size / OGS2_REPACK_ENTRY_SIZE != count ||
        data_off > size || index_size > size - OGS2_PAK_HEADER_SIZE ||
        OGS2_PAK_HEADER_SIZE + index_size > data_off)
        return OGS2_ERR_RANGE;
    pak->index = (uint8_t *)malloc(index_size ? index_size : 1);
    if (!pak->index)
        return OGS2_ERR_NOMEM;
    memcpy(pak->index, data + OGS2_PAK_HEADER_SIZE, index_size);
    for (i = 0; i < count; i++) {
        const uint8_t *e = pak->index + (size_t)i * OGS2_REPACK_ENTRY_SIZE;
        uint32_t rel = ogs2_rd32(e + 0x20);
        uint32_t comp = ogs2_rd32(e + 0x24);
        uint32_t method = ogs2_rd32(e + 0x2C);
        if (method > 1 || (method == 0 && comp != ogs2_rd32(e + 0x28)) ||
            (size_t)rel > size - data_off ||
            (size_t)comp > size - data_off - rel) {
            free(pak->index);
            memset(pak, 0, sizeof(*pak));
            return OGS2_ERR_RANGE;
        }
    }
    pak->data = data;
    pak->size = size;
    pak->count = count;
    pak->data_off = data_off;
    pak->repacked = 1;
    pak->cache_index = 0xFFFFFFFFu;
    return OGS2_OK;
}

ogs2_err ogs2_pak_open(const uint8_t *data, size_t size, ogs2_pak *pak)
{
    uint32_t idx_comp_size, count, data_off;
    uint8_t *idx_comp = NULL, *index = NULL;
    size_t index_size, out_len = 0, i;
    ogs2_err err;

    if (!data || !pak)
        return OGS2_ERR_INVAL;
    memset(pak, 0, sizeof(*pak));
    if (size < OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, ogs2_repack_magic, 13) == 0)
        return repack_open(data, size, pak);
    if (memcmp(data, ogs2_pak_magic, 15) != 0)
        return OGS2_ERR_FORMAT;

    idx_comp_size = ogs2_rd32(data + 0x10);
    count = ogs2_rd32(data + 0x14);
    data_off = ogs2_rd32(data + 0x18);

    if ((size_t)idx_comp_size > size - OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    if ((size_t)data_off > size)
        return OGS2_ERR_RANGE;
    index_size = (size_t)count * OGS2_PAK_ENTRY_SIZE;
    if (index_size / OGS2_PAK_ENTRY_SIZE != count)
        return OGS2_ERR_RANGE;

    if (!idx_comp_size && index_size > size - OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    index = (uint8_t *)malloc(index_size ? index_size : 1);
    if (!index)
        return OGS2_ERR_NOMEM;
    if (!idx_comp_size) {
        memcpy(index, data + OGS2_PAK_HEADER_SIZE, index_size);
    } else {
        idx_comp = (uint8_t *)malloc(idx_comp_size);
        if (!idx_comp) {
            err = OGS2_ERR_NOMEM;
            goto fail;
        }
        memcpy(idx_comp, data + OGS2_PAK_HEADER_SIZE, idx_comp_size);
        ogs2_xor_inplace(idx_comp, idx_comp_size);
        err = ogs2_lzss_decompress(idx_comp, idx_comp_size,
                                   index, index_size, &out_len);
        free(idx_comp);
        idx_comp = NULL;
        if (err != OGS2_OK)
            goto fail;
        if (out_len != index_size) {
            err = OGS2_ERR_FORMAT;
            goto fail;
        }
    }

    /* 每条条目的数据范围都必须落在文件内。 */
    for (i = 0; i < count; i++) {
        const uint8_t *e = index + i * OGS2_PAK_ENTRY_SIZE;
        uint32_t rel = ogs2_rd32(e + OGS2_PAK_NAME_SIZE);
        uint32_t entry_size = ogs2_rd32(e + OGS2_PAK_NAME_SIZE + 4);
        if ((size_t)rel > size - data_off ||
            (size_t)entry_size > size - data_off - rel) {
            err = OGS2_ERR_RANGE;
            goto fail;
        }
    }

    pak->data = data;
    pak->size = size;
    pak->count = count;
    pak->data_off = data_off;
    pak->index = index;
    return OGS2_OK;

fail:
    free(idx_comp);
    free(index);
    memset(pak, 0, sizeof(*pak));
    return err;
}

void ogs2_pak_close(ogs2_pak *pak)
{
    if (!pak)
        return;
    free(pak->index);
    free(pak->cache);
    memset(pak, 0, sizeof(*pak));
}

ogs2_err ogs2_pak_entry_at(const ogs2_pak *pak, uint32_t index,
                           ogs2_pak_entry *entry)
{
    const uint8_t *e;
    size_t name_len = 0;

    if (!pak || !pak->index || !entry)
        return OGS2_ERR_INVAL;
    if (index >= pak->count)
        return OGS2_ERR_RANGE;
    if (pak->repacked) {
        ogs2_pak *mp = (ogs2_pak *)pak; /* 解压缓存可变，单线程使用 */
        const uint8_t *re = pak->index + (size_t)index * OGS2_REPACK_ENTRY_SIZE;
        uint32_t rel = ogs2_rd32(re + 0x20);
        uint32_t comp = ogs2_rd32(re + 0x24);
        uint32_t raw = ogs2_rd32(re + 0x28);
        uint32_t method = ogs2_rd32(re + 0x2C);
        while (name_len < OGS2_PAK_NAME_SIZE && re[name_len] != 0)
            name_len++;
        memcpy(entry->name, re, name_len);
        entry->name[name_len] = '\0';
        entry->size = raw;
        if (method == 0) {
            entry->data = pak->data + pak->data_off + rel;
            return OGS2_OK;
        }
        if (mp->cache_index != index) {
            size_t out_len = 0;
            ogs2_err err;
            if (mp->cache_cap < raw) {
                uint8_t *nb = (uint8_t *)realloc(mp->cache, raw ? raw : 1);
                if (!nb)
                    return OGS2_ERR_NOMEM;
                mp->cache = nb;
                mp->cache_cap = raw;
            }
            mp->cache_index = 0xFFFFFFFFu;
            err = ogs2_inflate(pak->data + pak->data_off + rel, comp,
                               mp->cache, raw, &out_len);
            if (err != OGS2_OK)
                return err;
            mp->cache_index = index;
        }
        entry->data = mp->cache;
        return OGS2_OK;
    }
    e = pak->index + (size_t)index * OGS2_PAK_ENTRY_SIZE;
    while (name_len < OGS2_PAK_NAME_SIZE && e[name_len] != 0)
        name_len++;
    memcpy(entry->name, e, name_len);
    entry->name[name_len] = '\0';
    entry->data = pak->data + pak->data_off +
                  ogs2_rd32(e + OGS2_PAK_NAME_SIZE);
    entry->size = ogs2_rd32(e + OGS2_PAK_NAME_SIZE + 4);
    return OGS2_OK;
}

static int ogs2_pak_name_eq(const uint8_t *stored, const char *name)
{
    for (size_t pos = 0; pos < OGS2_PAK_NAME_SIZE; pos++) {
        uint8_t ca = stored[pos], cb = (uint8_t)name[pos];
        if (ca >= 'A' && ca <= 'Z')
            ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z')
            cb += 'a' - 'A';
        if (ca != cb)
            return 0;
        if (!ca)
            return 1;
    }
    return name[OGS2_PAK_NAME_SIZE] == 0;
}

ogs2_err ogs2_pak_find(const ogs2_pak *pak, const char *name,
                       ogs2_pak_entry *entry)
{
    size_t stride;
    if (!pak || !name || !entry)
        return OGS2_ERR_INVAL;
    if (pak->count && !pak->index)
        return OGS2_ERR_INVAL;
    stride = pak->repacked ? OGS2_REPACK_ENTRY_SIZE : OGS2_PAK_ENTRY_SIZE;
    for (uint32_t index = 0; index < pak->count; index++) {
        if (ogs2_pak_name_eq(pak->index + (size_t)index * stride, name))
            return ogs2_pak_entry_at(pak, index, entry);
    }
    return OGS2_ERR_RANGE;
}

ogs2_err ogs2_pak_set_find(const ogs2_pak *const *paks, size_t pak_count,
                           const char *name, ogs2_pak_entry *entry)
{
    size_t i;
    if (!paks || !name || !entry)
        return OGS2_ERR_INVAL;
    for (i = 0; i < pak_count; i++) {
        ogs2_err err;
        if (!paks[i])
            continue;
        err = ogs2_pak_find(paks[i], name, entry);
        if (err == OGS2_OK)
            return OGS2_OK;
        if (err != OGS2_ERR_RANGE)
            return err;
    }
    return OGS2_ERR_RANGE;
}
