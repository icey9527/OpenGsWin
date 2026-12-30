#include "ogs2_render.h"
#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"

#define GRP_HEADER_SIZE 40u
#define GRP_MAGIC 0x0F53FFFFu
#define GRP_MAX_DIM 8192u
#define GRP_MAX_PIXELS (16u * 1024u * 1024u)

/* x/255 精确整数式（x<=255*255）：免除法，低配 CPU 友好。 */
static int div255(int x)
{
    return (x + (x >> 8) + 1) >> 8;
}

/* RGB565 按 alpha 混合：src 盖 dst，a 0..255。通道展开到 8bit 后
   整数混合再压回，与旧 RGBA 路径结果一致（源色已量化到 565）。 */
/* RGB565 打包混合：R/B 两通道并行乘加，G 单独。a 0..255，
   结果与逐通道展开混合差 <=1 LSB（仅转场中间帧）。 */
static uint16_t blend565(uint16_t dst, uint16_t src, int a)
{
    int ia = 255 - a;
    uint32_t s_rb = ((uint32_t)(src & 0xF800) << 8) | (src & 0x001F);
    uint32_t d_rb = ((uint32_t)(dst & 0xF800) << 8) | (dst & 0x001F);
    uint32_t y = s_rb * (uint32_t)a + d_rb * (uint32_t)ia;
    uint32_t rb = ((y + ((y >> 8) & 0x00FF00FFu) + 0x00010001u) >> 8) &
                  0x00F8001Fu;
    int g = ((src >> 5) & 63) * a + ((dst >> 5) & 63) * ia;
    g = (g + (g >> 8) + 1) >> 8;
    return (uint16_t)(((rb >> 8) & 0xF800) | (g << 5) | (rb & 0x001F));
}

ogs2_err ogs2_grp_decode(const uint8_t *data, size_t size, ogs2_image *img)
{
    uint32_t comp_size, raw_size, w, h, bpp;
    size_t pixels, expect_raw, payload_len;
    const uint8_t *payload, *raw;
    uint8_t *raw_owned = NULL;
    uint16_t *px;
    uint8_t *alpha = NULL;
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
    if (comp_size != 0) {
        size_t out_len = 0;
        ogs2_err err;
        if (comp_size > payload_len)
            return OGS2_ERR_TRUNCATED;
        raw_owned = (uint8_t *)malloc(expect_raw);
        if (!raw_owned)
            return OGS2_ERR_NOMEM;
        err = ogs2_lzss_decompress(payload, comp_size, raw_owned,
                                   expect_raw, &out_len);
        if (err != OGS2_OK || out_len != expect_raw) {
            free(raw_owned);
            return err != OGS2_OK ? err : OGS2_ERR_FORMAT;
        }
        raw = raw_owned;
    } else {
        if (payload_len < expect_raw)
            return OGS2_ERR_TRUNCATED;
        raw = payload; /* 未压缩：零拷贝直读，省一次整图复制 */
    }

    /* 原版：8bpp 调色板 alpha 丢弃（FUN_0042bd60），24bpp alpha=0，
       只有 32bpp 保留 alpha；全零=无 alpha 信息而非不透明标记。 */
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
            img->index[i] = idx[i]; /* SYSG001M/402 像素编号命中 */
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
    img->has_alpha = has_alpha;
    img->px = px;
    img->alpha = alpha;
    img->colorkey = px[0]; /* 原版色键=左上角像素 (0,0) */
    img->src_bpp = (int)bpp;
    return OGS2_OK;
}

void ogs2_image_free(ogs2_image *img)
{
    if (!img)
        return;
    free(img->px);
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
    if ((color & 0xFF) == (color >> 8)) {
        memset(fb->px, color & 0xFF, n * 2);
        return;
    }
    for (i = 0; i < n; i++)
        fb->px[i] = color;
}

void ogs2_fb_fill_rect(ogs2_fb *fb, int x, int y, int w, int h,
                       uint16_t color)
{
    int x0, y0, x1, y1, xx, yy;
    if (!fb || !fb->px || w <= 0 || h <= 0)
        return;
    if (x + w < x || y + h < y)
        return;
    x0 = x < 0 ? 0 : x;
    y0 = y < 0 ? 0 : y;
    x1 = x + w > fb->width ? fb->width : x + w;
    y1 = y + h > fb->height ? fb->height : y + h;
    for (yy = y0; yy < y1; yy++) {
        uint16_t *dst = fb->px + (size_t)yy * fb->width;
        for (xx = x0; xx < x1; xx++)
            dst[xx] = color;
    }
}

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
    int sx, sy, dx, dy, w, h, yy;
    if (!fb || !fb->px || !img || !img->px)
        return;
    if (!clip_blit(fb, img, x, y, &sx, &sy, &dx, &dy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++)
        memcpy(fb->px + (size_t)(dy + yy) * fb->width + dx,
               img->px + (size_t)(sy + yy) * img->width + sx,
               (size_t)w * 2);
}

void ogs2_fb_blit_alpha(ogs2_fb *fb, const ogs2_image *img, int x, int y,
                        int global_alpha)
{
    int sx, sy, dx, dy, w, h, xx, yy;
    if (!fb || !fb->px || !img || !img->px || global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_blit(fb, img, x, y, &sx, &sy, &dx, &dy, &w, &h))
        return;
    if (!img->alpha && global_alpha == 255) {
        ogs2_fb_blit(fb, img, x, y);
        return;
    }
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src =
            img->px + (size_t)(sy + yy) * img->width + sx;
        const uint8_t *sa =
            img->alpha ? img->alpha + (size_t)(sy + yy) * img->width + sx
                       : NULL;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            int a = sa ? div255(sa[xx] * global_alpha) : global_alpha;
            if (a == 0)
                continue;
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a);
        }
    }
}

void ogs2_fb_blit_rect(ogs2_fb *fb, const ogs2_image *img,
                       int dx, int dy, int sx, int sy, int w, int h,
                       int alpha)
{
    int xx, yy, cw, ch;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0)
        return;
    /* 一次裁剪到源图与帧缓冲交集，内层无分支检查。 */
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    cw = img->width - sx;
    if (w > cw) w = cw;
    if (w > fb->width - dx) w = fb->width - dx;
    ch = img->height - sy;
    if (h > ch) h = ch;
    if (h > fb->height - dy) h = fb->height - dy;
    if (w <= 0 || h <= 0)
        return;
    if (!alpha || !img->alpha) {
        for (yy = 0; yy < h; yy++)
            memcpy(fb->px + (size_t)(dy + yy) * fb->width + dx,
                   img->px + (size_t)(sy + yy) * img->width + sx,
                   (size_t)w * 2);
        return;
    }
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        const uint8_t *sa = img->alpha + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            int a = sa[xx];
            if (a == 0)
                continue;
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a);
        }
    }
}

void ogs2_fb_blit_rect_alpha(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int sx, int sy, int w, int h,
                             int global_alpha)
{
    int xx, yy, cw, ch;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    cw = img->width - sx;
    if (w > cw) w = cw;
    if (w > fb->width - dx) w = fb->width - dx;
    ch = img->height - sy;
    if (h > ch) h = ch;
    if (h > fb->height - dy) h = fb->height - dy;
    if (w <= 0 || h <= 0)
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        const uint8_t *sa = img->alpha
            ? img->alpha + (size_t)(sy + yy) * img->width + sx : NULL;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            int a = sa ? div255(sa[xx] * global_alpha) : global_alpha;
            if (a == 0)
                continue;
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a);
        }
    }
}

/* 水平盒模糊：逐行滑动窗口和，采样 x 钳制到源矩形 [sx,sx+w)
   （边缘复制）。通道展开 8bit 求平均（四舍五入），alpha 无平面
   时恒 255。原版 alpha+2r=256，r 最大 128，滑动和 O(w)。 */
void ogs2_fb_blit_rect_blur_alpha(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h, int global_alpha,
                                  int blur_r)
{
    int xx, yy, win;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (blur_r <= 0) {
        ogs2_fb_blit_rect_alpha(fb, img, dx, dy, sx, sy, w, h,
                                global_alpha);
        return;
    }
    if (blur_r > 512)
        blur_r = 512;
    win = 2 * blur_r + 1;
    for (yy = 0; yy < h; yy++) {
        int ty = dy + yy, syy = sy + yy, k;
        long sr = 0, sg = 0, sb = 0, sa = 0;
        if (ty < 0 || ty >= fb->height || syy < 0 || syy >= img->height)
            continue;
        for (k = -blur_r; k <= blur_r; k++) {
            int cx = k < 0 ? 0 : k >= w ? w - 1 : k;
            size_t si = (size_t)syy * img->width + (sx + cx);
            uint16_t p = (sx + cx >= 0 && sx + cx < img->width)
                             ? img->px[si] : 0;
            sr += ((p >> 11) & 31) << 3;
            sg += ((p >> 5) & 63) << 2;
            sb += (p & 31) << 3;
            sa += img->alpha && sx + cx >= 0 && sx + cx < img->width
                      ? img->alpha[si] : 255;
        }
        for (xx = 0; xx < w; xx++) {
            int tx = dx + xx;
            if (tx >= 0 && tx < fb->width) {
                int a = div255((int)((sa + win / 2) / win) *
                               global_alpha);
                if (a > 0) {
                    uint16_t src = ogs2_rgb565(
                        (int)((sr + win / 2) / win),
                        (int)((sg + win / 2) / win),
                        (int)((sb + win / 2) / win));
                    uint16_t *dst =
                        &fb->px[(size_t)ty * fb->width + tx];
                    *dst = a == 255 ? src : blend565(*dst, src, a);
                }
            }
            if (xx + 1 < w) {
                int ox = xx - blur_r, nx = xx + blur_r + 1, c;
                size_t si;
                uint16_t p;
                c = ox < 0 ? 0 : ox;
                si = (size_t)syy * img->width + (sx + c);
                p = (sx + c >= 0 && sx + c < img->width) ? img->px[si] : 0;
                sr -= ((p >> 11) & 31) << 3;
                sg -= ((p >> 5) & 63) << 2;
                sb -= (p & 31) << 3;
                sa -= img->alpha && sx + c >= 0 && sx + c < img->width
                          ? img->alpha[si] : 255;
                c = nx >= w ? w - 1 : nx;
                si = (size_t)syy * img->width + (sx + c);
                p = (sx + c >= 0 && sx + c < img->width) ? img->px[si] : 0;
                sr += ((p >> 11) & 31) << 3;
                sg += ((p >> 5) & 63) << 2;
                sb += (p & 31) << 3;
                sa += img->alpha && sx + c >= 0 && sx + c < img->width
                          ? img->alpha[si] : 255;
            }
        }
    }
}

void ogs2_fb_blit_scaled_alpha(ogs2_fb *fb, const ogs2_image *img,
                               int dx, int dy, int dw, int dh,
                               int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || dw <= 0 || dh <= 0 ||
        global_alpha <= 0 || img->width <= 0 || img->height <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    for (yy = 0; yy < dh; yy++) {
        int ty = dy + yy;
        int sy;
        if (ty < 0 || ty >= fb->height)
            continue;
        sy = yy * img->height / dh;
        for (xx = 0; xx < dw; xx++) {
            int tx = dx + xx;
            int sx, a;
            uint16_t src;
            if (tx < 0 || tx >= fb->width)
                continue;
            sx = xx * img->width / dw;
            src = img->px[(size_t)sy * img->width + sx];
            a = img->alpha
                    ? div255(img->alpha[(size_t)sy * img->width + sx] *
                             global_alpha)
                    : global_alpha;
            if (a == 0)
                continue;
            fb->px[(size_t)ty * fb->width + tx] =
                a == 255 ? src
                         : blend565(fb->px[(size_t)ty * fb->width + tx],
                                    src, a);
        }
    }
}


static uint16_t add565(uint16_t dst, uint16_t src, int a)
{
    int r = ((dst >> 11) & 31) + div255(((src >> 11) & 31) * a);
    int g = ((dst >> 5) & 63) + div255(((src >> 5) & 63) * a);
    int b = (dst & 31) + div255((src & 31) * a);
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void ogs2_fb_blit_rect_key(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy, int w, int h)
{
    int xx, yy, cw, ch;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0)
        return;
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    cw = img->width - sx; if (w > cw) w = cw;
    if (w > fb->width - dx) w = fb->width - dx;
    ch = img->height - sy; if (h > ch) h = ch;
    if (h > fb->height - dy) h = fb->height - dy;
    if (w <= 0 || h <= 0)
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++)
            if (src[xx] != img->colorkey)
                dst[xx] = src[xx];
    }
}

void ogs2_fb_blit_key(ogs2_fb *fb, const ogs2_image *img, int x, int y)
{
    if (!img)
        return;
    ogs2_fb_blit_rect_key(fb, img, x, y, 0, 0, img->width, img->height);
}

void ogs2_fb_blit_rect_add(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy, int w, int h,
                           int global_alpha)
{
    int xx, yy, cw, ch;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    cw = img->width - sx; if (w > cw) w = cw;
    if (w > fb->width - dx) w = fb->width - dx;
    ch = img->height - sy; if (h > ch) h = ch;
    if (h > fb->height - dy) h = fb->height - dy;
    if (w <= 0 || h <= 0)
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        const uint8_t *sa = img->alpha
            ? img->alpha + (size_t)(sy + yy) * img->width + sx : NULL;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            int a = sa ? div255(sa[xx] * global_alpha) : global_alpha;
            if (a)
                dst[xx] = add565(dst[xx], src[xx], a);
        }
    }
}

void ogs2_fb_blit_scaled_add(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int dw, int dh,
                             int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || dw <= 0 || dh <= 0 ||
        global_alpha <= 0 || img->width <= 0 || img->height <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    for (yy = 0; yy < dh; yy++) {
        int ty = dy + yy, sy;
        if (ty < 0 || ty >= fb->height)
            continue;
        sy = yy * img->height / dh;
        for (xx = 0; xx < dw; xx++) {
            int tx = dx + xx, sx, a;
            size_t si;
            if (tx < 0 || tx >= fb->width)
                continue;
            sx = xx * img->width / dw;
            si = (size_t)sy * img->width + sx;
            a = img->alpha ? div255(img->alpha[si] * global_alpha)
                           : global_alpha;
            if (a)
                fb->px[(size_t)ty * fb->width + tx] =
                    add565(fb->px[(size_t)ty * fb->width + tx],
                           img->px[si], a);
        }
    }
}

void ogs2_fb_blend_color(ogs2_fb *dst, const ogs2_fb *src,
                         uint16_t color, int alpha)
{
    size_t i, n;
    if (!dst || !src || !dst->px || !src->px ||
        dst->width != src->width || dst->height != src->height)
        return;
    if (alpha < 0)
        alpha = 0;
    if (alpha > 255)
        alpha = 255;
    n = (size_t)dst->width * (size_t)dst->height;
    if (alpha == 0) {
        if (dst->px != src->px)
            memcpy(dst->px, src->px, n * 2);
        return;
    }
    if (alpha == 255) {
        ogs2_fb_clear(dst, color);
        return;
    }
    for (i = 0; i < n; i++)
        dst->px[i] = blend565(src->px[i], color, alpha);
}

void ogs2_fb_mask_blend(ogs2_fb *dst, const ogs2_fb *a, const ogs2_fb *b,
                        const ogs2_image *mask, int progress, int softness)
{
    int x, y;
    if (!dst || !a || !b || !dst->px || !a->px || !b->px ||
        dst->width != a->width || dst->height != a->height ||
        dst->width != b->width || dst->height != b->height)
        return;
    if (progress < 0)
        progress = 0;
    if (progress > 255)
        progress = 255;
    if (softness < 1)
        softness = 1;
    if (softness > 511)
        softness = 511;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            size_t i = (size_t)y * (size_t)dst->width + (size_t)x;
            int m = 255, t;
            if (mask && mask->px && x < mask->width && y < mask->height) {
                uint16_t px = mask->px[(size_t)y * (size_t)mask->width + x];
                int r = ((px >> 11) & 31) << 3;
                int g = ((px >> 5) & 63) << 2;
                int bl = (px & 31) << 3;
                m = (r + g + bl) / 3;
            }
            /* 原版 430c50：m<p-1 全过渡，软边内线性，之后未过渡。 */
            if (m < progress - 1)
                t = 255;
            else if (m >= progress - 1 + softness)
                t = 0;
            else
                t = 255 - (m - (progress - 1)) * 255 / softness;
            dst->px[i] = t == 0 ? a->px[i]
                         : t == 255 ? b->px[i]
                                    : blend565(a->px[i], b->px[i], t);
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
    if (t == 0) {
        if (dst->px != a->px)
            memcpy(dst->px, a->px, n * 2);
        return;
    }
    if (t == 255) {
        if (dst->px != b->px)
            memcpy(dst->px, b->px, n * 2);
        return;
    }
    for (i = 0; i < n; i++)
        dst->px[i] = blend565(a->px[i], b->px[i], t);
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
