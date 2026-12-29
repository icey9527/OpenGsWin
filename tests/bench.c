/* 正式基准：make bench [PAK=SCR.pak]。量 VM/GRP/贴图/文字/音频耗时与分配次数。 */
#define _POSIX_C_SOURCE 199309L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ogs2_audio.h"
#include "ogs2_engine.h"
#include "ogs2_render.h"
#include "ogs2_text.h"
#include "ogg_sample.h"

static long alloc_count;
void *__real_malloc(size_t n);
void *__real_calloc(size_t a, size_t b);
void *__wrap_malloc(size_t n) { alloc_count++; return __real_malloc(n); }
void *__wrap_calloc(size_t a, size_t b) { alloc_count++; return __real_calloc(a, b); }

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static volatile long sink;
#define BENCH(name, iters, body) do { \
    long a0 = alloc_count; double t0 = now_ms(); int i_; \
    for (i_ = 0; i_ < (iters); i_++) { body; } \
    double dt = now_ms() - t0; \
    printf("%-28s %6d iters %9.2f ms  %8.1f us/iter  allocs=%ld\n", \
           name, iters, dt, dt * 1000.0 / (iters), alloc_count - a0); \
} while (0)

static void put32(uint8_t *p, uint32_t v)
{ p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24; }

/* 合成 GRP：800x600，bpp 24 不透明 / 32 带 alpha，未压缩载荷。 */
static uint8_t *make_grp(int bpp, size_t *out_size)
{
    int w = 800, h = 600, i, n = w * h, bytes = bpp / 8;
    size_t raw = (size_t)n * bytes;
    uint8_t *d = (uint8_t *)malloc(40 + raw);
    memset(d, 0, 40);
    put32(d + 4, (uint32_t)raw);
    put32(d + 8, 0x0F53FFFFu); put32(d + 12, 1);
    put32(d + 16, (uint32_t)w); put32(d + 20, (uint32_t)h);
    put32(d + 24, (uint32_t)bpp);
    for (i = 0; i < n; i++) {
        uint8_t *p = d + 40 + (size_t)i * bytes;
        p[0] = (uint8_t)i; p[1] = (uint8_t)(i >> 3); p[2] = (uint8_t)(i >> 5);
        if (bytes == 4) p[3] = (uint8_t)(i & 255);
    }
    *out_size = 40 + raw;
    return d;
}

int main(int argc, char **argv)
{
    size_t sz24, sz32;
    uint8_t *g24 = make_grp(24, &sz24), *g32 = make_grp(32, &sz32);
    ogs2_image img, img_a;
    ogs2_fb fb, fb2;
    ogs2_atlas atlas;
    ogs2_audio *au;
    static int16_t pcm[44100 * 2];

    ogs2_grp_decode(g24, sz24, &img);
    ogs2_grp_decode(g32, sz32, &img_a);
    ogs2_fb_init(&fb, 800, 600);
    ogs2_fb_init(&fb2, 800, 600);
    ogs2_fb_clear(&fb2, 0x1234);

    BENCH("grp_decode_24bpp_800x600", 200, {
        ogs2_image t; ogs2_grp_decode(g24, sz24, &t);
        sink += t.width; ogs2_image_free(&t);
    });
    BENCH("grp_decode_32bpp_800x600", 200, {
        ogs2_image t; ogs2_grp_decode(g32, sz32, &t);
        sink += t.width; ogs2_image_free(&t);
    });
    BENCH("blit_opaque_800x600", 2000, ogs2_fb_blit(&fb, &img, 0, 0));
    BENCH("blit_alpha_800x600", 1000, ogs2_fb_blit_alpha(&fb, &img_a, 0, 0, 255));
    BENCH("blit_rect_opaque_800x600", 2000,
          ogs2_fb_blit_rect(&fb, &img, 0, 0, 0, 0, 800, 600, 0));
    BENCH("fb_blend_800x600", 1000, ogs2_fb_blend(&fb, &fb, &fb2, 128));
    BENCH("fb_clear_800x600", 5000, ogs2_fb_clear(&fb, 0x55AA));

    memset(&atlas, 0, sizeof(atlas));
    atlas.glyph_w = 16; atlas.glyph_h = 16; atlas.count = 0;
    atlas.data = (uint8_t *)malloc(256 * 16 * 16);
    memset(atlas.data, 0x80, 256 * 16 * 16);
    /* atlas 索引格式以 text.c 为准；无索引时走占位路径同样量绘制循环 */
    BENCH("text_draw_84_glyphs", 2000, {
        int k; for (k = 0; k < 84; k++)
            ogs2_text_draw_glyph(&fb, &atlas, 0x3042 + k,
                                 (k % 21) * 18, (k / 21) * 20, 16, 16, 0xFFFF);
    });

    au = ogs2_audio_new();
    ogs2_audio_play(au, OGS2_AUDIO_BGM, ogg_sample, sizeof(ogg_sample), 1, 0);
    BENCH("audio_render_1s_ogg", 200, ogs2_audio_render(au, pcm, 44100));
    sink += pcm[100];
    ogs2_audio_free(au);

    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (f) {
            long n; uint8_t *pak;
            fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
            pak = (uint8_t *)malloc((size_t)n);
            if (fread(pak, 1, (size_t)n, f) == (size_t)n) {
                BENCH("engine_title_300_frames", 5, {
                    ogs2_engine *e = ogs2_engine_new();
                    int k;
                    ogs2_engine_add_pak(e, OGS2_PAK_SCR, pak, (size_t)n);
                    ogs2_engine_start(e);
                    for (k = 0; k < 300; k++) {
                        ogs2_engine_update(e, 16);
                        sink += ogs2_engine_frame(e)->px[0];
                        if (k % 10 == 0) ogs2_engine_tap(e, 400, 300);
                    }
                    ogs2_engine_free(e);
                });
                BENCH("engine_idle_frame_x3000", 5, {
                    ogs2_engine *e = ogs2_engine_new();
                    int k;
                    ogs2_engine_add_pak(e, OGS2_PAK_SCR, pak, (size_t)n);
                    ogs2_engine_start(e);
                    ogs2_engine_update(e, 16);
                    for (k = 0; k < 3000; k++)
                        sink += ogs2_engine_frame(e)->px[0];
                    ogs2_engine_free(e);
                });
            }
            free(pak);
        }
        fclose(f);
    }
    printf("sink=%ld\n", sink);
    return 0;
}
