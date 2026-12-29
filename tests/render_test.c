/* 渲染合成测试：自己构造最小 GRP 字节流，不依赖游戏资源。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_render.h"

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
    CHECK(img.rgba[0] == 255 && img.rgba[1] == 0 && img.rgba[2] == 0 &&
          img.rgba[3] == 255);
    CHECK(img.rgba[4] == 0 && img.rgba[5] == 255 && img.rgba[6] == 0 &&
          img.rgba[7] == 128);
    ogs2_image_free(&img);

    /* alpha 全零 = 不透明 */
    {
        static const uint8_t pix0[4] = {30, 20, 10, 0};
        n = make_grp(buf, 1, 1, 32, pix0, sizeof(pix0), 0, sizeof(pix0));
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.has_alpha == 0);
        CHECK(img.rgba[0] == 10 && img.rgba[1] == 20 && img.rgba[2] == 30 &&
              img.rgba[3] == 255);
        ogs2_image_free(&img);
    }

    /* LZSS 压缩载荷：标志 0xFF + 8 个字面量 */
    {
        uint8_t comp[9];
        comp[0] = 0xFF;
        memcpy(comp + 1, pix, 8);
        n = make_grp(buf, 2, 1, 32, comp, sizeof(comp), sizeof(comp), 8);
        CHECK(ogs2_grp_decode(buf, n, &img) == OGS2_OK);
        CHECK(img.rgba[0] == 255 && img.rgba[7] == 128);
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
        CHECK(img.rgba[0] == 3 && img.rgba[1] == 2 && img.rgba[2] == 1 &&
              img.rgba[3] == 255);
        CHECK(img.rgba[4] == 6 && img.rgba[5] == 5 && img.rgba[6] == 4);
        ogs2_image_free(&img);
    }

    /* 8bpp 调色板 BGRA + 索引，含真实 alpha */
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
        CHECK(img.has_alpha == 1);
        CHECK(img.rgba[0] == 30 && img.rgba[1] == 20 && img.rgba[2] == 10 &&
              img.rgba[3] == 0);
        CHECK(img.rgba[4] == 60 && img.rgba[5] == 50 && img.rgba[6] == 40 &&
              img.rgba[7] == 128);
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
    CHECK(img.rgba == NULL);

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
    img.rgba = (uint8_t *)malloc((size_t)w * h * 4);
    for (i = 0; i < w * h; i++) {
        img.rgba[i * 4] = r;
        img.rgba[i * 4 + 1] = g;
        img.rgba[i * 4 + 2] = b;
        img.rgba[i * 4 + 3] = a;
    }
    return img;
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

    /* alpha 混合：半透明红盖黑底 -> r=128 */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit_alpha(&fb, &half_red, 0, 0, 255);
    CHECK(fb.px[0] == ogs2_rgb565(128, 0, 0));
    /* 整体 alpha 128 × 像素 255 同样效果 */
    ogs2_fb_clear(&fb, 0x0000);
    ogs2_fb_blit_alpha(&fb, &red, 0, 0, 128);
    CHECK(fb.px[0] == ogs2_rgb565(128, 0, 0));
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
    CHECK(dst.px[0] == ogs2_rgb565(128, 0, 127));
    CHECK(ogs2_fade_advance(&fade, 100) == 1);
    ogs2_fade_render(&fade, &dst);
    CHECK(dst.px[0] == 0x001F);

    ogs2_fb_free(&a);
    ogs2_fb_free(&b);
    ogs2_fb_free(&dst);
}

int main(void)
{
    test_grp_32();
    test_grp_24_8();
    test_grp_negative();
    test_blit();
    test_fade();
    printf("render tests: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
