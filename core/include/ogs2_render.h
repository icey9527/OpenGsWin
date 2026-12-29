#ifndef OGS2_RENDER_H
#define OGS2_RENDER_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 解码后的图像：RGBA8888，行优先，左上为原点。
   GRP 的 alpha 约定：8/32bpp 若 alpha 字节全为 0 视为不透明（has_alpha=0，
   解码后 alpha 填 255）；只要有非零 alpha 就按真实 alpha 用（0=全透明）。 */
typedef struct ogs2_image {
    int width;
    int height;
    int has_alpha;
    uint8_t *rgba; /* width*height*4，ogs2_image_free 释放 */
} ogs2_image;

/* GRP 解码（8/24/32bpp，载荷可 LZSS 压缩）。坏数据返回错误码，不崩溃。
   成功后 img 持有 rgba，调用方用 ogs2_image_free 释放；失败时 img 清零。 */
ogs2_err ogs2_grp_decode(const uint8_t *data, size_t size, ogs2_image *img);
void ogs2_image_free(ogs2_image *img);

/* RGB565 帧缓冲。 */
typedef struct ogs2_fb {
    int width;
    int height;
    uint16_t *px; /* width*height，ogs2_fb_free 释放 */
} ogs2_fb;

ogs2_err ogs2_fb_init(ogs2_fb *fb, int width, int height);
void ogs2_fb_free(ogs2_fb *fb);

static inline uint16_t ogs2_rgb565(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

void ogs2_fb_clear(ogs2_fb *fb, uint16_t color);
/* 矩形填充，自动裁剪到帧缓冲范围。 */
void ogs2_fb_fill_rect(ogs2_fb *fb, int x, int y, int w, int h,
                       uint16_t color);
/* 不透明贴图（BG）：忽略 alpha，自动裁剪。 */
void ogs2_fb_blit(ogs2_fb *fb, const ogs2_image *img, int x, int y);
/* alpha 混合贴图（CHARA/SPRITE）：global_alpha 0..255 为整体不透明度，
   与像素 alpha 相乘；自动裁剪。 */
void ogs2_fb_blit_alpha(ogs2_fb *fb, const ogs2_image *img, int x, int y,
                        int global_alpha);
/* 源矩形裁切贴图（MENU_BTN 图集、BG 源偏移、SPRITE 开窗）。
   alpha=0 不透明贴，alpha=1 按像素 alpha 混合。自动裁剪。 */
void ogs2_fb_blit_rect(ogs2_fb *fb, const ogs2_image *img,
                       int dx, int dy, int sx, int sy, int w, int h,
                       int alpha);

/* 两帧插值：dst = a*(255-t)/255 + b*t/255，t 0..255。
   三者尺寸必须一致，否则不做任何事。dst 可与 a 或 b 相同。 */
void ogs2_fb_blend(ogs2_fb *dst, const ogs2_fb *a, const ogs2_fb *b, int t);

/* 淡入淡出步进器：from/to 由调用方持有，步进只改进度不碰像素，
   render 时才合成；advance 传任意帧数即跳帧。 */
typedef struct ogs2_fade {
    const ogs2_fb *from;
    const ogs2_fb *to;
    int total_frames;
    int done_frames;
} ogs2_fade;

void ogs2_fade_start(ogs2_fade *fade, const ogs2_fb *from,
                     const ogs2_fb *to, int total_frames);
/* 推进 frames 帧，返回 1 表示已完成。 */
int ogs2_fade_advance(ogs2_fade *fade, int frames);
void ogs2_fade_render(const ogs2_fade *fade, ogs2_fb *dst);

#ifdef __cplusplus
}
#endif

#endif
