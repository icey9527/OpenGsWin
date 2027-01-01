/* 渲染合成测试：自己构造最小 GRP 字节流，不依赖游戏资源。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_render.h"
#include <limits.h>

static int fails;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);          \
            fails++;                                                       \
        }                                                                  \
    } while (0)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* 构造 GRP：comp_size=0 表示载荷未压缩。返回总长，buf 需足够大。 */
static size_t make_grp(uint8_t *buf, uint32_t w, uint32_t h, uint32_t bpp,
                       const uint8_t *payload, size_t payload_len,
                       uint32_t comp_size, uint32_t raw_size)
{
    memset(buf, 0, 40);
    put32(buf, comp_size);
    put32(buf + 4, raw_size);
    put32(buf + 8, 0x0F53FFFFu);
    put32(buf + 12, 1);
    put32(buf + 16, w);
    put32(buf + 20, h);
    put32(buf + 24, bpp);
    memcpy(buf + 40, payload, payload_len);
    return 40 + payload_len;
}

static void test_grp_32(void)
{
    /* 2x1 BGRA：红不透明、绿半透明 */
    static const uint8_t pix[8] = {0, 0, 255, 255, 0, 255, 0, 128};
    uint8_t buf[128];
    size_t n = make_grp(buf, 2, 1, 32, pix, sizeof(pix), 0, sizeof(pix));
    ogs2_image img;
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
    CHECK(img.width == 2 && img.height == 1 && img.has_alpha == 1);
    CHECK(img.px[0] == 0xF800 && img.alpha[0] == 255);
    CHECK(img.px[1] == 0x07E0 && img.alpha[1] == 128);
    ogs2_image_free(&img);

    /* alpha 全零 = 无 alpha 信息（透明由贴图模式决定） */
    {
        static const uint8_t pix0[4] = {30, 20, 10, 0};
        n = make_grp(buf, 1, 1, 32, pix0, sizeof(pix0), 0, sizeof(pix0));
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.has_alpha == 0);
        CHECK(img.px[0] == ogs2_rgb565(10, 20, 30) && img.alpha == NULL);
        ogs2_image_free(&img);
    }

    /* LZSS 压缩载荷：标志 0xFF + 8 个字面量 */
    {
        uint8_t comp[9];
        comp[0] = 0xFF;
        memcpy(comp + 1, pix, 8);
        n = make_grp(buf, 2, 1, 32, comp, sizeof(comp), sizeof(comp), 8);
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.px[0] == 0xF800 && img.alpha[1] == 128);
        ogs2_image_free(&img);
    }
}

static void test_grp_24_8(void)
{
    uint8_t buf[40 + 1024 + 16];
    ogs2_image img;
    size_t n;

    /* 24bpp BGR */
    {
        static const uint8_t pix[6] = {1, 2, 3, 4, 5, 6};
        n = make_grp(buf, 2, 1, 24, pix, sizeof(pix), 0, sizeof(pix));
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.has_alpha == 0);
        CHECK(img.px[0] == ogs2_rgb565(3, 2, 1) && img.alpha == NULL);
        CHECK(img.px[1] == ogs2_rgb565(6, 5, 4));
        ogs2_image_free(&img);
    }

    /* 8bpp 调色板 BGRA + 索引：原版丢弃调色板 alpha，保留索引平面 */
    {
        uint8_t payload[1024 + 2];
        memset(payload, 0, sizeof(payload));
        payload[1 * 4 + 0] = 10; payload[1 * 4 + 1] = 20;
        payload[1 * 4 + 2] = 30; payload[1 * 4 + 3] = 0;
        payload[2 * 4 + 0] = 40; payload[2 * 4 + 1] = 50;
        payload[2 * 4 + 2] = 60; payload[2 * 4 + 3] = 128;
        payload[1024] = 1;
        payload[1025] = 2;
        n = make_grp(buf, 2, 1, 8, payload, sizeof(payload), 0,
                     sizeof(payload));
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.has_alpha == 0 && img.alpha == NULL);
        CHECK(img.px[0] == ogs2_rgb565(30, 20, 10));
        CHECK(img.px[1] == ogs2_rgb565(60, 50, 40));
        CHECK(img.index[0] == 1 && img.index[1] == 2);
        CHECK(img.colorkey == img.px[0] && img.src_bpp == 8);
        ogs2_image_free(&img);
    }
}

static void test_grp_negative(void)
{
    static const uint8_t pix[4] = {0, 0, 255, 255};
    uint8_t buf[128];
    size_t n;
    ogs2_image img;

    n = make_grp(buf, 1, 1, 32, pix, sizeof(pix), 0, sizeof(pix));
    buf[8] ^= 0xFF; /* 坏 magic */
    CHECK(ogs2_grp_decode(buf, n, &img) != OGS2_OK);
    CHECK(img.px == NULL);

    n = make_grp(buf, 1, 1, 32, pix, sizeof(pix), 0, sizeof(pix));
    CHECK(ogs2_grp_decode(buf, 20, &img) == OGS2_ERR_TRUNCATED);
    CHECK(ogs2_grp_decode(buf, 42, &img) == OGS2_ERR_TRUNCATED);
    CHECK(ogs2_grp_decode(NULL, n, &img) == OGS2_ERR_INVAL);

    n = make_grp(buf, 1, 1, 16, pix, sizeof(pix), 0, 2);
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_ERR_FORMAT);
    n = make_grp(buf, 0, 1, 32, pix, sizeof(pix), 0, 0);
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_ERR_FORMAT);
    n = make_grp(buf, 1, 1, 32, pix, sizeof(pix), 0, 999);
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_ERR_FORMAT);
    n = make_grp(buf, 1, 1, 32, pix, sizeof(pix), 999, sizeof(pix));
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_ERR_TRUNCATED);
}

static ogs2_image solid_image(int w, int h, uint8_t r, uint8_t g, uint8_t b,
                              uint8_t a)
{
    ogs2_image img;
    int i;
    img.width = w;
    img.height = h;
    img.has_alpha = a != 255;
    img.px = (uint16_t *)malloc((size_t)w * h * 2 + (a != 255 ? (size_t)w * h : 0));
    img.alpha = a != 255 ? (uint8_t *)(img.px + (size_t)w * h) : NULL;
    img.colorkey = ogs2_rgb565(r, g, b);
    img.src_bpp = 0;
    img.index = NULL;
    for (i = 0; i < w * h; i++) {
        img.px[i] = ogs2_rgb565(r, g, b);
        if (img.alpha) img.alpha[i] = a;
    }
    return img;
}

static void test_edge_alpha(void)
{
    /* T001/LBGA030 752x400：Wine 原版截图反推的椭圆渐隐曲线。
       原版量测 alpha：中心行 x=25/50/75 约 0.14/0.63/0.98，
       中心列 y=30/50/70 约 0.27/0.73/0.98。 */
    ogs2_image img = solid_image(752, 400, 255, 255, 255, 255);
    CHECK(ogs2_image_add_edge_alpha(&img) == 1);
    CHECK(img.alpha != NULL && img.has_alpha);
    CHECK(img.alpha[200 * 752] <= 5);
    CHECK(img.alpha[200 * 752 + 376] == 255);
    CHECK(img.alpha[200 * 752 + 50] >= 120 &&
          img.alpha[200 * 752 + 50] <= 170);
    CHECK(img.alpha[200 * 752 + 75] >= 200);
    CHECK(img.alpha[200 * 752 + 170] == 255);
    CHECK(img.alpha[50 * 752 + 376] >= 170 &&
          img.alpha[50 * 752 + 376] <= 220);
    CHECK(img.alpha[30 * 752 + 376] >= 40 &&
          img.alpha[30 * 752 + 376] <= 90);
    CHECK(img.alpha[60 * 752 + 75] < img.alpha[200 * 752 + 75] / 2);
    ogs2_image_free(&img);
}

static void test_blit(void)
{
    ogs2_fb fb;
    ogs2_image red = solid_image(2, 2, 255, 0, 0, 255);
    ogs2_image half_red = solid_image(1, 1, 255, 0, 0, 128);

    CHECK(ogs2_fb_init(&fb, 4, 4) == OGS2_OK);
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit(&fb, &red, 1, 1);
    CHECK(fb.px[1 * 4 + 1] == 0xF800);
    CHECK(fb.px[2 * 4 + 2] == 0xF800);
    CHECK(fb.px[0] == 0x0000);

    /* 负坐标裁剪：只剩右下 1 像素落在 (0,0) */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit(&fb, &red, -1, -1);
    CHECK(fb.px[0] == 0xF800);
    CHECK(fb.px[1] == 0x0000);
    ogs2_fb_blit(&fb, &red, 100, 100); /* 完全在外，不崩 */
    ogs2_fb_blit(&fb, NULL, 0, 0);

    /* alpha 混合：半透明红盖黑底 -> r5=15/16（565 量化
       Bayer 抖动，平均 15.56；旧截断恒 15 偏暗成色环） */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit_alpha(&fb, &half_red, 0, 0, 255);
    CHECK(((fb.px[0] >> 11) & 31) >= 15 &&
          ((fb.px[0] >> 11) & 31) <= 16);
    /* 整体 alpha 128 × 像素 255 同样效果 */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit_alpha(&fb, &red, 0, 0, 128);
    CHECK(((fb.px[0] >> 11) & 31) >= 15 &&
          ((fb.px[0] >> 11) & 31) <= 16);
    /* alpha 0 不动底图 */
    ogs2_fb_blit_alpha(&fb, &red, 3, 3, 0);
    CHECK(fb.px[3 * 4 + 3] == 0x0000);

    /* 矩形填充与裁剪 */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_fill_rect(&fb, 2, 2, 10, 10, 0x07E0);
    CHECK(fb.px[3 * 4 + 3] == 0x07E0);
    CHECK(fb.px[1 * 4 + 1] == 0x0000);
    ogs2_fb_fill_rect(&fb, -5, -5, 6, 6, 0x001F);
    CHECK(fb.px[0] == 0x001F);

    ogs2_fb_free(&fb);
    ogs2_image_free(&red);
    ogs2_image_free(&half_red);
}

static void test_fade(void)
{
    ogs2_fb a, b, dst;
    ogs2_fade fade;

    CHECK(ogs2_fb_init(&a, 2, 2) == OGS2_OK);
    CHECK(ogs2_fb_init(&b, 2, 2) == OGS2_OK);
    CHECK(ogs2_fb_init(&dst, 2, 2) == OGS2_OK);
    ogs2_fb_clear(&a, 0xF800); /* 红 */
    ogs2_fb_clear(&b, 0x001F); /* 蓝 */

    ogs2_fb_blend(&dst, &a, &b, 0);
    CHECK(dst.px[0] == 0xF800);
    ogs2_fb_blend(&dst, &a, &b, 255);
    CHECK(dst.px[0] == 0x001F);

    /* 10 帧淡入淡出：推进 5 帧 t=127，跳帧推进 100 直接完成 */
    ogs2_fade_start(&fade, &a, &b, 10);
    CHECK(ogs2_fade_advance(&fade, 5) == 0);
    ogs2_fade_render(&fade, &dst);
    CHECK(((dst.px[0] >> 11) & 31) >= 15 && (dst.px[0] & 31) >= 15);
    CHECK(ogs2_fade_advance(&fade, 100) == 1);
    ogs2_fade_render(&fade, &dst);
    CHECK(dst.px[0] == 0x001F);

    ogs2_fb_free(&a);
    ogs2_fb_free(&b);
    ogs2_fb_free(&dst);
}


static void test_key_add(void)
{
    /* 24bpp 图标：左上黑=色键，右红。色键贴图黑区透出下层蓝。 */
    static const uint8_t pix[6] = {0,0,0, 0,0,255};
    uint8_t buf[128];
    size_t n = make_grp(buf, 2, 1, 24, pix, sizeof(pix), 0, sizeof(pix));
    ogs2_image img;
    ogs2_fb fb;
    CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
    CHECK(img.colorkey == 0 && img.src_bpp == 24 && !img.alpha);
    CHECK(ogs2_fb_init(&fb, 2, 1) == OGS2_OK);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_key(&fb, &img, 0, 0);
    CHECK(fb.px[0] == 0x001F); /* 透明区透出下层，不变黑 */
    CHECK(fb.px[1] == 0xF800);
    /* 加算：黑底 glow 加到蓝上，黑像素不改变下层 */
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_add(&fb, &img, 0, 0, 0, 0, 2, 1, 255);
    CHECK(fb.px[0] == 0x001F);
    CHECK(fb.px[1] == (0xF800 | 0x001F));
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_scaled_add(&fb, &img, 0, 0, 2, 1, 255);
    CHECK(fb.px[0] == 0x001F && fb.px[1] == (0xF800 | 0x001F));
    ogs2_fb_free(&fb);
    ogs2_image_free(&img);
}

static void test_blur(void)
{
    /* ANIM 水平盒模糊：5x1 黑黑白黑黑，r=1 窗口3、边缘复制 */
    ogs2_image img;
    ogs2_fb fb;
    int i;
    memset(&img, 0, sizeof(img));
    img.width = 5; img.height = 1; img.has_alpha = 1;
    img.px = (uint16_t *)malloc(5 * 2 + 5);
    img.alpha = (uint8_t *)(img.px + 5);
    for (i = 0; i < 5; i++) { img.px[i] = 0; img.alpha[i] = 255; }
    img.px[2] = 0xFFFF;
    CHECK(ogs2_fb_init(&fb, 5, 1) == OGS2_OK);
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_alpha(&fb, &img, 0, 0, 0, 0, 5, 1, 255, 1);
    CHECK(fb.px[0] == 0); /* 边缘复制：窗口全黑 */
    CHECK(((fb.px[1] >> 11) & 31) >= 10 && ((fb.px[1] >> 11) & 31) <= 11);
    CHECK(((fb.px[2] >> 11) & 31) >= 10 && ((fb.px[2] >> 11) & 31) <= 11);
    CHECK(((fb.px[3] >> 11) & 31) >= 10 && ((fb.px[3] >> 11) & 31) <= 11);
    CHECK(fb.px[4] == 0);
    /* alpha 通道同滤：白图 alpha 0,0,255,0,0 -> 中心 alpha 85 */
    for (i = 0; i < 5; i++) { img.px[i] = 0xFFFF; img.alpha[i] = 0; }
    img.alpha[2] = 255;
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_alpha(&fb, &img, 0, 0, 0, 0, 5, 1, 255, 1);
    CHECK(fb.px[0] == 0);
    CHECK(((fb.px[2] >> 11) & 31) >= 10 && ((fb.px[2] >> 11) & 31) <= 11);
    /* r=0 等价普通 alpha 贴图 */
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_alpha(&fb, &img, 0, 0, 0, 0, 5, 1, 255, 0);
    CHECK(fb.px[2] == 0xFFFF && fb.px[1] == 0);
    ogs2_fb_free(&fb);
    ogs2_image_free(&img);
}

static void test_extreme_and_mask(void)
{
    ogs2_fb fb, a, b;
    ogs2_image red = solid_image(2, 2, 255, 0, 0, 255);
    ogs2_image mask;
    int i;
    CHECK(ogs2_fb_init(&fb, 4, 4) == OGS2_OK);
    /* 极端坐标不得溢出/崩溃（UBSan 回归）：完全在外不动底图，
       跨界大矩形正确裁剪 */
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit(&fb, &red, INT_MIN, INT_MIN);
    ogs2_fb_blit_rect(&fb, &red, INT_MAX, 0, INT_MIN, 0, INT_MAX, 2, 0);
    ogs2_fb_blit_rect_alpha(&fb, &red, 0, INT_MIN, 0, INT_MAX, 2,
                            INT_MAX, 255);
    ogs2_fb_blit_rect_key(&fb, &red, INT_MIN, 0, 0, 0, INT_MAX, 2);
    ogs2_fb_blit_rect_add(&fb, &red, 0, 0, INT_MIN, INT_MIN,
                          INT_MAX, INT_MAX, 255);
    ogs2_fb_blit_scaled_alpha(&fb, &red, INT_MIN, 0, INT_MAX, 2, 255);
    ogs2_fb_blit_scaled_add(&fb, &red, 0, INT_MIN, 2, INT_MAX, 255);
    ogs2_fb_blit_rect_blur_alpha(&fb, &red, INT_MIN, 0, 0, 0,
                                 INT_MAX, 2, 255, 8);
    CHECK(fb.px[0] == 0 && fb.px[15] == 0);
    ogs2_fb_fill_rect(&fb, -2, -2, INT_MAX, INT_MAX, 0x07E0);
    CHECK(fb.px[0] == 0x07E0 && fb.px[15] == 0x07E0);
    ogs2_fb_fill_rect(&fb, INT_MAX, INT_MAX, INT_MAX, INT_MAX, 0xF800);
    CHECK(fb.px[15] == 0x07E0);
    /* 源矩形缩放：2x1 红蓝缩到 4x1 最近邻复制 */
    {
        ogs2_image rb = solid_image(2, 1, 255, 0, 0, 255);
        rb.px[1] = 0x001F;
        ogs2_fb_clear(&fb, 0);
        ogs2_fb_blit_rect_scaled_alpha(&fb, &rb, 0, 0, 4, 1,
                                       0, 0, 2, 1, 255);
        CHECK(fb.px[0] == 0xF800 && fb.px[1] == 0xF800);
        CHECK(fb.px[2] == 0x001F && fb.px[3] == 0x001F);
        ogs2_image_free(&rb);
    }
    /* 模糊越过源矩形读相邻像素（原版 surface 边缘才复制）：
       5x1 黑黑白黑黑，只贴 sx=0,w=2,r=1，x=1 窗口含白像素 */
    {
        ogs2_image img;
        memset(&img, 0, sizeof(img));
        img.width = 5; img.height = 1;
        img.px = (uint16_t *)malloc(5 * 2);
        for (i = 0; i < 5; i++) img.px[i] = 0;
        img.px[2] = 0xFFFF;
        ogs2_fb_clear(&fb, 0);
        ogs2_fb_blit_rect_blur_alpha(&fb, &img, 0, 0, 0, 0, 2, 1,
                                     255, 1);
        CHECK(fb.px[0] == 0);
        CHECK(fb.px[1] == ogs2_rgb565(85, 85, 85)); /* 渗入矩形外白 */
        ogs2_image_free(&img);
    }
    /* 掩膜 8bpp 用索引值而非调色板平均：索引 0 全过渡，
       调色板色故意设白（平均 255 会不过渡） */
    memset(&mask, 0, sizeof(mask));
    mask.width = 4; mask.height = 4; mask.src_bpp = 8;
    mask.px = (uint16_t *)malloc(4 * 4 * 2 + 4 * 4);
    mask.index = (uint8_t *)(mask.px + 16);
    for (i = 0; i < 16; i++) { mask.px[i] = 0xFFFF; mask.index[i] = 0; }
    CHECK(ogs2_fb_init(&a, 4, 4) == OGS2_OK);
    CHECK(ogs2_fb_init(&b, 4, 4) == OGS2_OK);
    ogs2_fb_clear(&a, 0xF800);
    ogs2_fb_clear(&b, 0x001F);
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 128, 64);
    CHECK(fb.px[0] == 0x001F);
    /* 中间帧 LUT（0x430c50）：progress=128,soft=64 时 m=127 全新、
       m=128（k=1）t=255-floor(255/64)=252 近全新（ceil 公式给
       251，汇编 idiv 向零截断确证 floor）、m=160（k=33）
       t=124 近半、m=192（k=65>=64）全旧；
       旧公式在 m=128 即全旧，爬升区错位一个 softness */
    for (i = 0; i < 16; i++) mask.index[i] = 127;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 128, 64);
    CHECK(fb.px[0] == 0x001F);
    for (i = 0; i < 16; i++) mask.index[i] = 128;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 128, 64);
    CHECK(((fb.px[0] >> 11) & 31) <= 1 && (fb.px[0] & 31) >= 30);
    for (i = 0; i < 16; i++) mask.index[i] = 160;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 128, 64);
    CHECK(((fb.px[0] >> 11) & 31) >= 14 &&
          ((fb.px[0] >> 11) & 31) <= 18); /* 红 31*(1-123/255)~16 */
    CHECK((fb.px[0] & 31) >= 13 && (fb.px[0] & 31) <= 17);
    for (i = 0; i < 16; i++) mask.index[i] = 192;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 128, 64);
    CHECK(fb.px[0] == 0xF800);
    /* 终态 progress=256 原版委托不透明贴，掩膜 255 也全亮成 b */
    for (i = 0; i < 16; i++) mask.index[i] = 255;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 256, 64);
    CHECK(fb.px[0] == 0x001F);
    /* 掩膜 192 处终态全过渡 */
    for (i = 0; i < 16; i++) mask.index[i] = 192;
    ogs2_fb_mask_blend(&fb, &a, &b, &mask, 256, 64);
    CHECK(fb.px[0] == 0x001F);
    ogs2_image_free(&mask);
    ogs2_fb_free(&a);
    ogs2_fb_free(&b);
    ogs2_fb_free(&fb);
    ogs2_image_free(&red);
}

/* 混合图集像素回归：同一图集内色键色/非色键色 × alpha 0/128/255
   混合，逐原语断言。像素行（左上=色键黑）：
   [0] 黑 a255（色键色） [1] 红 a0 [2] 红 a128 [3] 红 a255
   [4] 黑 a0（色键色+全透明） [5] 绿 a128
   下层统一蓝。期望：
   - 不透明：原色全盖（含 a0 红、色键黑）
   - 色键：[0][1][4] 透蓝（色键色或 a0），[2][3] 红、[5] 绿不透明
   - alpha-test：[1][4] 透蓝，[0] 黑、[2][3] 红、[5] 绿不透明
   - 逐像素 alpha：[0] 黑、[1][4] 透蓝、[2] 红蓝半混合、[3] 红
   - 仅全局 alpha128：忽略像素 alpha，[1] 红 a0 也半混合、[0] 黑半混合
   - 仅全局加算128：忽略像素 alpha，[1] 红 a0 也加算、[4] 黑不改变 */
static void test_blend_atlas(void)
{
    ogs2_image img;
    ogs2_fb fb;
    static const uint16_t px[6] = {0x0000, 0xF800, 0xF800,
                                   0xF800, 0x0000, 0x07E0};
    static const uint8_t al[6] = {255, 0, 128, 255, 0, 128};
    int i;
    memset(&img, 0, sizeof(img));
    img.width = 6; img.height = 1; img.has_alpha = 1;
    img.px = (uint16_t *)malloc(6 * 2 + 6);
    img.alpha = (uint8_t *)(img.px + 6);
    img.colorkey = 0x0000;
    for (i = 0; i < 6; i++) { img.px[i] = px[i]; img.alpha[i] = al[i]; }
    CHECK(ogs2_fb_init(&fb, 6, 1) == OGS2_OK);

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect(&fb, &img, 0, 0, 0, 0, 6, 1, 0); /* 不透明 */
    CHECK(fb.px[0] == 0x0000 && fb.px[1] == 0xF800 && fb.px[4] == 0x0000);

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_key(&fb, &img, 0, 0, 0, 0, 6, 1); /* 纯色键不看 alpha */
    CHECK(fb.px[0] == 0x001F && fb.px[1] == 0xF800 && fb.px[4] == 0x001F);
    CHECK(fb.px[2] == 0xF800 && fb.px[3] == 0xF800 && fb.px[5] == 0x07E0);

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_alpha_test(&fb, &img, 0, 0, 0, 0, 6, 1);
    CHECK(fb.px[0] == 0x0000); /* 色键色但 a255：不透明黑 */
    CHECK(fb.px[1] == 0x001F && fb.px[4] == 0x001F);
    CHECK(fb.px[2] == 0xF800 && fb.px[5] == 0x07E0); /* a128 不混合 */

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect(&fb, &img, 0, 0, 0, 0, 6, 1, 1); /* 逐像素 alpha */
    CHECK(fb.px[0] == 0x0000 && fb.px[1] == 0x001F && fb.px[3] == 0xF800);
    CHECK(((fb.px[2] >> 11) & 31) >= 15 && (fb.px[2] & 31) >= 15); /* 红 a128 盖蓝（抖动） */

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_alpha(&fb, &img, 0, 0, 0, 0, 6, 1, 128);
    CHECK(((fb.px[1] >> 11) & 31) >= 15 && (fb.px[1] & 31) >= 15);
    CHECK((fb.px[0] & 31) >= 15 && (fb.px[0] & 31) <= 16);
    CHECK(((fb.px[3] >> 11) & 31) >= 15 && (fb.px[3] & 31) >= 15);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_alpha(&fb, &img, 0, 0, 0, 0, 6, 1, 255);
    CHECK(fb.px[1] == 0xF800 && fb.px[0] == 0x0000); /* 255=不透明 */
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_alpha(&fb, &img, 0, 0, 0, 0, 6, 1, 0);
    CHECK(fb.px[3] == 0x001F);

    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_add(&fb, &img, 0, 0, 0, 0, 6, 1, 128);
    CHECK(((fb.px[1] >> 11) & 31) >= 15 && (fb.px[1] & 31) == 0x1F);
    CHECK(fb.px[4] == 0x001F);                /* 黑加算不改变 */
    CHECK(((fb.px[5] >> 5) & 63) >= 31 && (fb.px[5] & 31) == 0x1F);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_add(&fb, &img, 0, 0, 0, 0, 6, 1, 0);
    CHECK(fb.px[3] == 0x001F);

    /* 低 alpha 加算抖动（OP 闪烁层 alpha16 白加黑底）：565
       截断恒 r5=2 成同心色环，抖动后 r5=1/2 混排平均≈1.94 */
    {
        ogs2_image white;
        ogs2_fb big;
        int i, n1 = 0, n2 = 0, sum = 0;
        memset(&white, 0, sizeof(white));
        white.width = 16; white.height = 16;
        white.px = (uint16_t *)malloc(16 * 16 * 2);
        for (i = 0; i < 256; i++) white.px[i] = 0xFFFF;
        CHECK(ogs2_fb_init(&big, 16, 16) == OGS2_OK);
        ogs2_fb_clear(&big, 0);
        ogs2_fb_blit_rect_global_add(&big, &white, 0, 0, 0, 0,
                                     16, 16, 16);
        for (i = 0; i < 256; i++) {
            int r = (big.px[i] >> 11) & 31;
            sum += r;
            if (r == 1) n1++;
            if (r == 2) n2++;
        }
        CHECK(n1 > 0 && n2 > n1); /* 两档混排，非整面单档色环 */
        CHECK(sum > 256 * 17 / 10 && sum < 256 * 21 / 10);
        ogs2_fb_free(&big);
        ogs2_image_free(&white);
    }

    /* 无 alpha 平面：alpha-test 全不透明，色键只判色键色 */
    img.alpha = NULL; img.has_alpha = 0;
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_alpha_test(&fb, &img, 0, 0, 0, 0, 6, 1);
    CHECK(fb.px[0] == 0x0000 && fb.px[1] == 0xF800);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_key(&fb, &img, 0, 0, 0, 0, 6, 1);
    CHECK(fb.px[0] == 0x001F && fb.px[1] == 0xF800);

    /* 极端坐标：新原语不溢出、不动底图 */
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_global_alpha(&fb, &img, INT_MIN, 0, 0, 0,
                                   INT_MAX, 1, 128);
    ogs2_fb_blit_rect_global_add(&fb, &img, 0, INT_MIN, INT_MIN, 0,
                                 INT_MAX, INT_MAX, 128);
    ogs2_fb_blit_rect_alpha_test(&fb, &img, INT_MAX, 0, INT_MIN, 0,
                                 INT_MAX, 1);
    CHECK(fb.px[0] == 0x001F && fb.px[5] == 0x001F);

    ogs2_fb_free(&fb);
    ogs2_image_free(&img);
}


/* 自查分路1 新原语/分流像素断言：
   - blur 全局（ANIM type2/3 0x10001）忽略像素 alpha；
     blur 逐像素（type5 0x10021）alpha 同滤。
   - rect/scaled alpha_key 无平面色键透出、非键全局混合。
   - add 无平面跳过非黑/黑以外的色键区（不整块加亮）。 */
static void test_trans_modes(void)
{
    ogs2_image img;
    ogs2_fb fb;
    int i;
    /* 5x1 白 alpha 0,0,255,0,0：逐像素 blur 中心 a85；
       全局 blur 中心 a=global255 白全盖（RGB 模糊仍白） */
    memset(&img, 0, sizeof(img));
    img.width = 5; img.height = 1; img.has_alpha = 1;
    img.px = (uint16_t *)malloc(5 * 2 + 5);
    img.alpha = (uint8_t *)(img.px + 5);
    for (i = 0; i < 5; i++) { img.px[i] = 0xFFFF; img.alpha[i] = 0; }
    img.alpha[2] = 255;
    CHECK(ogs2_fb_init(&fb, 5, 1) == OGS2_OK);
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_alpha(&fb, &img, 0, 0, 0, 0, 5, 1, 255, 1);
    CHECK(((fb.px[2] >> 11) & 31) >= 10 && ((fb.px[2] >> 11) & 31) <= 11);
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_global_alpha(&fb, &img, 0, 0, 0, 0, 5, 1,
                                        255, 1);
    CHECK(fb.px[2] == 0xFFFF); /* a0 像素 RGB 也参与全局模糊贴图 */
    CHECK(fb.px[0] == 0xFFFF);
    ogs2_fb_clear(&fb, 0);
    ogs2_fb_blit_rect_blur_global_alpha(&fb, &img, 0, 0, 0, 0, 5, 1,
                                        128, 0); /* r0=仅全局 alpha */
    CHECK(fb.px[0] == ogs2_rgb565(128, 128, 128) ||
          fb.px[0] == ((15 << 11) | (31 << 5) | 15));
    ogs2_image_free(&img);

    /* 无平面 3x1：品红色键、红、绿（左上品红=key）下层蓝 */
    memset(&img, 0, sizeof(img));
    img.width = 3; img.height = 1;
    img.px = (uint16_t *)malloc(3 * 2);
    img.px[0] = ogs2_rgb565(255, 0, 255);
    img.px[1] = 0xF800; img.px[2] = 0x07E0;
    img.colorkey = img.px[0];
    ogs2_fb_free(&fb);
    CHECK(ogs2_fb_init(&fb, 3, 1) == OGS2_OK);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_alpha_key(&fb, &img, 0, 0, 0, 0, 3, 1, 255);
    CHECK(fb.px[0] == 0x001F); /* 色键透出，不贴品红/黑矩形 */
    CHECK(fb.px[1] == 0xF800 && fb.px[2] == 0x07E0);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_alpha_key(&fb, &img, 0, 0, 0, 0, 3, 1, 128);
    CHECK(fb.px[0] == 0x001F);
    CHECK(((fb.px[1] >> 11) & 31) >= 15 && (fb.px[1] & 31) >= 15);
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_scaled_alpha_key(&fb, &img, 0, 0, 3, 1, 255);
    CHECK(fb.px[0] == 0x001F && fb.px[1] == 0xF800);
    /* add：色键品红不加亮，红正常加算 */
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_add(&fb, &img, 0, 0, 0, 0, 3, 1, 255);
    CHECK(fb.px[0] == 0x001F);
    CHECK(fb.px[1] == (0xF800 | 0x001F));
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_scaled_add(&fb, &img, 0, 0, 3, 1, 255);
    CHECK(fb.px[0] == 0x001F && fb.px[2] == (0x07E0 | 0x001F));
    /* 极端坐标不溢出 */
    ogs2_fb_clear(&fb, 0x001F);
    ogs2_fb_blit_rect_alpha_key(&fb, &img, INT_MIN, 0, 0, 0, INT_MAX, 1,
                                128);
    ogs2_fb_blit_scaled_alpha_key(&fb, &img, INT_MAX, 0, INT_MAX, 1, 255);
    ogs2_fb_blit_rect_blur_global_alpha(&fb, &img, INT_MIN, 0, 0, 0,
                                        INT_MAX, 1, 128, 8);
    CHECK(fb.px[0] == 0x001F && fb.px[2] == 0x001F);
    ogs2_fb_free(&fb);
    ogs2_image_free(&img);
}

int main(void)
{
    test_blend_atlas();
    test_trans_modes();
    test_grp_32();
    test_grp_24_8();
    test_grp_negative();
    test_edge_alpha();
    test_blit();
    test_fade();
    test_key_add();
    test_blur();
    test_extreme_and_mask();
    printf("render tests: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
