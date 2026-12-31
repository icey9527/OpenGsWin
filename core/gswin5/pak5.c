#include "ogs_gswin5.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "../src/common/ogs2_endian.h"

/* DataPack5 读取。格式见 ogs_gswin5.h，出处 yami gswin5
   GswPak/PakArchive.cs 与 opcode5 datapack5_4320E0.asm。 */

#define PAK5_HEADER 0x48u
#define PAK5_ENTRY 0x68u
#define PAK5_NAME 0x40u

ogs2_err ogs5_pak_open(const uint8_t *data, size_t size, ogs5_pak *pak)
{
    uint32_t idx_comp, count, data_off, idx_off, stride;
    size_t idx_raw, out_len = 0;
    ogs2_err err;

    if (!data || !pak)
        return OGS2_ERR_INVAL;
    memset(pak, 0, sizeof(*pak));
    if (size < PAK5_HEADER)
        return OGS2_ERR_TRUNCATED;
    if (memcmp(data, "DataPack5", 9) != 0)
        return OGS2_ERR_FORMAT;
    idx_comp = ogs2_rd32(data + 0x34);
    count = ogs2_rd32(data + 0x3C);
    data_off = ogs2_rd32(data + 0x40);
    idx_off = ogs2_rd32(data + 0x44);
    if (count > 100000u)
        return OGS2_ERR_RANGE;
    if ((size_t)idx_off > size || (size_t)idx_comp > size - idx_off)
        return OGS2_ERR_TRUNCATED;
    if ((size_t)data_off > size)
        return OGS2_ERR_RANGE;

    stride = (ogs2_rd32(data + 0x30) >> 16) == 5 ? PAK5_ENTRY : 0x48u;
    idx_raw = (size_t)count * stride;
    if (!idx_comp && idx_raw > size - idx_off)
        return OGS2_ERR_TRUNCATED;
    pak->index = (uint8_t *)malloc(idx_raw ? idx_raw : 1);
    if (!pak->index)
        return OGS2_ERR_NOMEM;
    if (!idx_comp) {
        memcpy(pak->index, data + idx_off, idx_raw);
    } else {
        uint8_t *copy = NULL;
        if (data[0x38]) {
            copy = (uint8_t *)malloc(idx_comp);
            if (!copy) {
                ogs5_pak_close(pak);
                return OGS2_ERR_NOMEM;
            }
            memcpy(copy, data + idx_off, idx_comp);
            ogs5_save_crypt(copy, idx_comp, data[0x38]);
        }
        err = ogs2_lzss_decompress(copy ? copy : data + idx_off, idx_comp,
                                   pak->index, idx_raw, &out_len);
        free(copy);
        if (err != OGS2_OK || out_len != idx_raw) {
            ogs5_pak_close(pak);
            return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
        }
    }
    pak->index_stride = stride;
    pak->data = data;
    pak->size = size;
    pak->count = count;
    pak->data_off = data_off;
    memcpy(pak->game_id, data + 0x10, 16);
    pak->game_id[16] = 0;
    return OGS2_OK;
}

void ogs5_pak_close(ogs5_pak *pak)
{
    if (!pak)
        return;
    free(pak->index);
    memset(pak, 0, sizeof(*pak));
}

ogs2_err ogs5_pak_entry_at(const ogs5_pak *pak, uint32_t index,
                           ogs5_pak_entry *entry)
{
    const uint8_t *e;
    uint32_t rel, sz;
    size_t name_len;

    if (!pak || !entry)
        return OGS2_ERR_INVAL;
    if (index >= pak->count)
        return OGS2_ERR_RANGE;
    e = pak->index + (size_t)index * pak->index_stride;
    name_len = 0;
    while (name_len < PAK5_NAME && e[name_len])
        name_len++;
    memcpy(entry->name, e, name_len);
    entry->name[name_len] = 0;
    rel = ogs2_rd32(e + 0x40);
    sz = ogs2_rd32(e + 0x44);
    if ((size_t)rel > pak->size - pak->data_off ||
        (size_t)sz > pak->size - pak->data_off - rel)
        return OGS2_ERR_TRUNCATED;
    entry->data = pak->data + pak->data_off + rel;
    entry->size = sz;
    return OGS2_OK;
}

static int name_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb)
            return 0;
    }
    return *a == *b;
}

ogs2_err ogs5_pak_find(const ogs5_pak *pak, const char *name,
                       ogs5_pak_entry *entry)
{
    uint32_t i;
    if (!pak || !name || !entry)
        return OGS2_ERR_INVAL;
    for (i = 0; i < pak->count; i++) {
        ogs2_err err = ogs5_pak_entry_at(pak, i, entry);
        if (err != OGS2_OK)
            return err;
        if (name_eq_ci(entry->name, name))
            return OGS2_OK;
    }
    return OGS2_ERR_RANGE;
}
