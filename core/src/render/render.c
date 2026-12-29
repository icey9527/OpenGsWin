#include "ogs2_render.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"

#define GRP_HEADER_SIZE 40u
#define GRP_MAGIC 0x0F53FFFFu
#define GRP_MAX_DIM 8192u
#define GRP_MAX_PIXELS (16u * 1024u * 1024u)

ogs2_err ogs2_grp_decode(const uint8_t *data, size_t size, ogs2_image *img)
{
    uint32_t comp_size, raw_size, w, h, bpp;
    size_t pixels, expect_raw, payload_len;
    const uint8_t *payload;
    uint8_t *raw = NULL, *rgba = NULL;
    int has_alpha = 0;
    size_t i;

    if (!data || !img)
        return OGS2_ERR_INVAL;
    memset(img, 0, sizeof(*img));
    if (size < GRP_HEADER_SIZE)
        return OGS2_ERR_TRUNCATED;

    comp_size = ogs2_rd32(data);
    raw_size = ogs2_rd32(data + 4);
    if (ogs2_rd32(data + 8) != GRP_MAGIC || ogs2_rd32(data + 12) != 1)
        return OGS2_ERR_FORMAT;
    w = ogs2_rd32(data + 16);
    h = ogs2_rd32(data + 20);
    bpp = ogs2_rd32(data + 24);
    if (w == 0 || h == 0 || w > GRP_MAX_DIM || h > GRP_MAX_DIM)
        return OGS2_ERR_FORMAT;
    if (bpp != 8 && bpp != 24 && bpp != 32)
        return OGS2_ERR_FORMAT;
    pixels = (size_t)w * h;
    if (pixels > GRP_MAX_PIXELS)
        return OGS2_ERR_RANGE;
    expect_raw = (bpp == 8) ? 1024 + pixels : pixels * (bpp / 8);
    if (raw_size != expect_raw)
        return OGS2_ERR_FORMAT;

    payload = data + GRP_HEADER_SIZE;
    payload_len = size - GRP_HEADER_SIZE;
    raw = (uint8_t *)malloc(expect_raw);
    if (!raw)
        return OGS2_ERR_NOMEM;
    if (comp_size != 0) {
        size_t out_len = 0;
        ogs2_err err;
        if (comp_size > payload_len) {
            free(raw);
            return OGS2_ERR_TRUNCATED;
        }
        err = ogs2_lzss_decompress(payload, comp_size, raw, expect_raw,
                                   &out_len);
        if (err != OGS2_OK || out_len != expect_raw) {
            free(raw);
            return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
        }
    } else {
        if (payload_len < expect_raw) {
            free(raw);
            return OGS2_ERR_TRUNCATED;
        }
        memcpy(raw, payload, expect_raw);
    }

    rgba = (uint8_t *)malloc(pixels * 4);
    if (!rgba) {
        free(raw);
        return OGS2_ERR_NOMEM;
    }

    if (bpp == 8) {
        const uint8_t *pal = raw;
        const uint8_t *idx = raw + 1024;
        for (i = 3; i < 1024; i += 4)
            if (pal[i] != 0)
                has_alpha = 1;
        for (i = 0; i < pixels; i++) {
            const uint8_t *p = pal + (size_t)idx[i] * 4;
            rgba[i * 4] = p[2];
            rgba[i * 4 + 1] = p[1];
            rgba[i * 4 + 2] = p[0];
            rgba[i * 4 + 3] = has_alpha ? p[3] : 255;
        }
    } else if (bpp == 24) {
        for (i = 0; i < pixels; i++) {
            rgba[i * 4] = raw[i * 3 + 2];
            rgba[i * 4 + 1] = raw[i * 3 + 1];
            rgba[i * 4 + 2] = raw[i * 3];
            rgba[i * 4 + 3] = 255;
        }
    } else {
        for (i = 3; i < pixels * 4; i += 4)
            if (raw[i] != 0)
                has_alpha = 1;
        for (i = 0; i < pixels; i++) {
            rgba[i * 4] = raw[i * 4 + 2];
            rgba[i * 4 + 1] = raw[i * 4 + 1];
            rgba[i * 4 + 2] = raw[i * 4];
            rgba[i * 4 + 3] = has_alpha ? raw[i * 4 + 3] : 255;
        }
    }
    free(raw);

    img->width = (int)w;
    img->height = (int)h;
    img->has_alpha = has_alpha;
    img->rgba = rgba;
    return OGS2_OK;
}

void ogs2_image_free(ogs2_image *img)
{
    if (!img)
        return;
    free(img->rgba);
    memset(img, 0, sizeof(*img));
}

ogs2_err ogs2_fb_init(ogs2_fb *fb, int width, int height)
{
    if (!fb || width <= 0 || height <= 0 ||
        width > (int)GRP_MAX_DIM || height > (int)GRP_MAX_DIM)
        return OGS2_ERR_INVAL;
    if ((size_t)width * (size_t)height > GRP_MAX_PIXELS)
        return OGS2_ERR_RANGE;
    fb->px = (uint16_t *)calloc((size_t)width * (size_t)height, 2);
    if (!fb->px)
        return OGS2_ERR_NOMEM;
    fb->width = width;
    fb->height = height;
    return OGS2_OK;
}

void ogs2_fb_free(ogs2_fb *fb)
{
    if (!fb)
        return;
    free(fb->px);
    memset(fb, 0, sizeof(*fb));
}

void ogs2_fb_clear(ogs2_fb *fb, uint16_t color)
{
    size_t i, n;
    if (!fb || !fb->px)
        return;
    n = (size_t)fb->width * (size_t)fb->height;
    for (i = 0; i < n; i++)
        fb->px[i] = color;
}

void ogs2_fb_fill_rect(ogs2_fb *fb, int x, int y, int w, int h,
                       uint16_t color)
{
    int x0, y0, x1, y1, xx, yy;
    if (!fb || !fb->px || w <= 0 || h <= 0)
        return;
    x0 = x < 0 ? 0 : x;
    y0 = y < 0 ? 0 : y;
    x1 = x + w > fb->width ? fb->width : x + w;
    y1 = y + h > fb->height ? fb->height : y + h;
    if (x + w < x || y + h < y)
        return; /* 整数溢出，视为无效矩形 */
    for (yy = y0; yy < y1; yy++)
        for (xx = x0; xx < x1; xx++)
            fb->px[(size_t)yy * fb->width + xx] = color;
}

/* 裁剪后源图与帧缓冲的交集，返回 0 表示完全在画面外。 */
static int clip_blit(const ogs2_fb *fb, const ogs2_image *img, int x, int y,
                     int *sx, int *sy, int *dx, int *dy, int *w, int *h)
{
    *sx = x < 0 ? -x : 0;
    *sy = y < 0 ? -y : 0;
    *dx = x < 0 ? 0 : x;
    *dy = y < 0 ? 0 : y;
    *w = img->width - *sx;
    *h = img->height - *sy;
    if (*w > fb->width - *dx)
        *w = fb->width - *dx;
    if (*h > fb->height - *dy)
        *h = fb->height - *dy;
    return *w > 0 && *h > 0;
}

void ogs2_fb_blit(ogs2_fb *fb, const ogs2_image *img, int x, int y)
{
    int sx, sy, dx, dy, w, h, xx, yy;
    if (!fb || !fb->px || !img || !img->rgba)
        return;
    if (!clip_blit(fb, img, x, y, &sx, &sy, &dx, &dy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint8_t *src =
            img->rgba + ((size_t)(sy + yy) * img->width + sx) * 4;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++, src += 4)
            dst[xx] = ogs2_rgb565(src[0], src[1], src[2]);
    }
}

static void expand565(uint16_t c, int *r, int *g, int *b)
{
    int r5 = (c >> 11) & 0x1F, g6 = (c >> 5) & 0x3F, b5 = c & 0x1F;
    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

void ogs2_fb_blit_alpha(ogs2_fb *fb, const ogs2_image *img, int x, int y,
                        int global_alpha)
{
    int sx, sy, dx, dy, w, h, xx, yy;
    if (!fb || !fb->px || !img || !img->rgba || global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_blit(fb, img, x, y, &sx, &sy, &dx, &dy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint8_t *src =
            img->rgba + ((size_t)(sy + yy) * img->width + sx) * 4;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++, src += 4) {
            int a = src[3] * global_alpha / 255;
            int dr, dg, db;
            if (a == 0)
                continue;
            if (a == 255) {
                dst[xx] = ogs2_rgb565(src[0], src[1], src[2]);
                continue;
            }
            expand565(dst[xx], &dr, &dg, &db);
            dst[xx] = ogs2_rgb565(
                (src[0] * a + dr * (255 - a)) / 255,
                (src[1] * a + dg * (255 - a)) / 255,
                (src[2] * a + db * (255 - a)) / 255);
        }
    }
}

void ogs2_fb_blit_rect(ogs2_fb *fb, const ogs2_image *img,
                       int dx, int dy, int sx, int sy, int w, int h,
                       int alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->rgba || w <= 0 || h <= 0)
        return;
    for (yy = 0; yy < h; yy++) {
        int ty = dy + yy, syy = sy + yy;
        if (ty < 0 || ty >= fb->height || syy < 0 || syy >= img->height)
            continue;
        for (xx = 0; xx < w; xx++) {
            int tx = dx + xx, sxx = sx + xx;
            const uint8_t *src;
            if (tx < 0 || tx >= fb->width || sxx < 0 || sxx >= img->width)
                continue;
            src = img->rgba + ((size_t)syy * img->width + sxx) * 4;
            if (alpha && src[3] == 0)
                continue;
            if (!alpha || src[3] == 255) {
                fb->px[(size_t)ty * fb->width + tx] =
                    ogs2_rgb565(src[0], src[1], src[2]);
            } else {
                int dr, dg, db, a = src[3];
                expand565(fb->px[(size_t)ty * fb->width + tx], &dr, &dg, &db);
                fb->px[(size_t)ty * fb->width + tx] = ogs2_rgb565(
                    (src[0] * a + dr * (255 - a)) / 255,
                    (src[1] * a + dg * (255 - a)) / 255,
                    (src[2] * a + db * (255 - a)) / 255);
            }
        }
    }
}

void ogs2_fb_blend(ogs2_fb *dst, const ogs2_fb *a, const ogs2_fb *b, int t)
{
    size_t i, n;
    if (!dst || !a || !b || !dst->px || !a->px || !b->px)
        return;
    if (dst->width != a->width || dst->height != a->height ||
        dst->width != b->width || dst->height != b->height)
        return;
    if (t < 0)
        t = 0;
    if (t > 255)
        t = 255;
    n = (size_t)dst->width * (size_t)dst->height;
    for (i = 0; i < n; i++) {
        int ar, ag, ab, br, bg, bb;
        expand565(a->px[i], &ar, &ag, &ab);
        expand565(b->px[i], &br, &bg, &bb);
        dst->px[i] = ogs2_rgb565((ar * (255 - t) + br * t) / 255,
                                 (ag * (255 - t) + bg * t) / 255,
                                 (ab * (255 - t) + bb * t) / 255);
    }
}

void ogs2_fade_start(ogs2_fade *fade, const ogs2_fb *from,
                     const ogs2_fb *to, int total_frames)
{
    if (!fade)
        return;
    fade->from = from;
    fade->to = to;
    fade->total_frames = total_frames > 0 ? total_frames : 1;
    fade->done_frames = 0;
}

int ogs2_fade_advance(ogs2_fade *fade, int frames)
{
    if (!fade)
        return 1;
    if (frames > 0)
        fade->done_frames += frames;
    if (fade->done_frames > fade->total_frames)
        fade->done_frames = fade->total_frames;
    return fade->done_frames >= fade->total_frames;
}

void ogs2_fade_render(const ogs2_fade *fade, ogs2_fb *dst)
{
    int t;
    if (!fade || !fade->from || !fade->to || !dst)
        return;
    t = fade->done_frames * 255 / fade->total_frames;
    ogs2_fb_blend(dst, fade->from, fade->to, t);
}
