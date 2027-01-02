#ifndef OGS2_RENDER_H
#define OGS2_RENDER_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 解码后的图像：RGB565 像素 + 可选 alpha 平面，行优先，左上为原点。
   直接存帧缓冲格式：不透明图 2B/px 且贴图可整行 memcpy，带 alpha 图
   3B/px（旧 RGBA8888 为 4B/px）。px 与 alpha/index 同一块分配。
   原版约定（伪C FUN_0042b329/42b970）：8bpp 调色板第4字节丢弃、
   24bpp alpha=0、32bpp alpha 原样；alpha 全零只是无 alpha 信息，
   透明与否由贴图模式决定（不透明/色键/逐像素 alpha/加算）。
   colorkey = 左上角像素 RGB565（色键比较忽略 alpha）。 */
typedef struct ogs2_image {
    int width;
    int height;
    int has_alpha;
    uint16_t *px;   /* width*height，ogs2_image_free 释放 */
    uint8_t *alpha; /* width*height 或 NULL（无 alpha 信息） */
    uint16_t colorkey; /* 左上角像素，色键贴图/命中用 */
    int src_bpp;       /* 源 GRP 位深 8/24/32，0=合成图 */
    uint8_t *index;    /* 8bpp 原始索引平面（SYSG001M/402 像素命中），或 NULL */
    int off_x, off_y;  /* GsWin5 IMG 头放置偏移（flag15 时有效，
                          立绘/OBG 默认坐标），GsWin2 为 0 */
} ogs2_image;

/* GRP 解码（8/24/32bpp，载荷可 LZSS 压缩）。坏数据返回错误码，不崩溃。
   成功后 img 持有 px/alpha，调用方用 ogs2_image_free 释放；失败时 img 清零。 */
ogs2_err ogs2_grp_decode(const uint8_t *data, size_t size, ogs2_image *img);
void ogs2_image_free(ogs2_image *img);
/* BG_FADE 覆盖层（LBG* 752x400 8bpp 无 alpha）原版呈椭圆暗角：
   椭圆渐隐 alpha=smoothstep(2*(1-q2))（2027-01-01 Wine 原版
   T001 截图与源图逐像素比值反推拟合，见 render.c）。
   已有 alpha 平面时不动。返回 1 成功/已有，0 失败。 */
int ogs2_image_add_edge_alpha(ogs2_image *img);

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
/* 源矩形贴图并乘全局 alpha 0..255（BOOK_SEL 悬停交叉淡化、ANIM）。 */
void ogs2_fb_blit_rect_alpha(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int sx, int sy, int w, int h,
                             int global_alpha);
/* 水平一维盒模糊贴图（ANIM type2/3/5，原版 FUN_0040be70）：
   窗口 2*blur_r+1、边缘复制，RGB+alpha 四通道同滤后乘全局 alpha。
   blur_r<=0 等价 ogs2_fb_blit_rect_alpha。
   global 变体只乘全局 alpha、忽略像素 alpha（ANIM type2/3 的
   mode 0x10001 推断，见 docs/render-audit.md；type5 为
   0x10021 逐像素 alpha）。blur_r<=0 等价
   ogs2_fb_blit_rect_global_alpha。 */
void ogs2_fb_blit_rect_blur_alpha(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h, int global_alpha,
                                  int blur_r);
/* 同上但忽略像素 alpha 平面：模糊 RGB 按仅全局 alpha 混合
   （原版 ANIM type2/3 mode 0x10001；type5 才是 0x10021 逐像素）。 */
void ogs2_fb_blit_rect_blur_global_alpha(ogs2_fb *fb,
                                         const ogs2_image *img,
                                         int dx, int dy, int sx, int sy,
                                         int w, int h, int global_alpha,
                                         int blur_r);
/* 逐像素 alpha×全局贴图，无 alpha 平面时跳过色键、其余按全局
   alpha 混合（BOOK chip 交叉淡化 0x121 的无平面形态）。 */
void ogs2_fb_blit_rect_alpha_key(ogs2_fb *fb, const ogs2_image *img,
                                 int dx, int dy, int sx, int sy,
                                 int w, int h, int global_alpha);
/* 色键贴图：像素==colorkey 或像素 alpha==0 跳过，其余不透明拷贝
   （原版色键模式，窗口按钮/等待光标/TITLE_A 数字/chip 非矩形分支）。 */
void ogs2_fb_blit_key(ogs2_fb *fb, const ogs2_image *img, int x, int y);
void ogs2_fb_blit_rect_key(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy, int w, int h);
/* 仅全局 alpha 贴图：忽略像素 alpha 平面，整矩形按 global_alpha
   0..255 与下层混合（原版全局 alpha 模式，如 SYSG400 说明条淡入、
   BG 的 ANIM 全局淡变；255 即不透明）。 */
void ogs2_fb_blit_rect_global_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int sx, int sy,
                                    int w, int h, int global_alpha);
/* 仅全局加算贴图：忽略像素 alpha 平面，dst=saturate(dst+
   src*global/255)（如 BOOK 说明条淡入加算）。 */
void ogs2_fb_blit_rect_global_add(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h, int global_alpha);
/* alpha-test 贴图：像素 alpha==0 跳过，其余（含半透明）不透明
   拷贝、不混合；无 alpha 平面视为全不透明（如 SYSG500 面板、
   SYSG400 图块）。 */
void ogs2_fb_blit_rect_alpha_test(ogs2_fb *fb, const ogs2_image *img,
                                  int dx, int dy, int sx, int sy,
                                  int w, int h);
/* 加算贴图：dst=saturate(dst+src*global/255)（原版 0x122 逐像素
   alpha 加算，如选择 glow SYSG003、SYSG400 脉冲）。无 alpha 平面
   时跳过色键像素（透明编码只剩色键，同 alpha 类 UI 面分流；
   黑色键加算本为恒等，非黑色键不得整块加亮）。 */
void ogs2_fb_blit_rect_add(ogs2_fb *fb, const ogs2_image *img,
                           int dx, int dy, int sx, int sy, int w, int h,
                           int global_alpha);
void ogs2_fb_blit_scaled_add(ogs2_fb *fb, const ogs2_image *img,
                             int dx, int dy, int dw, int dh,
                             int global_alpha);
/* 整图缩放贴图（最近邻）并乘全局 alpha：选择肢入场/退出居中缩放。 */
void ogs2_fb_blit_scaled_alpha(ogs2_fb *fb, const ogs2_image *img,
                               int dx, int dy, int dw, int dh,
                               int global_alpha);
/* 同上但无 alpha 平面时跳过色键像素（选择肢底图 SYSG002
   0x121：有平面逐像素 alpha×全局，无平面透明只剩色键）。 */
void ogs2_fb_blit_scaled_alpha_key(ogs2_fb *fb, const ogs2_image *img,
                                   int dx, int dy, int dw, int dh,
                                   int global_alpha);
/* 源矩形缩放贴图：源矩形 (sx,sy,sw,sh) 最近邻缩放到目标
   (dx,dy,dw,dh) 并乘全局 alpha（GsWin5 图层矩形不一致时）。 */
void ogs2_fb_blit_rect_scaled_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int dw, int dh,
                                    int sx, int sy, int sw, int sh,
                                    int global_alpha);
/* 马赛克贴图（原版 mode 0x20000/0x20001，worker 0x430a70->
   0x4334d0/0x4335c0）：block×block 块取左上像素填充，alpha 为
   全局混合（0x20000 不透明传 255），block<=1 等价普通贴图。 */
void ogs2_fb_blit_rect_mosaic_alpha(ogs2_fb *fb, const ogs2_image *img,
                                    int dx, int dy, int sx, int sy,
                                    int w, int h, int global_alpha,
                                    int block);
/* dst = base + src*alpha/256 饱和加算整帧（原版 mode2 查表
   FUN_00435e60 kind1：dst+src*a/256，EFFECT 24-27）。 */
void ogs2_fb_add_blend(ogs2_fb *dst, const ogs2_fb *base,
                       const ogs2_fb *src, int alpha);
/* dst = base*(1-alpha/256 + alpha*src/65280) 整帧乘法
   （原版 mode4 查表 kind3，EFFECT 62/63 掩膜面 src）。src 为
   图（掩膜），尺寸不足处 src 按 255。 */
void ogs2_fb_multiply_blend(ogs2_fb *dst, const ogs2_fb *base,
                            const ogs2_image *src, int alpha);
/* 径向波纹（原版 mode 0x400000/0x400001，worker 0x431aa0->
   0x4347e0/0x434910，距离/角度表 FUN_0042bf30）：dst 先取
   base（NULL 则保留 dst），再以 alpha 把 src 按径向位移
   r'=sin((dist+phase)*freq)*amp 采样混合；src 越界像素不画。
   alpha>=255 不透明。中心为帧中心。 */
void ogs2_fb_radial_blend(ogs2_fb *dst, const ogs2_fb *base,
                          const ogs2_fb *src, int alpha, int amp,
                          int phase, int freq);
/* 逐行正弦横移（EFFECT 106 handler 0x423040）：dst 每行取
   src 同行横移 cur*sin((cur%360+2y) 度)，移出部分填黑。 */
void ogs2_fb_row_wave(ogs2_fb *dst, const ogs2_fb *src, int cur);
/* dst = src 按 alpha 0..255 与纯色混合（淡入/淡出/压暗）。 */
void ogs2_fb_blend_color(ogs2_fb *dst, const ogs2_fb *src,
                         uint16_t color, int alpha);
/* EFFECT 20/21 掩膜交叉：掩膜越暗越先过渡，softness 软边宽（原版默认64）。
   progress 0..255；掩膜尺寸不足处按 255（最后过渡）处理。 */
void ogs2_fb_mask_blend(ogs2_fb *dst, const ogs2_fb *a, const ogs2_fb *b,
                        const ogs2_image *mask, int progress, int softness);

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
