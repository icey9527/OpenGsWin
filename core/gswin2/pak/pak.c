#include "ogs2_pak.h"

#include <stdlib.h>
#include <string.h>

#include "ogs2_endian.h"
#include "ogs2_lzss.h"
#include "ogs2_inflate.h"

/* GswSys PACK 2.0：
   头 0x1C：magic(15) + ?(1) + 索引压缩大小 u32@0x10 + 条目数 u32@0x14
            + 数据区偏移 u32@0x18
   索引紧跟头：压缩长为 0 时直存，否则 XOR+LZSS；每条 0x28：名字 0x20 + 相对偏移 u32 + 大小 u32
   条目数据在 data_off + 相对偏移 处。
   双后端：内存（data 指针零拷贝）/ 文件（read_at 按条目读，
   低内存平台如 PSV 不整包进内存，条目进单条目缓存）。 */
#define OGS2_PAK_HEADER_SIZE 0x1Cu
#define OGS2_PAK_ENTRY_SIZE 0x28u
#define OGS2_PAK_NAME_SIZE 0x20u
static const char ogs2_pak_magic[] = "GswSys PACK 2.0"; /* 15 字节 */
/* 重打包格式：头 0x1C 同布局，magic "OGS2 PACK 1.0"，索引明文紧跟头，
   每条 0x30：名字 0x20 + 相对偏移 + 压缩大小 + 原始大小 + method
   (0=store 1=deflate)；data_off 指向数据区。 */
static const char ogs2_repack_magic[] = "OGS2 PACK 1.0";
#define OGS2_REPACK_ENTRY_SIZE 0x30u

/* 名字哈希（核心共用，全端受益）：原线性扫近千条/次，启动与
   运行期每图/每音都查；打开时按索引顺序建开放寻址表，
   重名只留首条（与线性查找语义一致），表约 count*8 字节。 */
static uint32_t pak_name_hash(const uint8_t *name, size_t max_len)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < max_len && name[i]; i++) {
        uint8_t c = name[i];
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 'a' - 'A');
        h = (h ^ c) * 16777619u;
    }
    return h;
}
static int pak_name_eq_fwd(const uint8_t *stored, const char *name);
static void pak_build_hash(ogs2_pak *pak)
{
    size_t cap = 16, stride;
    uint32_t i;
    while (cap < (size_t)pak->count * 2)
        cap *= 2;
    pak->name_hash = (uint32_t *)calloc(cap, sizeof(uint32_t));
    if (!pak->name_hash)
        return; /* 低内存分配失败回退线性查找 */
    stride = pak->repacked ? OGS2_REPACK_ENTRY_SIZE : OGS2_PAK_ENTRY_SIZE;
    for (i = 0; i < pak->count; i++) {
        const uint8_t *e = pak->index + (size_t)i * stride;
        size_t slot = pak_name_hash(e, OGS2_PAK_NAME_SIZE) & (cap - 1);
        int dup = 0;
        while (pak->name_hash[slot]) {
            const uint8_t *o = pak->index +
                (size_t)(pak->name_hash[slot] - 1) * stride;
            char tmp[OGS2_PAK_NAME_SIZE + 1];
            size_t n = 0;
            while (n < OGS2_PAK_NAME_SIZE && e[n]) { tmp[n] = (char)e[n]; n++; }
            tmp[n] = '\0';
            if (pak_name_eq_fwd(o, tmp)) { dup = 1; break; }
            slot = (slot + 1) & (cap - 1);
        }
        if (!dup)
            pak->name_hash[slot] = i + 1;
    }
    /* cap 存进表外不可见处：用 cache_cap 无关字段不合适，
       改由 count 推导（查找时同样算法） */
}
static size_t pak_hash_cap(uint32_t count)
{
    size_t cap = 16;
    while (cap < (size_t)count * 2)
        cap *= 2;
    return cap;
}

typedef struct {
    const uint8_t *data;
    ogs2_pak_read_at read_at;
    void *read_user;
    size_t size;
} pak_src;

static int src_fetch(const pak_src *src, size_t off, uint8_t *buf,
                     size_t len)
{
    if (off > src->size || len > src->size - off)
        return 0;
    if (src->data) {
        memcpy(buf, src->data + off, len);
        return 1;
    }
    return src->read_at(src->read_user, off, buf, len);
}

static ogs2_err repack_open(const pak_src *src, const uint8_t *header,
                            ogs2_pak *pak)
{
    uint32_t count = ogs2_rd32(header + 0x14);
    uint32_t data_off = ogs2_rd32(header + 0x18);
    size_t index_size = (size_t)count * OGS2_REPACK_ENTRY_SIZE;
    uint32_t i;
    if (index_size / OGS2_REPACK_ENTRY_SIZE != count ||
        data_off > src->size ||
        index_size > src->size - OGS2_PAK_HEADER_SIZE ||
        OGS2_PAK_HEADER_SIZE + index_size > data_off)
        return OGS2_ERR_RANGE;
    pak->index = (uint8_t *)malloc(index_size ? index_size : 1);
    if (!pak->index)
        return OGS2_ERR_NOMEM;
    if (!src_fetch(src, OGS2_PAK_HEADER_SIZE, pak->index, index_size)) {
        free(pak->index);
        memset(pak, 0, sizeof(*pak));
        return OGS2_ERR_TRUNCATED;
    }
    for (i = 0; i < count; i++) {
        const uint8_t *e = pak->index + (size_t)i * OGS2_REPACK_ENTRY_SIZE;
        uint32_t rel = ogs2_rd32(e + 0x20);
        uint32_t comp = ogs2_rd32(e + 0x24);
        uint32_t method = ogs2_rd32(e + 0x2C);
        if (method > 1 || (method == 0 && comp != ogs2_rd32(e + 0x28)) ||
            (size_t)rel > src->size - data_off ||
            (size_t)comp > src->size - data_off - rel) {
            free(pak->index);
            memset(pak, 0, sizeof(*pak));
            return OGS2_ERR_RANGE;
        }
    }
    pak->data = src->data;
    pak->read_at = src->read_at;
    pak->read_user = src->read_user;
    pak->size = src->size;
    pak->count = count;
    pak->data_off = data_off;
    pak->repacked = 1;
    pak->cache_index = 0xFFFFFFFFu;
    pak_build_hash(pak);
    return OGS2_OK;
}

static ogs2_err pak_open_src(const pak_src *src, ogs2_pak *pak)
{
    uint8_t header[OGS2_PAK_HEADER_SIZE];
    uint32_t idx_comp_size, count, data_off;
    uint8_t *idx_comp = NULL, *index = NULL;
    size_t index_size, out_len = 0, i;
    ogs2_err err;

    memset(pak, 0, sizeof(*pak));
    if (src->size < OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    if (!src_fetch(src, 0, header, sizeof(header)))
        return OGS2_ERR_TRUNCATED;
    if (memcmp(header, ogs2_repack_magic, 13) == 0)
        return repack_open(src, header, pak);
    if (memcmp(header, ogs2_pak_magic, 15) != 0)
        return OGS2_ERR_FORMAT;

    idx_comp_size = ogs2_rd32(header + 0x10);
    count = ogs2_rd32(header + 0x14);
    data_off = ogs2_rd32(header + 0x18);

    if ((size_t)idx_comp_size > src->size - OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    if ((size_t)data_off > src->size)
        return OGS2_ERR_RANGE;
    index_size = (size_t)count * OGS2_PAK_ENTRY_SIZE;
    if (index_size / OGS2_PAK_ENTRY_SIZE != count)
        return OGS2_ERR_RANGE;

    if (!idx_comp_size && index_size > src->size - OGS2_PAK_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;
    index = (uint8_t *)malloc(index_size ? index_size : 1);
    if (!index)
        return OGS2_ERR_NOMEM;
    if (!idx_comp_size) {
        if (!src_fetch(src, OGS2_PAK_HEADER_SIZE, index, index_size)) {
            err = OGS2_ERR_TRUNCATED;
            goto fail;
        }
    } else {
        idx_comp = (uint8_t *)malloc(idx_comp_size);
        if (!idx_comp) {
            err = OGS2_ERR_NOMEM;
            goto fail;
        }
        if (!src_fetch(src, OGS2_PAK_HEADER_SIZE, idx_comp,
                       idx_comp_size)) {
            err = OGS2_ERR_TRUNCATED;
            goto fail;
        }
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
        if ((size_t)rel > src->size - data_off ||
            (size_t)entry_size > src->size - data_off - rel) {
            err = OGS2_ERR_RANGE;
            goto fail;
        }
    }

    pak->data = src->data;
    pak->read_at = src->read_at;
    pak->read_user = src->read_user;
    pak->size = src->size;
    pak->count = count;
    pak->data_off = data_off;
    pak->index = index;
    pak->cache_index = 0xFFFFFFFFu;
    pak_build_hash(pak);
    return OGS2_OK;

fail:
    free(idx_comp);
    free(index);
    memset(pak, 0, sizeof(*pak));
    return err;
}

ogs2_err ogs2_pak_open(const uint8_t *data, size_t size, ogs2_pak *pak)
{
    pak_src src;
    if (!data || !pak)
        return OGS2_ERR_INVAL;
    src.data = data;
    src.read_at = NULL;
    src.read_user = NULL;
    src.size = size;
    return pak_open_src(&src, pak);
}

ogs2_err ogs2_pak_open_file(ogs2_pak_read_at read_at, void *user,
                            size_t size, ogs2_pak *pak)
{
    pak_src src;
    if (!read_at || !pak)
        return OGS2_ERR_INVAL;
    src.data = NULL;
    src.read_at = read_at;
    src.read_user = user;
    src.size = size;
    return pak_open_src(&src, pak);
}

void ogs2_pak_close(ogs2_pak *pak)
{
    if (!pak)
        return;
    free(pak->index);
    free(pak->cache);
    free(pak->comp_cache);
    free(pak->name_hash);
    memset(pak, 0, sizeof(*pak));
}

static ogs2_err ensure_buf(uint8_t **buf, size_t *cap, size_t need)
{
    if (*cap < need) {
        uint8_t *nb = (uint8_t *)realloc(*buf, need ? need : 1);
        if (!nb)
            return OGS2_ERR_NOMEM;
        *buf = nb;
        *cap = need;
    }
    return OGS2_OK;
}

/* 文件后端：把 [off, off+len) 读进单条目缓存。 */
static ogs2_err file_entry_read(ogs2_pak *mp, uint32_t index,
                                size_t off, size_t len,
                                const uint8_t **out)
{
    ogs2_err err;
    if (mp->cache_index == index) {
        *out = mp->cache;
        return OGS2_OK;
    }
    err = ensure_buf(&mp->cache, &mp->cache_cap, len);
    if (err != OGS2_OK)
        return err;
    mp->cache_index = 0xFFFFFFFFu;
    if (len && !mp->read_at(mp->read_user, off, mp->cache, len))
        return OGS2_ERR_TRUNCATED;
    mp->cache_index = index;
    *out = mp->cache;
    return OGS2_OK;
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
            if (!pak->read_at) {
                entry->data = pak->data + pak->data_off + rel;
                return OGS2_OK;
            }
            return file_entry_read(mp, index,
                                   (size_t)pak->data_off + rel, raw,
                                   &entry->data);
        }
        if (mp->cache_index != index) {
            const uint8_t *comp_data;
            size_t out_len = 0;
            ogs2_err err = ensure_buf(&mp->cache, &mp->cache_cap, raw);
            if (err != OGS2_OK)
                return err;
            if (pak->read_at) {
                err = ensure_buf(&mp->comp_cache, &mp->comp_cap, comp);
                if (err != OGS2_OK)
                    return err;
                if (comp && !pak->read_at(pak->read_user,
                                          (size_t)pak->data_off + rel,
                                          mp->comp_cache, comp))
                    return OGS2_ERR_TRUNCATED;
                comp_data = mp->comp_cache;
            } else {
                comp_data = pak->data + pak->data_off + rel;
            }
            mp->cache_index = 0xFFFFFFFFu;
            err = ogs2_inflate(comp_data, comp, mp->cache, raw, &out_len);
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
    entry->size = ogs2_rd32(e + OGS2_PAK_NAME_SIZE + 4);
    if (pak->read_at)
        return file_entry_read((ogs2_pak *)pak, index,
                               (size_t)pak->data_off +
                                   ogs2_rd32(e + OGS2_PAK_NAME_SIZE),
                               entry->size, &entry->data);
    entry->data = pak->data + pak->data_off +
                  ogs2_rd32(e + OGS2_PAK_NAME_SIZE);
    return OGS2_OK;
}

static int pak_name_eq_fwd(const uint8_t *stored, const char *name)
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
    if (pak->name_hash) {
        size_t cap = pak_hash_cap(pak->count);
        size_t slot = pak_name_hash((const uint8_t *)name,
                                    OGS2_PAK_NAME_SIZE) & (cap - 1);
        while (pak->name_hash[slot]) {
            uint32_t index = pak->name_hash[slot] - 1;
            if (pak_name_eq_fwd(pak->index + (size_t)index * stride, name))
                return ogs2_pak_entry_at(pak, index, entry);
            slot = (slot + 1) & (cap - 1);
        }
        return OGS2_ERR_RANGE;
    }
    for (uint32_t index = 0; index < pak->count; index++) {
        if (pak_name_eq_fwd(pak->index + (size_t)index * stride, name))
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
