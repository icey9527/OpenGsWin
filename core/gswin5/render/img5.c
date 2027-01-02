#include "ogs_gswin5.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "ogs2_endian.h"

/* IMG5 解码。格式见 ogs_gswin5.h，出处 yami gswin5
   GswPak/ImageCodec.cs。alpha 约定与 GsWin2 GRP 相同。 */

#define IMG5_HEADER 0x74u
#define IMG5_MAX_DIM 8192u
#define IMG5_MAX_PIXELS (16u * 1024u * 1024u)

int ogs5_img_is(const uint8_t *data, size_t size)
{
    uint32_t w, h, bpp;
    if (!data || size < IMG5_HEADER)
        return 0;
    if (ogs2_rd32(data + 0x0C) != IMG5_HEADER)
        return 0;
    w = ogs2_rd32(data + 0x14);
    h = ogs2_rd32(data + 0x18);
    bpp = ogs2_rd32(data + 0x1C);
    return w > 0 && w <= IMG5_MAX_DIM && h > 0 && h <= IMG5_MAX_DIM &&
           (bpp == 8 || bpp == 24 || bpp == 32);
}

ogs2_err ogs5_img_decode(const uint8_t *data, size_t size, ogs2_image *img)
{
    uint32_t comp_sz, raw_sz, w, h, bpp;
    size_t pixels, expect_raw, payload_len, i;
    const uint8_t *payload, *raw;
    uint8_t *raw_owned = NULL;
    uint16_t *px;
    uint8_t *alpha = NULL;
    int has_alpha = 0;

    if (!data || !img)
        return OGS2_ERR_INVAL;
    memset(img, 0, sizeof(*img));
    if (size < IMG5_HEADER)
        return OGS2_ERR_TRUNCATED;
    comp_sz = ogs2_rd32(data + 0x04);
    raw_sz = ogs2_rd32(data + 0x08);
    if (ogs2_rd32(data + 0x0C) != IMG5_HEADER)
        return OGS2_ERR_FORMAT;
    w = ogs2_rd32(data + 0x14);
    h = ogs2_rd32(data + 0x18);
    bpp = ogs2_rd32(data + 0x1C);
    if (w == 0 || h == 0 || w > IMG5_MAX_DIM || h > IMG5_MAX_DIM)
        return OGS2_ERR_FORMAT;
    if (bpp != 8 && bpp != 24 && bpp != 32)
        return OGS2_ERR_FORMAT;
    pixels = (size_t)w * h;
    if (pixels > IMG5_MAX_PIXELS)
        return OGS2_ERR_RANGE;
    expect_raw = (bpp == 8) ? 1024 + pixels : pixels * (bpp / 8);
    if (raw_sz != expect_raw)
        return OGS2_ERR_FORMAT;

    payload = data + IMG5_HEADER;
    payload_len = size - IMG5_HEADER;
    if (comp_sz != 0) {
        size_t out_len = 0;
        ogs2_err err;
        if (comp_sz > payload_len)
            return OGS2_ERR_TRUNCATED;
        raw_owned = (uint8_t *)malloc(expect_raw);
        if (!raw_owned)
            return OGS2_ERR_NOMEM;
        err = ogs2_lzss_decompress(payload, comp_sz, raw_owned,
                                   expect_raw, &out_len);
        if (err != OGS2_OK || out_len != expect_raw) {
            free(raw_owned);
            return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
        }
        raw = raw_owned;
    } else {
        if (payload_len < expect_raw)
            return OGS2_ERR_TRUNCATED;
        raw = payload;
    }

    if (bpp == 32) {
        for (i = 3; i < pixels * 4; i += 4)
            if (raw[i] != 0) { has_alpha = 1; break; }
    }
    px = (uint16_t *)malloc(pixels * 2 + (has_alpha ? pixels : 0) +
                            (bpp == 8 ? pixels : 0));
    if (!px) {
        free(raw_owned);
        return OGS2_ERR_NOMEM;
    }
    if (has_alpha)
        alpha = (uint8_t *)(px + pixels);
    if (bpp == 8)
        img->index = (uint8_t *)(px + pixels) + (has_alpha ? pixels : 0);

    if (bpp == 8) {
        uint16_t pal565[256];
        const uint8_t *idx = raw + 1024;
        for (i = 0; i < 256; i++) {
            const uint8_t *p = raw + i * 4;
            pal565[i] = ogs2_rgb565(p[2], p[1], p[0]);
        }
        for (i = 0; i < pixels; i++) {
            px[i] = pal565[idx[i]];
            img->index[i] = idx[i];
        }
    } else if (bpp == 24) {
        for (i = 0; i < pixels; i++)
            px[i] = ogs2_rgb565(raw[i * 3 + 2], raw[i * 3 + 1], raw[i * 3]);
    } else {
        for (i = 0; i < pixels; i++) {
            px[i] = ogs2_rgb565(raw[i * 4 + 2], raw[i * 4 + 1], raw[i * 4]);
            if (alpha)
                alpha[i] = raw[i * 4 + 3];
        }
    }
    free(raw_owned);

    img->width = (int)w;
    img->height = (int)h;
    /* 头 @0x20 flag=15 时 @0x24/@0x28 为放置坐标（立绘/OBG，
       真包 117 张）；此前丢弃，立绘全贴左上角偏 97-245px */
    if (ogs2_rd32(data + 0x20) == 15) {
        img->off_x = (int32_t)ogs2_rd32(data + 0x24);
        img->off_y = (int32_t)ogs2_rd32(data + 0x28);
    }
    img->has_alpha = has_alpha;
    img->px = px;
    img->alpha = alpha;
    img->colorkey = px[0];
    img->src_bpp = (int)bpp;
    return OGS2_OK;
}
