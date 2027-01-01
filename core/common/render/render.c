#include "ogs2_render.h"
#include "ogs2_lzss.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_endian.h"

#define GRP_HEADER_SIZE 40u
#define GRP_MAGIC 0x0F53FFFFu
#define GRP_MAX_DIM 8192u
#define GRP_MAX_PIXELS (16u * 1024u * 1024u)

/* x/255 精确整数式（x<=255*255）：免除法，低配 CPU 友好。 */
static int div255(int x)
{
    return (x + (x >> 8) + 1) >> 8;
}

/* RGB565 量化有序抖动：原版 32bpp 表面低 alpha 加算/混合是
   平滑渐变（如 OP 闪烁层 OP_OV01 alpha 表 8/24/16 加算 over
   黑底，FUN_00402fd0 mode2），565 直接截断会把渐变压成
   同心色环（2027-01-01 用户 Windows 截图）。混合在 8bit
   通道算完后按 Bayer 4x4 阈值量化回 565，平均亮度不变，
   色环散成抖动纹理。x/y 为目标帧坐标。 */
static const uint8_t bayer4[4][4] = {
    {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}
};
static int quant_dither(int v8, int maxv, int bayer)
{
    int num = v8 * maxv;
    int q = num / 255;
    int rem = num - q * 255;
    if (rem * 32 > (2 * bayer + 1) * 255 && q < maxv)
        q++;
    return q;
}
static uint16_t pack565_dither(int r, int g, int b, int x, int y)
{
    int bayer = bayer4[y & 3][x & 3];
    return (uint16_t)((quant_dither(r, 31, bayer) << 11) |
                      (quant_dither(g, 63, bayer) << 5) |
                      quant_dither(b, 31, bayer));
}
static void expand565(uint16_t px, int *r, int *g, int *b)
{
    int r5 = (px >> 11) & 31, g6 = (px >> 5) & 63, b5 = px & 31;
    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}
/* RGB565 按 alpha 混合：src 盖 dst，a 0..255。 */
static uint16_t blend565(uint16_t dst, uint16_t src, int a, int x, int y)
{
    int ia = 255 - a, sr, sg, sb, dr, dg, db;
    expand565(src, &sr, &sg, &sb);
    expand565(dst, &dr, &dg, &db);
    return pack565_dither(div255(sr * a + dr * ia),
                          div255(sg * a + dg * ia),
                          div255(sb * a + db * ia), x, y);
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

/* BG_FADE overlay 椭圆渐隐 alpha：2027-01-01 Wine 原版实跑
   T001/LBGA030 截图与源图逐像素比值反推 alpha 平面，拟合
   alpha=smoothstep(2*(1-q2))，q2=(dx/rx)^2+(dy/ry)^2，
   rx=380/752*w、ry=185/400*h（752x400 时 MAE 0.015；旧四边
   170/110 smoothstep 乘积 MAE 0.081，侧边过暗）。原版 alpha
   平面生成 worker 在伪 C 缺失段（vtable+0x30=0x430fb0 只把
   alpha 平面拷入像素高字节再混合），公式为量测拟合非确证。 */
int ogs2_image_add_edge_alpha(ogs2_image *img)
{
    size_t pixels;
    uint16_t *px;
    uint8_t *alpha;
    int x, y;
    if (!img || !img->px || img->width <= 0 || img->height <= 0)
        return 0;
    if (img->alpha)
        return 1;
    pixels = (size_t)img->width * (size_t)img->height;
    px = (uint16_t *)malloc(pixels * 2 + pixels +
                            (img->index ? pixels : 0));
    if (!px)
        return 0;
    memcpy(px, img->px, pixels * 2);
    alpha = (uint8_t *)(px + pixels);
    {
        /* rx/ry 按 752x400 定标比例缩放；q2 以 1/256 定点计算：
           dx2=(2x-(w-1))，rx2=2*rx=760/752*w，项=(dx2/rx2)^2。 */
        int rx2 = img->width * 760 / 752;
        int ry2 = img->height * 370 / 400;
        if (rx2 <= 0)
            rx2 = 1;
        if (ry2 <= 0)
            ry2 = 1;
        for (y = 0; y < img->height; y++) {
            int dy2 = 2 * y - (img->height - 1);
            int qy = dy2 * dy2 * 256 / (ry2 * ry2);
            for (x = 0; x < img->width; x++) {
                int dx2 = 2 * x - (img->width - 1);
                int q2 = dx2 * dx2 * 256 / (rx2 * rx2) + qy;
                /* t=2*(1-q2/256)，以 0..255 表示：t255=2*(256-q2) */
                int t = 2 * (256 - q2);
                int a;
                if (t <= 0)
                    a = 0;
                else if (t >= 255)
                    a = 255;
                else
                    a = t * t * (765 - 2 * t) / 65025; /* smoothstep */
                alpha[(size_t)y * (size_t)img->width + x] = (uint8_t)a;
            }
        }
    }
    if (img->index)
        memcpy(alpha + pixels, img->index, pixels);
    free(img->px);
    img->px = px;
    img->alpha = alpha;
    img->has_alpha = 1;
    if (img->index)
        img->index = alpha + pixels;
    return 1;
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
    long long ex, ey;
    if (!fb || !fb->px || w <= 0 || h <= 0)
        return;
    /* 坐标可来自脚本极端值：用 64 位求交，禁止 x+w 溢出 UB。 */
    ex = (long long)x + w;
    ey = (long long)y + h;
    x0 = x < 0 ? 0 : x > fb->width ? fb->width : x;
    y0 = y < 0 ? 0 : y > fb->height ? fb->height : y;
    x1 = ex < 0 ? 0 : ex > fb->width ? fb->width : (int)ex;
    y1 = ey < 0 ? 0 : ey > fb->height ? fb->height : (int)ey;
    for (yy = y0; yy < y1; yy++) {
        uint16_t *dst = fb->px + (size_t)yy * fb->width;
        for (xx = x0; xx < x1; xx++)
            dst[xx] = color;
    }
}

/* 源矩形贴图裁剪：目标矩形 [dx,dx+w) 与帧缓冲、源图三方求交。
   全部 64 位运算，脚本给 INT_MIN/INT_MAX 坐标也不溢出（原版
   FUN_00428650 非缩放裁剪同义，含翻转矩形本移植未实现）。 */
static int clip_rect(const ogs2_fb *fb, const ogs2_image *img,
                     int dx, int dy, int sx, int sy, int w, int h,
                     int *odx, int *ody, int *osx, int *osy,
                     int *ow, int *oh)
{
    long long lo_x, hi_x, lo_y, hi_y;
    if (w <= 0 || h <= 0 || img->width <= 0 || img->height <= 0)
        return 0;
    lo_x = dx;
    if (lo_x < 0) lo_x = 0;
    if (lo_x < (long long)dx - sx) lo_x = (long long)dx - sx;
    hi_x = (long long)dx + w;
    if (hi_x > fb->width) hi_x = fb->width;
    if (hi_x > (long long)dx - sx + img->width)
        hi_x = (long long)dx - sx + img->width;
    lo_y = dy;
    if (lo_y < 0) lo_y = 0;
    if (lo_y < (long long)dy - sy) lo_y = (long long)dy - sy;
    hi_y = (long long)dy + h;
    if (hi_y > fb->height) hi_y = fb->height;
    if (hi_y > (long long)dy - sy + img->height)
        hi_y = (long long)dy - sy + img->height;
    if (hi_x <= lo_x || hi_y <= lo_y)
        return 0;
    *odx = (int)lo_x;
    *ody = (int)lo_y;
    *osx = (int)(sx + (lo_x - dx));
    *osy = (int)(sy + (lo_y - dy));
    *ow = (int)(hi_x - lo_x);
    *oh = (int)(hi_y - lo_y);
    return 1;
}

static int clip_blit(const ogs2_fb *fb, const ogs2_image *img, int x, int y,
                     int *sx, int *sy, int *dx, int *dy, int *w, int *h)
{
    return clip_rect(fb, img, x, y, 0, 0, img->width, img->height,
                     dx, dy, sx, sy, w, h);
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
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a, dx + xx, dy + yy);
        }
    }
}

void ogs2_fb_blit_rect(ogs2_fb *fb, const ogs2_image *img,
                       int dx, int dy, int sx, int sy, int w, int h,
                       int alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0)
        return;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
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
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a, dx + xx, dy + yy);
        }
    }
}

void ogs2_fb_blit_rect_alpha(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int sx, int sy, int w, int h,
                             int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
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
            dst[xx] = a == 255 ? src[xx] : blend565(dst[xx], src[xx], a, dx + xx, dy + yy);
        }
    }
}

/* 水平盒模糊：逐行滑动窗口和。采样越过源矩形左右界时继续读
   源图相邻像素，只在源图（原版 surface）边界复制边缘——原版
   FUN_00432b30/432d80/433060 的 param7/param8 是距 surface
   左右界的可用像素数，不是距源矩形的。平均用原版定点式
   (sum*(65536/win)+0x8000)>>16；通道 565 位复制展开到 8bit。
   alpha 无平面时恒 255。原版 alpha+2r=256，r 最大 128。 */
static void blur_sample(const ogs2_image *img, int syy, long long cx,
                        long *sr, long *sg, long *sb, long *sa, int sign,
                        int pixel_alpha)
{
    int x = cx < 0 ? 0 : cx >= img->width ? img->width - 1 : (int)cx;
    size_t si = (size_t)syy * (size_t)img->width + (size_t)x;
    uint16_t px = img->px[si];
    int r5 = (px >> 11) & 31, g6 = (px >> 5) & 63, b5 = px & 31;
    *sr += sign * ((r5 << 3) | (r5 >> 2));
    *sg += sign * ((g6 << 2) | (g6 >> 4));
    *sb += sign * ((b5 << 3) | (b5 >> 2));
    *sa += sign * ((pixel_alpha && img->alpha) ? img->alpha[si] : 255);
}

void ogs2_fb_blit_rect_global_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int sx, int sy,
                                    int w, int h, int global_alpha);
static void blit_rect_blur(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy,
                           int w, int h, int global_alpha,
                           int blur_r, int pixel_alpha)
{
    long long yy, yy0, yy1, xx0, xx1;
    int win, scale;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0 || img->width <= 0 || img->height <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (blur_r <= 0) {
        if (pixel_alpha)
            ogs2_fb_blit_rect_alpha(fb, img, dx, dy, sx, sy, w, h,
                                    global_alpha);
        else
            ogs2_fb_blit_rect_global_alpha(fb, img, dx, dy, sx, sy,
                                           w, h, global_alpha);
        return;
    }
    if (blur_r > 512)
        blur_r = 512;
    win = 2 * blur_r + 1;
    scale = 65536 / win;
    /* 只遍历目标在帧缓冲内、源行在图内的行列（64 位求界防溢出） */
    yy0 = 0;
    if (yy0 < -(long long)dy) yy0 = -(long long)dy;
    if (yy0 < -(long long)sy) yy0 = -(long long)sy;
    yy1 = h;
    if (yy1 > (long long)fb->height - dy) yy1 = (long long)fb->height - dy;
    if (yy1 > (long long)img->height - sy) yy1 = (long long)img->height - sy;
    xx0 = 0;
    if (xx0 < -(long long)dx) xx0 = -(long long)dx;
    xx1 = w;
    if (xx1 > (long long)fb->width - dx) xx1 = (long long)fb->width - dx;
    if (xx1 <= xx0)
        return;
    for (yy = yy0; yy < yy1; yy++) {
        int ty = (int)(dy + yy), syy = (int)(sy + yy), k;
        long sr = 0, sg = 0, sb = 0, sa = 0;
        long long xx;
        for (k = -blur_r; k <= blur_r; k++)
            blur_sample(img, syy, (long long)sx + xx0 + k,
                        &sr, &sg, &sb, &sa, 1, pixel_alpha);
        for (xx = xx0; xx < xx1; xx++) {
            int tx = (int)(dx + xx);
            int a = pixel_alpha
                        ? div255((int)(((long long)sa * scale + 0x8000) >> 16) *
                                 global_alpha)
                        : global_alpha;
            if (a > 0) {
                uint16_t src = ogs2_rgb565(
                    (int)(((long long)sr * scale + 0x8000) >> 16),
                    (int)(((long long)sg * scale + 0x8000) >> 16),
                    (int)(((long long)sb * scale + 0x8000) >> 16));
                uint16_t *dst = &fb->px[(size_t)ty * fb->width + tx];
                *dst = a == 255 ? src : blend565(*dst, src, a, tx, ty);
            }
            if (xx + 1 < xx1) {
                blur_sample(img, syy, (long long)sx + xx - blur_r,
                            &sr, &sg, &sb, &sa, -1, pixel_alpha);
                blur_sample(img, syy, (long long)sx + xx + blur_r + 1,
                            &sr, &sg, &sb, &sa, 1, pixel_alpha);
            }
        }
    }
}

void ogs2_fb_blit_rect_blur_alpha(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h, int global_alpha,
                                  int blur_r)
{
    blit_rect_blur(fb, img, dx, dy, sx, sy, w, h, global_alpha,
                   blur_r, 1);
}

void ogs2_fb_blit_rect_blur_global_alpha(ogs2_fb *fb,
                                         const ogs2_image *img,
                                         int dx, int dy, int sx, int sy,
                                         int w, int h, int global_alpha,
                                         int blur_r)
{
    blit_rect_blur(fb, img, dx, dy, sx, sy, w, h, global_alpha,
                   blur_r, 0);
}

/* 源矩形缩放贴图（最近邻）：原版贴图分发 dst/src 矩形尺寸不同
   即缩放（FUN_004289e0 16.16 定点步进裁剪），GsWin5 图层源
   矩形与目标尺寸不一致时走此路，不再裁剪冒充。 */
void ogs2_fb_blit_rect_scaled_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int dw, int dh,
                                    int sx, int sy, int sw, int sh,
                                    int global_alpha)
{
    long long yy, yy0, yy1, xx0, xx1;
    if (!fb || !fb->px || !img || !img->px || dw <= 0 || dh <= 0 ||
        sw <= 0 || sh <= 0 || global_alpha <= 0 ||
        img->width <= 0 || img->height <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    yy0 = 0;
    if (yy0 < -(long long)dy) yy0 = -(long long)dy;
    yy1 = dh;
    if (yy1 > (long long)fb->height - dy) yy1 = (long long)fb->height - dy;
    xx0 = 0;
    if (xx0 < -(long long)dx) xx0 = -(long long)dx;
    xx1 = dw;
    if (xx1 > (long long)fb->width - dx) xx1 = (long long)fb->width - dx;
    for (yy = yy0; yy < yy1; yy++) {
        int ty = (int)(dy + yy);
        long long syy = (long long)sy + yy * sh / dh;
        long long xx;
        if (syy < 0 || syy >= img->height)
            continue;
        for (xx = xx0; xx < xx1; xx++) {
            int tx = (int)(dx + xx), a;
            long long sxx = (long long)sx + xx * sw / dw;
            size_t si;
            uint16_t src;
            if (sxx < 0 || sxx >= img->width)
                continue;
            si = (size_t)syy * (size_t)img->width + (size_t)sxx;
            src = img->px[si];
            a = img->alpha ? div255(img->alpha[si] * global_alpha)
                           : global_alpha;
            if (a == 0)
                continue;
            fb->px[(size_t)ty * fb->width + tx] =
                a == 255 ? src
                         : blend565(fb->px[(size_t)ty * fb->width + tx],
                                    src, a, tx, ty);
        }
    }
}

void ogs2_fb_blit_scaled_alpha(ogs2_fb *fb, const ogs2_image *img,
                               int dx, int dy, int dw, int dh,
                               int global_alpha)
{
    if (!img)
        return;
    ogs2_fb_blit_rect_scaled_alpha(fb, img, dx, dy, dw, dh,
                                   0, 0, img->width, img->height,
                                   global_alpha);
}


void ogs2_fb_blit_scaled_alpha_key(ogs2_fb *fb, const ogs2_image *img,
                                   int dx, int dy, int dw, int dh,
                                   int global_alpha)
{
    long long yy, yy0, yy1, xx0, xx1;
    if (!fb || !fb->px || !img || !img->px || dw <= 0 || dh <= 0 ||
        global_alpha <= 0 || img->width <= 0 || img->height <= 0)
        return;
    if (img->alpha) { /* 有平面：与普通缩放 alpha 相同 */
        ogs2_fb_blit_scaled_alpha(fb, img, dx, dy, dw, dh, global_alpha);
        return;
    }
    if (global_alpha > 255)
        global_alpha = 255;
    yy0 = 0;
    if (yy0 < -(long long)dy) yy0 = -(long long)dy;
    yy1 = dh;
    if (yy1 > (long long)fb->height - dy) yy1 = (long long)fb->height - dy;
    xx0 = 0;
    if (xx0 < -(long long)dx) xx0 = -(long long)dx;
    xx1 = dw;
    if (xx1 > (long long)fb->width - dx) xx1 = (long long)fb->width - dx;
    for (yy = yy0; yy < yy1; yy++) {
        int ty = (int)(dy + yy);
        int syy = (int)(yy * img->height / dh);
        long long xx;
        for (xx = xx0; xx < xx1; xx++) {
            int tx = (int)(dx + xx);
            int sxx = (int)(xx * img->width / dw);
            uint16_t src = img->px[(size_t)syy * (size_t)img->width + sxx];
            uint16_t *dst = &fb->px[(size_t)ty * fb->width + tx];
            if (src == img->colorkey)
                continue; /* 无平面：色键区透出下层，不贴黑矩形 */
            *dst = global_alpha == 255 ? src
                                        : blend565(*dst, src, global_alpha, tx, ty);
        }
    }
}

static uint16_t add565(uint16_t dst, uint16_t src, int a, int x, int y)
{
    int sr, sg, sb, dr, dg, db, r, g, b;
    expand565(src, &sr, &sg, &sb);
    expand565(dst, &dr, &dg, &db);
    r = dr + div255(sr * a);
    g = dg + div255(sg * a);
    b = db + div255(sb * a);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return pack565_dither(r, g, b, x, y);
}

void ogs2_fb_blit_rect_alpha_key(ogs2_fb *fb, const ogs2_image *img,
                                 int dx, int dy, int sx, int sy,
                                 int w, int h, int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (img->alpha) {
        ogs2_fb_blit_rect_alpha(fb, img, dx, dy, sx, sy, w, h,
                                global_alpha);
        return;
    }
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            if (src[xx] == img->colorkey)
                continue;
            dst[xx] = global_alpha == 255
                          ? src[xx]
                          : blend565(dst[xx], src[xx], global_alpha, dx + xx, dy + yy);
        }
    }
}

void ogs2_fb_blit_rect_key(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy, int w, int h)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0)
        return;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++)
            /* 纯色键（原版 mode 0x10000000）：不看 alpha。
               SYSG013 等待光标行 alpha 全零、按钮行非零，旧实现
               alpha==0 跳过使真包光标永不可见。 */
            if (src[xx] != img->colorkey)
                dst[xx] = src[xx];
    }
}

void ogs2_fb_blit_rect_global_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int sx, int sy,
                                    int w, int h, int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        if (global_alpha == 255) {
            memcpy(dst, src, (size_t)w * 2);
            continue;
        }
        for (xx = 0; xx < w; xx++)
            dst[xx] = blend565(dst[xx], src[xx], global_alpha, dx + xx, dy + yy);
    }
}

void ogs2_fb_blit_rect_global_add(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h, int global_alpha)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++)
            dst[xx] = add565(dst[xx], src[xx], global_alpha, dx + xx, dy + yy);
    }
}

void ogs2_fb_blit_rect_alpha_test(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h)
{
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0)
        return;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    if (!img->alpha) { /* 无 alpha 平面：全不透明 */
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
        for (xx = 0; xx < w; xx++)
            if (sa[xx] != 0)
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
    int xx, yy;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (!clip_rect(fb, img, dx, dy, sx, sy, w, h,
                   &dx, &dy, &sx, &sy, &w, &h))
        return;
    for (yy = 0; yy < h; yy++) {
        const uint16_t *src = img->px + (size_t)(sy + yy) * img->width + sx;
        const uint8_t *sa = img->alpha
            ? img->alpha + (size_t)(sy + yy) * img->width + sx : NULL;
        uint16_t *dst = fb->px + (size_t)(dy + yy) * fb->width + dx;
        for (xx = 0; xx < w; xx++) {
            int a = sa ? div255(sa[xx] * global_alpha) : global_alpha;
            if (!sa && src[xx] == img->colorkey)
                continue; /* 无平面：色键透明区不加亮 */
            if (a)
                dst[xx] = add565(dst[xx], src[xx], a, dx + xx, dy + yy);
        }
    }
}

void ogs2_fb_blit_scaled_add(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int dw, int dh,
                             int global_alpha)
{
    long long yy, yy0, yy1, xx0, xx1;
    if (!fb || !fb->px || !img || !img->px || dw <= 0 || dh <= 0 ||
        global_alpha <= 0 || img->width <= 0 || img->height <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    yy0 = 0;
    if (yy0 < -(long long)dy) yy0 = -(long long)dy;
    yy1 = dh;
    if (yy1 > (long long)fb->height - dy) yy1 = (long long)fb->height - dy;
    xx0 = 0;
    if (xx0 < -(long long)dx) xx0 = -(long long)dx;
    xx1 = dw;
    if (xx1 > (long long)fb->width - dx) xx1 = (long long)fb->width - dx;
    for (yy = yy0; yy < yy1; yy++) {
        int ty = (int)(dy + yy);
        int syy = (int)(yy * img->height / dh);
        long long xx;
        for (xx = xx0; xx < xx1; xx++) {
            int tx = (int)(dx + xx), a;
            int sxx = (int)(xx * img->width / dw);
            size_t si = (size_t)syy * (size_t)img->width + (size_t)sxx;
            a = img->alpha ? div255(img->alpha[si] * global_alpha)
                           : global_alpha;
            if (!img->alpha && img->px[si] == img->colorkey)
                continue; /* 无平面：色键透明区不加亮 */
            if (a)
                fb->px[(size_t)ty * fb->width + tx] =
                    add565(fb->px[(size_t)ty * fb->width + tx],
                           img->px[si], a, tx, ty);
        }
    }
}

void ogs2_fb_blit_rect_mosaic_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int sx, int sy,
                                    int w, int h, int global_alpha,
                                    int block)
{
    int bx, by;
    if (!fb || !fb->px || !img || !img->px || w <= 0 || h <= 0 ||
        global_alpha <= 0)
        return;
    if (global_alpha > 255)
        global_alpha = 255;
    if (block <= 1) {
        ogs2_fb_blit_rect_global_alpha(fb, img, dx, dy, sx, sy, w, h,
                                       global_alpha);
        return;
    }
    if (block > 512)
        block = 512;
    /* 原版 worker 以块左上像素填满整块（含边缘残块） */
    for (by = 0; by < h; by += block) {
        int bh = block < h - by ? block : h - by;
        for (bx = 0; bx < w; bx += block) {
            int bw = block < w - bx ? block : w - bx;
            int px = sx + bx, py = sy + by, xx, yy;
            uint16_t src;
            if (px < 0 || py < 0 || px >= img->width ||
                py >= img->height)
                continue;
            src = img->px[(size_t)py * (size_t)img->width + px];
            for (yy = 0; yy < bh; yy++) {
                int ty = dy + by + yy;
                if (ty < 0 || ty >= fb->height)
                    continue;
                for (xx = 0; xx < bw; xx++) {
                    int tx = dx + bx + xx;
                    uint16_t *dst;
                    if (tx < 0 || tx >= fb->width)
                        continue;
                    dst = &fb->px[(size_t)ty * (size_t)fb->width + tx];
                    *dst = global_alpha == 255
                               ? src
                               : blend565(*dst, src, global_alpha, tx, ty);
                }
            }
        }
    }
}

void ogs2_fb_add_blend(ogs2_fb *dst, const ogs2_fb *base,
                       const ogs2_fb *src, int alpha)
{
    size_t i, n;
    if (!dst || !base || !src || !dst->px || !base->px || !src->px ||
        dst->width != base->width || dst->height != base->height ||
        dst->width != src->width || dst->height != src->height)
        return;
    if (alpha < 0)
        alpha = 0;
    if (alpha > 256)
        alpha = 256;
    n = (size_t)dst->width * (size_t)dst->height;
    for (i = 0; i < n; i++)
        dst->px[i] = add565(base->px[i], src->px[i],
                            alpha > 255 ? 255 : alpha,
                            (int)(i % (size_t)dst->width),
                            (int)(i / (size_t)dst->width));
}

void ogs2_fb_multiply_blend(ogs2_fb *dst, const ogs2_fb *base,
                            const ogs2_image *src, int alpha)
{
    int x, y;
    if (!dst || !base || !dst->px || !base->px ||
        dst->width != base->width || dst->height != base->height)
        return;
    if (alpha < 0)
        alpha = 0;
    if (alpha > 256)
        alpha = 256;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            size_t i = (size_t)y * (size_t)dst->width + (size_t)x;
            uint16_t b = base->px[i], s = 0xFFFF;
            int r, g, bl;
            if (src && src->px && x < src->width && y < src->height)
                s = src->px[(size_t)y * (size_t)src->width + (size_t)x];
            /* mode4 查表：dst*(1-a/256) + dst*src*a/65280，
               通道在 565 量程内等价缩放 */
            r = ((b >> 11) & 31) * (256 - alpha) / 256 +
                ((b >> 11) & 31) * ((s >> 11) & 31) * alpha / (31 * 256);
            g = ((b >> 5) & 63) * (256 - alpha) / 256 +
                ((b >> 5) & 63) * ((s >> 5) & 63) * alpha / (63 * 256);
            bl = (b & 31) * (256 - alpha) / 256 +
                 (b & 31) * (s & 31) * alpha / (31 * 256);
            if (r > 31) r = 31;
            if (g > 63) g = 63;
            if (bl > 31) bl = 31;
            dst->px[i] = (uint16_t)((r << 11) | (g << 5) | bl);
        }
    }
}

void ogs2_fb_radial_blend(ogs2_fb *dst, const ogs2_fb *base,
                          const ogs2_fb *src, int alpha, int amp,
                          int phase, int freq)
{
    int x, y, cx, cy;
    if (!dst || !src || !dst->px || !src->px ||
        dst->width != src->width || dst->height != src->height)
        return;
    if (base && base->px && base->width == dst->width &&
        base->height == dst->height && dst->px != base->px)
        memcpy(dst->px, base->px,
               (size_t)dst->width * (size_t)dst->height * 2);
    if (alpha <= 0)
        return;
    if (alpha > 255)
        alpha = 255;
    cx = dst->width / 2;
    cy = dst->height / 2;
    /* 原版距离表 dist=sqrt(dx^2+dy^2)*4096、角度表
       atan2(-dy,dx)/pi*128+256，位移
       r'=sin[((dist>>12)+phase)*freq & 0xff]*amp>>12（sin 表
       256 项/周期、幅值 4096），src 坐标 x+cos*r'、y-sin*r'。
       此处以浮点等价式逐像素算（仅转场帧），565 量化误差内。 */
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            double dx = (double)(cx - x), dy = (double)(cy - y);
            double dist = sqrt(dx * dx + dy * dy);
            double ang = atan2(-dy, dx);
            int idx = (int)(((int)dist + phase) * freq) & 0xff;
            double rp = sin(idx * 3.141592653589793 / 128.0) * amp;
            int sx = x + (int)(cos(ang) * rp);
            int sy = y - (int)(sin(ang) * rp);
            uint16_t *d;
            if (sx < 0 || sy < 0 || sx >= src->width ||
                sy >= src->height)
                continue; /* 原版越界不画，保留 base */
            d = &dst->px[(size_t)y * (size_t)dst->width + (size_t)x];
            *d = alpha == 255
                     ? src->px[(size_t)sy * (size_t)src->width + sx]
                     : blend565(*d,
                                src->px[(size_t)sy * (size_t)src->width +
                                        sx],
                                alpha, x, y);
        }
    }
}

void ogs2_fb_row_wave(ogs2_fb *dst, const ogs2_fb *src, int cur)
{
    int y;
    if (!dst || !src || !dst->px || !src->px ||
        dst->width != src->width || dst->height != src->height)
        return;
    /* handler 0x423040：正弦表按 cur 缩放（FUN_00423110），
       每行偏移 FUN_00423140(cur%360+2y)，src 行贴到
       dst x=偏移，移出部分原版不贴（显示面保留旧像素）；
       移植 dst 先取 src 再横移、空缺填黑近似保留面。 */
    for (y = 0; y < dst->height; y++) {
        int ang = (cur % 360 + 2 * y) % 360;
        int off = (int)(sin(ang * 3.141592653589793 / 180.0) * cur);
        uint16_t *d = dst->px + (size_t)y * (size_t)dst->width;
        const uint16_t *s = src->px + (size_t)y * (size_t)src->width;
        int w = dst->width - (off >= 0 ? off : -off);
        memset(d, 0, (size_t)dst->width * 2);
        if (w > 0)
            memcpy(d + (off > 0 ? off : 0), s + (off < 0 ? -off : 0),
                   (size_t)w * 2);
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
        dst->px[i] = blend565(src->px[i], color, alpha,
                              (int)(i % (size_t)dst->width),
                              (int)(i / (size_t)dst->width));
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
    if (progress > 256)
        progress = 256;
    if (softness < 1)
        softness = 1;
    if (softness > 511)
        softness = 511;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            size_t i = (size_t)y * (size_t)dst->width + (size_t)x;
            int m = 255, t;
            if (mask && mask->index && x < mask->width &&
                y < mask->height) {
                /* MASK opcode120 以 8bpp 加载（FUN_004071b0 type1），
                   原版掩膜 worker FUN_00433c90 直接用掩膜字节查表，
                   即索引值本身，不是调色板 RGB 平均。 */
                m = mask->index[(size_t)y * (size_t)mask->width + x];
            } else if (mask && mask->px && x < mask->width &&
                       y < mask->height) {
                uint16_t px = mask->px[(size_t)y * (size_t)mask->width + x];
                int r = ((px >> 11) & 31) << 3;
                int g = ((px >> 5) & 63) << 2;
                int bl = (px & 31) << 3;
                m = (r + g + bl) / 3;
            }
            /* 掩膜 LUT（mode 0x80001 虚表+0x20 实现 0x430c50 建表、
               worker 0x433c90 查表，2027-01-01 汇编逐指令复核）：
               progress=cur(1..255) 时 m<cur 全新画面（LUT 前 cur-1
               项填 255，m=cur-1 爬升首项亦 255）；m=cur-1+k
               （1<=k<softness）建表循环 ecx=-255k、idiv softness
               向零截断再 dec，即 alpha=255-floor(255k/softness)
               （旧移植写 ceil，爬升区每像素差 1）；k>=softness
               填 0 旧画面。softness 原版钳 0..511，=0 时爬升循环
               不跑、硬边（m<cur 全新其余全旧），此处钳 >=1 后
               k>=1 即 t=0 等价。cur=256 原版委托不透明贴新画面，
               终态全亮；cur=0 不绘制。 */
            if (progress <= 0)
                t = 0;
            else if (progress >= 256)
                t = 255;
            else {
                int k = m - (progress - 1);
                if (k <= 0)
                    t = 255;
                else if (k >= softness)
                    t = 0;
                else
                    t = 255 - 255 * k / softness;
            }
            dst->px[i] = t == 0 ? a->px[i]
                         : t == 255 ? b->px[i]
                                    : blend565(a->px[i], b->px[i], t, x, y);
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
        dst->px[i] = blend565(a->px[i], b->px[i], t,
                              (int)(i % (size_t)dst->width),
                              (int)(i / (size_t)dst->width));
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
