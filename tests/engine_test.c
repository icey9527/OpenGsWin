#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_engine.h"
#include "ogs2_lzss.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
/* 系统画面进出转场 settle：effect18 16帧/83 5帧，25ms步进 */
static void settle_sys(ogs2_engine *e) { int k; for (k = 0; k < 24; k++) ogs2_engine_update(e, 25); }

/* 原版 System.sav G 段读写（测试用）：解 LZSS+XOR 段取 G[idx]，
   或改值后重编码整文件（返回新缓冲，调用方 free 并更新 size）。 */
static uint32_t sys_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t sys_g_get(const uint8_t *sys, size_t size, int idx)
{
    uint32_t g_len = sys_rd32(sys + 0x338) ^ 0xFFu;
    uint32_t extra = sys_rd32(sys + 0x33C);
    uint8_t *seg, *plain;
    size_t out = 0;
    int32_t v = -99999;
    if (900 + (size_t)extra + g_len > size)
        return v;
    seg = (uint8_t *)malloc(g_len);
    plain = (uint8_t *)malloc(20000);
    memcpy(seg, sys + 900 + extra, g_len);
    ogs2_xor_inplace(seg, g_len);
    if (ogs2_lzss_decompress(seg, g_len, plain, 20000, &out) == OGS2_OK &&
        out == 20000)
        v = (int32_t)sys_rd32(plain + idx * 4);
    free(seg);
    free(plain);
    return v;
}
static uint8_t *sys_g_set(const uint8_t *sys, size_t size, int idx,
                          int32_t val, size_t *out_size)
{
    uint32_t g_len = sys_rd32(sys + 0x338) ^ 0xFFu;
    uint32_t extra = sys_rd32(sys + 0x33C);
    uint8_t *seg, *plain, *nseg, *nsys;
    size_t out = 0, need = 0;
    if (900 + (size_t)extra + g_len > size)
        return NULL;
    seg = (uint8_t *)malloc(g_len);
    plain = (uint8_t *)malloc(20000);
    memcpy(seg, sys + 900 + extra, g_len);
    ogs2_xor_inplace(seg, g_len);
    if (ogs2_lzss_decompress(seg, g_len, plain, 20000, &out) != OGS2_OK) {
        free(seg); free(plain);
        return NULL;
    }
    plain[idx * 4] = (uint8_t)val;
    plain[idx * 4 + 1] = (uint8_t)(val >> 8);
    plain[idx * 4 + 2] = (uint8_t)(val >> 16);
    plain[idx * 4 + 3] = (uint8_t)(val >> 24);
    ogs2_lzss_compress(plain, 20000, NULL, 0, &need);
    nseg = (uint8_t *)malloc(need);
    ogs2_lzss_compress(plain, 20000, nseg, need, &out);
    ogs2_xor_inplace(nseg, need);
    nsys = (uint8_t *)malloc(900 + extra + need);
    memcpy(nsys, sys, 900 + extra);
    memcpy(nsys + 900 + extra, nseg, need);
    need ^= 0xFFu;
    nsys[0x338] = (uint8_t)need;
    nsys[0x339] = (uint8_t)(need >> 8);
    nsys[0x33A] = (uint8_t)(need >> 16);
    nsys[0x33B] = (uint8_t)(need >> 24);
    *out_size = 900 + extra + (need ^ 0xFFu);
    free(seg); free(plain); free(nseg);
    return nsys;
}

static void test_text(void)
{
    size_t adv;
    /* UTF-8: あ = E3 81 82 */
    const uint8_t u[] = {0xE3, 0x81, 0x82, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_UTF8, u, 4, &adv) == 0x3042);
    CHECK(adv == 3);
    CHECK(ogs2_text_count(OGS2_ENCODING_UTF8, u, 4) == 2);
    /* CP932: あ = 82 A0，半角 ｱ = B1 */
    const uint8_t s[] = {0x82, 0xA0, 0xB1, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_CP932, s, 4, &adv) == 0x82A0);
    CHECK(adv == 2);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP932, s, 4) == 3);
    /* CP936: 中 = D6 D0 */
    const uint8_t g[] = {0xD6, 0xD0, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_CP936, g, 3, &adv) == 0xD6D0);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP936, g, 3) == 2);
    /* 坏字节不崩 */
    const uint8_t bad[] = {0xFF, 0x82};
    CHECK(ogs2_text_count(OGS2_ENCODING_UTF8, bad, 2) == 2);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP932, bad, 2) == 2);

    /* 对话框逐字 + 点按 */
    ogs2_textbox box;
    memset(&box, 0, sizeof(box));
    ogs2_textbox_set(&box, u, 4, OGS2_ENCODING_UTF8);
    CHECK(box.total_chars == 2);
    CHECK(ogs2_textbox_update(&box, 100, 100) == 0);
    CHECK(box.shown_chars == 1);
    CHECK(ogs2_textbox_tap(&box) == 0);
    CHECK(ogs2_textbox_done(&box));
    CHECK(ogs2_textbox_tap(&box) == 1);

    /* 名字解析 #F【名前】#F\n正文（CP932） */
    {
        static const uint8_t m[] = {'#','F',0x81,0x79,0x96,0xBC,0x81,0x7A,
                             '#','F','\n','A','B'};
        const uint8_t *name, *body;
        size_t name_len, body_len;
        CHECK(ogs2_msg_parse_name(OGS2_ENCODING_CP932, m, sizeof(m),
                                  &name, &name_len, &body, &body_len) == 1);
        CHECK(name_len == 2 && body_len == 2 && body[0] == 'A');
        CHECK(ogs2_msg_parse_name(OGS2_ENCODING_CP932, u, 4,
                                  &name, &name_len, &body, &body_len) == 0);
        ogs2_textbox_set(&box, m, sizeof(m), OGS2_ENCODING_CP932);
        CHECK(box.name_len == 2 && box.total_chars == 2);
    }

    /* 无图集绘制占位不崩，坏图集被拒 */
    ogs2_fb fb;
    ogs2_atlas atlas;
    CHECK(ogs2_fb_init(&fb, 800, 600) == OGS2_OK);
    ogs2_textbox_draw(&fb, &box, NULL, 16, 452, 768, 132);
    {   /* 缺字不画占位格子：整帧仍全黑 */
        int i, any = 0;
        for (i = 0; i < 800 * 600; i++) if (fb.px[i]) any = 1;
        CHECK(!any);
    }
    CHECK(ogs2_atlas_load(u, 4, &atlas) == OGS2_ERR_FORMAT);
    ogs2_fb_free(&fb);
}

/* ---------- 合成图层端到端：BG/CHARA/SPRITE/BG_FADE 叠加像素断言 ----------
   回归真机 bug：CHARA visible 参数脚本恒省略，旧代码读成 0 立绘全消失。 */
typedef struct tbuf { uint8_t *d; size_t len, cap; } tbuf;
static void tb(tbuf *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2 + 64;
        b->d = (uint8_t *)realloc(b->d, b->cap);
    }
    if (n) memcpy(b->d + b->len, p, n);
    b->len += n;
}
static void tb32(tbuf *b, uint32_t v)
{
    uint8_t p[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                    (uint8_t)(v >> 24)};
    tb(b, p, 4);
}
static void tb_node(tbuf *b, int kind, int32_t value)
{
    int i;
    uint8_t h[4] = {(uint8_t)kind, (uint8_t)(kind >> 8),
                    (uint8_t)kind, (uint8_t)(kind >> 8)};
    tb(b, h, 4);
    tb32(b, (uint32_t)value);
    tb32(b, 0x1D);
    for (i = 0; i < 5; i++) tb32(b, 0);
}
static void tb_arg_str(tbuf *b, int str_idx) { tb32(b, 1); tb_node(b, 2, str_idx); }
static void tb_arg_int(tbuf *b, int32_t v) { tb32(b, 1); tb_node(b, 1, v); }
static void tb_arg_omit(tbuf *b) { tb32(b, 0xFFFFFFFFu); }

/* instrs: opcode + body 数组；strings 字符串表。返回 malloc 的 SCW 字节。 */
static uint8_t *make_scw(const uint32_t *ops, tbuf *bodies, int count,
                         const char **strings, int nstr, size_t *out_len)
{
    tbuf raw = {0, 0, 0};
    uint32_t offs[256];
    size_t code_off, strings_off;
    uint32_t str_offs[256], str_lens[256];
    int i;
    uint8_t *file;
    for (i = 0; i < count + nstr; i++) { tb32(&raw,0); tb32(&raw,0); tb32(&raw,0); tb32(&raw,0); }
    code_off = raw.len;
    for (i = 0; i < count; i++) {
        offs[i] = (uint32_t)(raw.len - code_off);
        tb32(&raw, ops[i]);
        tb32(&raw, 24 + (uint32_t)bodies[i].len);
        tb32(&raw, 0); tb32(&raw, (uint32_t)i); tb32(&raw, 0); tb32(&raw, 0);
        tb(&raw, bodies[i].d, bodies[i].len);
    }
    strings_off = raw.len;
    for (i = 0; i < nstr; i++) {
        size_t l = strlen(strings[i]) + 1;
        str_offs[i] = (uint32_t)(raw.len - strings_off);
        str_lens[i] = (uint32_t)l;
        tb(&raw, strings[i], l);
    }
    for (i = 0; i < count; i++) memcpy(raw.d + i * 16, &offs[i], 4);
    for (i = 0; i < nstr; i++) {
        memcpy(raw.d + (count + i) * 16, &str_offs[i], 4);
        memcpy(raw.d + (count + i) * 16 + 8, &str_lens[i], 4);
    }
    file = (uint8_t *)calloc(1, 0xC8 + raw.len);
    memcpy(file, "SCW for GswSys", 14);
    {
        uint32_t v;
        v = 0x03000003; memcpy(file + 0x10, &v, 4);
        v = 0; memcpy(file + 0x14, &v, 4);
        v = (uint32_t)raw.len; memcpy(file + 0x18, &v, 4);
        memcpy(file + 0x1C, &v, 4);
        v = 1; memcpy(file + 0x24, &v, 4);
        v = (uint32_t)count; memcpy(file + 0x28, &v, 4);
        v = (uint32_t)nstr; memcpy(file + 0x2C, &v, 4);
        v = (uint32_t)(strings_off - code_off); memcpy(file + 0x34, &v, 4);
        v = (uint32_t)(raw.len - strings_off); memcpy(file + 0x38, &v, 4);
    }
    memcpy(file + 0xC8, raw.d, raw.len);
    free(raw.d);
    *out_len = 0xC8 + raw.len;
    return file;
}

/* 纯色 GRP（未压缩载荷）。bpp 8 用调色板索引 1；alpha 仅 32bpp 用。 */
static uint8_t *make_grp_solid(int w, int h, int bpp,
                               uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                               size_t *out_len)
{
    size_t pixels = (size_t)w * h, raw_len, i;
    uint8_t *file, *raw;
    raw_len = bpp == 8 ? 1024 + pixels : pixels * (bpp / 8);
    file = (uint8_t *)calloc(1, 40 + raw_len);
    raw = file + 40;
    {
        uint32_t v;
        v = 0; memcpy(file, &v, 4);
        v = (uint32_t)raw_len; memcpy(file + 4, &v, 4);
        v = 0x0F53FFFFu; memcpy(file + 8, &v, 4);
        v = 1; memcpy(file + 12, &v, 4);
        v = (uint32_t)w; memcpy(file + 16, &v, 4);
        v = (uint32_t)h; memcpy(file + 20, &v, 4);
        v = (uint32_t)bpp; memcpy(file + 24, &v, 4);
    }
    if (bpp == 8) {
        raw[4] = b; raw[5] = g; raw[6] = r; raw[7] = a;
        memset(raw + 1024, 1, pixels);
    } else if (bpp == 24) {
        for (i = 0; i < pixels; i++) {
            raw[i*3] = b; raw[i*3+1] = g; raw[i*3+2] = r;
        }
    } else {
        for (i = 0; i < pixels; i++) {
            raw[i*4] = b; raw[i*4+1] = g; raw[i*4+2] = r; raw[i*4+3] = a;
        }
    }
    *out_len = 40 + raw_len;
    return file;
}

/* OGS2 PACK 1.0 store 格式打包（测试用，引擎双格式兼容）。 */
typedef struct pak_entry_in { const char *name; const uint8_t *data; size_t len; } pak_entry_in;
static uint8_t *make_pak(const pak_entry_in *entries, int count, size_t *out_len)
{
    size_t data_off = 0x1C + (size_t)count * 0x30, total = data_off, rel = 0;
    uint8_t *file;
    int i;
    for (i = 0; i < count; i++) total += entries[i].len;
    file = (uint8_t *)calloc(1, total);
    memcpy(file, "OGS2 PACK 1.0", 13);
    {
        uint32_t v = (uint32_t)count; memcpy(file + 0x14, &v, 4);
        v = (uint32_t)data_off; memcpy(file + 0x18, &v, 4);
    }
    for (i = 0; i < count; i++) {
        uint8_t *e = file + 0x1C + (size_t)i * 0x30;
        uint32_t v;
        memcpy(e, entries[i].name, strlen(entries[i].name));
        v = (uint32_t)rel; memcpy(e + 0x20, &v, 4);
        v = (uint32_t)entries[i].len; memcpy(e + 0x24, &v, 4);
        memcpy(e + 0x28, &v, 4);
        v = 0; memcpy(e + 0x2C, &v, 4);
        memcpy(file + data_off + rel, entries[i].data, entries[i].len);
        rel += entries[i].len;
    }
    *out_len = total;
    return file;
}

static uint16_t px_at(const ogs2_fb *fb, int x, int y)
{
    return fb->px[y * OGS2_LOGICAL_W + x];
}

static uint8_t *test_save_data;
static size_t test_save_len;
static int test_save_info(void *user, int slot, ogs2_save_info *info)
{
    (void)user;
    memset(info, 0, sizeof(*info));
    info->chapter = -1;
    if (slot == 0) {
        info->exists = 1;
        info->chapter = 0;
        info->year = 2026; info->month = 12; info->day = 30;
        info->hour = 9; info->minute = 51;
    }
    return 1;
}
static int test_save_load(void *user, int slot,
                          const uint8_t **data, size_t *size)
{
    (void)user;
    if (slot != 0 || !test_save_data)
        return 0;
    *data = test_save_data;
    *size = test_save_len;
    return 1;
}

static void test_movie(void)
{
    const char *strings[] = {"STRIP", "after"};
    const uint32_t ops[] = {118, 82, 186, 82, 104, 2};
    const int moves[][7] = {
        {0, 0, 2 * 65536, 0, 6, 0, 0},
        {4, 0, -32768, 0, 2, 0, 0},
        {0, 0, 65536, 0, 6, 0, 1},
        {0, 0, 65536, 0, 6, 0, 0}
    };
    size_t image_len;
    uint8_t *image = make_grp_solid(7, 1, 24, 0, 0, 255, 255, &image_len);
    image[40 + 2 * 3] = 0;
    image[40 + 2 * 3 + 2] = 255;
    for (int variant = 0; variant < 4; variant++) {
        tbuf bodies[6] = {{0}};
        size_t script_len, pak_len;
        ogs2_engine *engine = ogs2_engine_new();
        tb_arg_str(&bodies[0], 0);
        tb_arg_int(&bodies[1], variant == 3);
        for (int arg = 0; arg < 7; arg++)
            tb_arg_int(&bodies[2], moves[variant][arg]);
        tb_arg_int(&bodies[3], 0);
        tb32(&bodies[4], 1);
        tb32(&bodies[4], UINT32_MAX);
        uint8_t *script = make_scw(ops, bodies, 6, strings, 2, &script_len);
        pak_entry_in entries[] = {{"PAN", script, script_len}, {"STRIP", image, image_len}};
        uint8_t *pak = make_pak(entries, 2, &pak_len);
        CHECK(ogs2_engine_add_pak(engine, OGS2_PAK_OTHER, pak, pak_len) == OGS2_OK);
        CHECK(ogs2_engine_start_script(engine, "PAN") == OGS2_OK);
        ogs2_engine_update(engine, 0);
        if (variant < 3) {
            CHECK(!ogs2_engine_msg_active(engine));
            ogs2_engine_tap(engine, 400, 300);
            if (variant < 2) {
                ogs2_engine_update(engine, 19);
                CHECK(px_at(ogs2_engine_frame(engine), 0, 0) == 0x001f);
                ogs2_engine_update(engine, 1);
                if (variant == 0)
                    CHECK(px_at(ogs2_engine_frame(engine), 0, 0) == 0xf800);
                ogs2_engine_update(engine, 39);
                CHECK(!ogs2_engine_msg_active(engine));
            }
            ogs2_engine_update(engine, 1);
        }
        CHECK(ogs2_engine_msg_active(engine));
        CHECK(ogs2_engine_backlog_count(engine) == 1);
        CHECK(px_at(ogs2_engine_frame(engine), 0, 0) == (variant == 1 ? 0xf800 : 0x001f));
        ogs2_engine_free(engine);
        free(pak);
        free(script);
        for (int pos = 0; pos < 6; pos++) free(bodies[pos].d);
    }
    free(image);
}

static void test_layers(void)
{
    /* 脚本 T1: BG 蓝 + CHARA 红(visible 省略) + END */
    const char *strs[] = {"BGIMG", "FACE32", "FACE8", "FACEA0", "FACEA128",
                          "OVER", "SPR", "NOPE", "BG2", "MASKIMG",
                          "ATLAS", "LABEL", "DESC",
                          "#F\x81\x79\x89\xb4\x81\x7a#F\nAB#BCD"};
    uint32_t ops[16];
    tbuf bodies[16];
    int n = 0, i;
    uint8_t *scw1, *scw2, *scw3, *scw4, *scw5, *scw6, *scw7, *scw8;
    uint8_t *scw9, *scw10, *scw11, *scw12;
    size_t l1, l2, l3, l4, l5, l6, l7, l8, l9, l10, l11, l12;
    uint8_t *bg, *f32, *f8, *fa0, *fa128, *over, *spr;
    uint8_t *bg2, *maskimg, *atlasimg, *stripimg;
    size_t lbg, lf32, lf8, lfa0, lfa128, lover, lspr;
    size_t lbg2, lmask, latlas, lstrip;
    uint8_t *pak;
    size_t lpak;
    pak_entry_in entries[29];

    memset(bodies, 0, sizeof(bodies));
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw1 = make_scw(ops, bodies, n, strs, 14, &l1);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T2: BG + CHARA 8bpp + WIN_HIDE */
    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 2); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 132; n++;
    ops[n] = 2; n++;
    scw2 = make_scw(ops, bodies, n, strs, 14, &l2);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T3: BG + CHARA alpha 全零(不透明) + SPRITE 绿 + BG_FADE 黄覆盖 */
    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 3); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 119; tb_arg_int(&bodies[n], 0); tb_arg_str(&bodies[n], 6);
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 3); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 128; tb_arg_str(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 128; tb_arg_str(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw3 = make_scw(ops, bodies, n, strs, 14, &l3);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T4: T3 后 EFFECT2 清覆盖；T5: CHARA 缺图 + visible 显式 0 */
    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 128; tb_arg_str(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 129; tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    scw4 = make_scw(ops, bodies, n, strs, 14, &l4);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 7); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw5 = make_scw(ops, bodies, n, strs, 14, &l5);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T6: BG 清 slot2/3，不清脸图 */
    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 119; tb_arg_int(&bodies[n], 2); tb_arg_str(&bodies[n], 6);
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 128; tb_arg_str(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 8);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw6 = make_scw(ops, bodies, n, strs, 14, &l6);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T7: 白掩膜 EFFECT21 初期不过渡（蓝保留） */
    n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 120; tb_arg_str(&bodies[n], 9); n++;
    ops[n] = 89; n++; /* PAUSE */
    ops[n] = 118; tb_arg_str(&bodies[n], 8);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 126; tb_arg_int(&bodies[n], 21); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw7 = make_scw(ops, bodies, n, strs, 14, &l7);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T8 TITLE_B / T9 BOOK_SEL / T10 TITLE_A */
    n = 0; ops[n] = 210; n++; ops[n] = 2; n++;
    scw8 = make_scw(ops, bodies, n, strs, 14, &l8);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 212; n++; ops[n] = 2; n++;
    scw9 = make_scw(ops, bodies, n, strs, 14, &l9);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 208; n++; ops[n] = 2; n++;
    scw10 = make_scw(ops, bodies, n, strs, 14, &l10);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T11 菜单悬停说明文 */
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x1001); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 10); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 11); tb_arg_str(&bodies[n], 12); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw11 = make_scw(ops, bodies, n, strs, 14, &l11);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* T12 MSG #B 第二流 + 【俺】颜色 */
    n = 0;
    ops[n] = 103; tb32(&bodies[n], 13); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw12 = make_scw(ops, bodies, n, strs, 14, &l12);
    for (i = 0; i < n; i++) free(bodies[i].d);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);       /* 蓝 */
    f32 = make_grp_solid(100, 200, 32, 255, 0, 0, 255, &lf32);     /* 红 */
    f8 = make_grp_solid(100, 200, 8, 255, 0, 0, 255, &lf8);        /* 红 */
    fa0 = make_grp_solid(100, 200, 32, 255, 0, 0, 0, &lfa0);       /* 红 a0 */
    fa128 = make_grp_solid(100, 200, 32, 255, 0, 0, 128, &lfa128);
    over = make_grp_solid(200, 200, 32, 255, 255, 0, 255, &lover); /* 黄 */
    spr = make_grp_solid(50, 50, 32, 0, 255, 0, 255, &lspr);       /* 绿 */
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);     /* 绿BG */
    maskimg = make_grp_solid(800, 600, 8, 255, 255, 255, 255, &lmask);
    /* 掩膜 8bpp 以索引值为准：白掩膜=索引255（调色板255设白） */
    maskimg[40 + 255 * 4] = maskimg[40 + 255 * 4 + 1] =
        maskimg[40 + 255 * 4 + 2] = 255;
    memset(maskimg + 40 + 1024, 255, 800 * 600);
    atlasimg = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    memset(atlasimg + 40, 0, 4); /* (0,0) 透明黑=色键 */
    stripimg = make_grp_solid(232, 364, 32, 0, 255, 255, 255, &lstrip);
    entries[0] = (pak_entry_in){"T1", scw1, l1};
    entries[1] = (pak_entry_in){"T2", scw2, l2};
    entries[2] = (pak_entry_in){"T3", scw3, l3};
    entries[3] = (pak_entry_in){"T4", scw4, l4};
    entries[4] = (pak_entry_in){"T5", scw5, l5};
    entries[5] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[6] = (pak_entry_in){"FACE32", f32, lf32};
    entries[7] = (pak_entry_in){"FACE8", f8, lf8};
    entries[8] = (pak_entry_in){"FACEA0", fa0, lfa0};
    entries[9] = (pak_entry_in){"FACEA128", fa128, lfa128};
    entries[10] = (pak_entry_in){"OVER", over, lover};
    entries[11] = (pak_entry_in){"SPR", spr, lspr};
    entries[12] = (pak_entry_in){"T6", scw6, l6};
    entries[13] = (pak_entry_in){"T7", scw7, l7};
    entries[14] = (pak_entry_in){"T8", scw8, l8};
    entries[15] = (pak_entry_in){"T9", scw9, l9};
    entries[16] = (pak_entry_in){"T10", scw10, l10};
    entries[17] = (pak_entry_in){"T11", scw11, l11};
    entries[18] = (pak_entry_in){"T12", scw12, l12};
    entries[19] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[20] = (pak_entry_in){"MASKIMG", maskimg, lmask};
    entries[21] = (pak_entry_in){"ATLAS", atlasimg, latlas};
    entries[22] = (pak_entry_in){"SYSG101", bg, lbg};
    entries[23] = (pak_entry_in){"SYSG102", atlasimg, latlas};
    entries[24] = (pak_entry_in){"SYSG103", stripimg, lstrip};
    entries[25] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[26] = (pak_entry_in){"SYSG301", atlasimg, latlas};
    entries[27] = (pak_entry_in){"SYSG610", bg, lbg};
    entries[28] = (pak_entry_in){"SYSG600", atlasimg, latlas};
    pak = make_pak(entries, 29, &lpak);

    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T1") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 700, 100) == ogs2_rgb565(0, 0, 255));   /* BG */
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(255, 0, 0));    /* 立绘左下 */
        CHECK(px_at(fb, 50, 399) == ogs2_rgb565(0, 0, 255));    /* 立绘上方 */
        CHECK(ogs2_engine_image_fail_count(e) == 0);
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T2") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(0, 0, 255)); /* WIN_HIDE 撤脸 */
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T3") == OGS2_OK);
        { int k; for (k = 0; k < 200; k++) ogs2_engine_update(e, 20); } /* ANIM 阻塞跑满 */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(255, 0, 0)); /* alpha全零不透明 */
        /* BG_FADE 两段式后 slot3 矩形外保留 84 压暗：sprite 绿
           压暗约半、BG 蓝压暗约半（SPRITE slot0 只换 surface） */
        CHECK(((px_at(fb, 310, 110) >> 5) & 63) >= 28 &&
              ((px_at(fb, 310, 110) >> 5) & 63) <= 35);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));   /* 覆盖层偏移 */
        CHECK((px_at(fb, 700, 100) & 31) >= 13 &&
              (px_at(fb, 700, 100) & 31) <= 17);
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T4") == OGS2_OK);
        { int k; for (k = 0; k < 200; k++) ogs2_engine_update(e, 20); }
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(0, 0, 255)); /* EFFECT2 清覆盖 */
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T5") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(ogs2_engine_image_fail_count(e) == 1);          /* 缺图计数 */
        CHECK(strcmp(ogs2_engine_image_fail_name(e), "NOPE") == 0);
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(0, 0, 255)); /* visible=0 隐藏 */
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T6") == OGS2_OK);
        { int k; for (k = 0; k < 200; k++) ogs2_engine_update(e, 20); } /* ANIM 阻塞跑满 */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 310, 110) == ogs2_rgb565(0, 255, 0)); /* sprite2 已清，绿BG */
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(0, 255, 0));   /* 覆盖已清 */
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(255, 0, 0));  /* 脸图保留 */
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T7") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 300) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 300); /* PAUSE 推进 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 300) == ogs2_rgb565(0, 0, 255)); /* 白掩膜未过渡 */
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T8") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_title_active(e) == 2);
        settle_sys(e); /* 入场转场 */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 540, 125) == ogs2_rgb565(255, 0, 255)); /* 滑块 */
        ogs2_engine_tap(e, 346, 125); /* 轨道 tap 只步进1不跳值 */
        CHECK(ogs2_engine_settings(e)->volume == 79);
        ogs2_engine_press(e, 545, 125); /* 拇指偏移拖动：按下不跳 */
        CHECK(ogs2_engine_settings(e)->volume == 79);
        ogs2_engine_hover(e, 586, 125); /* +41px -> v246 */
        CHECK(ogs2_engine_settings(e)->volume == 96);
        ogs2_engine_hover(e, -1, -1); /* 离场结束拖动 */
        ogs2_engine_hover(e, 346, 125);
        CHECK(ogs2_engine_settings(e)->volume == 96);
        ogs2_engine_tap(e, 680, 556); /* 返回 */
        CHECK(ogs2_engine_title_active(e) == 0);
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T9") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_book_active(e));
        ogs2_engine_hover(e, 400, 110);
        CHECK(ogs2_engine_book_hover(e) == -1); /* 入场转场期不输入 */
        { int k; for (k = 0; k < 60; k++) ogs2_engine_update(e, 20); }
        ogs2_engine_hover(e, 400, 110);
        CHECK(ogs2_engine_book_hover(e) == 0);
        ogs2_engine_update(e, 2000);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 110) >> 11) & 31) == 31); /* 书+光晕加算 */
        CHECK(px_at(fb, 320, 285) == ogs2_rgb565(255, 0, 255)); /* 说明文条 */
        ogs2_engine_tap(e, 400, 110);
        CHECK(!ogs2_engine_book_active(e));
        ogs2_engine_free(e);
    }
    {
        /* 先造一份存档字节供 TITLE_A 确认读档 */
        ogs2_engine *e0 = ogs2_engine_new();
        size_t need = 0, written = 0;
        CHECK(ogs2_engine_add_pak(e0, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e0, "T1") == OGS2_OK);
        ogs2_engine_update(e0, 16);
        CHECK(ogs2_engine_save(e0, NULL, 0, &need) == OGS2_OK);
        test_save_data = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_save(e0, test_save_data, need, &written) == OGS2_OK);
        test_save_len = written;
        ogs2_engine_free(e0);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_save_cb(e, test_save_info, test_save_load, NULL);
        CHECK(ogs2_engine_start_script(e, "T10") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_title_active(e) == 1);
        settle_sys(e);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 200, 200) == ogs2_rgb565(255, 0, 255)); /* 面板 */
        /* 章节条色键：纯青条=色键色，透出面板品红（旧不透明误画青） */
        CHECK(px_at(fb, 160, 165) == ogs2_rgb565(255, 0, 255));
        ogs2_engine_tap(e, 200, 165); /* 槽0 -> 确认框 */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 250, 200) == ogs2_rgb565(255, 0, 255)); /* 确认面板 */
        ogs2_engine_tap(e, 346, 303); /* 确认读档 */
        CHECK(ogs2_engine_title_active(e) == 0);
        ogs2_engine_free(e);
        free(test_save_data);
        test_save_data = NULL;
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        const uint8_t *desc;
        size_t desc_len = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T11") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_menu_active(e));
        ogs2_engine_hover(e, 120, 110);
        desc = ogs2_engine_menu_desc(e, &desc_len);
        CHECK(desc != NULL && desc_len == 4);
        ogs2_engine_free(e);
    }
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t len2 = 0;
        const uint8_t *t2;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "T12") == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        CHECK(ogs2_engine_msg_color(e) == 0xFF80F0F0u);
        t2 = ogs2_engine_msg_text2(e, &len2);
        CHECK(t2 != NULL && len2 == 2 && t2[0] == 'C');
        CHECK(ogs2_engine_msg_shown1(e) == 2);
        CHECK(ogs2_engine_msg_shown2(e) == 2);
        ogs2_engine_free(e);
    }
    free(scw1); free(scw2); free(scw3); free(scw4); free(scw5);
    free(scw6); free(scw7); free(scw8); free(scw9); free(scw10);
    free(scw11); free(scw12);
    free(bg); free(f32); free(f8); free(fa0); free(fa128);
    free(over); free(spr); free(bg2); free(maskimg);
    free(atlasimg); free(stripimg); free(pak);
}

/* ---------- 对话框 SYSG001 透明回归（真机：框全纯黑、透明失效） ----------
   框图 800x210：内区黑、y20..29 品红边框条。三种数据形态：
   24bpp / 32bpp alpha 全零（解码无 alpha 平面，透明只能靠色键
   (0,0)=黑）与 32bpp 真 alpha（内区黑 a128 半透明混合）。
   BG 蓝 + 脸图红 + MSG 文本，断言边框非黑、内区透出/半透、
   脸图与文本压在框之上可见。 */
static uint8_t *make_win_grp(int bpp, uint8_t interior_a, uint8_t border_a,
                             size_t *out_len)
{
    uint8_t *file = make_grp_solid(800, 210, bpp, 0, 0, 0,
                                   interior_a, out_len);
    int x, y;
    for (y = 20; y < 30; y++)
        for (x = 0; x < 800; x++) {
            uint8_t *p = file + 40 + ((size_t)y * 800 + x) * (bpp / 8);
            p[0] = 255; p[1] = 0; p[2] = 255; /* BGR 品红 */
            if (bpp == 32)
                p[3] = border_a;
        }
    return file;
}

static void test_window_frame(void)
{
    const char *strs[] = {"BGIMG", "FACE32", "AB"};
    uint32_t ops[4];
    tbuf bodies[4];
    int n = 0, i, variant;
    uint8_t *scw, *bg, *face;
    size_t lscw, lbg, lface;
    /* 最小字形图集：'A' 1x1 全 alpha，文本像素可断言 */
    uint8_t atlas_data[32 + 8 + 1];
    ogs2_atlas atlas;
    memset(bodies, 0, sizeof(bodies));
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 103; tb32(&bodies[n], 2); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw = make_scw(ops, bodies, n, strs, 3, &lscw);
    for (i = 0; i < n; i++) free(bodies[i].d);
    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);     /* 蓝 */
    face = make_grp_solid(100, 200, 32, 255, 0, 0, 255, &lface); /* 红 */
    memset(atlas_data, 0, sizeof(atlas_data));
    memcpy(atlas_data, "OGS2ATLAS1", 10);
    atlas_data[12] = 1; atlas_data[16] = 1; atlas_data[20] = 1;
    atlas_data[32] = 'A'; atlas_data[40] = 255;
    CHECK(ogs2_atlas_load(atlas_data, sizeof(atlas_data), &atlas) == OGS2_OK);

    for (variant = 0; variant < 3; variant++) {
        /* 0:24bpp 1:32bpp alpha全零 2:32bpp 内区 a128 */
        size_t lwin0;
        uint8_t *win = make_win_grp(variant == 0 ? 24 : 32,
                                    variant == 2 ? 128 : 0,
                                    variant == 2 ? 255 : 0, &lwin0);
        size_t lwin = 40 + (size_t)800 * 210 * (variant == 0 ? 3 : 4);
        pak_entry_in entries[4] = {
            {"TW", scw, lscw}, {"BGIMG", bg, lbg},
            {"FACE32", face, lface}, {"SYSG001", win, lwin}};
        uint8_t *pak;
        size_t lpak;
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        uint16_t interior;
        pak = make_pak(entries, 4, &lpak);
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_atlas(e, &atlas);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "TW") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        /* 边框条 dst y=390+20..29：品红，非黑 */
        CHECK(px_at(fb, 400, 415) == ogs2_rgb565(255, 0, 255));
        interior = px_at(fb, 400, 560);
        if (variant == 2) {
            /* 真 alpha：黑 a128 盖蓝 = 暗蓝，半透而非纯黑/全透 */
            CHECK((interior >> 11) == 0 && ((interior >> 5) & 63) == 0);
            CHECK((interior & 31) >= 12 && (interior & 31) <= 18);
        } else {
            /* 无 alpha 平面：色键黑区透出 BG 蓝，不得纯黑 */
            CHECK(interior == ogs2_rgb565(0, 0, 255));
            CHECK(px_at(fb, 700, 395) == ogs2_rgb565(0, 0, 255));
        }
        CHECK(px_at(fb, 50, 500) == ogs2_rgb565(255, 0, 0)); /* 脸图在框上 */
        /* 文本 'A' 左上 (210,456)：暖白字色，压在框之上 */
        CHECK(px_at(fb, 210, 456) == ogs2_rgb565(240, 230, 230));
        ogs2_engine_free(e);
        free(pak);
        free(win);
    }
    ogs2_atlas_free(&atlas);
    free(scw); free(bg); free(face);
}

/* ---------- Ghidra 对账回归 ---------- */
static int test_write_slot, test_write_count;
static int test_save_write(void *user, int slot, const uint8_t *data,
                           size_t size)
{
    (void)user; (void)data; (void)size;
    test_write_slot = slot;
    test_write_count++;
    return 1;
}

static void test_ghidra(void)
{
    /* 禁则/控制码单元 */
    CHECK(ogs2_text_is_kinsoku(OGS2_ENCODING_CP932, 0x8141)); /* 、 */
    CHECK(ogs2_text_is_kinsoku(OGS2_ENCODING_CP932, 0x8142)); /* 。 */
    CHECK(ogs2_text_is_kinsoku(OGS2_ENCODING_UTF8, 0x3001));
    CHECK(!ogs2_text_is_kinsoku(OGS2_ENCODING_CP932, 0x82A0));
    CHECK(ogs2_text_is_control('#', 'D'));
    CHECK(ogs2_text_is_control('#', 'W'));
    CHECK(!ogs2_text_is_control('#', 'X'));
    /* #F 即时段 */
    {
        ogs2_textbox box;
        const uint8_t t[] = "AB#FCDEF#FGH";
        memset(&box, 0, sizeof(box));
        ogs2_textbox_set(&box, t, sizeof(t) - 1, OGS2_ENCODING_CP932);
        CHECK(box.total_chars == 8);
        ogs2_textbox_update(&box, 40, 40);
        ogs2_textbox_update(&box, 40, 40); /* 进段首整段一次显示 */
        CHECK(box.shown_chars >= 6);
    }

    {
        const char *strs[] = {"BGIMG", "ATLAS", "LABEL", "DESC",
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", /* 200 半角 */
            "HELLO", "A", "B", "LA", "LB"};
        uint32_t ops[16];
        tbuf bodies[16];
        int n, i;
        uint8_t *scw_menu, *scw_title_b, *scw_msg, *scw_hello, *scw_choice;
        size_t lm, ltb, lmsg, lh, lc;
        uint8_t *bg, *atlas, *strip;
        size_t lbg, latlas, lstrip;
        uint8_t *pak;
        size_t lpak;
        pak_entry_in entries[14];

        /* MENU flags=0x10000000（矩形命中，TITLE 恒带）：chip 必须可见 */
        memset(bodies, 0, sizeof(bodies));
        n = 0;
        ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
        ops[n] = 118; tb_arg_str(&bodies[n], 0);
        tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
        tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
        ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
        ops[n] = 177; tb_arg_int(&bodies[n], 2);
        tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
        tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
        ops[n] = 173; n++;
        ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
        ops[n] = 2; n++;
        scw_menu = make_scw(ops, bodies, n, strs, 9, &lm);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

        n = 0; ops[n] = 210; n++; ops[n] = 2; n++;
        scw_title_b = make_scw(ops, bodies, n, strs, 9, &ltb);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

        n = 0;
        ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
        ops[n] = 2; n++;
        scw_msg = make_scw(ops, bodies, n, strs, 9, &lmsg);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

        n = 0;
        ops[n] = 83; tb_arg_int(&bodies[n], 1); n++; /* BTN_EN 1 */
        ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
        ops[n] = 2; n++;
        scw_hello = make_scw(ops, bodies, n, strs, 9, &lh);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

        n = 0;
        ops[n] = 146; n++;
        ops[n] = 148; tb_arg_str(&bodies[n], 6);
        tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 8);
        tb_arg_omit(&bodies[n]); n++;
        ops[n] = 148; tb_arg_str(&bodies[n], 7);
        tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 8);
        tb_arg_omit(&bodies[n]); n++;
        ops[n] = 147; n++;
        ops[n] = 2; n++;
        scw_choice = make_scw(ops, bodies, n, strs, 9, &lc);
        for (i = 0; i < n; i++) free(bodies[i].d);

        bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
        atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
        memset(atlas + 40, 0, 4);
        strip = make_grp_solid(232, 364, 32, 0, 255, 255, 255, &lstrip);
        entries[0] = (pak_entry_in){"GMENU", scw_menu, lm};
        entries[1] = (pak_entry_in){"GTB", scw_title_b, ltb};
        entries[2] = (pak_entry_in){"GMSG", scw_msg, lmsg};
        entries[3] = (pak_entry_in){"GHELLO", scw_hello, lh};
        entries[4] = (pak_entry_in){"GCHOICE", scw_choice, lc};
        entries[5] = (pak_entry_in){"BGIMG", bg, lbg};
        entries[6] = (pak_entry_in){"ATLAS", atlas, latlas};
        entries[7] = (pak_entry_in){"SYSG100", bg, lbg};
        entries[8] = (pak_entry_in){"SYSG101", bg, lbg};
        entries[9] = (pak_entry_in){"SYSG102", atlas, latlas};
        entries[10] = (pak_entry_in){"SYSG103", strip, lstrip};
        entries[11] = (pak_entry_in){"SYSG301", atlas, latlas};
        entries[12] = (pak_entry_in){"SYSG300", bg, lbg};
        entries[13] = (pak_entry_in){"SYSG500", atlas, latlas};
        pak = make_pak(entries, 14, &lpak);

        /* 菜单 chip 可见（抑制位修复主回归） */
        {
            ogs2_engine *e = ogs2_engine_new();
            const ogs2_fb *fb;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GMENU") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_menu_active(e));
            CHECK(ogs2_engine_menu_visible(e));
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 120, 110) == ogs2_rgb565(255, 0, 255));
            ogs2_engine_free(e);
        }
        /* TITLE_B 暂存-确认：右键取消不应用，确认才应用；单选语义对调 */
        {
            ogs2_engine *e = ogs2_engine_new();
            ogs2_settings *st;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GTB") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_title_active(e) == 2);
            { const ogs2_fb *fb = ogs2_engine_frame(e);
              /* 入场 effect18 中途：滑块品红与底图蓝混合，非纯色硬切 */
              CHECK(px_at(fb, 540, 125) != ogs2_rgb565(255, 0, 255)); }
            settle_sys(e);
            { const ogs2_fb *fb = ogs2_engine_frame(e);
              CHECK(px_at(fb, 540, 125) == ogs2_rgb565(255, 0, 255)); }
            st = ogs2_engine_settings(e);
            CHECK(st->bgm_enabled == 1 && st->auto_speed_level == 2);
            ogs2_engine_tap(e, 679, 168); /* BGM 开关入暂存 */
            ogs2_engine_tap(e, 400, 304); /* 组A=3 自动等待 */
            ogs2_engine_tap(e, 400, 333); /* 组B=3 文字速度 */
            CHECK(st->bgm_enabled == 1);          /* 未确认不应用 */
            CHECK(st->auto_speed_level == 2);
            CHECK(st->text_speed_level == 2);
            ogs2_engine_cancel(e, 400, 300);      /* 右键取消丢弃 */
            CHECK(ogs2_engine_title_active(e) == 0);
            CHECK(st->bgm_enabled == 1 && st->auto_speed_level == 2);
            settle_sys(e);                        /* 退出转场（脚本随之结束） */
            CHECK(ogs2_engine_start_script(e, "GTB") == OGS2_OK);
            ogs2_engine_update(e, 16);            /* 重开设置 */
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 2);
            ogs2_engine_tap(e, 679, 168);
            ogs2_engine_tap(e, 400, 304);
            ogs2_engine_tap(e, 400, 333);
            ogs2_engine_tap(e, 682, 556);         /* 确认 */
            CHECK(ogs2_engine_title_active(e) == 0);
            CHECK(st->bgm_enabled == 0);
            CHECK(st->auto_speed_level == 3);
            CHECK(st->text_speed_level == 3);
            CHECK(st->text_speed == 60);          /* tick 表派生 */
            ogs2_engine_free(e);
        }
        /* SYSG500 回标题/退出确认 + 系统画面间切换 + 存档 BTN_EN gate */
        {
            ogs2_engine *e = ogs2_engine_new();
            const ogs2_fb *fb;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GMSG") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_command(e, 1) == 0); /* BTN_EN 未置 */
            settle_sys(e);
            ogs2_engine_free(e);
            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_command(e, 4) == 1);
            { const ogs2_fb *fb = ogs2_engine_frame(e);
              /* effect83 压暗中面板未出现 */
              CHECK(px_at(fb, 220, 170) != ogs2_rgb565(255, 0, 255)); }
            settle_sys(e);
            CHECK(ogs2_engine_confirm_active(e) == 1);
            CHECK(ogs2_engine_command(e, 4) == 0);
            settle_sys(e);
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 220, 170) == ogs2_rgb565(255, 0, 255));
            ogs2_engine_tap(e, 100, 100);
            CHECK(ogs2_engine_confirm_active(e) == 1);
            ogs2_engine_cancel(e, 400, 300);
            CHECK(ogs2_engine_confirm_active(e) == 0);
            settle_sys(e); /* 否淡回 */
            CHECK(ogs2_engine_command(e, 3) == 1);
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 2);
            CHECK(ogs2_engine_command(e, 3) == 0);
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 4) == 1);
            settle_sys(e);
            ogs2_engine_tap(e, 453, 303); /* 否：底层设置保留 */
            CHECK(ogs2_engine_confirm_active(e) == 0);
            CHECK(ogs2_engine_title_active(e) == 2);
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 2) == 1);
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 1);
            CHECK(ogs2_engine_command(e, 2) == 0);
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 1) == 1);
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 1) == 0);
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 11) == 1);
            settle_sys(e);
            CHECK(ogs2_engine_confirm_active(e) == 2);
            ogs2_engine_tap(e, 453, 303);
            CHECK(ogs2_engine_confirm_active(e) == 0);
            CHECK(!ogs2_engine_exit_requested(e));
            settle_sys(e);
            CHECK(ogs2_engine_command(e, 11) == 1);
            settle_sys(e);
            ogs2_engine_tap(e, 346, 303); /* 是 */
            CHECK(ogs2_engine_exit_requested(e));
            CHECK(ogs2_engine_done(e));
            ogs2_engine_free(e);
        }
        /* 原版顶部菜单 SYSG006：桌面顶边悬停/触屏下拉/按键 toggle，
           TITLE 不开，五项矩形/hover/按下 8 帧后执行，谓词挡当前画面 */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_update(e, 16);
            /* 桌面：y<28 弹、hover SAVE(32..112)，y>=28 隐藏 */
            ogs2_engine_hover(e, 72, 10);
            CHECK(ogs2_engine_top_menu_active(e) == 1);
            CHECK(ogs2_engine_top_menu_hover(e) == 0);
            ogs2_engine_hover(e, 160, 14);
            CHECK(ogs2_engine_top_menu_hover(e) == 1); /* LOAD */
            ogs2_engine_hover(e, 700, 14);
            CHECK(ogs2_engine_top_menu_hover(e) == -1); /* 条上空白 */
            ogs2_engine_hover(e, 400, 28);
            CHECK(ogs2_engine_top_menu_active(e) == 0);
            /* 点击 CONFIG(208..288)：按下态 160ms 内不执行，满后进设置 */
            ogs2_engine_hover(e, 248, 14);
            CHECK(ogs2_engine_top_menu_hover(e) == 2);
            ogs2_engine_tap(e, 248, 14);
            ogs2_engine_update(e, 100);
            CHECK(ogs2_engine_title_active(e) == 0);
            CHECK(ogs2_engine_top_menu_active(e) == 1); /* 按下态保持 */
            ogs2_engine_update(e, 100);
            CHECK(ogs2_engine_top_menu_active(e) == 0);
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 2); /* 设置画面 */
            /* 系统画面内顶边再弹，CONFIG 谓词挡（hover -1），
               点 LOAD 切读档画面 */
            ogs2_engine_hover(e, 248, 14);
            CHECK(ogs2_engine_top_menu_active(e) == 1);
            CHECK(ogs2_engine_top_menu_hover(e) == -1);
            ogs2_engine_tap(e, 160, 14);
            ogs2_engine_update(e, 200);
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 1); /* 读档画面 */
            ogs2_engine_cancel(e, 400, 300); /* 退出系统画面 */
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 0);
            /* 按键 toggle：默认选首可用项，方向选、确认执行 QUIT */
            CHECK(ogs2_engine_top_menu_toggle(e) == 1);
            CHECK(ogs2_engine_top_menu_hover(e) == 0);
            CHECK(ogs2_engine_cursor_move(e, 1) == 1);
            CHECK(ogs2_engine_top_menu_hover(e) == 1);
            CHECK(ogs2_engine_cursor_move(e, -1) == 1);
            CHECK(ogs2_engine_top_menu_hover(e) == 0);
            ogs2_engine_cancel(e, 400, 300); /* 取消先关条 */
            CHECK(ogs2_engine_top_menu_active(e) == 0);
            CHECK(ogs2_engine_top_menu_toggle(e) == 1);
            ogs2_engine_cursor_move(e, 1);
            ogs2_engine_cursor_move(e, 1);
            ogs2_engine_cursor_move(e, 1);
            CHECK(ogs2_engine_top_menu_hover(e) == 3); /* QUIT */
            CHECK(ogs2_engine_cursor_confirm(e) == 1);
            ogs2_engine_update(e, 200);
            settle_sys(e);
            CHECK(ogs2_engine_confirm_active(e) == 1); /* 回标题确认 */
            ogs2_engine_cancel(e, 400, 300);
            settle_sys(e);
            /* 触屏：hover 不自动弹，下拉 show 后点条外隐藏不推进 */
            ogs2_engine_set_touch_mode(e, 1);
            ogs2_engine_hover(e, 72, 10);
            CHECK(ogs2_engine_top_menu_active(e) == 0);
            CHECK(ogs2_engine_top_menu_show(e, 1) == 1);
            ogs2_engine_tap(e, 400, 300);
            CHECK(ogs2_engine_top_menu_active(e) == 0);
            CHECK(ogs2_engine_top_menu_show(e, 1) == 1);
            ogs2_engine_tap(e, 424, 14); /* EXIT(384..464) */
            ogs2_engine_update(e, 200);
            settle_sys(e);
            CHECK(ogs2_engine_confirm_active(e) == 2); /* 退出确认 */
            ogs2_engine_tap(e, 453, 303); /* 否 */
            settle_sys(e);
            ogs2_engine_free(e);
        }
        /* TITLE_A 空槽存档直存不确认；有档槽先确认 */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            ogs2_engine_set_save_cb(e, test_save_info, test_save_load, NULL);
            ogs2_engine_set_save_write_cb(e, test_save_write);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_update(e, 16);
            test_write_count = 0; test_write_slot = -1;
            ogs2_engine_command(e, 1);            /* 存档画面 SYSG100 */
            settle_sys(e);
            CHECK(ogs2_engine_title_active(e) == 1);
            ogs2_engine_tap(e, 200, 199);         /* 槽1 空：直存停留32帧 */
            CHECK(test_write_count == 1 && test_write_slot == 1);
            CHECK(ogs2_engine_title_active(e) == 1);
            ogs2_engine_tap(e, 400, 300);         /* 点按再退出 */
            CHECK(ogs2_engine_title_active(e) == 0);
            settle_sys(e);
            ogs2_engine_command(e, 1);
            settle_sys(e);
            ogs2_engine_tap(e, 200, 165);         /* 槽0 有档：确认框 */
            CHECK(test_write_count == 1);
            CHECK(ogs2_engine_title_active(e) == 1);
            ogs2_engine_cancel(e, 400, 300);
            ogs2_engine_free(e);
        }
        /* MSG 分页满4行等待清屏继续 */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GMSG") == OGS2_OK);
            ogs2_engine_settings(e)->text_speed_level = 0;
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_msg_active(e));
            CHECK(ogs2_engine_msg_shown1(e) == 172); /* 43半角x4行（原版字節容量） */
            CHECK(ogs2_engine_msg_page_start(e) == 0);
            ogs2_engine_tap(e, 400, 300);            /* 清屏下一页 */
            CHECK(ogs2_engine_msg_page_start(e) == 172);
            CHECK(ogs2_engine_msg_shown1(e) == 200);
            ogs2_engine_wheel(e, 1, 400, 300);       /* 滚轮下推进 */
            CHECK(!ogs2_engine_msg_active(e));
            ogs2_engine_free(e);
        }
        /* 已读 skip：cfg12 开时未读停 skip；关时未读可 skip */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_toggle_skip(e);
            CHECK(ogs2_engine_skip_mode(e) == 1);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_msg_active(e));
            CHECK(ogs2_engine_skip_mode(e) == 0);    /* 未读停住 */
            ogs2_engine_free(e);
            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_settings(e)->switches[1] = 0; /* cfg12 关 */
            ogs2_engine_toggle_skip(e);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_skip_mode(e) == 1);
            CHECK(ogs2_engine_msg_shown1(e) == 5);   /* 瞬显 */
            ogs2_engine_free(e);
        }
        /* choice hover 初值 -1，入场锁输入 */
        {
            ogs2_engine *e = ogs2_engine_new();
            int k;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GCHOICE") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_choice_count(e) == 2);
            CHECK(ogs2_engine_choice_hover(e) == -1);
            ogs2_engine_choice_move(e, 1);           /* 入场未完锁 */
            CHECK(ogs2_engine_choice_hover(e) == -1);
            for (k = 0; k < 50; k++) ogs2_engine_update(e, 20);
            ogs2_engine_choice_move(e, 1);           /* cursor0 下->1 */
            CHECK(ogs2_engine_choice_hover(e) == 1);
            ogs2_engine_wheel(e, 1, 400, 300);       /* 滚轮只移光标 */
            CHECK(ogs2_engine_choice_hover(e) == 0);
            CHECK(ogs2_engine_choice_count(e) == 2); /* 未选中 */
            ogs2_engine_free(e);
        }
        /* 存档元数据尾 + System 尾部往返 */
        {
            ogs2_engine *e = ogs2_engine_new();
            size_t need = 0, written = 0, sys_size = 0;
            uint8_t *buf, *sys;
            ogs2_save_info info;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "GHELLO") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
            buf = (uint8_t *)malloc(need);
            CHECK(ogs2_engine_save(e, buf, need, &written) == OGS2_OK);
            memset(&info, 0, sizeof(info));
            CHECK(ogs2_engine_save_info_parse(buf, written, &info) == 1);
            CHECK(info.exists == 1 && info.year >= 2026);
            CHECK(info.month >= 1 && info.month <= 12);
            free(buf);
            ogs2_engine_settings(e)->text_shadow = 0;
            CHECK(ogs2_engine_system_save(e, NULL, 0, &sys_size) == OGS2_OK);
            sys = (uint8_t *)malloc(sys_size);
            CHECK(ogs2_engine_system_save(e, sys, sys_size,
                                          &sys_size) == OGS2_OK);
            ogs2_engine_free(e);
            e = ogs2_engine_new();
            CHECK(ogs2_engine_system_load(e, sys, sys_size) == OGS2_OK);
            CHECK(ogs2_engine_settings(e)->text_shadow == 0);
            free(sys);
            ogs2_engine_free(e);
        }
        free(scw_menu); free(scw_title_b); free(scw_msg);
        free(scw_hello); free(scw_choice);
        free(bg); free(atlas); free(strip); free(pak);
    }
}


/* ---------- 按钮效果回归（fix/button-effects） ---------- */
static int test_sys_write_count;
static int test_system_write(void *user, const uint8_t *data, size_t size)
{
    (void)user; (void)data; (void)size;
    test_sys_write_count++;
    return 1;
}
static int blue_ch(uint16_t px) { return px & 31; }
static int red_ch(uint16_t px) { return (px >> 11) & 31; }

static void test_button_effects(void)
{
    const char *strs[] = {"BGIMG", "BG2", "ATLAS", "LABEL", "DESC",
                          "DEF", "HELLO", "A", "B", "LA", "LB"};
    uint32_t ops[20];
    tbuf bodies[20];
    int n, i, k;
    uint8_t *scw_eff[6], *scw_menu, *scw_choice, *scw_skipchoice, *scw_autochoice;
    uint8_t *scw_msg, *scw_book, *scw_tb, *scw_title;
    size_t l_eff[6], l_menu, l_choice, l_skipchoice, l_autochoice, l_msg, l_book, l_tb, l_title;
    uint8_t *bg, *bg2, *atlas;
    size_t lbg, lbg2, latlas, lpak;
    uint8_t *pak;
    pak_entry_in entries[17];
    static const int eff_types[6] = {10, 11, 14, 15, 12, 12};

    for (k = 0; k < 6; k++) {
        memset(bodies, 0, sizeof(bodies));
        n = 0;
        ops[n] = 118; tb_arg_str(&bodies[n], 0);
        tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
        tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
        ops[n] = 126; tb_arg_int(&bodies[n], eff_types[k]);
        tb_arg_int(&bodies[n], 0); tb_arg_omit(&bodies[n]);
        if (k == 5) tb_arg_int(&bodies[n], 2); else tb_arg_omit(&bodies[n]);
        n++;
        ops[n] = 2; n++;
        scw_eff[k] = make_scw(ops, bodies, n, strs, 11, &l_eff[k]);
        for (i = 0; i < n; i++) free(bodies[i].d);
    }
    /* 抑制位菜单 + 默认说明文 + 死 chip */
    memset(bodies, 0, sizeof(bodies));
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x01001000); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 2); n++;
    ops[n] = 179; tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 3); tb_arg_str(&bodies[n], 4); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 9); /* 死 chip */
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    for (i = 0; i < 9; i++) { tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); }
    tb_arg_str(&bodies[n], 3); tb_arg_str(&bodies[n], 4); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 1);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw_menu = make_scw(ops, bodies, n, strs, 11, &l_menu);
    for (i = 0; i < n; i++) free(bodies[i].d);

    memset(bodies, 0, sizeof(bodies));
    n = 0;
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 7);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 9); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 8);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 10); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 2; n++;
    scw_choice = make_scw(ops, bodies, n, strs, 11, &l_choice);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0;
    ops[n] = 82; tb_arg_int(&bodies[n], 1); n++; /* SKIP_SET */
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 7);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 9); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 2; n++;
    scw_skipchoice = make_scw(ops, bodies, n, strs, 11, &l_skipchoice);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0;
    ops[n] = 85; tb_arg_int(&bodies[n], 1); n++; /* AUTO_SET */
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 7);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 9); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 2; n++;
    scw_autochoice = make_scw(ops, bodies, n, strs, 11, &l_autochoice);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++; /* BTN_EN */
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_msg = make_scw(ops, bodies, n, strs, 11, &l_msg);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 212; n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 1);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw_book = make_scw(ops, bodies, n, strs, 11, &l_book);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 210; n++; ops[n] = 2; n++;
    scw_tb = make_scw(ops, bodies, n, strs, 11, &l_tb);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0;
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_title = make_scw(ops, bodies, n, strs, 11, &l_title);
    for (i = 0; i < n; i++) free(bodies[i].d);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
        memset(atlas + 40, 0, 4);
    entries[0] = (pak_entry_in){"EFF0", scw_eff[0], l_eff[0]};
    entries[1] = (pak_entry_in){"EFF1", scw_eff[1], l_eff[1]};
    entries[2] = (pak_entry_in){"EFF2", scw_eff[2], l_eff[2]};
    entries[3] = (pak_entry_in){"EFF3", scw_eff[3], l_eff[3]};
    entries[4] = (pak_entry_in){"EFF4", scw_eff[4], l_eff[4]};
    entries[5] = (pak_entry_in){"EFF5", scw_eff[5], l_eff[5]};
    entries[6] = (pak_entry_in){"BMENU", scw_menu, l_menu};
    entries[7] = (pak_entry_in){"BCHOICE", scw_choice, l_choice};
    entries[8] = (pak_entry_in){"BSKIPCH", scw_skipchoice, l_skipchoice};
    entries[9] = (pak_entry_in){"BMSG", scw_msg, l_msg};
    entries[10] = (pak_entry_in){"BBOOK", scw_book, l_book};
    entries[11] = (pak_entry_in){"BTB", scw_tb, l_tb};
    entries[12] = (pak_entry_in){"TITLE", scw_title, l_title};
    entries[13] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[14] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[15] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[16] = (pak_entry_in){"BAUTOCH", scw_autochoice, l_autochoice};
    pak = make_pak(entries, 17, &lpak);
    /* SYSG 借 ATLAS/BG 别名包另加：TITLE_B/BOOK 需系统图，复用同 pak 不行，
       用第二个 pak 追加 */
    {
        pak_entry_in sys_entries[6];
        uint8_t *syspak;
        size_t lsys;
        sys_entries[0] = (pak_entry_in){"SYSG300", bg, lbg};
        sys_entries[1] = (pak_entry_in){"SYSG301", atlas, latlas};
        sys_entries[2] = (pak_entry_in){"SYSG610", bg, lbg};
        sys_entries[3] = (pak_entry_in){"SYSG600", atlas, latlas};
        sys_entries[4] = (pak_entry_in){"SYSG002", atlas, latlas};
        sys_entries[5] = (pak_entry_in){"SYSG400", bg2, lbg2};
        syspak = make_pak(sys_entries, 6, &lsys);

        /* EFFECT 10 黑->新 / 11 新->黑 / 14 白->新 / 15 新->白 */
        {
            static const char *names[4] = {"EFF0", "EFF1", "EFF2", "EFF3"};
            int first_blue[4], mid_blue[4], first_red[4];
            for (k = 0; k < 4; k++) {
                ogs2_engine *e = ogs2_engine_new();
                const ogs2_fb *fb;
                CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
                CHECK(ogs2_engine_start_script(e, names[k]) == OGS2_OK);
                ogs2_engine_update(e, 16);
                fb = ogs2_engine_frame(e);
                first_blue[k] = blue_ch(px_at(fb, 400, 300));
                first_red[k] = red_ch(px_at(fb, 400, 300));
                { int j; for (j = 0; j < 16; j++)
                    ogs2_engine_update(e, 25); } /* 逐帧推进, dt不跳步 */
                fb = ogs2_engine_frame(e);
                mid_blue[k] = blue_ch(px_at(fb, 400, 300));
                ogs2_engine_free(e);
            }
            /* 首帧即推进一帧: 初值不单独停一帧 */
            CHECK(first_blue[0] <= 1 && mid_blue[0] > 0);      /* 10 黑->新 */
            CHECK(first_blue[1] <= 1 && mid_blue[1] <= 1);     /* 11 冷启动黑->黑 */
            CHECK(first_red[2] >= 29);                          /* 14 白->新 */
            CHECK(first_red[3] <= 1 && first_blue[3] <= 1);    /* 15 冷启动黑->白 */
        }
        /* opt3 按 base 缩放：12 步8 vs opt3=2 步16 */
        {
            int ch[2];
            for (k = 0; k < 2; k++) {
                ogs2_engine *e = ogs2_engine_new();
                const ogs2_fb *fb;
                CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
                CHECK(ogs2_engine_start_script(e, k ? "EFF5" : "EFF4") == OGS2_OK);
                ogs2_engine_update(e, 16);
                ogs2_engine_update(e, 250);
                fb = ogs2_engine_frame(e);
                ch[k] = blue_ch(px_at(fb, 400, 300));
                ogs2_engine_free(e);
            }
            CHECK(ch[1] > ch[0]);
        }
        /* 抑制位菜单：不初绘，hover 才画；默认说明文；选中保留至 BG */
        {
            ogs2_engine *e = ogs2_engine_new();
            const ogs2_fb *fb;
            const uint8_t *desc;
            size_t desc_len = 0;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BMENU") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_menu_active(e));
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 120, 110) == ogs2_rgb565(0, 0, 255)); /* 未初绘 */
            desc = ogs2_engine_menu_desc(e, &desc_len);
            CHECK(desc != NULL && desc_len == 3); /* 179 默认说明文 DEF */
            ogs2_engine_hover(e, 120, 110);
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 120, 110) == ogs2_rgb565(255, 0, 255)); /* hover 画 */
            desc = ogs2_engine_menu_desc(e, &desc_len);
            CHECK(desc != NULL && desc_len == 4); /* chip 说明 DESC */
            ogs2_engine_tap(e, 120, 110);
            CHECK(!ogs2_engine_menu_active(e));
            CHECK(ogs2_engine_menu_visible(e)); /* 保留 chip */
            ogs2_engine_update(e, 16);          /* BG 清除 */
            CHECK(!ogs2_engine_menu_visible(e));
            ogs2_engine_free(e);
        }
        /* 选择肢：cursor/confirm只选hover/退出动画/空白清skip */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BCHOICE") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_choice_count(e) == 2);
            CHECK(ogs2_engine_choice_factor(e, 0) < 256); /* 入场缩放 */
            CHECK(ogs2_engine_command(e, 1) == 0);        /* 选择中挡命令 */
            settle_sys(e);
            for (k = 0; k < 50; k++) ogs2_engine_update(e, 20);
            CHECK(ogs2_engine_choice_factor(e, 0) == 256);
            /* D1: 146 默认色 0xa2a2a2 经引擎暴露给壳层，不写死 242 */
            CHECK(ogs2_engine_choice_color(e, 0) == 0xA2A2A2u);
            CHECK(ogs2_engine_choice_color(e, 1) == 0xA2A2A2u);
            CHECK(ogs2_engine_choice_confirm(e) == 0);    /* 无 hover 不选 */
            {   /* D2: 鼠标 hover 只写 hover 不写 cursor（410ac0 type1）；
                   hover 第2肢后按「下」按 cursor 初值0 -> 第2肢 */
                int rx, ry, rw, rh;
                ogs2_engine_choice_rect(e, 1, &rx, &ry, &rw, &rh);
                ogs2_engine_hover(e, rx + rw / 2, ry + rh / 2);
                CHECK(ogs2_engine_choice_hover(e) == 1);
                ogs2_engine_choice_move(e, 1);
                CHECK(ogs2_engine_choice_hover(e) == 1);
            }
            ogs2_engine_hover(e, 10, 10);                 /* 未命中清 -1 */
            CHECK(ogs2_engine_choice_hover(e) == -1);
            ogs2_engine_choice_move(e, -1);               /* cursor1 上->0 */
            CHECK(ogs2_engine_choice_hover(e) == 0);
            CHECK(ogs2_engine_choice_confirm(e) == 1);    /* 进入退出动画 */
            CHECK(ogs2_engine_choice_count(e) == 2);      /* VM 阻塞 */
            for (k = 0; k < 16; k++) ogs2_engine_update(e, 20);
            CHECK(ogs2_engine_choice_factor(e, 0) == 256); /* 前半选中保持 */
            CHECK(ogs2_engine_choice_factor(e, 1) < 256);  /* 未选缩小淡出 */
            for (k = 0; k < 16; k++) ogs2_engine_update(e, 20);
            /* D4: 退出中点 fa8=256 帧未选肢不重贴快照，factor=8 残影保留
               （4120f0 case3），后半程不擦除 */
            CHECK(ogs2_engine_choice_factor(e, 1) == 8);
            CHECK(ogs2_engine_choice_factor(e, 0) == 256);
            for (k = 0; k < 80; k++) ogs2_engine_update(e, 20);
            CHECK(ogs2_engine_choice_count(e) == 0);       /* 退出完成 */
            ogs2_engine_free(e);

            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BSKIPCH") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_skip_mode(e) == 1);
            CHECK(ogs2_engine_choice_factor(e, 0) == 256); /* skip 入场即时 */
            ogs2_engine_tap(e, 10, 10);                    /* 空白清 skip */
            CHECK(ogs2_engine_skip_mode(e) == 0);
            ogs2_engine_free(e);

            /* D5: 退出动画期点按清 skip（4041a0 前置，e44=0x88 非 0x93） */
            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BSKIPCH") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_skip_mode(e) == 1);
            { int rx, ry, rw, rh;
              ogs2_engine_choice_rect(e, 0, &rx, &ry, &rw, &rh);
              ogs2_engine_tap(e, rx + rw / 2, ry + rh / 2); }
            ogs2_engine_tap(e, 10, 10);                    /* 退出期空白点按 */
            CHECK(ogs2_engine_skip_mode(e) == 0);
            ogs2_engine_free(e);

            /* D5: 入场动画期点按清 auto（同前置分支 402920） */
            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BAUTOCH") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_auto_mode(e) == 1);
            CHECK(ogs2_engine_choice_factor(e, 0) < 256);  /* 入场未完 */
            ogs2_engine_tap(e, 10, 10);
            CHECK(ogs2_engine_auto_mode(e) == 0);
            CHECK(ogs2_engine_choice_count(e) == 1);       /* 不误选 */
            ogs2_engine_free(e);
        }
        /* 窗口按钮：门控落穿/快存+System/冷却落穿 */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
            ogs2_engine_set_save_write_cb(e, test_save_write);
            ogs2_engine_set_system_write_cb(e, test_system_write);
            ogs2_engine_settings(e)->text_speed_level = 3;
            CHECK(ogs2_engine_start_script(e, "BMSG") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_msg_active(e));
            ogs2_engine_tap(e, 758, 523); /* btn2 开 skip */
            CHECK(ogs2_engine_skip_mode(e) == 1);
            ogs2_engine_tap(e, 758, 496); /* btn1 开 auto 被 skip 挡，落穿推进 */
            CHECK(ogs2_engine_auto_mode(e) == 0);
            CHECK(ogs2_engine_skip_mode(e) == 0); /* 落穿 msg_confirm 清 skip */
            test_write_count = 0; test_sys_write_count = 0;
            ogs2_engine_tap(e, 370, 568); /* btn6 快存 */
            CHECK(test_write_count == 1 && test_write_slot == 103); /* 快存槽103 */
            CHECK(test_sys_write_count == 1); /* 即时写 System */
            ogs2_engine_free(e);
        }
        /* BOOK 保留至 BG */
        {
            ogs2_engine *e = ogs2_engine_new();
            const ogs2_fb *fb;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BBOOK") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_book_active(e));
            ogs2_engine_tap(e, 400, 110);
            CHECK(ogs2_engine_book_active(e)); /* 转场期不输入 */
            for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
            ogs2_engine_tap(e, 400, 110);
            CHECK(!ogs2_engine_book_active(e));
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 400, 110) == ogs2_rgb565(255, 0, 255)); /* 保留 */
            ogs2_engine_update(e, 16); /* BG */
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 400, 110) == ogs2_rgb565(0, 255, 0));
            ogs2_engine_free(e);
        }
        /* TITLE_B 全屏即时生效，取消不回滚 */
        {
            ogs2_engine *e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
            ogs2_engine_settings(e)->fullscreen = 0;
            CHECK(ogs2_engine_start_script(e, "BTB") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_title_active(e) == 2);
            settle_sys(e);
            ogs2_engine_tap(e, 410, 260); /* 全屏侧 */
            CHECK(ogs2_engine_settings(e)->fullscreen == 1); /* 即时 */
            ogs2_engine_cancel(e, 400, 300);
            CHECK(ogs2_engine_settings(e)->fullscreen == 1);
            ogs2_engine_free(e);
        }
        /* 坏档全校验：失败不改状态；重播 logo 命令 */
        {
            ogs2_engine *e = ogs2_engine_new();
            size_t need = 0, written = 0;
            uint8_t *buf;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BMSG") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
            buf = (uint8_t *)malloc(need);
            CHECK(ogs2_engine_save(e, buf, need, &written) == OGS2_OK);
            ogs2_engine_settings(e)->volume = 77;
            CHECK(ogs2_engine_load(e, buf, written - 100) != OGS2_OK);
            CHECK(ogs2_engine_settings(e)->volume == 77); /* 未提交 */
            free(buf);
            CHECK(ogs2_engine_command(e, 7) == 1); /* 重播 logo 回 TITLE */
            CHECK(strcmp(ogs2_engine_script_name(e), "TITLE") == 0);
            /* 首运行重置 cmd15：G70/G100 都置 1 后清零回 TITLE；
               cmd7 只清 G70、保留 G100（对照组） */
            {
                size_t sys_size = 0, nsize = 0;
                uint8_t *sys, *nsys;
                CHECK(ogs2_engine_system_save(e, NULL, 0,
                                              &sys_size) == OGS2_OK);
                sys = (uint8_t *)malloc(sys_size);
                CHECK(ogs2_engine_system_save(e, sys, sys_size,
                                              &sys_size) == OGS2_OK);
                nsys = sys_g_set(sys, sys_size, 70, 1, &nsize);
                CHECK(nsys != NULL); free(sys); sys = nsys; sys_size = nsize;
                nsys = sys_g_set(sys, sys_size, 100, 1, &nsize);
                CHECK(nsys != NULL); free(sys); sys = nsys; sys_size = nsize;
                CHECK(ogs2_engine_system_load(e, sys, sys_size) == OGS2_OK);
                free(sys);
                CHECK(ogs2_engine_command(e, 7) == 1);
                CHECK(ogs2_engine_system_save(e, NULL, 0,
                                              &sys_size) == OGS2_OK);
                sys = (uint8_t *)malloc(sys_size);
                CHECK(ogs2_engine_system_save(e, sys, sys_size,
                                              &sys_size) == OGS2_OK);
                CHECK(sys_g_get(sys, sys_size, 70) == 0 &&
                      sys_g_get(sys, sys_size, 100) == 1);
                free(sys);
                CHECK(ogs2_engine_command(e, 15) == 1);
                CHECK(strcmp(ogs2_engine_script_name(e), "TITLE") == 0);
                CHECK(ogs2_engine_system_save(e, NULL, 0,
                                              &sys_size) == OGS2_OK);
                sys = (uint8_t *)malloc(sys_size);
                CHECK(ogs2_engine_system_save(e, sys, sys_size,
                                              &sys_size) == OGS2_OK);
                CHECK(sys_g_get(sys, sys_size, 70) == 0 &&
                      sys_g_get(sys, sys_size, 100) == 0);
                free(sys);
            }
            ogs2_engine_free(e);
        }
        /* SYSG400 鉴赏：合成 401 图集/402 索引图，V2539=1 解锁块7 */
        {
            uint32_t ops2[8]; tbuf bodies2[8]; int n2 = 0, xx, yy;
            uint8_t *scw_sysg, *g400, *g401, *g402, *pak2;
            size_t l_scw, l400, l401, l402, lpak2;
            pak_entry_in ent2[5];
            ogs2_engine *e;
            const ogs2_fb *fb;
            memset(bodies2, 0, sizeof(bodies2));
            /* SET V2539 = 1 */
            ops2[n2] = 96;
            tb32(&bodies2[n2], 1);
            tb32(&bodies2[n2], 4 | (1u << 16)); /* kind4 subkind1 */
            tb32(&bodies2[n2], 2539); tb32(&bodies2[n2], 0x1D);
            tb32(&bodies2[n2], 0); tb32(&bodies2[n2], 0);
            tb32(&bodies2[n2], 0); tb32(&bodies2[n2], 0);
            tb32(&bodies2[n2], 0);
            tb32(&bodies2[n2], 0x2F);
            tb32(&bodies2[n2], 1);
            tb32(&bodies2[n2], 1 | (1u << 16));
            tb32(&bodies2[n2], 1); tb32(&bodies2[n2], 0x1D);
            tb32(&bodies2[n2], 0); tb32(&bodies2[n2], 0);
            tb32(&bodies2[n2], 0); tb32(&bodies2[n2], 0);
            tb32(&bodies2[n2], 0);
            n2++;
            ops2[n2] = 83; tb_arg_int(&bodies2[n2], 1); n2++; /* BTN_EN */
            ops2[n2] = 103; tb32(&bodies2[n2], 6);
            tb32(&bodies2[n2], 0xFFFFFFFFu); n2++; /* MSG */
            ops2[n2] = 2; n2++;
            scw_sysg = make_scw(ops2, bodies2, n2, strs, 11, &l_scw);
            for (xx = 0; xx < n2; xx++) free(bodies2[xx].d);
            g400 = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &l400);
            g401 = make_grp_solid(800, 648, 32, 0, 0, 0, 255, &l401);
            /* 401: 块7 src(0,0,73,92) 红；说明条 src(632,446) 绿；
               退出 src(0,580) 黄 / (0,614) 青（BGRA 字节序） */
            for (yy = 0; yy < 92; yy++)
                for (xx = 0; xx < 73; xx++) {
                    uint8_t *q = g401 + 40 + (yy * 800 + xx) * 4;
                    q[0] = 0; q[1] = 0; q[2] = 255;
                }
            for (yy = 446; yy < 476; yy++)
                for (xx = 632; xx < 858 && xx < 800; xx++) {
                    uint8_t *q = g401 + 40 + (yy * 800 + xx) * 4;
                    q[0] = 0; q[1] = 255; q[2] = 0;
                }
            for (yy = 580; yy < 614; yy++)
                for (xx = 0; xx < 100; xx++) {
                    uint8_t *q = g401 + 40 + (yy * 800 + xx) * 4;
                    q[0] = 0; q[1] = 255; q[2] = 255;
                }
            for (yy = 614; yy < 648; yy++)
                for (xx = 0; xx < 100; xx++) {
                    uint8_t *q = g401 + 40 + (yy * 800 + xx) * 4;
                    q[0] = 255; q[1] = 255; q[2] = 0;
                }
            g401[40 + 2] = 0; /* 左上角保持色键黑 */
            g402 = make_grp_solid(800, 600, 8, 0, 0, 0, 255, &l402);
            memset(g402 + 40 + 1024, 0, 800u * 600u);
            for (yy = 105; yy < 197; yy++)
                for (xx = 118; xx < 191; xx++)
                    g402[40 + 1024 + yy * 800 + xx] = 0x21 + 7;
            ent2[0] = (pak_entry_in){"BSYSG", scw_sysg, l_scw};
            ent2[1] = (pak_entry_in){"SYSG400", g400, l400};
            ent2[2] = (pak_entry_in){"SYSG401", g401, l401};
            ent2[3] = (pak_entry_in){"SYSG402", g402, l402};
            ent2[4] = (pak_entry_in){"BGIMG", bg, lbg};
            pak2 = make_pak(ent2, 5, &lpak2);
            e = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak2, lpak2) ==
                  OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BSYSG") == OGS2_OK);
            ogs2_engine_update(e, 16);
            CHECK(ogs2_engine_command(e, 10) == 1); /* F7 进入鉴赏 */
            CHECK(ogs2_engine_sysg400_active(e));
            for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
            /* 图块7 红贴出（dst 118,105） */
            CHECK(px_at(fb, 700, 573) == ogs2_rgb565(255, 255, 0));
            /* 退出 chip 黄 */
            ogs2_engine_hover(e, 150, 150);
            CHECK(ogs2_engine_sysg400_hover(e) == 7); /* 402 索引命中 */
            for (k = 0; k < 40; k++) ogs2_engine_update(e, 20);
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 400, 575) == ogs2_rgb565(0, 255, 0));
            /* 说明条绿（dst 290,560）淡入完成 */
            ogs2_engine_hover(e, 700, 573);
            fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 700, 573) == ogs2_rgb565(0, 255, 255));
            /* 退出 chip 悬停青 */
            ogs2_engine_sysg400_move(e, 1);
            CHECK(ogs2_engine_sysg400_hover(e) == 7); /* warp 到块7 */
            ogs2_engine_tap(e, 700, 573); /* 左键退出 chip */
            CHECK(!ogs2_engine_sysg400_active(e));
            /* 长按后门 command16=强制 CG鉴赏全解锁（CGMODE1）；
               合成包无此脚本应失败且不进道具 ITEM 界面 */
            CHECK(ogs2_engine_command(e, 16) == 0);
            CHECK(!ogs2_engine_sysg400_active(e));
            ogs2_engine_free(e);
            free(scw_sysg); free(g400); free(g401); free(g402);
            free(pak2);
        }
        /* BOOK 光晕加色：悬停后书上方背景被光晕提亮 */
        {
            ogs2_engine *e = ogs2_engine_new();
            const ogs2_fb *fb;
            uint16_t before, after;
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) ==
                  OGS2_OK);
            CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) ==
                  OGS2_OK);
            CHECK(ogs2_engine_start_script(e, "BBOOK") == OGS2_OK);
            ogs2_engine_update(e, 16);
            for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
            fb = ogs2_engine_frame(e);
            before = px_at(fb, 398, 40);
            ogs2_engine_hover(e, 400, 110);
            for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
            fb = ogs2_engine_frame(e);
            after = px_at(fb, 398, 40);
            CHECK(after != before); /* 光晕加算像素变化 */
            CHECK(((after >> 11) & 31) > ((before >> 11) & 31));
            ogs2_engine_free(e);
        }
        free(syspak);
    }
    for (k = 0; k < 6; k++) free(scw_eff[k]);
    free(scw_menu); free(scw_choice); free(scw_skipchoice); free(scw_autochoice);
    free(scw_msg); free(scw_book); free(scw_tb); free(scw_title);
    free(bg); free(bg2); free(atlas); free(pak);
}

/* ---------- ANIM 模糊闪烁 + EFFECT 逐类型（fix/anim-effect） ---------- */
static void test_anim_effect(void)
{
    const char *strs[] = {"BGIMG", "BG2", "WHITE", "STRIPE", "AB"};
    uint32_t ops[32];
    tbuf bodies[32];
    int n, i, k;
    uint8_t *scw[18];
    size_t ls[18];
    uint8_t *bg, *bg2, *white, *stripe, *pak;
    size_t lbg, lbg2, lwhite, lstripe, lpak;
    pak_entry_in entries[23];

    memset(bodies, 0, sizeof(bodies));
#define RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define OP_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define OP_EFFECT(ty, fl) do { ops[n] = 126; tb_arg_int(&bodies[n], ty); \
    tb_arg_int(&bodies[n], fl); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); n++; } while (0)
#define OP_PAUSE() do { ops[n] = 89; n++; } while (0)
#define OP_END() do { ops[n] = 2; n++; } while (0)

    /* A0 快照旧面+停黑+BG清hold: BG蓝 PAUSE BG绿 EFFECT11 PAUSE BG绿 */
    n = 0; OP_BG(0); OP_PAUSE(); OP_BG(1); OP_EFFECT(11, 0);
    OP_PAUSE(); OP_BG(1); OP_END();
    scw[0] = make_scw(ops, bodies, n, strs, 5, &ls[0]); RESET();
    /* A1 82时长20帧+停压暗, 85解除: BG蓝 EFFECT82 PAUSE EFFECT85 */
    OP_BG(0); OP_EFFECT(82, 1); OP_PAUSE(); OP_EFFECT(85, 1); OP_END();
    scw[1] = make_scw(ops, bodies, n, strs, 5, &ls[1]); RESET();
    /* A2 震动106 / A3 震动100: 先呈现 BG 再震 (快照=旧显示面) */
    OP_BG(0); OP_PAUSE(); OP_EFFECT(106, 1); OP_END();
    scw[2] = make_scw(ops, bodies, n, strs, 5, &ls[2]); RESET();
    OP_BG(0); OP_PAUSE(); OP_EFFECT(100, 1); OP_END();
    scw[3] = make_scw(ops, bodies, n, strs, 5, &ls[3]); RESET();
    /* A4 闪烁后台: BG蓝 SPRITE7白 ANIM(1,1) PAUSE */
    OP_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 7); tb_arg_str(&bodies[n], 2);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    OP_PAUSE(); OP_END();
    scw[4] = make_scw(ops, bodies, n, strs, 5, &ls[4]); RESET();
    /* A5 ANIM模糊: BG蓝 SPRITE1条纹 ANIM(3,0,1,1) */
    OP_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 1); tb_arg_str(&bodies[n], 3);
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 3); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 1); n++;
    OP_END();
    scw[5] = make_scw(ops, bodies, n, strs, 5, &ls[5]); RESET();
    /* A6 即时flag1恢复窗口: BG蓝 EFFECT11 PAUSE EFFECT6,1 PAUSE */
    OP_BG(0); OP_EFFECT(11, 0); OP_PAUSE(); OP_EFFECT(6, 1);
    OP_PAUSE(); OP_END();
    scw[6] = make_scw(ops, bodies, n, strs, 5, &ls[6]); RESET();
    /* A7 90时长90帧: BG蓝 EFFECT90 PAUSE BG绿 */
    OP_BG(0); OP_EFFECT(90, 1); OP_PAUSE(); OP_BG(1); OP_END();
    scw[7] = make_scw(ops, bodies, n, strs, 5, &ls[7]); RESET();
    /* A8 BG 后复用旧 sprite: BG蓝 SPRITE4白 BG绿 ANIM(2,1,0,1) */
    OP_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 4); tb_arg_str(&bodies[n], 2);
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    OP_BG(1);
    ops[n] = 244; tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1); n++;
    OP_END();
    scw[8] = make_scw(ops, bodies, n, strs, 5, &ls[8]); RESET();
    /* A9 闪烁停止: BG蓝 SPRITE7白 ANIM(1,1) PAUSE ANIM(1,0) PAUSE */
    OP_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 7); tb_arg_str(&bodies[n], 2);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    OP_PAUSE();
    ops[n] = 244; tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    OP_PAUSE(); OP_END();
    scw[9] = make_scw(ops, bodies, n, strs, 5, &ls[9]); RESET();
    /* A10 EFFECT48 慢档64帧: BG蓝 EFFECT48 PAUSE BG绿 */
    OP_BG(0); OP_EFFECT(48, 1); OP_PAUSE(); OP_BG(1); OP_END();
    scw[10] = make_scw(ops, bodies, n, strs, 5, &ls[10]); RESET();
    /* A11 EFFECT87 步长-8 共16帧: BG蓝 EFFECT84 PAUSE EFFECT87 PAUSE BG绿 */
    OP_BG(0); OP_EFFECT(84, 1); OP_PAUSE(); OP_EFFECT(87, 1);
    OP_PAUSE(); OP_BG(1); OP_END();
    scw[11] = make_scw(ops, bodies, n, strs, 5, &ls[11]); RESET();
    /* A12 bypass 88 保留旧显示面: BG蓝 PAUSE BG绿 EFFECT88 PAUSE */
    OP_BG(0); OP_PAUSE(); OP_BG(1); OP_EFFECT(88, 1); OP_PAUSE();
    OP_END();
    scw[12] = make_scw(ops, bodies, n, strs, 5, &ls[12]); RESET();
#define OP_SPRITE(slot) do { ops[n] = 119; tb_arg_int(&bodies[n], slot); \
    tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 300); \
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 0); \
    tb_arg_int(&bodies[n], 0); n++; } while (0)
#define OP_ANIM(a,b,c,d) do { ops[n] = 244; tb_arg_int(&bodies[n], a); \
    tb_arg_int(&bodies[n], b); tb_arg_int(&bodies[n], c); \
    tb_arg_int(&bodies[n], d); n++; } while (0)
    /* A13 别名 slot0: BG蓝 SPRITE0白 PAUSE ANIM(3,0,0,1) PAUSE */
    OP_BG(0); OP_SPRITE(0); OP_PAUSE(); OP_ANIM(3, 0, 0, 1);
    OP_PAUSE(); OP_END();
    scw[13] = make_scw(ops, bodies, n, strs, 5, &ls[13]); RESET();
    /* A14 别名 slot1+WIN_HIDE名空no-op: SPRITE1 PAUSE WIN_HIDE ANIM(2,0,1,0) */
    OP_BG(0); OP_SPRITE(1); OP_PAUSE();
    ops[n] = 132; n++;
    OP_ANIM(2, 0, 1, 0); OP_PAUSE(); OP_END();
    scw[14] = make_scw(ops, bodies, n, strs, 5, &ls[14]); RESET();
    /* A15 别名 slot3 EFFECT2名空no-op: SPRITE3 EFFECT2(11,0) PAUSE */
    OP_BG(0); OP_SPRITE(3);
    ops[n] = 129; tb_arg_int(&bodies[n], 11); tb_arg_int(&bodies[n], 0); n++;
    OP_PAUSE(); OP_END();
    scw[15] = make_scw(ops, bodies, n, strs, 5, &ls[15]); RESET();
    /* A16 别名 slot3 BG_FADE名空两段式: SPRITE3 PAUSE BG_FADE白19,1 PAUSE */
    OP_BG(0); OP_SPRITE(3); OP_PAUSE();
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 19);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    OP_PAUSE(); OP_END();
    scw[16] = make_scw(ops, bodies, n, strs, 5, &ls[16]); RESET();
    /* A17 活动特效窗口在上: BG蓝 MSG EFFECT14,1 PAUSE */
    OP_BG(0);
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    OP_EFFECT(14, 1); OP_PAUSE(); OP_END();
    scw[17] = make_scw(ops, bodies, n, strs, 5, &ls[17]); RESET();
#undef OP_SPRITE
#undef OP_ANIM

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    white = make_grp_solid(100, 100, 32, 255, 255, 255, 255, &lwhite);
    stripe = make_grp_solid(100, 50, 32, 255, 255, 255, 255, &lstripe);
    /* 条纹右半改黑 */
    { int x, y; for (y = 0; y < 50; y++) for (x = 50; x < 100; x++) {
        uint8_t *p = stripe + 40 + (y * 100 + x) * 4;
        p[0] = p[1] = p[2] = 0; } }
    entries[0] = (pak_entry_in){"A0", scw[0], ls[0]};
    entries[1] = (pak_entry_in){"A1", scw[1], ls[1]};
    entries[2] = (pak_entry_in){"A2", scw[2], ls[2]};
    entries[3] = (pak_entry_in){"A3", scw[3], ls[3]};
    entries[4] = (pak_entry_in){"A4", scw[4], ls[4]};
    entries[5] = (pak_entry_in){"A5", scw[5], ls[5]};
    entries[6] = (pak_entry_in){"A6", scw[6], ls[6]};
    entries[7] = (pak_entry_in){"A7", scw[7], ls[7]};
    entries[8] = (pak_entry_in){"A8", scw[8], ls[8]};
    entries[9] = (pak_entry_in){"A9", scw[9], ls[9]};
    entries[10] = (pak_entry_in){"A10", scw[10], ls[10]};
    entries[11] = (pak_entry_in){"A11", scw[11], ls[11]};
    entries[12] = (pak_entry_in){"A12", scw[12], ls[12]};
    entries[13] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[14] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[15] = (pak_entry_in){"WHITE", white, lwhite};
    entries[16] = (pak_entry_in){"STRIPE", stripe, lstripe};
    entries[17] = (pak_entry_in){"F11", scw[10], ls[10]};
    entries[18] = (pak_entry_in){"A13", scw[13], ls[13]};
    entries[19] = (pak_entry_in){"A14", scw[14], ls[14]};
    entries[20] = (pak_entry_in){"A15", scw[15], ls[15]};
    entries[21] = (pak_entry_in){"A16", scw[16], ls[16]};
    entries[22] = (pak_entry_in){"A17", scw[17], ls[17]};
    pak = make_pak(entries, 23, &lpak);

    {   /* A0: 快照应为旧蓝面（非新绿），终态停黑，BG 后恢复 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A0") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* PAUSE 推进 */
        ogs2_engine_update(e, 25);    /* BG绿+EFFECT11 启动首帧 cur=4 */
        fb = ogs2_engine_frame(e);
        /* 快照旧蓝面 (非新绿): G=0 且 B 近满 */
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) == 0 &&
              (px_at(fb, 400, 100) & 31) >= 29);
        for (k = 0; k < 80; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == 0); /* 终态停黑不恢复全亮 */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 0)); /* BG清hold */
        ogs2_engine_free(e);
    }
    {   /* A1: 82 共20帧（旧实现32帧），停压暗160，85解除回全亮 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A1") == OGS2_OK);
        ogs2_engine_update(e, 25); /* 启动 */
        for (k = 0; k < 18; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* 未满20帧：tap 只跳特效 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        b = px_at(fb, 400, 100) & 31;
        CHECK(b >= 10 && b <= 12); /* 黑alpha160停压暗，保留96/256（原版对比图） */
        CHECK(px_at(fb, 400, 100) != ogs2_rgb565(0, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* PAUSE 推进 -> EFFECT85 */
        for (k = 0; k < 40; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255)); /* 解除 */
        ogs2_engine_free(e);
        /* 时长直测：不点按，22 次 update 内应已到 PAUSE（tap 直达85） */
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A1") == OGS2_OK);
        for (k = 0; k < 22; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        b = px_at(fb, 400, 100) & 31;
        CHECK(b >= 10 && b <= 12); /* 已停压暗（32帧旧实现此时未满） */
        ogs2_engine_free(e);
    }
    for (i = 0; i < 2; i++) { /* A2/A3 震动振幅 128 vs 32 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int maxrun = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, i ? "A3" : "A2") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e); /* 呈现蓝面 */
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> EFFECT */
        for (k = 0; k < 40; k++) {
            int run = 0, runr = 0;
            ogs2_engine_update(e, 25);
            fb = ogs2_engine_frame(e);
            while (run < 800 && px_at(fb, run, 100) == 0) run++;
            while (runr < 800 && px_at(fb, 799 - runr, 100) == 0) runr++;
            if (run > maxrun) maxrun = run;
            if (runr > maxrun) maxrun = runr;
        }
        if (i == 0) CHECK(maxrun > 32);  /* 106 振幅128 */
        else CHECK(maxrun <= 32);        /* 100 振幅32 */
        ogs2_engine_free(e);
    }
    {   /* A4 闪烁表 [8,24,16,8,24,16] 加色：G 增量取 {2,4,6}
       （565 量化 Bayer 抖动，平均 1.98/5.93/3.95） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int seen[64] = {0}, distinct = 0, mx = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A4") == OGS2_OK);
        for (k = 0; k < 60; k++) {
            int g;
            ogs2_engine_update(e, 20);
            fb = ogs2_engine_frame(e);
            g = (px_at(fb, 50, 50) >> 5) & 63;
            if (!seen[g]) { seen[g] = 1; distinct++; }
            if (g > mx) mx = g;
            CHECK(g == 2 || g == 4 || g == 6);
        }
        CHECK(distinct >= 2 && mx == 6); /* 表值24出现 */
        ogs2_engine_free(e);
    }
    {   /* A5 ANIM type3 模糊：边界亮度渐变（无模糊则阶跃） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r1, r2, r3;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A5") == OGS2_OK);
        ogs2_engine_update(e, 20); /* 启动 t=252 */
        for (k = 0; k < 32; k++) ogs2_engine_update(e, 20); /* t=124 */
        fb = ogs2_engine_frame(e);
        r1 = (px_at(fb, 310, 120) >> 11) & 31;
        r2 = (px_at(fb, 340, 120) >> 11) & 31;
        r3 = (px_at(fb, 370, 120) >> 11) & 31;
        CHECK(r1 > r2 && r2 > r3); /* 水平盒模糊跨边界渐变 */
        ogs2_engine_free(e);
    }
    {   /* A6 即时 type6 flag=1 恢复窗口（停黑被清+窗口底栏出现） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A6") == OGS2_OK);
        for (k = 0; k < 80; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == 0); /* 停黑 */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255)); /* hold清 */
        CHECK(px_at(fb, 400, 550) != ogs2_rgb565(0, 0, 255)); /* 窗口恢复 */
        ogs2_engine_free(e);
    }
    {   /* A7 type90 共90帧：80帧未完（tap只跳特效），100帧已完 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A7") == OGS2_OK);
        for (k = 0; k < 80; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) != ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A7") == OGS2_OK);
        for (k = 0; k < 100; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* A8: BG 只隐藏 sprite 不释放，ANIM 复用旧图盖绿 BG */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A8") == OGS2_OK);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 350, 150) == ogs2_rgb565(255, 255, 255));
        CHECK(px_at(fb, 700, 100) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* A9: ANIM(1,0) 停闪烁后 slot7 不残留 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A9") == OGS2_OK);
        for (k = 0; k < 30; k++) ogs2_engine_update(e, 20);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> ANIM(1,0) */
        for (k = 0; k < 30; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 50, 50) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A10: 48 慢档 64 帧（旧快慢写反为 32 帧） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A10") == OGS2_OK);
        for (k = 0; k < 50; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* 未完：只跳特效 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) != ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A10") == OGS2_OK);
        for (k = 0; k < 70; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* A11: 87 步长 -8 共 16 帧（旧 -16 为 8 帧） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A11") == OGS2_OK);
        for (k = 0; k < 30; k++) ogs2_engine_update(e, 25); /* 84 完 */
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> EFFECT87 */
        for (k = 0; k < 10; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* 未完：只跳特效 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) != ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* A12: Ctrl-skip bypass 88 不贴新绿/不填黑, 保留旧蓝面
           (FUN_00420690 LAB_00421375 直接 return) */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A12") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e); /* 旧蓝面已上屏 */
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_set_ctrl_skip(e, 1);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿+EFFECT88 bypass */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_update(e, 25); /* 保留持续, 不自行落新画面 */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A13: SPRITE slot0 不立即可见，ANIM 才画 surface，BG 可见层保留 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A13") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 310, 110) == ogs2_rgb565(0, 0, 255));
        CHECK(px_at(fb, 700, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 350, 150) == ogs2_rgb565(255, 255, 255));
        CHECK(px_at(fb, 700, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A14: SPRITE slot1 不成脸图；WIN_HIDE 名空 no-op，surface 保留 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A14") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 310, 110) == ogs2_rgb565(0, 0, 255));
        CHECK(px_at(fb, 50, 550) == ogs2_rgb565(0, 0, 255)); /* 非脸图 */
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 350, 150) == ogs2_rgb565(255, 255, 255));
        ogs2_engine_free(e);
    }
    {   /* A15: SPRITE slot3 后 EFFECT2 仍名空 no-op，不停黑不显覆盖 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A15") == OGS2_OK);
        for (k = 0; k < 80; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        CHECK(px_at(fb, 310, 110) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A16: SPRITE slot3 后 BG_FADE 仍名空走两段式先压暗 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A16") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 310, 110) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 6; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        b = px_at(fb, 700, 100) & 31;
        CHECK(b < 31 && b > 8); /* 第一段压暗中（单段则全亮蓝） */
        CHECK(((px_at(fb, 30, 30) >> 11) & 31) < 31); /* 覆盖未全显 */
        for (k = 0; k < 300; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 255));
        /* 第二段只转 slot3 矩形，矩形外保留 84 压暗（原版 dst
           矩形外显示面未被贴），不回全亮蓝 */
        b = px_at(fb, 700, 100) & 31;
        CHECK(b >= 13 && b <= 17);
        ogs2_engine_free(e);
    }
    {   /* A17: 活动 EFFECT14 只混场景，窗口在其上（同 hold 层序） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int scene_r, win_r;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "A17") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK((px_at(fb, 400, 550) & 31) == 10); /* 窗口底栏暗蓝 */
        ogs2_engine_tap(e, 400, 100); /* MSG 推进 -> EFFECT14 */
        for (k = 0; k < 16; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        scene_r = (px_at(fb, 400, 100) >> 11) & 31;
        win_r = (px_at(fb, 400, 550) >> 11) & 31;
        CHECK(scene_r > 12);  /* 场景白淡入中 */
        CHECK(win_r < scene_r / 2); /* 窗口重绘在上，未被白混亮 */
        for (k = 0; k < 100; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        CHECK((px_at(fb, 400, 550) & 31) == 10);
        ogs2_engine_free(e);
    }
    for (i = 0; i < 18; i++) free(scw[i]);
    free(bg); free(bg2); free(white); free(stripe); free(pak);
#undef RESET
#undef OP_BG
#undef OP_EFFECT
#undef OP_PAUSE
#undef OP_END
}


/* 带 1 个标签的 SCW（ONKEY/MENU 跳转断言用）：label 指向第
   label_idx 条指令。 */
static uint8_t *make_scw1label(const uint32_t *ops, tbuf *bodies, int count,
                               const char **strings, int nstr,
                               const char *label, int label_idx,
                               size_t *out_len)
{
    tbuf raw = {0, 0, 0};
    uint32_t offs[256], str_offs[256], str_lens[256];
    size_t code_off, strings_off;
    int i;
    uint8_t *file;
    for (i = 0; i < count + nstr + 1; i++) {
        tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0);
    }
    code_off = raw.len;
    for (i = 0; i < count; i++) {
        offs[i] = (uint32_t)(raw.len - code_off);
        tb32(&raw, ops[i]);
        tb32(&raw, 24 + (uint32_t)bodies[i].len);
        tb32(&raw, 0); tb32(&raw, (uint32_t)i); tb32(&raw, 0); tb32(&raw, 0);
        tb(&raw, bodies[i].d, bodies[i].len);
    }
    strings_off = raw.len;
    for (i = 0; i < nstr; i++) {
        size_t l = strlen(strings[i]) + 1;
        str_offs[i] = (uint32_t)(raw.len - strings_off);
        str_lens[i] = (uint32_t)l;
        tb(&raw, strings[i], l);
    }
    tb(&raw, label, strlen(label) + 1); /* 标签名区 */
    for (i = 0; i < count; i++) memcpy(raw.d + i * 16, &offs[i], 4);
    for (i = 0; i < nstr; i++) {
        memcpy(raw.d + (count + i) * 16, &str_offs[i], 4);
        memcpy(raw.d + (count + i) * 16 + 8, &str_lens[i], 4);
    }
    {
        uint32_t v = 0;
        memcpy(raw.d + (count + nstr) * 16, &v, 4);
        memcpy(raw.d + (count + nstr) * 16 + 4, &offs[label_idx], 4);
    }
    file = (uint8_t *)calloc(1, 0xC8 + raw.len);
    memcpy(file, "SCW for GswSys", 14);
    {
        uint32_t v;
        v = 0x03000003; memcpy(file + 0x10, &v, 4);
        v = 0; memcpy(file + 0x14, &v, 4);
        v = (uint32_t)raw.len; memcpy(file + 0x18, &v, 4);
        memcpy(file + 0x1C, &v, 4);
        v = 1; memcpy(file + 0x24, &v, 4);
        v = (uint32_t)count; memcpy(file + 0x28, &v, 4);
        v = (uint32_t)nstr; memcpy(file + 0x2C, &v, 4);
        v = 1; memcpy(file + 0x30, &v, 4);
        v = (uint32_t)(strings_off - code_off); memcpy(file + 0x34, &v, 4);
        v = (uint32_t)(raw.len - strings_off - strlen(label) - 1);
        memcpy(file + 0x38, &v, 4);
        v = (uint32_t)strlen(label) + 1; memcpy(file + 0x3C, &v, 4);
    }
    memcpy(file + 0xC8, raw.d, raw.len);
    free(raw.d);
    *out_len = 0xC8 + raw.len;
    return file;
}


/* ---------- EFFECT 渐变采样 + ANIM P1 (fix/effect-grad) ----------
   逐类型 progress 25/50/75/100% 像素断言: 旧面蓝/新面绿,
   量程步长对 FUN_00420690 (base 默认2: 慢步4/快步8, 26/30/31
   固定步, 69 步4; 相对步长确证, base 表值不在伪C)。
   kind: 0黑->新 1旧->黑 2白->新 3旧->白 4交叉旧->新 5掩膜
         6旧->白(69, 终态无hold回新面; 像素变换未确证)
   26/30/31 交叉与 20/21 掩膜公式为近似 (update 表不在伪C),
   断言锁定现行公式防回归, 不冒充逐指令确证。 */
static void test_effect_grad(void)
{
    const char *strs[] = {"BGIMG", "BG2", "MASKIMG", "WHITE"};
    static const struct { int ty, frames, kind; } cases[18] = {
        {10,64,0},{11,64,1},{12,32,0},{13,32,1},{14,64,2},{15,64,3},
        {16,32,2},{17,32,3},{18,32,4},{19,64,4},{20,32,5},{21,64,5},
        {26,32,7},{30,32,4},{31,32,4},{69,64,6},{88,64,1},{89,32,1}
    };
    uint32_t ops[16];
    tbuf bodies[16];
    int n, i, k, q;
    uint8_t *scw[22];
    size_t ls[22];
    uint8_t *bg, *bg2, *mask, *white, *pak;
    size_t lbg, lbg2, lmask, lwhite, lpak;
    pak_entry_in entries[26];
    static char names[22][8];

    memset(bodies, 0, sizeof(bodies));
#define GR_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define GR_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define GR_PAUSE() do { ops[n] = 89; n++; } while (0)
#define GR_END() do { ops[n] = 2; n++; } while (0)
#define GR_ANIM(ty,p2,p3,p4) do { ops[n] = 244; \
    tb_arg_int(&bodies[n], ty); tb_arg_int(&bodies[n], p2); \
    tb_arg_int(&bodies[n], p3); tb_arg_int(&bodies[n], p4); n++; } while (0)
#define GR_SPRITE(slot,x,y) do { ops[n] = 119; \
    tb_arg_int(&bodies[n], slot); tb_arg_str(&bodies[n], 3); \
    tb_arg_int(&bodies[n], x); tb_arg_int(&bodies[n], y); \
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++; } while (0)

    for (k = 0; k < 18; k++) {
        n = 0; GR_BG(0);
        ops[n] = 120; tb_arg_str(&bodies[n], 2); n++; /* MASK */
        GR_PAUSE(); GR_BG(1);
        ops[n] = 126; tb_arg_int(&bodies[n], cases[k].ty);
        tb_arg_int(&bodies[n], 1); tb_arg_omit(&bodies[n]);
        tb_arg_omit(&bodies[n]); n++;
        GR_PAUSE(); GR_END();
        scw[k] = make_scw(ops, bodies, n, strs, 4, &ls[k]); GR_RESET();
        snprintf(names[k], sizeof(names[k]), "G%d", cases[k].ty);
    }
    /* P0 ANIM4 累积 / P1 ANIM1,2 累积 / P2 闪烁slot0矩形 / P3 ANIM5首矩形 */
    n = 0; GR_BG(0); GR_PAUSE(); GR_BG(1); GR_ANIM(4,1,0,0);
    GR_PAUSE(); GR_END();
    scw[18] = make_scw(ops, bodies, n, strs, 4, &ls[18]); GR_RESET();
    n = 0; GR_BG(0); GR_PAUSE(); GR_BG(1); GR_SPRITE(7,300,100);
    GR_ANIM(1,2,0,0); GR_PAUSE(); GR_END();
    scw[19] = make_scw(ops, bodies, n, strs, 4, &ls[19]); GR_RESET();
    n = 0; GR_BG(0); GR_SPRITE(7,300,100); GR_ANIM(1,1,0,0);
    GR_PAUSE(); GR_END();
    scw[20] = make_scw(ops, bodies, n, strs, 4, &ls[20]); GR_RESET();
    n = 0; GR_BG(0); GR_SPRITE(1,200,100); GR_SPRITE(2,500,100);
    GR_ANIM(5,0,1,2); GR_PAUSE(); GR_END();
    scw[21] = make_scw(ops, bodies, n, strs, 4, &ls[21]); GR_RESET();
    snprintf(names[18], 8, "P0"); snprintf(names[19], 8, "P1");
    snprintf(names[20], 8, "P2"); snprintf(names[21], 8, "P3");

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    mask = make_grp_solid(800, 600, 24, 255, 255, 255, 255, &lmask);
    { int x, y; for (y = 0; y < 600; y++) for (x = 0; x < 400; x++) {
        uint8_t *px = mask + 40 + (y * 800 + x) * 3;
        px[0] = px[1] = px[2] = 0; } } /* 左半 m=0 右半 m=255 */
    white = make_grp_solid(200, 100, 32, 255, 255, 255, 255, &lwhite);
    for (k = 0; k < 22; k++)
        entries[k] = (pak_entry_in){names[k], scw[k], ls[k]};
    entries[22] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[23] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[24] = (pak_entry_in){"MASKIMG", mask, lmask};
    entries[25] = (pak_entry_in){"WHITE", white, lwhite};
    pak = make_pak(entries, 26, &lpak);

    for (k = 0; k < 18; k++) {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int steps = 1; /* 启动当帧已推进第一帧 */
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, names[k]) == OGS2_OK);
        ogs2_engine_update(e, 25); /* BG蓝+MASK, PAUSE */
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25); /* BG绿+EFFECT 首帧 */
        fb = ogs2_engine_frame(e);
        if ((cases[k].kind == 0 || cases[k].kind == 4) &&
            cases[k].frames == 32)
            CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 1); /* 非初值停帧 */
        for (q = 1; q <= 4; q++) {
            int target = cases[k].frames * q / 4;
            int r, g, b, er = 0, eg = 0, eb = 0;
            double f = q / 4.0;
            while (steps < target) { ogs2_engine_update(e, 25); steps++; }
            fb = ogs2_engine_frame(e);
            if (cases[k].kind == 5) {
                uint16_t pl = px_at(fb, 100, 100), pr = px_at(fb, 700, 100);
                /* 左 m=0: 25% 已全过渡; 右 m~249: LUT 爬升区
                   [cur,cur+64)，75%（cur192,k~58）t~23 近旧面，
                   终态 cur256 不透明贴全亮（0x430c50 确证） */
                if (!(((pl >> 5) & 63) >= 61 && (pl & 31) <= 1 &&
                      (q < 3 ? (pr & 31) >= 30 && ((pr >> 5) & 63) <= 1
                       : q == 3 ? (pr & 31) >= 25 && ((pr >> 5) & 63) <= 8
                                : ((pr >> 5) & 63) >= 61 && (pr & 31) <= 1)))
                    printf("mask type%d q%d left %04x right %04x\n",
                           cases[k].ty, q, pl, pr);
                CHECK(((pl >> 5) & 63) >= 61 && (pl & 31) <= 1);
                CHECK(q < 3 ? (pr & 31) >= 30 && ((pr >> 5) & 63) <= 1
                      : q == 3 ? (pr & 31) >= 25 && ((pr >> 5) & 63) <= 8
                               : ((pr >> 5) & 63) >= 61 && (pr & 31) <= 1);
                continue;
            }
            r = (px_at(fb, 400, 100) >> 11) & 31;
            g = (px_at(fb, 400, 100) >> 5) & 63;
            b = px_at(fb, 400, 100) & 31;
            switch (cases[k].kind) {
            case 0: eg = (int)(63 * f + 0.5); break;
            case 1: eb = (int)(31 * (1 - f) + 0.5); break;
            case 2: er = eb = (int)(31 * (1 - f) + 0.5); eg = 63; break;
            case 3: er = (int)(31 * f + 0.5); eg = (int)(63 * f + 0.5);
                    eb = 31; break;
            case 4: eg = (int)(63 * f + 0.5);
                    eb = (int)(31 * (1 - f) + 0.5); break;
            case 7: /* 26 加算: 旧蓝保留 + 新绿*cur/256 */
                    eg = (int)(63 * f + 0.5); eb = 31; break;
            default: /* 69: 旧蓝面 mode2 加算快照 alpha=cur/4,
                        蓝已饱和 r/g 不升, 终态保留旧面不跳新绿 */
                er = 0; eg = 0; eb = 31;
                break;
            }
            if (abs(r - er) > 2 || abs(g - eg) > 2 || abs(b - eb) > 2)
                printf("grad type%d q%d got r%d g%d b%d want r%d g%d b%d\n",
                       cases[k].ty, q, r, g, b, er, eg, eb);
            CHECK(abs(r - er) <= 2 && abs(g - eg) <= 2 && abs(b - eb) <= 2);
        }
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> END */
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_done(e)); /* 恰 frames 步播完 */
        ogs2_engine_free(e);
    }
    {   /* dt 大跳只推一步: EFFECT18 update(250) 不跳到终态 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "G18") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e); /* 旧蓝面呈现 */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25); /* 首帧 progress8 */
        fb = ogs2_engine_frame(e);
        ogs2_engine_update(e, 250); /* 只再推一步 progress16 */
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) <= 6 &&
              (px_at(fb, 400, 100) & 31) >= 27);
        ogs2_engine_free(e);
    }
    {   /* P0 ANIM4 累积 alpha: t=64 时近全绿 (黑底线性仅 g~15) */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "P0") == OGS2_OK);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 20); /* BG绿+ANIM4 首帧 t=2 */
        for (k = 0; k < 31; k++) ogs2_engine_update(e, 20); /* t=64 */
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 56 &&
              (px_at(fb, 400, 100) & 31) <= 4); /* 抖动累积差<=2 LSB */
        ogs2_engine_free(e);
        /* 滞后跳绘制: type4 update(250) 推 t 不绘制, 下帧才画 */
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "P0") == OGS2_OK);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e); /* 旧蓝面呈现后再换 BG */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        { int g1 = (px_at(fb, 400, 100) >> 5) & 63;
          ogs2_engine_update(e, 250);
          fb = ogs2_engine_frame(e);
          CHECK(((px_at(fb, 400, 100) >> 5) & 63) == g1);
          ogs2_engine_update(e, 20);
          fb = ogs2_engine_frame(e);
          CHECK(((px_at(fb, 400, 100) >> 5) & 63) > g1); }
        ogs2_engine_free(e);
    }
    {   /* P1 ANIM1 p2=2 累积: 首帧 alpha252 近不透明贴新 BG, 不向黑淡 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "P1") == OGS2_OK);
        ogs2_engine_update(e, 20);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) >= 58);
        ogs2_engine_free(e);
    }
    {   /* P2 闪烁 slot7 用 slot0 矩形: sprite 在 (300,100), 加色在 (0,0) */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int g;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "P2") == OGS2_OK);
        for (k = 0; k < 10; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        g = (px_at(fb, 50, 50) >> 5) & 63;
        CHECK(g == 2 || g == 4 || g == 6);
        CHECK(px_at(fb, 350, 150) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* P3 ANIM5 只恢复首矩形: slot2 累积贴白远白于 slot1 单帧 alpha */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r1, r2;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "P3") == OGS2_OK);
        ogs2_engine_update(e, 20); /* 启动 t=252 */
        for (k = 0; k < 32; k++) ogs2_engine_update(e, 20); /* t=124 */
        fb = ogs2_engine_frame(e);
        r1 = (px_at(fb, 300, 150) >> 11) & 31;
        r2 = (px_at(fb, 600, 150) >> 11) & 31;
        CHECK(r2 >= 27 && r1 <= 20 && r2 > r1);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 22; k++) free(scw[k]);
    free(bg); free(bg2); free(mask); free(white); free(pak);
#undef GR_RESET
#undef GR_BG
#undef GR_PAUSE
#undef GR_END
#undef GR_ANIM
#undef GR_SPRITE
}

/* ---------- 全面自查分路4：EFFECT44/45、BG_FADE 默认 type、
   ANIM type3/5 alpha 语义、MENU alpha 绘制/opcode176、
   ONKEY idle/系统画面门控、MSG 控制码计数 ---------- */
static void test_selfcheck_fx(void)
{
    const char *strs[] = {"BGIMG", "BG2", "OVER", "SPRT", "ATLAS",
                          "LBL", "AB#DCD#BEF", "SYSG300", "SYSG301"};
    uint32_t ops[32];
    tbuf bodies[32];
    int n, i, k;
    uint8_t *scw[17];
    size_t ls[17];
    uint8_t *bg, *bg2, *over, *sprt, *atlas, *pak;
    size_t lbg, lbg2, lover, lsprt, latlas, lpak;
    pak_entry_in entries[24];

    memset(bodies, 0, sizeof(bodies));
#define FX_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define FX_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define FX_EFFECT(ty) do { ops[n] = 126; tb_arg_int(&bodies[n], ty); \
    tb_arg_int(&bodies[n], 1); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); n++; } while (0)

    /* F1/F2 EFFECT44/45: 无 case(0x44/0x45=68/69 误读纠正),
       default return4 即时保留旧蓝面不阻塞 */
    n = 0; FX_BG(0); ops[n] = 89; n++; FX_BG(1); FX_EFFECT(44);
    ops[n] = 89; n++; FX_BG(0); ops[n] = 2; n++;
    scw[0] = make_scw(ops, bodies, n, strs, 9, &ls[0]); FX_RESET();
    FX_BG(0); ops[n] = 89; n++; FX_BG(1); FX_EFFECT(45);
    ops[n] = 89; n++; FX_BG(0); ops[n] = 2; n++;
    scw[1] = make_scw(ops, bodies, n, strs, 9, &ls[1]); FX_RESET();
    /* F3 BG_FADE 只给图名：type 默认 0（两段后即时），非 19 */
    FX_BG(0);
    ops[n] = 128; tb_arg_str(&bodies[n], 2);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw[2] = make_scw(ops, bodies, n, strs, 9, &ls[2]); FX_RESET();
    /* F4 ANIM type3 / F5 type5：半透明 sprite */
    for (k = 0; k < 2; k++) {
        FX_BG(0);
        ops[n] = 119; tb_arg_int(&bodies[n], 1); tb_arg_str(&bodies[n], 3);
        tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
        ops[n] = 244; tb_arg_int(&bodies[n], k ? 5 : 3);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1);
        tb_arg_int(&bodies[n], 1); n++;
        ops[n] = 2; n++;
        scw[3 + k] = make_scw(ops, bodies, n, strs, 9, &ls[3 + k]);
        FX_RESET();
    }
    /* F6 MENU alpha 位绘制 / F7 opcode176 改色键 */
    ops[n] = 172; tb_arg_int(&bodies[n], 0x20000000); n++;
    FX_BG(0);
    ops[n] = 175; tb_arg_str(&bodies[n], 4); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw[5] = make_scw1label(ops, bodies, n, strs, 9, "LBL", n - 1, &ls[5]);
    FX_RESET();
    ops[n] = 172; tb_arg_int(&bodies[n], 0); n++;
    FX_BG(0);
    ops[n] = 175; tb_arg_str(&bodies[n], 4); n++;
    ops[n] = 176; tb_arg_int(&bodies[n], 150); tb_arg_int(&bodies[n], 10); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw[6] = make_scw1label(ops, bodies, n, strs, 9, "LBL", n - 1, &ls[6]);
    FX_RESET();
    /* F8 ONKEY kind2 idle：同坐标 hover 不重置 */
    FX_BG(0);
    ops[n] = 75; tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1000);
    tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 89; n++;
    ops[n] = 2; n++;
    FX_BG(1); /* LBL */
    ops[n] = 2; n++;
    scw[7] = make_scw1label(ops, bodies, n, strs, 9, "LBL", 4, &ls[7]);
    FX_RESET();
    /* F9 ONKEY kind0 系统画面期间不触发 */
    FX_BG(0);
    ops[n] = 75; tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 210; n++; /* TITLE_B */
    ops[n] = 2; n++;
    FX_BG(1); /* LBL */
    ops[n] = 2; n++;
    scw[8] = make_scw1label(ops, bodies, n, strs, 9, "LBL", 4, &ls[8]);
    FX_RESET();
    /* F10 MSG #D 零宽计数：stream1=ABCD stream2=EF */
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw[9] = make_scw(ops, bodies, n, strs, 9, &ls[9]); FX_RESET();
    /* F11 BG_FADE type19 两段式: 点按第一段应进第二段而非取消 */
    FX_BG(0);
    ops[n] = 128; tb_arg_str(&bodies[n], 2);
    tb_arg_int(&bodies[n], 19); tb_arg_int(&bodies[n], 1);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); n++;
    ops[n] = 2; n++;
    scw[10] = make_scw(ops, bodies, n, strs, 9, &ls[10]); FX_RESET();
#define FX_BGFADE(ty) do { ops[n] = 128; tb_arg_str(&bodies[n], 2); \
    tb_arg_int(&bodies[n], ty); tb_arg_int(&bodies[n], 1); \
    tb_arg_int(&bodies[n], 25); tb_arg_int(&bodies[n], 20); \
    tb_arg_omit(&bodies[n]); n++; } while (0)
    /* F12 BG_FADE type19 矩形转场 / F13 EFFECT2 type11 矩形填黑 */
    FX_BG(0); FX_BGFADE(19); ops[n] = 2; n++;
    scw[11] = make_scw(ops, bodies, n, strs, 9, &ls[11]); FX_RESET();
    FX_BG(0); FX_BGFADE(0); ops[n] = 89; n++;
    ops[n] = 129; tb_arg_int(&bodies[n], 11);
    tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    scw[12] = make_scw(ops, bodies, n, strs, 9, &ls[12]); FX_RESET();
    /* F14 BG_FADE type11 bypass 只填 slot3 矩形黑 */
    FX_BG(0); FX_BGFADE(0); ops[n] = 89; n++; FX_BGFADE(11);
    ops[n] = 2; n++;
    scw[13] = make_scw(ops, bodies, n, strs, 9, &ls[13]); FX_RESET();
    /* F15 bypass 100 震动 / F16 bypass 89 保留旧显示面 */
    FX_BG(0); ops[n] = 89; n++; FX_BG(1); FX_EFFECT(100);
    ops[n] = 89; n++; ops[n] = 2; n++;
    scw[14] = make_scw(ops, bodies, n, strs, 9, &ls[14]); FX_RESET();
    FX_BG(0); ops[n] = 89; n++; FX_BG(1); FX_EFFECT(89);
    ops[n] = 89; n++; ops[n] = 2; n++;
    scw[15] = make_scw(ops, bodies, n, strs, 9, &ls[15]); FX_RESET();
    /* F17 BG_FADE type88 bypass: 84 压暗后保留, 不落 overlay255 */
    FX_BG(0); FX_BGFADE(88); ops[n] = 2; n++;
    scw[16] = make_scw(ops, bodies, n, strs, 9, &ls[16]); FX_RESET();
#undef FX_BGFADE

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    over = make_grp_solid(200, 200, 32, 255, 255, 0, 255, &lover);
    sprt = make_grp_solid(50, 50, 32, 255, 0, 0, 255, &lsprt);
    { int x, y; for (y = 0; y < 50; y++) for (x = 25; x < 50; x++)
        sprt[40 + (y * 50 + x) * 4 + 3] = 0; } /* 右半 alpha0 */
    atlas = make_grp_solid(200, 100, 32, 255, 0, 255, 255, &latlas);
    { int x, y; for (y = 0; y < 100; y++) for (x = 100; x < 200; x++) {
        uint8_t *p = atlas + 40 + (y * 200 + x) * 4;
        p[0] = 255; p[1] = 255; p[2] = 0; } } /* 右半青 */
    atlas[40 + (10 * 200 + 10) * 4 + 3] = 0; /* (10,10) alpha0 */
    entries[0] = (pak_entry_in){"F1", scw[0], ls[0]};
    entries[1] = (pak_entry_in){"F2", scw[1], ls[1]};
    entries[2] = (pak_entry_in){"F3", scw[2], ls[2]};
    entries[3] = (pak_entry_in){"F4", scw[3], ls[3]};
    entries[4] = (pak_entry_in){"F5", scw[4], ls[4]};
    entries[5] = (pak_entry_in){"F6", scw[5], ls[5]};
    entries[6] = (pak_entry_in){"F7", scw[6], ls[6]};
    entries[7] = (pak_entry_in){"F8", scw[7], ls[7]};
    entries[8] = (pak_entry_in){"F9", scw[8], ls[8]};
    entries[9] = (pak_entry_in){"F10", scw[9], ls[9]};
    entries[10] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[11] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[12] = (pak_entry_in){"OVER", over, lover};
    entries[13] = (pak_entry_in){"SPRT", sprt, lsprt};
    entries[14] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[15] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[16] = (pak_entry_in){"SYSG301", atlas, latlas};
    entries[17] = (pak_entry_in){"F11", scw[10], ls[10]};
    entries[18] = (pak_entry_in){"F12", scw[11], ls[11]};
    entries[19] = (pak_entry_in){"F13", scw[12], ls[12]};
    entries[20] = (pak_entry_in){"F14", scw[13], ls[13]};
    entries[21] = (pak_entry_in){"F15", scw[14], ls[14]};
    entries[22] = (pak_entry_in){"F16", scw[15], ls[15]};
    entries[23] = (pak_entry_in){"F17", scw[16], ls[16]};
    pak = make_pak(entries, 24, &lpak);

    for (k = 0; k < 2; k++) { /* F1/F2: 44/45 即时保留旧蓝面到 PAUSE */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "F2" : "F1") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿+EFFECT44/45 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG蓝 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "F2" : "F1") == OGS2_OK);
        ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 70; i++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG蓝 */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* F3: 20 次 update 后覆盖层已全黄（type19 此时仍混合） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F3") == OGS2_OK);
        for (i = 0; i < 20; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* F11: 第一段(84压暗)中点按 -> 第二段19照常, 矩形内全黄,
           矩形外保留压暗 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F11") == OGS2_OK);
        ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* 跳第一段, 进第二段 */
        for (i = 0; i < 200; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        { int b = px_at(fb, 400, 300) & 31; CHECK(b >= 13 && b <= 17); }
        ogs2_engine_free(e);
    }
    {   /* F12: BG_FADE 第二段只转 slot3 矩形(25,20,200,200):
           矩形内混合中, 矩形外保留 84 压暗不消失 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F12") == OGS2_OK);
        for (i = 0; i < 21; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) != ogs2_rgb565(255, 255, 0));
        CHECK(px_at(fb, 30, 30) != ogs2_rgb565(0, 0, 255));
        { int b = px_at(fb, 400, 300) & 31; CHECK(b >= 13 && b <= 17); }
        { int b = px_at(fb, 10, 10) & 31; CHECK(b >= 13 && b <= 17); }
        ogs2_engine_free(e);
    }
    {   /* F13: EFFECT2 第一段 type11 只在 slot3 矩形内向黑过渡 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F13") == OGS2_OK);
        for (i = 0; i < 30; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> EFFECT2 11 */
        for (i = 0; i < 20; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK((px_at(fb, 30, 30) >> 11) > 0 &&
              (px_at(fb, 30, 30) >> 11) < 31); /* 黄->黑混合中 */
        { int b = px_at(fb, 400, 300) & 31; CHECK(b >= 13 && b <= 17); }
        ogs2_engine_free(e);
    }
    {   /* F14: BG_FADE type11 bypass 填黑只限 slot3 矩形 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F14") == OGS2_OK);
        for (i = 0; i < 30; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_set_ctrl_skip(e, 1);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG_FADE 11 bypass */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == 0);
        { int b = px_at(fb, 400, 300) & 31; CHECK(b >= 13 && b <= 17); }
        ogs2_engine_free(e);
    }
    for (k = 0; k < 2; k++) { /* F15 bypass100 / F16 bypass89 保留旧蓝面 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "F16" : "F15") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_set_ctrl_skip(e, 1);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿+EFFECT bypass */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        CHECK(px_at(fb, 400, 100) != ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* F17: BG_FADE 88 bypass 两段: 84 压暗终态被保留,
           overlay 不升 255, 矩形外蓝压暗约半 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F17") == OGS2_OK);
        ogs2_engine_set_ctrl_skip(e, 1);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        b = px_at(fb, 400, 300) & 31;
        CHECK(b >= 13 && b <= 17); /* 蓝压暗 128/255 */
        CHECK(px_at(fb, 30, 30) != ogs2_rgb565(255, 255, 0));
        /* 第一段 overlay 未上屏: 矩形内也是压暗蓝, 无黄 ghost */
        CHECK((px_at(fb, 30, 30) >> 11) == 0);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 2; k++) { /* F4 type3 全局alpha终态不透明 /
                                  F5 type5 逐像素alpha透出 BG */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "F5" : "F4") == OGS2_OK);
        for (i = 0; i < 200; i++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 310, 120) == ogs2_rgb565(255, 0, 0));
        CHECK(px_at(fb, 340, 120) ==
              (k ? ogs2_rgb565(0, 0, 255) : ogs2_rgb565(255, 0, 0)));
        ogs2_engine_free(e);
    }
    {   /* F6: alpha 位 chip 逐像素 alpha 绘制（非色键） */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F6") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(ogs2_engine_menu_active(e));
        CHECK(px_at(fb, 110, 110) == ogs2_rgb565(0, 0, 255)); /* a0 透 */
        CHECK(px_at(fb, 120, 110) == ogs2_rgb565(255, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* F7: opcode176 把青设为色键，青 chip 色键绘制消失 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F7") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 120, 110) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* F8: idle 1000ms，同坐标重复 hover 不重置、位移重置 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F8") == OGS2_OK);
        ogs2_engine_update(e, 16);
        ogs2_engine_hover(e, 10, 10); /* 位移：idle 起点 */
        ogs2_engine_update(e, 600);
        ogs2_engine_hover(e, 10, 10); /* 同坐标：不重置 */
        ogs2_engine_update(e, 600);   /* idle 1200>1000 触发跳 LBL */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* F9: TITLE_B 期间 tap 不触发 ONKEY kind0 */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "F9") == OGS2_OK);
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_title_active(e) == 2);
        ogs2_engine_tap(e, 100, 100);
        CHECK(ogs2_engine_title_active(e) == 2); /* 未跳 LBL */
        ogs2_engine_free(e);
    }
    {   /* F10: #D 零宽，shown1=4 shown2=2 */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "F10") == OGS2_OK);
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_msg_shown1(e) == 4);
        CHECK(ogs2_engine_msg_shown2(e) == 2);
        ogs2_engine_free(e);
    }
    for (i = 0; i < 17; i++) free(scw[i]);
    free(bg); free(bg2); free(over); free(sprt); free(atlas); free(pak);
#undef FX_RESET
#undef FX_BG
#undef FX_EFFECT
}

/* ---------- backlog 完整呈现 + 已读分表 + 选择肢曲线 ---------- */
static uint8_t *test_msrf_data;
static size_t test_msrf_len;
static int test_msrf_write_count;
static int test_msrf_load(void *user, const uint8_t **data, size_t *size)
{
    (void)user;
    if (!test_msrf_data)
        return 0;
    *data = test_msrf_data;
    *size = test_msrf_len;
    return 1;
}
static int test_msrf_write(void *user, const uint8_t *data, size_t size)
{
    (void)user;
    free(test_msrf_data);
    test_msrf_data = (uint8_t *)malloc(size);
    memcpy(test_msrf_data, data, size);
    test_msrf_len = size;
    test_msrf_write_count++;
    return 1;
}
static uint32_t trd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---------- GPT 审查逐条像素断言 (fix/effect-gpt) ----------
   1 hold6 不重画 sprite / 2 矩形外保留旧面（F11/F12/A16）/
   3 BG_FADE 同步 slot3 矩形、EFFECT2 取 slot3 矩形 /
   4 prev_fb 不含旧窗口 / 6 ANIM 终帧保留累积、闪烁 slot0 矩形 /
   7 lag_skip 终帧不绘制 */
static void test_effect_gpt(void)
{
    const char *strs[] = {"BGIMG", "BG2", "OVER", "WHITE", "HALF", "AB"};
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i, k;
    uint8_t *scw[6];
    size_t ls[6];
    uint8_t *bg, *bg2, *over, *white, *half, *pak;
    size_t lbg, lbg2, lover, lwhite, lhalf, lpak;
    pak_entry_in entries[12];

    memset(bodies, 0, sizeof(bodies));
#define GT_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define GT_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define GT_SPRITE(slot, si, x, y) do { ops[n] = 119; \
    tb_arg_int(&bodies[n], slot); tb_arg_str(&bodies[n], si); \
    tb_arg_int(&bodies[n], x); tb_arg_int(&bodies[n], y); \
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++; } while (0)
#define GT_ANIM(a,b,c,d) do { ops[n] = 244; tb_arg_int(&bodies[n], a); \
    tb_arg_int(&bodies[n], b); tb_arg_int(&bodies[n], c); \
    tb_arg_int(&bodies[n], d); n++; } while (0)
#define GT_PAUSE() do { ops[n] = 89; n++; } while (0)
#define GT_END() do { ops[n] = 2; n++; } while (0)

    /* H1 hold6: BG蓝 SPRITE1半透白 ANIM5显 PAUSE EFFECT88 PAUSE */
    n = 0; GT_BG(0); GT_SPRITE(1, 4, 300, 100); GT_ANIM(5, 0, 1, 1);
    GT_PAUSE();
    ops[n] = 126; tb_arg_int(&bodies[n], 88); tb_arg_int(&bodies[n], 1);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    GT_PAUSE(); GT_END();
    scw[0] = make_scw(ops, bodies, n, strs, 6, &ls[0]); GT_RESET();
    /* H3 BG_FADE 同步 slot3 + SPRITE3 移位后 EFFECT2 取 slot3 矩形 */
    GT_BG(0);
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    GT_PAUSE(); GT_SPRITE(3, 3, 500, 300);
    ops[n] = 129; tb_arg_int(&bodies[n], 11); tb_arg_int(&bodies[n], 1);
    n++;
    GT_PAUSE(); GT_END();
    scw[1] = make_scw(ops, bodies, n, strs, 6, &ls[1]); GT_RESET();
    /* H4 prev 无旧窗口: BG蓝 MSG BG绿 EFFECT19,1 PAUSE */
    GT_BG(0);
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    GT_BG(1);
    ops[n] = 126; tb_arg_int(&bodies[n], 19); tb_arg_int(&bodies[n], 1);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    GT_PAUSE(); GT_END();
    scw[2] = make_scw(ops, bodies, n, strs, 6, &ls[2]); GT_RESET();
    /* H5/H7 ANIM4 淡出终帧保留累积 / lag 终帧不绘制 */
    GT_BG(0); GT_PAUSE(); GT_BG(1); GT_ANIM(4, 0, 0, 0);
    GT_PAUSE(); GT_END();
    scw[3] = make_scw(ops, bodies, n, strs, 6, &ls[3]); GT_RESET();
    /* H6 闪烁 slot0 矩形: SPRITE0 白@(400,200) SPRITE7 白 ANIM(1,1) */
    GT_BG(0); GT_SPRITE(0, 3, 400, 200); GT_SPRITE(7, 3, 0, 0);
    GT_ANIM(1, 1, 0, 0); GT_PAUSE(); GT_END();
    scw[4] = make_scw(ops, bodies, n, strs, 6, &ls[4]); GT_RESET();
    /* H8 ANIM1 淡入终帧保留闪烁累积: BG蓝 PAUSE BG绿 SPRITE7 ANIM(1,4) */
    GT_BG(0); GT_PAUSE(); GT_BG(1); GT_SPRITE(7, 3, 0, 0);
    GT_ANIM(1, 4, 0, 0); GT_PAUSE(); GT_END();
    scw[5] = make_scw(ops, bodies, n, strs, 6, &ls[5]); GT_RESET();

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    over = make_grp_solid(200, 200, 32, 255, 255, 0, 255, &lover);
    white = make_grp_solid(200, 100, 32, 255, 255, 255, 255, &lwhite);
    half = make_grp_solid(200, 100, 32, 255, 255, 255, 128, &lhalf);
    entries[0] = (pak_entry_in){"H1", scw[0], ls[0]};
    entries[1] = (pak_entry_in){"H3", scw[1], ls[1]};
    entries[2] = (pak_entry_in){"H4", scw[2], ls[2]};
    entries[3] = (pak_entry_in){"H5", scw[3], ls[3]};
    entries[4] = (pak_entry_in){"H6", scw[4], ls[4]};
    entries[5] = (pak_entry_in){"H8", scw[5], ls[5]};
    entries[6] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[7] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[8] = (pak_entry_in){"OVER", over, lover};
    entries[9] = (pak_entry_in){"WHITE", white, lwhite};
    entries[10] = (pak_entry_in){"HALF", half, lhalf};
    pak = make_pak(entries, 11, &lpak);

    {   /* H1: bypass88 hold6 后半透 sprite 只叠一次 (r~15, 重画 r~23) */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "H1") == OGS2_OK);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        r = (px_at(fb, 350, 150) >> 11) & 31;
        CHECK(r >= 13 && r <= 17);
        ogs2_engine_set_ctrl_skip(e, 1);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> EFFECT88 bypass */
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        r = (px_at(fb, 350, 150) >> 11) & 31;
        CHECK(r >= 13 && r <= 17);
        /* 冷启动 ANIM5 只恢复首矩形, 矩形外显示面为空(黑) */
        CHECK(px_at(fb, 400, 300) == 0);
        ogs2_engine_free(e);
    }
    {   /* H3: EFFECT2 矩形=(500,300) slot3 新坐标, 旧覆盖区黄不转黑 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "H3") == OGS2_OK);
        for (k = 0; k < 30; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> SPRITE3+EFFECT2 11 */
        for (k = 0; k < 20; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        b = px_at(fb, 550, 350) & 31;
        CHECK(b >= 3 && b <= 13); /* slot3 矩形内压暗蓝 -> 黑混合中 */
        ogs2_engine_free(e);
    }
    {   /* H4: 转场混合源无旧窗口: 窗口底栏 b~5 (含旧窗口则 b~1) */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "H4") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK((px_at(fb, 400, 550) & 31) == 10); /* 窗口底栏暗蓝 */
        ogs2_engine_tap(e, 400, 100); /* MSG -> BG绿+EFFECT19 */
        for (k = 0; k < 32; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 24 &&
              ((px_at(fb, 400, 100) >> 5) & 63) <= 40);
        CHECK((px_at(fb, 400, 550) & 31) >= 4);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 2; k++) { /* H5 终帧保留 / H7 lag 终帧不绘制 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "H5") == OGS2_OK);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿+ANIM4 淡出 */
        if (k == 0) {
            for (i = 0; i < 200; i++) ogs2_engine_update(e, 20);
        } else {
            for (i = 0; i < 127; i++) ogs2_engine_update(e, 20);
            ogs2_engine_update(e, 250); /* lag 终帧: 只推 t 不绘制 */
        }
        fb = ogs2_engine_frame(e);
        /* 累积面近全绿保留, 不跳 bg_alpha=0 的黑 */
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 58);
        ogs2_engine_free(e);
    }
    {   /* H6: 后台闪烁先不透明重贴 slot0 白@(400,200) 再 slot7
           加色 (FUN_00402fd0 p2&1, OP 蛋本体), 不在 BG 原点 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int g;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "H6") == OGS2_OK);
        for (k = 0; k < 10; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        g = (px_at(fb, 450, 250) >> 5) & 63;
        CHECK(g >= 58);
        CHECK(px_at(fb, 50, 50) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* H8: ANIM1 淡入终帧闪烁累积保留, 不回纯绿 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "H8") == OGS2_OK);
        ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        r = (px_at(fb, 50, 50) >> 11) & 31;
        CHECK(r >= 1); /* slot7 加色累积 (纯绿 r=0) */
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 58);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 6; k++) free(scw[k]);
    free(bg); free(bg2); free(over); free(white); free(half); free(pak);
#undef GT_RESET
#undef GT_BG
#undef GT_SPRITE
#undef GT_ANIM
#undef GT_PAUSE
#undef GT_END
}

static void test_backlog_read(void)
{
    const char *strs[] = {"ONE", "V001", "TWO #N and #M", "THREE#BSECOND",
                          "FOUR", "FIVE", "SIX", "LA", "LB", "CA", "CB"};
    const char *strs2[] = {"OTHER", "X"};
    uint32_t ops[16];
    tbuf bodies[16];
    int n, i, k;
    uint8_t *scw_msg, *scw_msg2, *scw_long, *scw_choice, *pak;
    size_t l1, l2, l3, l4, lpak;
    pak_entry_in entries[5];
    uint8_t *sysg012;
    size_t lsysg;
    const uint8_t *text;
    size_t len;
    int x, y, w, h;

    memset(bodies, 0, sizeof(bodies));
    n = 0;
    for (i = 0; i < 5; i++) {
        static const int idx[5] = {0, 2, 3, 4, 5};
        ops[n] = 103; tb32(&bodies[n], (uint32_t)idx[i]);
        tb32(&bodies[n], i == 0 ? 1u : 0xFFFFFFFFu); n++;
    }
    ops[n] = 2; n++;
    scw_msg = make_scw(ops, bodies, n, strs, 11, &l1);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0;
    ops[n] = 103; tb32(&bodies[n], 0); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_msg2 = make_scw(ops, bodies, n, strs2, 2, &l2);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 2; n++;
    scw_long = make_scw(ops, bodies, n, strs2, 2, &l3);
    /* 选择肢 2 肢 */
    n = 0;
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 9);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 7); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 10);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 8); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 2; n++;
    scw_choice = make_scw(ops, bodies, n, strs, 11, &l4);
    for (i = 0; i < n; i++) free(bodies[i].d);
    entries[0] = (pak_entry_in){"RBMSG", scw_msg, l1};
    entries[1] = (pak_entry_in){"RBMSG2", scw_msg2, l2};
    entries[2] = (pak_entry_in){"RBVERYLONGSCRIPT", scw_long, l3};
    entries[3] = (pak_entry_in){"RBCHOICE", scw_choice, l4};
    sysg012 = make_grp_solid(80, 420, 32, 0, 255, 0, 255, &lsysg);
    entries[4] = (pak_entry_in){"SYSG012", sysg012, lsysg};
    pak = make_pak(entries, 5, &lpak);

    /* backlog 预处理/顺序/滚动/退出 + 已读标记时机 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_player_names(e, "ALICE", "BOB");
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "RBMSG") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_command(e, 5) == 0); /* <2 条不进 */
        for (k = 0; k < 4; k++) {
            ogs2_engine_tap(e, 400, 300);
            ogs2_engine_update(e, 16);
        }
        CHECK(ogs2_engine_backlog_count(e) == 5);
        CHECK(ogs2_engine_command(e, 5) == 1);
        CHECK(ogs2_engine_backlog_active(e));
        /* 上旧下新：[THREE..., FOUR, FIVE]，#B 展开为换行拼接 */
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len));
        CHECK(len == strlen("THREE\nSECOND") &&
              memcmp(text, "THREE\nSECOND", len) == 0);
        CHECK(ogs2_engine_backlog_entry(e, 2, &text, &len));
        CHECK(len == 4 && memcmp(text, "FIVE", 4) == 0);
        ogs2_engine_backlog_rect(e, 1, &x, &y, &w, &h);
        CHECK(x == 210 && y == 168 && w == 528 && h == 104);
        /* 左键点条目不退出；无语音条目不悬停 */
        ogs2_engine_hover(e, 300, 64 + 104 + 10);
        CHECK(ogs2_engine_backlog_hover(e) == -1);
        ogs2_engine_tap(e, 300, 200);
        CHECK(ogs2_engine_backlog_active(e));
        /* 滚轮向旧逐条：[TWO ALICE and BOB, THREE, FOUR] */
        ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len));
        CHECK(len == strlen("TWO ALICE and BOB") &&
              memcmp(text, "TWO ALICE and BOB", len) == 0);
        ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len));
        CHECK(len == 3 && memcmp(text, "ONE", 3) == 0);
        /* 有语音条目悬停 */
        ogs2_engine_hover(e, 300, 74);
        CHECK(ogs2_engine_backlog_hover(e) == 0);
        ogs2_engine_wheel(e, -1, 400, 300); /* 已最旧不动 */
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) && len == 3);
        /* 箭头向新 + 最新处滚轮下不退出 */
        ogs2_engine_tap(e, 767, 360);
        ogs2_engine_wheel(e, 1, 400, 300);
        ogs2_engine_wheel(e, 1, 400, 300);
        CHECK(ogs2_engine_backlog_active(e));
        CHECK(ogs2_engine_backlog_entry(e, 2, &text, &len) && len == 4);
        /* SYSG012 箭头按原版图名绘制（759,77 17x17） */
        {
            const ogs2_fb *fb = ogs2_engine_frame(e);
            CHECK(px_at(fb, 767, 85) == ogs2_rgb565(0, 255, 0));
            /* 原版 backlog：SYSG012 只贴源矩形 (0,0,112,368) 到
               (685,40)，箭头源区 y>=368 不得整图多画到下部 */
            CHECK(px_at(fb, 700, 50) == ogs2_rgb565(0, 255, 0));
            CHECK(px_at(fb, 700, 430) != ogs2_rgb565(0, 255, 0));
            CHECK(px_at(fb, 100, 100) != ogs2_rgb565(16, 24, 64));
        }
        /* 箭头按住：press 先滚一格，延迟10帧后重复（状态2），
           tap 被吞不重复滚 */
        ogs2_engine_press(e, 767, 85);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) &&
              len == strlen("TWO ALICE and BOB"));
        for (k = 0; k < 9; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) &&
              len == strlen("TWO ALICE and BOB")); /* 未到重复 */
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) && len == 3);
        ogs2_engine_release(e);
        ogs2_engine_press(e, 767, 360); /* 向新一格 */
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) &&
              len == strlen("TWO ALICE and BOB"));
        ogs2_engine_tap(e, 767, 360);   /* press 已滚，tap 吞掉 */
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len) &&
              len == strlen("TWO ALICE and BOB"));
        ogs2_engine_release(e);
        /* 右键取消退出 */
        ogs2_engine_cancel(e, 400, 300);
        CHECK(!ogs2_engine_backlog_active(e));
        ogs2_engine_free(e);
    }
    /* 已读分表：标记在推进完成时、跨脚本隔离、MSRF 往返 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t need = 0;
        uint8_t *buf;
        free(test_msrf_data); test_msrf_data = NULL; test_msrf_len = 0;
        test_msrf_write_count = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_msrf_cb(e, test_msrf_load, test_msrf_write, NULL);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "RBMSG") == OGS2_OK);
        ogs2_engine_update(e, 16); /* MSG ONE 到达，未推进 */
        CHECK(ogs2_engine_msrf_save(e, NULL, 0, &need) == OGS2_OK);
        buf = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_msrf_save(e, buf, need, &need) == OGS2_OK);
        /* 头 {1,8} + 条目 RBMSG 长 ceil(11/8)=2 偏移0 + bitset 全零 */
        CHECK(trd32(buf) == 1 && trd32(buf + 4) == 8);
        CHECK(memcmp(buf + 8, "RBMSG\0\0\0\0\0\0\0\0\0\0\0", 16) == 0);
        CHECK(trd32(buf + 24) == 2 && trd32(buf + 28) == 0);
        CHECK(buf[32] == 0 && buf[33] == 0); /* 到达不标记 */
        free(buf);
        ogs2_engine_tap(e, 400, 300); /* 推进完成 ONE */
        ogs2_engine_update(e, 16);    /* TWO 到达 */
        CHECK(ogs2_engine_msrf_save(e, NULL, 0, &need) == OGS2_OK);
        buf = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_msrf_save(e, buf, need, &need) == OGS2_OK);
        CHECK(buf[32] == 0x01); /* idx0 已标记，idx2 未标记 */
        free(buf);
        /* 普通 skip + cfg12 开：已读 ONE 不停、未读 TWO 停。
           重启脚本（backlog 清、已读表保留） */
        CHECK(ogs2_engine_start_script(e, "RBMSG") == OGS2_OK);
        ogs2_engine_toggle_skip(e);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_skip_mode(e) == 1); /* ONE 已读不停 */
        CHECK(ogs2_engine_msg_active(e));
        ogs2_engine_tap(e, 400, 300); /* skip 中点按停 skip+补全 */
        CHECK(ogs2_engine_skip_mode(e) == 0);
        ogs2_engine_tap(e, 400, 300); /* 推进到 TWO */
        ogs2_engine_toggle_skip(e);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_skip_mode(e) == 0); /* TWO 未读停住 */
        /* 跨脚本隔离：RBMSG2 idx0 与 RBMSG idx0 独立 */
        CHECK(ogs2_engine_start_script(e, "RBMSG2") == OGS2_OK);
        CHECK(test_msrf_write_count > 0); /* 切表落盘 */
        ogs2_engine_toggle_skip(e);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_skip_mode(e) == 0); /* OTHER 未读停 */
        /* 长脚本名截断 16B 入表 */
        CHECK(ogs2_engine_start_script(e, "RBVERYLONGSCRIPTNAME") ==
              OGS2_OK);
        CHECK(ogs2_engine_msrf_save(e, NULL, 0, &need) == OGS2_OK);
        buf = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_msrf_save(e, buf, need, &need) == OGS2_OK);
        CHECK(trd32(buf) == 3);
        CHECK(memcmp(buf + 8 + 48, "RBVERYLONGSCRIPT", 16) == 0);
        /* MSRF 往返：新引擎载入后 ONE 已读 */
        {
            ogs2_engine *e2 = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e2, OGS2_PAK_OTHER, pak, lpak) ==
                  OGS2_OK);
            CHECK(ogs2_engine_msrf_load(e2, buf, need) == OGS2_OK);
            ogs2_engine_settings(e2)->text_speed_level = 0;
            CHECK(ogs2_engine_start_script(e2, "RBMSG") == OGS2_OK);
            ogs2_engine_toggle_skip(e2);
            ogs2_engine_update(e2, 16);
            CHECK(ogs2_engine_skip_mode(e2) == 1);
            /* 尺寸不符整表丢弃：RBMSG 条目长改 9（补足字节使
               文件结构合法），载入后切表时整表清零 */
            {
                uint8_t *buf2 = (uint8_t *)calloc(1, need + 16);
                memcpy(buf2, buf, need);
                buf2[24] = 9;
                CHECK(ogs2_engine_msrf_load(e2, buf2, need + 16) ==
                      OGS2_OK);
                free(buf2);
            }
            CHECK(ogs2_engine_start_script(e2, "RBMSG2") == OGS2_OK);
            CHECK(ogs2_engine_start_script(e2, "RBMSG") == OGS2_OK);
            ogs2_engine_toggle_skip(e2);
            ogs2_engine_update(e2, 16);
            CHECK(ogs2_engine_skip_mode(e2) == 0); /* 表已丢弃，ONE 未读 */
            ogs2_engine_free(e2);
        }
        free(buf);
        ogs2_engine_free(e);
    }
    /* 选择肢入场 32tick/glow 不钳制曲线 */
    {
        ogs2_engine *e = ogs2_engine_new();
        int peak = 0, trough = 999;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "RBCHOICE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_choice_count(e) == 2);
        CHECK(ogs2_engine_choice_factor(e, 0) == 8); /* 入场初值 */
        for (k = 0; k < 30; k++)
            ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_factor(e, 0) == 248);
        ogs2_engine_update(e, 20); /* 第 31 tick 到 256（共 32 帧） */
        CHECK(ogs2_engine_choice_factor(e, 0) == 256);
        /* 首悬停步长 +4：44 tick 到 176，再 tick 冲 180 转 -2 */
        ogs2_engine_choice_move(e, 1); /* hover=1 */
        CHECK(ogs2_engine_choice_hover(e) == 1);
        for (k = 0; k < 44; k++)
            ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 176);
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 180);
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 178); /* 步长 -2 */
        /* 谷：178 以 -2 落到 80，alpha<81 即转步长 +2（不钳制，
           只是偶数步长恰落 80） */
        for (k = 0; k < 49; k++)
            ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 80);
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 82); /* 步长已 +2 */
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 84);
        /* 峰不钳制：80 以 +2 升，180 转向，峰值恰 180；
           衰减：移开 hover，-4/帧到 0 后步长重置 +2 */
        for (k = 0; k < 60; k++) {
            int g;
            ogs2_engine_update(e, 20);
            g = ogs2_engine_choice_glow(e, 1);
            if (g > peak) peak = g;
            if (g < trough) trough = g;
        }
        CHECK(peak == 180 && trough >= 80);
        ogs2_engine_choice_move(e, 1); /* hover=0，肢1 衰减 */
        for (k = 0; k < 60; k++)
            ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 0);
        ogs2_engine_choice_move(e, 1); /* 回 hover=1，步长 +2 */
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_glow(e, 1) == 2);
        ogs2_engine_free(e);
    }
    /* 环形 200 条覆盖最旧 + 文本截断 384 + 读档首条去重 */
    {
        static uint32_t ops2[210];
        static tbuf bodies2[210];
        const char *strs3[206];
        char *owned[205];
        uint8_t *scw_many, *pak2;
        size_t lm, lp2;
        pak_entry_in ent2[1];
        ogs2_engine *e;
        int j;
        memset(bodies2, 0, sizeof(bodies2));
        for (j = 0; j < 205; j++) {
            char tmp[16];
            snprintf(tmp, sizeof(tmp), "M%d", j);
            owned[j] = (char *)malloc(strlen(tmp) + 1);
            strcpy(owned[j], tmp);
            strs3[j] = owned[j];
            ops2[j] = 103; tb32(&bodies2[j], (uint32_t)j);
            tb32(&bodies2[j], 0xFFFFFFFFu);
        }
        strs3[205] = "END";
        ops2[205] = 2;
        scw_many = make_scw(ops2, bodies2, 206, strs3, 206, &lm);
        for (j = 0; j < 206; j++) free(bodies2[j].d);
        ent2[0] = (pak_entry_in){"RBMANY", scw_many, lm};
        pak2 = make_pak(ent2, 1, &lp2);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak2, lp2) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "RBMANY") == OGS2_OK);
        for (j = 0; j < 205; j++) {
            ogs2_engine_update(e, 16);
            ogs2_engine_tap(e, 400, 300);
        }
        CHECK(ogs2_engine_backlog_count(e) == 200);
        CHECK(ogs2_engine_command(e, 5) == 1);
        CHECK(ogs2_engine_backlog_entry(e, 2, &text, &len));
        CHECK(len == 4 && memcmp(text, "M204", 4) == 0); /* 最新 */
        for (j = 0; j < 197; j++)
            ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_backlog_entry(e, 0, &text, &len));
        CHECK(len == 2 && memcmp(text, "M5", 2) == 0); /* 最旧保留 */
        ogs2_engine_free(e);
        free(scw_many); free(pak2);
        for (j = 0; j < 205; j++) free(owned[j]);
    }
    {
        /* 同文本同索引连发：正常加两条；读档后首条去重只加一条 */
        const char *strs4[] = {"SAME"};
        uint32_t ops3[4];
        tbuf bodies3[4];
        uint8_t *scw_same, *pak3;
        size_t ls, lp3, need = 0;
        pak_entry_in ent3[1];
        ogs2_engine *e;
        uint8_t *buf;
        memset(bodies3, 0, sizeof(bodies3));
        ops3[0] = 103; tb32(&bodies3[0], 0); tb32(&bodies3[0], 0xFFFFFFFFu);
        ops3[1] = 103; tb32(&bodies3[1], 0); tb32(&bodies3[1], 0xFFFFFFFFu);
        ops3[2] = 2;
        scw_same = make_scw(ops3, bodies3, 3, strs4, 1, &ls);
        for (i = 0; i < 3; i++) free(bodies3[i].d);
        ent3[0] = (pak_entry_in){"RBSAME", scw_same, ls};
        pak3 = make_pak(ent3, 1, &lp3);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak3, lp3) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "RBSAME") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
        buf = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_save(e, buf, need, &need) == OGS2_OK);
        CHECK(ogs2_engine_load(e, buf, need) == OGS2_OK);
        free(buf);
        ogs2_engine_tap(e, 400, 300); /* 推进恢复的 SAME */
        ogs2_engine_update(e, 16);    /* 第二条 SAME：去重不加 */
        CHECK(ogs2_engine_backlog_count(e) == 1);
        ogs2_engine_free(e);
        free(scw_same); free(pak3);
    }
    free(scw_msg); free(scw_msg2); free(scw_long); free(scw_choice);
    free(sysg012);
    free(pak);
}

/* ---------- 输入全函数对账回归（fix/input-audit） ---------- */
/* 带标签表 SCW（选择肢/ONKEY 测试用）：labels[i] 指向 ops[label_op[i]] */
static uint8_t *make_scw_lbl(const uint32_t *ops, tbuf *bodies, int count,
                             const char **strings, int nstr,
                             const char **labels, const int *label_op,
                             int nlbl, size_t *out_len)
{
    tbuf raw = {0, 0, 0};
    uint32_t offs[256], code_off, str_off, lbl_off, so = 0;
    uint8_t *file;
    int i, j;
    for (i = 0; i < count + nstr + nlbl; i++) {
        tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0);
    }
    code_off = (uint32_t)raw.len;
    for (i = 0; i < count; i++) {
        offs[i] = (uint32_t)raw.len - code_off;
        tb32(&raw, ops[i]);
        tb32(&raw, 24 + (uint32_t)bodies[i].len);
        tb32(&raw, 0); tb32(&raw, (uint32_t)i); tb32(&raw, 0); tb32(&raw, 0);
        tb(&raw, bodies[i].d, bodies[i].len);
    }
    str_off = (uint32_t)raw.len;
    for (i = 0; i < nstr; i++)
        tb(&raw, strings[i], strlen(strings[i]) + 1);
    lbl_off = (uint32_t)raw.len;
    for (i = 0; i < nlbl; i++)
        tb(&raw, labels[i], strlen(labels[i]) + 1);
    for (i = 0; i < count; i++)
        memcpy(raw.d + i * 16, &offs[i], 4);
    for (j = 0; j < nstr; j++) {
        uint32_t sl = (uint32_t)strlen(strings[j]) + 1;
        memcpy(raw.d + (count + j) * 16, &so, 4);
        memcpy(raw.d + (count + j) * 16 + 8, &sl, 4);
        so += sl;
    }
    so = 0;
    for (j = 0; j < nlbl; j++) {
        uint32_t no = so, io = offs[label_op[j]];
        memcpy(raw.d + (count + nstr + j) * 16, &no, 4);
        memcpy(raw.d + (count + nstr + j) * 16 + 4, &io, 4);
        so += (uint32_t)strlen(labels[j]) + 1;
    }
    file = (uint8_t *)calloc(1, 0xC8 + raw.len);
    memcpy(file, "SCW for GswSys", 14);
    {
        uint32_t v;
        v = 0x03000003; memcpy(file + 0x10, &v, 4);
        v = (uint32_t)raw.len;
        memcpy(file + 0x18, &v, 4);
        memcpy(file + 0x1C, &v, 4);
        v = 1; memcpy(file + 0x24, &v, 4);
        v = (uint32_t)count; memcpy(file + 0x28, &v, 4);
        v = (uint32_t)nstr; memcpy(file + 0x2C, &v, 4);
        v = (uint32_t)nlbl; memcpy(file + 0x30, &v, 4);
        v = str_off - code_off; memcpy(file + 0x34, &v, 4);
        v = lbl_off - str_off; memcpy(file + 0x38, &v, 4);
        v = 6; memcpy(file + 0x3C, &v, 4);
    }
    memcpy(file + 0xC8, raw.d, raw.len);
    free(raw.d);
    *out_len = 0xC8 + raw.len;
    return file;
}

/* 特殊 UI 状态机自查（fix/selfcheck-ui）：逐界面进-悬停-方向-
   确认/取消-互切-再进。光标语义=原版 chip cursor 初值0、
   hover 移出保留（FUN_00416110/416270/4163c0/416400）。 */
static void test_ui_state_machine(void)
{
    const char *strs[] = {"BGIMG", "ATLAS", "LABEL", "DESC", "DEF",
                          "M1", "M2", "M3", "M4", "A", "B", "LA", "LB"};
    const char *labels[] = {"LA", "LB"};
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i, k;
    uint8_t *scw_msg, *scw_menu, *scw_book, *scw_choice, *scw_onkey;
    uint8_t *scw_win;
    size_t l_msg, l_menu, l_book, l_choice, l_onkey, l_win, lbg, latlas, lpak;
    uint8_t *bg, *atlas, *pak;
    pak_entry_in entries[18];
#define UI_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
    memset(bodies, 0, sizeof(bodies));
    /* UIMSG: BTN_EN + 4 MSG */
    n = 0;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    for (i = 0; i < 4; i++) {
        ops[n] = 103; tb32(&bodies[n], (uint32_t)(5 + i));
        tb32(&bodies[n], 0xFFFFFFFFu); n++;
    }
    ops[n] = 2; n++;
    scw_msg = make_scw(ops, bodies, n, strs, 13, &l_msg);
    UI_RESET();
    /* UIMENU: 矩形命中+说明文 flags，默认说明 DEF，两 chip */
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10001000); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    ops[n] = 179; tb_arg_str(&bodies[n], 4); n++;
    for (i = 0; i < 2; i++) {
        ops[n] = 177; tb_arg_int(&bodies[n], 2);
        tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100 + i * 50);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
        tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
    }
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw_menu = make_scw(ops, bodies, n, strs, 13, &l_menu);
    UI_RESET();
    /* UIBOOK: BTN_EN + BOOK_SEL */
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 212; n++;
    ops[n] = 2; n++;
    scw_book = make_scw(ops, bodies, n, strs, 13, &l_book);
    UI_RESET();
    /* UICHOICE: BTN_EN + MSG(开窗) + 两选择肢 -> MSG */
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 9);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 11); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 10);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 12); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    { int lo[2] = {7, 7};
      scw_choice = make_scw_lbl(ops, bodies, n, strs, 13, labels, lo, 2,
                                &l_choice); }
    UI_RESET();
    /* UIONKEY: ONKEY 定时 kind1 100ms -> LA(MSG M2)；先 MSG M1 */
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 75; tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 100);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 11); n++;
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    { int lo[2] = {3, 3};
      scw_onkey = make_scw_lbl(ops, bodies, n, strs, 13, labels, lo, 2,
                               &l_onkey); }
    UI_RESET();
    /* UIWIN: MSG -> opcode150(0) 隐藏 -> MSG -> opcode150(1) -> MSG */
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 150; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 150; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 7); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_win = make_scw(ops, bodies, n, strs, 13, &l_win);
    for (i = 0; i < n; i++) free(bodies[i].d);
#undef UI_RESET
    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    atlas = make_grp_solid(1000, 700, 32, 255, 0, 255, 255, &latlas);
    memset(atlas + 40, 0, 4);
    entries[0] = (pak_entry_in){"UIMSG", scw_msg, l_msg};
    entries[1] = (pak_entry_in){"UIMENU", scw_menu, l_menu};
    entries[2] = (pak_entry_in){"UIBOOK", scw_book, l_book};
    entries[3] = (pak_entry_in){"UICHOICE", scw_choice, l_choice};
    entries[4] = (pak_entry_in){"UIONKEY", scw_onkey, l_onkey};
    entries[5] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[6] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[7] = (pak_entry_in){"SYSG500", atlas, latlas};
    entries[8] = (pak_entry_in){"SYSG100", bg, lbg};
    entries[9] = (pak_entry_in){"SYSG101", bg, lbg};
    entries[10] = (pak_entry_in){"SYSG102", atlas, latlas};
    entries[11] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[12] = (pak_entry_in){"SYSG301", atlas, latlas};
    entries[13] = (pak_entry_in){"SYSG610", bg, lbg};
    entries[14] = (pak_entry_in){"SYSG600", atlas, latlas};
    entries[15] = (pak_entry_in){"SYSG400", bg, lbg};
    entries[16] = (pak_entry_in){"SYSG103", atlas, latlas};
    entries[17] = (pak_entry_in){"UIWIN", scw_win, l_win};
    pak = make_pak(entries, 18, &lpak);

    /* TITLE_A/B + SYSG500 互切/光标保留/存后停留/滑杆门控 */
    {
        ogs2_engine *e = ogs2_engine_new();
        int vol0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_save_write_cb(e, test_save_write);
        ogs2_engine_set_save_cb(e, test_save_info, test_save_load,
                                test_save_write);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UIMSG") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_command(e, 1) == 1);       /* 进存档 */
        settle_sys(e);
        CHECK(ogs2_engine_title_active(e) == 1);
        CHECK(ogs2_engine_command(e, 1) == 0);       /* 同画面挡 */
        settle_sys(e);
        ogs2_engine_hover(e, 732, 210);              /* 页签1 hover（当前页0不在chip集） */
        ogs2_engine_hover(e, 400, 60);               /* 移出保留 cursor */
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);   /* 下->页签2 */
        CHECK(ogs2_engine_cursor_confirm(e) == 1);   /* 切页2 */
        CHECK(ogs2_engine_command(e, 3) == 1);       /* 互切设置 */
        settle_sys(e);
        CHECK(ogs2_engine_title_active(e) == 2);
        CHECK(ogs2_engine_command(e, 3) == 0);
        settle_sys(e);
        /* 滑杆拖动中开确认框：press 不重开、hover 不改值 */
        ogs2_engine_press(e, 465, 125);
        vol0 = ogs2_engine_settings(e)->volume;
        CHECK(ogs2_engine_command(e, 4) == 1);       /* 回标题确认 */
        settle_sys(e);
        CHECK(ogs2_engine_confirm_active(e) == 1);
        ogs2_engine_press(e, 586, 125);              /* 确认框下 press */
        ogs2_engine_hover(e, 586, 125);
        CHECK(ogs2_engine_settings(e)->volume == vol0);
        /* 确认光标：hover 否->移出->下环绕是->上回否，右键=否回设置 */
        ogs2_engine_hover(e, 453, 303);
        ogs2_engine_hover(e, 400, 60);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);   /* 否下->是 */
        CHECK(ogs2_engine_cursor_move(e, -1) == 1);  /* 是上->否 */
        ogs2_engine_cancel(e, 400, 300);
        CHECK(ogs2_engine_confirm_active(e) == 0);
        CHECK(ogs2_engine_title_active(e) == 2);     /* 返回上一画面 */
        settle_sys(e);
        CHECK(ogs2_engine_command(e, 11) == 1);      /* 退出确认互切 */
        settle_sys(e);
        CHECK(ogs2_engine_confirm_active(e) == 2);
        CHECK(ogs2_engine_command(e, 11) == 0);      /* 同框挡 */
        settle_sys(e);
        CHECK(ogs2_engine_command(e, 1) == 1);       /* 确认框切存档 */
        settle_sys(e);
        CHECK(ogs2_engine_confirm_active(e) == 0);
        CHECK(ogs2_engine_title_active(e) == 1);
        /* 空槽存 -> 停留：右键/方向/hover 无效，点按退出 */
        test_write_count = 0;
        ogs2_engine_tap(e, 200, 165);                /* 页2槽40 空槽存 */
        CHECK(test_write_count == 1);
        ogs2_engine_cancel(e, 400, 300);
        CHECK(ogs2_engine_title_active(e) == 1);     /* 停留右键无效 */
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        ogs2_engine_hover(e, 660, 515);
        ogs2_engine_tap(e, 400, 300);                /* 点按退出停留 */
        CHECK(ogs2_engine_title_active(e) == 0);
        settle_sys(e);
        CHECK(ogs2_engine_msg_active(e));
        CHECK(ogs2_engine_command(e, 1) == 1);
        settle_sys(e);
        ogs2_engine_tap(e, 200, 165);
        CHECK(test_write_count == 2);
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(ogs2_engine_title_active(e) == 0);
        settle_sys(e);
        /* 再进读档：确认槽方向/取消只关框/返回退出 */
        CHECK(ogs2_engine_command(e, 2) == 1);
        settle_sys(e);
        ogs2_engine_tap(e, 730, 140);                /* 页码保留2,切回页0 */
        ogs2_engine_tap(e, 200, 165);                /* 槽0 有档->确认框 */
        CHECK(ogs2_engine_cursor_move(e, -1) == 1);  /* cursor是上->否 */
        CHECK(ogs2_engine_cursor_confirm(e) == 1);   /* 否只关框 */
        CHECK(ogs2_engine_title_active(e) == 1);
        CHECK(ogs2_engine_cursor_confirm(e) == 0);
        ogs2_engine_tap(e, 200, 165);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(ogs2_engine_title_active(e) == 1);
        ogs2_engine_tap(e, 200, 165);
        ogs2_engine_hover(e, 346, 303);
        ogs2_engine_cancel(e, 400, 300);
        CHECK(ogs2_engine_cursor_confirm(e) == 0);
        ogs2_engine_cancel(e, 400, 300);
        CHECK(ogs2_engine_title_active(e) == 0);
        ogs2_engine_free(e);
    }
    /* backlog 箭头可滚才亮/方向不移下层/选择中窗口按钮与回想 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UIMSG") == OGS2_OK);
        ogs2_engine_update(e, 16);
        for (k = 0; k < 3; k++) {
            ogs2_engine_tap(e, 400, 300);
            ogs2_engine_update(e, 16);
        }
        CHECK(ogs2_engine_backlog_count(e) == 4);
        CHECK(ogs2_engine_command(e, 5) == 1);
        CHECK(ogs2_engine_backlog_active(e));
        ogs2_engine_hover(e, 767, 360);              /* 下箭头最新处不亮 */
        CHECK(ogs2_engine_backlog_hover(e) == -1);
        ogs2_engine_hover(e, 767, 85);               /* 上箭头可向旧 */
        CHECK(ogs2_engine_backlog_hover(e) == -1);   /* getter 只报条目 */
        ogs2_engine_tap(e, 767, 85);                 /* 向旧一页 */
        ogs2_engine_hover(e, 767, 85);               /* 已最旧不亮 */
        ogs2_engine_hover(e, 767, 360);              /* 下箭头可向新 */
        CHECK(ogs2_engine_cursor_move(e, 1) == 0);   /* 不移下层光标 */
        ogs2_engine_wheel(e, 1, 400, 300);           /* 向新回最新 */
        CHECK(ogs2_engine_backlog_active(e));
        ogs2_engine_cancel(e, 400, 300);
        CHECK(!ogs2_engine_backlog_active(e));
        /* 隐藏中 auto/skip/backlog 门控，恢复后可用 */
        CHECK(ogs2_engine_command(e, 6) == 1);
        CHECK(ogs2_engine_window_hidden(e));
        CHECK(ogs2_engine_command(e, 8) == 0);
        CHECK(ogs2_engine_command(e, 9) == 0);
        CHECK(ogs2_engine_command(e, 5) == 0);
        CHECK(ogs2_engine_command(e, 6) == 1);
        CHECK(!ogs2_engine_window_hidden(e));
        ogs2_engine_free(e);
    }
    /* 冷门UI：滑杆按住加速/方向chip集/窗口淡变/opcode150 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UIMSG") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_command(e, 3) == 1);      /* 设置 */
        settle_sys(e);
        /* 主音量+ 按住：步长1x4帧后2（v204->205 press,208,210） */
        ogs2_engine_press(e, 619, 125);
        for (k = 0; k < 3; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_settings(e)->volume == 81); /* v208 */
        ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_settings(e)->volume == 82); /* v210 步长2 */
        ogs2_engine_release(e);
        ogs2_engine_tap(e, 619, 125);               /* press 后 tap 吞 */
        CHECK(ogs2_engine_settings(e)->volume == 82);
        /* 轨道按住左步进减，松手无预览（值变化可测） */
        ogs2_engine_press(e, 400, 125);
        CHECK(ogs2_engine_settings(e)->volume == 81); /* v209 */
        ogs2_engine_release(e);
        /* 已选侧（全屏左）不在 chip 集：hover 不命中，cursor 保留；
           未选侧（窗口右）命中后下移=单选A首未选 */
        ogs2_engine_hover(e, 410, 260);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        ogs2_engine_hover(e, 536, 260);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        CHECK(ogs2_engine_cursor_confirm(e) == 1);  /* 单选A 值3 */
        ogs2_engine_cancel(e, 400, 300);            /* 丢弃暂存退出 */
        CHECK(ogs2_engine_title_active(e) == 0);
        settle_sys(e);
        /* 窗口淡出/淡入：隐藏态立即置位，淡变中点按反向恢复 */
        CHECK(ogs2_engine_msg_visible(e));
        CHECK(ogs2_engine_command(e, 6) == 1);      /* 隐藏淡出 */
        CHECK(ogs2_engine_window_hidden(e));
        for (k = 0; k < 4; k++) ogs2_engine_update(e, 20);
        ogs2_engine_tap(e, 400, 300);               /* 淡出中反向 */
        CHECK(!ogs2_engine_window_hidden(e));
        for (k = 0; k < 8; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_msg_visible(e));
        CHECK(ogs2_engine_command(e, 6) == 1);
        for (k = 0; k < 8; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_window_hidden(e));
        ogs2_engine_tap(e, 400, 300);               /* 恢复淡入 */
        for (k = 0; k < 8; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_msg_visible(e));
        ogs2_engine_free(e);
    }
    {
        /* opcode150 窗口显隐阻塞 VM 至淡变完成 */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UIWIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        ogs2_engine_tap(e, 400, 300);               /* 推进到150(0) */
        ogs2_engine_update(e, 16);
        CHECK(!ogs2_engine_msg_active(e));          /* 淡出阻塞 */
        for (k = 0; k < 8; k++) ogs2_engine_update(e, 20);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));           /* M2 到达 */
        ogs2_engine_tap(e, 400, 300);               /* 150(1) 淡入 */
        ogs2_engine_update(e, 16);
        for (k = 0; k < 8; k++) ogs2_engine_update(e, 20);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));           /* M3 到达 */
        ogs2_engine_free(e);
    }
    /* 选择中：窗口按钮 auto/backlog 叠加退出恢复；方向光标保留 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UICHOICE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        ogs2_engine_tap(e, 400, 300);                /* 推进 MSG 到选择 */
        ogs2_engine_update(e, 16);
        for (k = 0; k < 50; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_choice_count(e) == 2);
        ogs2_engine_tap(e, 758, 496);                /* 窗口按钮1 AUTO */
        CHECK(ogs2_engine_auto_mode(e) == 1);
        CHECK(ogs2_engine_choice_count(e) == 2);     /* 选择保留 */
        ogs2_engine_tap(e, 758, 496);
        CHECK(ogs2_engine_auto_mode(e) == 0);
        CHECK(ogs2_engine_command(e, 9) == 1);       /* 选择中 skip 开 */
        CHECK(ogs2_engine_skip_mode(e) == 1);
        CHECK(ogs2_engine_command(e, 8) == 0);       /* skip 中 auto 挡 */
        CHECK(ogs2_engine_command(e, 9) == 1);
        ogs2_engine_hover(e, 400, 314);              /* 肢1 hover */
        CHECK(ogs2_engine_choice_hover(e) == 1);
        ogs2_engine_hover(e, 400, 60);               /* 移出清 hover */
        CHECK(ogs2_engine_choice_hover(e) == -1);
        ogs2_engine_choice_move(e, 1);               /* hover 不写 cursor
            （410ac0 type1）：cursor 初值0 下->1 */
        CHECK(ogs2_engine_choice_hover(e) == 1);
        ogs2_engine_free(e);
    }
    /* BOOK->鉴赏互切恢复；鉴赏 btn4 区不退出、F7 不 toggle、光标保留 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "UIBOOK") == OGS2_OK);
        ogs2_engine_update(e, 16);
        for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_book_active(e));
        ogs2_engine_hover(e, 398, 114);              /* 书0 hover */
        CHECK(ogs2_engine_book_hover(e) == 0);
        ogs2_engine_hover(e, 400, 20);               /* 移出保留 cursor */
        ogs2_engine_cursor_move(e, 1);               /* cursor0下->书1 */
        CHECK(ogs2_engine_book_hover(e) == 1);
        CHECK(ogs2_engine_command(e, 10) == 1);      /* BOOK 进鉴赏 */
        CHECK(ogs2_engine_sysg400_active(e));
        for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_command(e, 10) == 0);      /* F7 不 toggle */
        ogs2_engine_tap(e, 400, 500);                /* 图块/空白不退出 */
        CHECK(ogs2_engine_sysg400_active(e));
        ogs2_engine_cursor_move(e, 1);               /* cursor退出下->首解锁/退出 */
        ogs2_engine_cancel(e, 400, 300);             /* 右键退出回 BOOK */
        CHECK(!ogs2_engine_sysg400_active(e));
        CHECK(ogs2_engine_book_active(e));
        for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_book_hover(e) == 1);       /* BOOK 状态保留 */
        ogs2_engine_cancel(e, 400, 300);             /* BOOK 右键无效 */
        CHECK(ogs2_engine_book_active(e));
        CHECK(ogs2_engine_cursor_confirm(e) == 1);   /* 选中书1 */
        CHECK(!ogs2_engine_book_active(e));
        ogs2_engine_free(e);
    }
    /* 菜单说明文：默认->hover chip->移出清空不回默认；方向保留 */
    {
        ogs2_engine *e = ogs2_engine_new();
        const uint8_t *desc;
        size_t desc_len = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "UIMENU") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_menu_active(e));
        desc = ogs2_engine_menu_desc(e, &desc_len);
        CHECK(desc != NULL && desc_len == 3);        /* DEF */
        ogs2_engine_hover(e, 140, 165);              /* chip1 */
        CHECK(ogs2_engine_menu_hover(e) == 1);
        desc = ogs2_engine_menu_desc(e, &desc_len);
        CHECK(desc != NULL && desc_len == 4);        /* DESC */
        ogs2_engine_hover(e, 400, 60);               /* 移出清空 */
        CHECK(ogs2_engine_menu_hover(e) == -1);
        desc = ogs2_engine_menu_desc(e, &desc_len);
        CHECK(desc == NULL);                         /* 不回默认 */
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);   /* cursor1下->0 */
        CHECK(ogs2_engine_menu_hover(e) == 0);
        desc = ogs2_engine_menu_desc(e, &desc_len);
        CHECK(desc != NULL && desc_len == 4);
        ogs2_engine_cancel(e, 400, 300);             /* flags bit0 未置无效 */
        CHECK(ogs2_engine_menu_active(e));
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(!ogs2_engine_menu_active(e));
        ogs2_engine_free(e);
    }
    /* ONKEY 定时在系统画面冻结，关闭后触发 */
    {
        ogs2_engine *e = ogs2_engine_new();
        const uint8_t *txt;
        size_t txt_len = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "UIONKEY") == OGS2_OK);
        ogs2_engine_update(e, 16);
        txt = ogs2_engine_msg_text(e, &txt_len);
        CHECK(txt != NULL && txt_len == 2 && txt[1] == '1'); /* M1 */
        CHECK(ogs2_engine_command(e, 3) == 1);       /* 进设置冻结 */
        settle_sys(e);
        ogs2_engine_update(e, 500);                  /* 超时不触发 */
        CHECK(ogs2_engine_title_active(e) == 2);
        ogs2_engine_tap(e, 400, 300);                /* 系统画面点按不触发 */
        CHECK(ogs2_engine_title_active(e) == 2);
        ogs2_engine_cancel(e, 400, 300);             /* 关闭后触发跳 LA */
        ogs2_engine_update(e, 16);
        txt = ogs2_engine_msg_text(e, &txt_len);
        CHECK(txt != NULL && txt_len == 2 && txt[1] == '2'); /* M2 */
        ogs2_engine_free(e);
    }
    free(scw_msg); free(scw_menu); free(scw_book);
    free(scw_choice); free(scw_onkey); free(scw_win);
    free(bg); free(atlas); free(pak);
}

static void test_input_audit(void)
{
    const char *strs[] = {"BGIMG", "ATLAS", "LABEL", "DESC", "HELLO",
                          "A", "B", "LA", "LB", "M1", "M2", "M3"};
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i, k;
    uint8_t *scw_menu, *scw_msgs, *scw_choice, *scw_book, *scw_tb;
    size_t l_menu, l_msgs, l_choice, l_book, l_tb, lbg, latlas, lpak, lsys;
    uint8_t *bg, *atlas, *pak, *syspak;
    pak_entry_in entries[10], sys_entries[6];

    /* 三 chip 菜单（矩形命中 flags） */
    memset(bodies, 0, sizeof(bodies));
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    for (i = 0; i < 3; i++) {
        ops[n] = 177; tb_arg_int(&bodies[n], 2);
        tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100 + i * 50);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
        tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
    }
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw_menu = make_scw(ops, bodies, n, strs, 12, &l_menu);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* BTN_EN + 三条 MSG（backlog/快存/确认框） */
    n = 0;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    for (i = 0; i < 3; i++) {
        ops[n] = 103; tb32(&bodies[n], (uint32_t)(9 + i));
        tb32(&bodies[n], 0xFFFFFFFFu); n++;
    }
    ops[n] = 2; n++;
    scw_msgs = make_scw(ops, bodies, n, strs, 12, &l_msgs);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* BTN_EN + 选择肢，选后 MSG */
    n = 0;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 146; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 5);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 7); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 6);
    tb32(&bodies[n], 1); tb_node(&bodies[n], 32, 8); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    { /* make_scw 无标签表：手工拼带 LA/LB 标签的 SCW（指向 MSG） */
        tbuf raw = {0, 0, 0};
        uint32_t offs[16], code_off, str_off, lbl_off;
        int j;
        for (j = 0; j < n + 12 + 2; j++) {
            tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0); tb32(&raw, 0);
        }
        code_off = (uint32_t)raw.len;
        for (j = 0; j < n; j++) {
            offs[j] = (uint32_t)raw.len - code_off;
            tb32(&raw, ops[j]);
            tb32(&raw, 24 + (uint32_t)bodies[j].len);
            tb32(&raw, 0); tb32(&raw, (uint32_t)j);
            tb32(&raw, 0); tb32(&raw, 0);
            tb(&raw, bodies[j].d, bodies[j].len);
        }
        str_off = (uint32_t)raw.len;
        for (j = 0; j < 12; j++)
            tb(&raw, strs[j], strlen(strs[j]) + 1);
        lbl_off = (uint32_t)raw.len;
        tb(&raw, "LA", 3); tb(&raw, "LB", 3);
        for (j = 0; j < n; j++)
            memcpy(raw.d + j * 16, &offs[j], 4);
        {
            uint32_t so = 0;
            for (j = 0; j < 12; j++) {
                uint32_t sl = (uint32_t)strlen(strs[j]) + 1;
                memcpy(raw.d + (n + j) * 16, &so, 4);
                memcpy(raw.d + (n + j) * 16 + 8, &sl, 4);
                so += sl;
            }
        }
        for (j = 0; j < 2; j++) {
            uint32_t no = (uint32_t)(j * 3), io = offs[n - 2];
            memcpy(raw.d + (n + 12 + j) * 16, &no, 4);
            memcpy(raw.d + (n + 12 + j) * 16 + 4, &io, 4);
        }
        scw_choice = (uint8_t *)calloc(1, 0xC8 + raw.len);
        memcpy(scw_choice, "SCW for GswSys", 14);
        {
            uint32_t v;
            v = 0x03000003; memcpy(scw_choice + 0x10, &v, 4);
            v = (uint32_t)raw.len;
            memcpy(scw_choice + 0x18, &v, 4);
            memcpy(scw_choice + 0x1C, &v, 4);
            v = 1; memcpy(scw_choice + 0x24, &v, 4);
            v = (uint32_t)n; memcpy(scw_choice + 0x28, &v, 4);
            v = 12; memcpy(scw_choice + 0x2C, &v, 4);
            v = 2; memcpy(scw_choice + 0x30, &v, 4);
            v = str_off - code_off; memcpy(scw_choice + 0x34, &v, 4);
            v = lbl_off - str_off; memcpy(scw_choice + 0x38, &v, 4);
            v = 6; memcpy(scw_choice + 0x3C, &v, 4);
        }
        memcpy(scw_choice + 0xC8, raw.d, raw.len);
        l_choice = 0xC8 + raw.len;
        free(raw.d);
    }
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    n = 0; ops[n] = 212; n++; ops[n] = 2; n++;
    scw_book = make_scw(ops, bodies, n, strs, 12, &l_book);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; ops[n] = 210; n++; ops[n] = 2; n++;
    scw_tb = make_scw(ops, bodies, n, strs, 12, &l_tb);
    for (i = 0; i < n; i++) free(bodies[i].d);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    memset(atlas + 40, 0, 4);
    entries[0] = (pak_entry_in){"IMENU", scw_menu, l_menu};
    entries[1] = (pak_entry_in){"IMSGS", scw_msgs, l_msgs};
    entries[2] = (pak_entry_in){"ICHOICE", scw_choice, l_choice};
    entries[3] = (pak_entry_in){"IBOOK", scw_book, l_book};
    entries[4] = (pak_entry_in){"ITB", scw_tb, l_tb};
    entries[5] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[6] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[7] = (pak_entry_in){"SYSG500", atlas, latlas};
    entries[8] = (pak_entry_in){"SYSG100", bg, lbg};
    entries[9] = (pak_entry_in){"SYSG101", bg, lbg};
    pak = make_pak(entries, 10, &lpak);
    sys_entries[0] = (pak_entry_in){"SYSG300", bg, lbg};
    sys_entries[1] = (pak_entry_in){"SYSG301", atlas, latlas};
    sys_entries[2] = (pak_entry_in){"SYSG610", bg, lbg};
    sys_entries[3] = (pak_entry_in){"SYSG600", atlas, latlas};
    sys_entries[4] = (pak_entry_in){"SYSG002", atlas, latlas};
    sys_entries[5] = (pak_entry_in){"SYSG102", atlas, latlas};
    syspak = make_pak(sys_entries, 6, &lsys);

    /* 菜单滚轮上=prev 不进 backlog；下=next 不选中；确认只选 hover */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "IMENU") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_menu_active(e));
        CHECK(ogs2_engine_menu_hover(e) == -1);
        CHECK(ogs2_engine_cursor_confirm(e) == 0); /* 无 hover 不选 */
        ogs2_engine_wheel(e, -1, 400, 300);        /* 上=prev 环绕末项 */
        CHECK(!ogs2_engine_backlog_active(e));
        CHECK(ogs2_engine_menu_hover(e) == 2);
        ogs2_engine_wheel(e, 1, 400, 300);         /* 下=next 环绕首项 */
        CHECK(ogs2_engine_menu_hover(e) == 0);
        CHECK(ogs2_engine_menu_active(e));         /* 未选中 */
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        CHECK(ogs2_engine_menu_hover(e) == 1);
        ogs2_engine_hover(e, 10, 10);              /* 移出清 hover */
        CHECK(ogs2_engine_menu_hover(e) == -1);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1); /* cursor 保留->2 */
        CHECK(ogs2_engine_menu_hover(e) == 2);
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(!ogs2_engine_menu_active(e));
        ogs2_engine_free(e);
    }
    /* 正文滚轮上进 backlog（>=2 条）、滚轮下逐条向新不退出；
       确认框滚轮切换是/否；快存槽103；Ctrl 按住挡快存命令 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_save_write_cb(e, test_save_write);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "IMSGS") == OGS2_OK);
        ogs2_engine_update(e, 16);
        ogs2_engine_wheel(e, -1, 400, 300); /* 仅1条不进 */
        CHECK(!ogs2_engine_backlog_active(e));
        ogs2_engine_tap(e, 400, 300);
        ogs2_engine_update(e, 16);
        ogs2_engine_tap(e, 400, 300);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 3);
        ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_backlog_active(e));
        ogs2_engine_wheel(e, 1, 400, 300);
        CHECK(ogs2_engine_backlog_active(e)); /* 最新不退出 */
        ogs2_engine_cancel(e, 400, 300);
        CHECK(!ogs2_engine_backlog_active(e));
        test_write_count = 0; test_write_slot = -1;
        CHECK(ogs2_engine_command(e, 13) == 1); /* S 快存 */
        CHECK(test_write_count == 1 && test_write_slot == 103);
        ogs2_engine_set_ctrl_skip(e, 1);
        CHECK(ogs2_engine_command(e, 13) == 0); /* Ctrl 挡 flags 谓词 */
        ogs2_engine_set_ctrl_skip(e, 0);
        CHECK(ogs2_engine_command(e, 4) == 1);  /* 回标题确认 */
        settle_sys(e);
        CHECK(ogs2_engine_cursor_confirm(e) == 0); /* 无 hover 不选 */
        ogs2_engine_wheel(e, 1, 400, 300);      /* 光标下->否 */
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(ogs2_engine_confirm_active(e) == 0);
        CHECK(ogs2_engine_msg_active(e));       /* 否保留正文 */
        ogs2_engine_free(e);
    }
    /* 上一选择肢：选中后推进，再 Ctrl+R 回到选择 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "ICHOICE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_choice_count(e) == 2);
        CHECK(ogs2_engine_command(e, 12) == 0); /* 未选中无快照 */
        for (k = 0; k < 50; k++) ogs2_engine_update(e, 20);
        ogs2_engine_choice_move(e, 1);
        CHECK(ogs2_engine_choice_confirm(e) == 1);
        for (k = 0; k < 100 && ogs2_engine_choice_count(e) > 0; k++)
            ogs2_engine_update(e, 20);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        CHECK(ogs2_engine_command(e, 12) == 1); /* Ctrl+R */
        CHECK(ogs2_engine_choice_count(e) == 2);
        CHECK(ogs2_engine_choice_hover(e) == -1);
        ogs2_engine_free(e);
    }
    /* BOOK 滚轮移光标、release 不清 hover、确认选中 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "IBOOK") == OGS2_OK);
        ogs2_engine_update(e, 16);
        for (k = 0; k < 60; k++) ogs2_engine_update(e, 20);
        CHECK(ogs2_engine_book_active(e));
        ogs2_engine_wheel(e, 1, 400, 300);
        CHECK(ogs2_engine_book_hover(e) == 1); /* cursor初值0,下->1 */
        ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_book_hover(e) == 0);
        ogs2_engine_wheel(e, -1, 400, 300);
        CHECK(ogs2_engine_book_hover(e) == 5); /* 上环绕末书 */
        ogs2_engine_release(e);
        CHECK(ogs2_engine_book_hover(e) == 5); /* 抬手不清 hover */
        CHECK(ogs2_engine_cursor_confirm(e) == 1);
        CHECK(!ogs2_engine_book_active(e));
        ogs2_engine_free(e);
    }
    /* TITLE_B 滚轮移控件光标；隐藏+系统画面时 cancel 先关系统画面 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, syspak, lsys) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "ITB") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_title_active(e) == 2);
        settle_sys(e);
        CHECK(ogs2_engine_cursor_move(e, 1) == 1);
        CHECK(ogs2_engine_cursor_confirm(e) == 1); /* cursor初值首控件,下->次控件暂存 */
        ogs2_engine_cancel(e, 400, 300);           /* 丢弃暂存退出 */
        CHECK(ogs2_engine_title_active(e) == 0);
        ogs2_engine_free(e);
    }
    free(scw_menu); free(scw_msgs); free(scw_choice);
    free(scw_book); free(scw_tb);
    free(bg); free(atlas); free(pak); free(syspak);
}

/* logo 根因回归：System.sav 读入成功后清 G[70..79]（原版 exe
   初始化行为），G[100] 首运行标志保留；读入后 update 不连写。
   orig 与 legacy(OGS2SYS1) 两条读入路径都断言。 */
static void test_logo_system_load(void)
{
    int i;
    /* legacy 路径 */
    {
        size_t size = 8 + 18 * 4 + 5000 * 4;
        uint8_t *buf = (uint8_t *)calloc(1, size);
        ogs2_engine *e = ogs2_engine_new();
        size_t sys_size = 0;
        uint8_t *sys;
        memcpy(buf, "OGS2SYS1", 8);
        for (i = 70; i <= 79; i++)
            buf[8 + 18 * 4 + i * 4] = (uint8_t)(i - 69); /* G70..79 非零 */
        buf[8 + 18 * 4 + 100 * 4] = 1;                   /* G100=1 */
        ogs2_engine_set_system_write_cb(e, test_system_write);
        test_sys_write_count = 0;
        CHECK(ogs2_engine_system_load(e, buf, size) == OGS2_OK);
        free(buf);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sys_size) == OGS2_OK);
        sys = (uint8_t *)malloc(sys_size);
        CHECK(ogs2_engine_system_save(e, sys, sys_size, &sys_size) == OGS2_OK);
        for (i = 70; i <= 79; i++)
            CHECK(sys_g_get(sys, sys_size, i) == 0);
        CHECK(sys_g_get(sys, sys_size, 100) == 1);
        for (i = 0; i < 10; i++)
            ogs2_engine_update(e, 16);
        CHECK(test_sys_write_count == 0); /* 读入后不连写 */
        ogs2_engine_free(e);

        /* orig 路径：把 G70/71/79 写回非零再读入，仍清零 */
        {
            size_t nsize = 0;
            uint8_t *nsys = sys_g_set(sys, sys_size, 70, 1, &nsize);
            CHECK(nsys != NULL);
            free(sys); sys = nsys; sys_size = nsize;
            nsys = sys_g_set(sys, sys_size, 79, 9, &nsize);
            CHECK(nsys != NULL);
            free(sys); sys = nsys; sys_size = nsize;
        }
        e = ogs2_engine_new();
        ogs2_engine_set_system_write_cb(e, test_system_write);
        test_sys_write_count = 0;
        CHECK(ogs2_engine_system_load(e, sys, sys_size) == OGS2_OK);
        free(sys);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sys_size) == OGS2_OK);
        sys = (uint8_t *)malloc(sys_size);
        CHECK(ogs2_engine_system_save(e, sys, sys_size, &sys_size) == OGS2_OK);
        CHECK(sys_g_get(sys, sys_size, 70) == 0);
        CHECK(sys_g_get(sys, sys_size, 79) == 0);
        CHECK(sys_g_get(sys, sys_size, 100) == 1);
        free(sys);
        for (i = 0; i < 10; i++)
            ogs2_engine_update(e, 16);
        CHECK(test_sys_write_count == 0);
        ogs2_engine_free(e);
    }
}


/* 二次路径断言：二次冷启动/回标题再进/读档后/系统互切。
   漏清零回归（G51-55/G60/G50 条件清/cfg13/15/btn/G500/
   TITLE 帧 backlog/MENU hover/BOOK 与 SYSG400 chip）。 */
static void test_secondary_paths(void)
{
    const char *strs[] = {"BGIMG", "ATLAS", "LABEL", "DESC", "HELLO",
                          "WORLD"};
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i;
    uint8_t *scw_title, *scw_main, *scw_menu, *scw_book, *scw_sysg;
    size_t lt, lmain, lmenu, lbook, lsysg;
    uint8_t *bg, *atlas, *idximg;
    size_t lbg, latlas, lidx;
    uint8_t *pak;
    size_t lpak;
    pak_entry_in entries[17];

    memset(bodies, 0, sizeof(bodies));
    /* TITLE: MSG */
    n = 0;
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_title = make_scw(ops, bodies, n, strs, 6, &lt);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* MAIN: BTN_EN + MSG + MSG */
    n = 0;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 103; tb32(&bodies[n], 5); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_main = make_scw(ops, bodies, n, strs, 6, &lmain);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* MENU: INIT/BG/BG图集/BTN x2/FREE/RUN */
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    for (i = 0; i < 2; i++) {
        ops[n] = 177; tb_arg_int(&bodies[n], 2);
        tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100 + i * 60);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
        tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
        tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
        tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
    }
    ops[n] = 173; n++; /* MENU_FREE */
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++; /* MENU_RUN */
    ops[n] = 2; n++;
    scw_menu = make_scw(ops, bodies, n, strs, 6, &lmenu);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* BOOK: MENU 定义后 BOOK_SEL（不清 chip_count） */
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
    ops[n] = 212; n++; /* BOOK_SEL */
    ops[n] = 2; n++;
    scw_book = make_scw(ops, bodies, n, strs, 6, &lbook);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* SYSG: chip 定义 + BTN_EN + MSG（鉴赏入口清 chip） */
    n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 2); tb_arg_str(&bodies[n], 3); n++;
    ops[n] = 173; n++;
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_sysg = make_scw(ops, bodies, n, strs, 6, &lsysg);
    for (i = 0; i < n; i++) free(bodies[i].d);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    idximg = make_grp_solid(800, 600, 8, 255, 255, 255, 255, &lidx);
    entries[0] = (pak_entry_in){"TITLE", scw_title, lt};
    entries[1] = (pak_entry_in){"MAIN", scw_main, lmain};
    entries[2] = (pak_entry_in){"MENU", scw_menu, lmenu};
    entries[3] = (pak_entry_in){"BOOK", scw_book, lbook};
    entries[4] = (pak_entry_in){"SYSG", scw_sysg, lsysg};
    entries[5] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[6] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[7] = (pak_entry_in){"SYSG100", bg, lbg};
    entries[8] = (pak_entry_in){"SYSG101", bg, lbg};
    entries[9] = (pak_entry_in){"SYSG102", atlas, latlas};
    entries[10] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[11] = (pak_entry_in){"SYSG301", atlas, latlas};
    entries[12] = (pak_entry_in){"SYSG500", atlas, latlas};
    entries[13] = (pak_entry_in){"SYSG610", bg, lbg};
    entries[14] = (pak_entry_in){"SYSG600", atlas, latlas};
    entries[15] = (pak_entry_in){"SYSG400", bg, lbg};
    entries[16] = (pak_entry_in){"SYSG103", atlas, latlas};
    pak = make_pak(entries, 17, &lpak);

    /* 无文件冷启动：switches[0]=0、G60=1、G51-55 本地时间范围 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t sz = 0;
        uint8_t *sys;
        CHECK(ogs2_engine_settings(e)->switches[0] == 0);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys_g_get(sys, sz, 60) == 1);
        CHECK(sys_g_get(sys, sz, 51) >= 1 && sys_g_get(sys, sz, 51) <= 12);
        CHECK(sys_g_get(sys, sz, 52) >= 1 && sys_g_get(sys, sz, 52) <= 31);
        CHECK(sys_g_get(sys, sz, 53) >= 0 && sys_g_get(sys, sz, 53) <= 23);
        CHECK(sys_g_get(sys, sz, 54) >= 0 && sys_g_get(sys, sz, 54) <= 59);
        CHECK(sys_g_get(sys, sz, 55) >= 0 && sys_g_get(sys, sz, 55) <= 6);
        free(sys);
        ogs2_engine_free(e);
    }
    /* 二次冷启动：读 System 后 G51 重写、G60 取文件、G50 不误清、
       cfg13/15 回标题清 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t sz = 0, nsz = 0;
        uint8_t *sys, *nsys;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        nsys = sys_g_set(sys, sz, 51, 99, &nsz); free(sys); sys = nsys; sz = nsz;
        nsys = sys_g_set(sys, sz, 60, 7, &nsz); free(sys); sys = nsys; sz = nsz;
        nsys = sys_g_set(sys, sz, 50, 0xFFFF, &nsz); free(sys); sys = nsys; sz = nsz;
        sys[0x10 + 13] = 1; sys[0x10 + 15] = 1;
        ogs2_engine_free(e);
        e = ogs2_engine_new(); /* 二次冷启动 */
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_system_load(e, sys, sz) == OGS2_OK);
        free(sys);
        CHECK(ogs2_engine_start_script(e, "TITLE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys_g_get(sys, sz, 51) >= 1 && sys_g_get(sys, sz, 51) <= 12);
        CHECK(sys_g_get(sys, sz, 60) == 7);
        CHECK(sys_g_get(sys, sz, 50) == 0xFFFF); /* 冷启动不误清 */
        CHECK(sys[0x10 + 13] == 0 && sys[0x10 + 15] == 0);
        free(sys);
        ogs2_engine_free(e);
    }
    /* 回标题再进：确认路径清 btn/backlog，TITLE 再进 MSG */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_command(e, 4) == 1);
        settle_sys(e);
        ogs2_engine_tap(e, 346, 303); /* 是：回标题 */
        CHECK(strcmp(ogs2_engine_script_name(e), "TITLE") == 0);
        CHECK(ogs2_engine_backlog_count(e) == 0);
        CHECK(ogs2_engine_command(e, 1) == 0); /* btn_enabled 已清 */
        settle_sys(e);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e)); /* 再进 TITLE 正常推进 */
        ogs2_engine_free(e);
    }
    /* 读档后：G500=0、btn 清、G50 条件清（skip 开时清低位组）；
       TITLE 帧存档 backlog 清 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t sz = 0, written = 0;
        uint8_t *save, *sys;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_save(e, NULL, 0, &sz) == OGS2_OK);
        save = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_save(e, save, sz, &written) == OGS2_OK);
        ogs2_engine_toggle_skip(e);
        CHECK(ogs2_engine_skip_mode(e) == 1);
        CHECK(ogs2_engine_load(e, save, written) == OGS2_OK);
        CHECK(ogs2_engine_skip_mode(e) == 0);
        CHECK(ogs2_engine_command(e, 1) == 0); /* btn 读档清 */
        settle_sys(e);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys_g_get(sys, sz, 500) == 0);
        CHECK((sys_g_get(sys, sz, 50) & 0xF00F) == 0);
        free(sys);
        free(save);
        ogs2_engine_free(e);

        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "TITLE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_save(e, NULL, 0, &sz) == OGS2_OK);
        save = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_save(e, save, sz, &written) == OGS2_OK);
        CHECK(ogs2_engine_load(e, save, written) == OGS2_OK);
        CHECK(ogs2_engine_backlog_count(e) == 0); /* TITLE 帧清 */
        free(save);
        ogs2_engine_free(e);
    }
    /* 系统互切：设置暂存 -> 确认框 -> 否重进设置（暂存重置）；
       设置 -> 读档画面互切 */
    {
        ogs2_engine *e = ogs2_engine_new();
        ogs2_settings *st;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        st = ogs2_engine_settings(e);
        CHECK(ogs2_engine_command(e, 3) == 1);
        settle_sys(e);
        CHECK(ogs2_engine_title_active(e) == 2);
        ogs2_engine_tap(e, 679, 168); /* BGM 入暂存关 */
        CHECK(ogs2_engine_command(e, 4) == 1);
        settle_sys(e);
        CHECK(ogs2_engine_confirm_active(e) == 1);
        ogs2_engine_tap(e, 453, 303); /* 否：重进设置 */
        CHECK(ogs2_engine_confirm_active(e) == 0);
        CHECK(ogs2_engine_title_active(e) == 2);
        settle_sys(e);
        ogs2_engine_tap(e, 682, 556); /* 确认应用（暂存已重置） */
        CHECK(st->bgm_enabled == 1);
        settle_sys(e);
        CHECK(ogs2_engine_command(e, 3) == 1);
        settle_sys(e);
        CHECK(ogs2_engine_command(e, 2) == 1); /* 互切读档 */
        settle_sys(e);
        CHECK(ogs2_engine_title_active(e) == 1);
        CHECK(ogs2_engine_command(e, 3) == 1); /* 互切设置 */
        settle_sys(e);
        CHECK(ogs2_engine_title_active(e) == 2);
        ogs2_engine_free(e);
    }
    /* MENU_FREE 清 hover、选中保留 hover；BOOK 不清 chip、
       SYSG400 入口清 chip */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MENU") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_menu_active(e));
        CHECK(ogs2_engine_menu_hover(e) == -1); /* MENU_FREE 已清 */
        ogs2_engine_hover(e, 140, 175);
        CHECK(ogs2_engine_menu_hover(e) == 1);
        ogs2_engine_tap(e, 140, 175);
        CHECK(!ogs2_engine_menu_active(e));
        CHECK(ogs2_engine_menu_hover(e) == 1); /* 选中保留 */
        ogs2_engine_free(e);

        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "BOOK") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_book_active(e));
        CHECK(ogs2_engine_menu_chip_count(e) == 1); /* BOOK 不清 */
        ogs2_engine_free(e);

        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "SYSG") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_menu_chip_count(e) == 1);
        CHECK(ogs2_engine_command(e, 10) == 1);
        CHECK(ogs2_engine_sysg400_active(e));
        CHECK(ogs2_engine_menu_chip_count(e) == 0); /* 入口清 chip */
        ogs2_engine_free(e);
    }
    free(scw_title); free(scw_main); free(scw_menu);
    free(scw_book); free(scw_sysg);
    free(bg); free(atlas); free(idximg); free(pak);
}


/* chip alpha 模式（flags 0x20000000）：原版绘制 0x21 逐像素
   alpha，半透明红盖蓝底应半混合；旧实现误作色键会透蓝、
   不透明会全红。 */
static void test_chip_alpha_mode(void)
{
    const char *strs[] = {"BGIMG", "ATLAS", "LABEL"};
    uint32_t ops[8];
    tbuf bodies[8];
    int n = 0, i;
    uint8_t *scw, *bg, *atlas, *pak;
    size_t lscw, lbg, latlas, lpak;
    ogs2_engine *e;
    const ogs2_fb *fb;
    memset(bodies, 0, sizeof(bodies));
    ops[n] = 172; tb_arg_int(&bodies[n], 0x20000000); n++;
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 1); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 2); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw = make_scw(ops, bodies, n, strs, 3, &lscw);
    for (i = 0; i < n; i++) free(bodies[i].d);
    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    atlas = make_grp_solid(200, 100, 32, 255, 0, 0, 128, &latlas);
    {
        pak_entry_in entries[3] = {{"TM", scw, lscw},
                                   {"BGIMG", bg, lbg},
                                   {"ATLAS", atlas, latlas}};
        pak = make_pak(entries, 3, &lpak);
    }
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "TM") == OGS2_OK);
    ogs2_engine_update(e, 16);
    fb = ogs2_engine_frame(e);
    /* 红 a128 盖蓝：红蓝各半（打包混合 +-1 LSB） */
    CHECK(((px_at(fb, 120, 110) >> 11) & 31) >= 14);
    CHECK(((px_at(fb, 120, 110) >> 11) & 31) <= 16);
    CHECK((px_at(fb, 120, 110) & 31) >= 14);
    CHECK((px_at(fb, 120, 110) & 31) <= 16);
    ogs2_engine_free(e);
    free(scw); free(bg); free(atlas); free(pak);
}
/* 生命周期二次断言（本轮）：冷启动入口清 cfg13/15 不误清 G50、
   auto cfg13/15 镜像、start 失败不毁状态、TITLE 内重入重置、
   orig 读档切已读表不误标、TITLE_A 存档写 System。 */
static int msrf_bit(const uint8_t *buf, const char *name, int idx)
{
    uint32_t count = trd32(buf), i;
    size_t bits_base = 8 + (size_t)count * 24;
    for (i = 0; i < count; i++) {
        const uint8_t *e = buf + 8 + (size_t)i * 24;
        if (strncmp((const char *)e, name, strlen(name)) == 0 &&
            e[strlen(name)] == 0) {
            uint32_t off = trd32(e + 20);
            return (buf[bits_base + off + idx / 8] >> (idx % 8)) & 1;
        }
    }
    return -1;
}
static void test_lifecycle2(void)
{
    const char *strs[] = {"TITLE", "HELLO", "WORLD"};
    uint32_t ops[8];
    tbuf bodies[8];
    int n, i;
    uint8_t *scw_title, *scw_main, *scw_other, *bg, *atlas, *pak;
    size_t lt, lmain, lother, lbg, latlas, lpak;
    pak_entry_in entries[10];

    memset(bodies, 0, sizeof(bodies));
    n = 0; /* TITLE: MSG -> JUMP_SCR TITLE（重入） */
    ops[n] = 103; tb32(&bodies[n], 1); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 137; tb_arg_str(&bodies[n], 0); n++;
    ops[n] = 2; n++;
    scw_title = make_scw(ops, bodies, n, strs, 3, &lt);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; /* MAIN: BTN_EN + MSG + MSG */
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++;
    ops[n] = 103; tb32(&bodies[n], 1); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 103; tb32(&bodies[n], 2); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_main = make_scw(ops, bodies, n, strs, 3, &lmain);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    n = 0; /* OTHER: MSG */
    ops[n] = 103; tb32(&bodies[n], 2); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_other = make_scw(ops, bodies, n, strs, 3, &lother);
    for (i = 0; i < n; i++) free(bodies[i].d);
    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    entries[0] = (pak_entry_in){"TITLE", scw_title, lt};
    entries[1] = (pak_entry_in){"MAIN", scw_main, lmain};
    entries[2] = (pak_entry_in){"OTHER", scw_other, lother};
    entries[3] = (pak_entry_in){"SYSG100", bg, lbg};
    entries[4] = (pak_entry_in){"SYSG101", bg, lbg};
    entries[5] = (pak_entry_in){"SYSG102", atlas, latlas};
    entries[6] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[7] = (pak_entry_in){"SYSG301", atlas, latlas};
    entries[8] = (pak_entry_in){"SYSG500", atlas, latlas};
    entries[9] = (pak_entry_in){"SYSG103", atlas, latlas};
    pak = make_pak(entries, 10, &lpak);

    /* 冷启动 engine_start 入口 TITLE：cfg13/15 清、G50 不误清 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t sz = 0, nsz = 0;
        uint8_t *sys, *nsys;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        nsys = sys_g_set(sys, sz, 50, 0xFFFF, &nsz);
        free(sys); sys = nsys; sz = nsz;
        sys[0x10 + 13] = 1; sys[0x10 + 14] = 1; sys[0x10 + 15] = 1;
        ogs2_engine_free(e);
        e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_system_load(e, sys, sz) == OGS2_OK);
        free(sys);
        CHECK(ogs2_engine_start(e) == OGS2_OK);
        CHECK(strcmp(ogs2_engine_script_name(e), "TITLE") == 0);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys[0x10 + 13] == 0 && sys[0x10 + 15] == 0);
        CHECK(sys[0x10 + 14] == 1); /* 字节14 不清 */
        CHECK(sys_g_get(sys, sz, 50) == 0xFFFF);
        free(sys);
        /* auto 镜像：开 -> cfg13=1/cfg15=1（14 开），关 -> 0/0 */
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys[0x10 + 13] == 1 && sys[0x10 + 15] == 1);
        free(sys);
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        CHECK(ogs2_engine_system_save(e, NULL, 0, &sz) == OGS2_OK);
        sys = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_system_save(e, sys, sz, &sz) == OGS2_OK);
        CHECK(sys[0x10 + 13] == 0 && sys[0x10 + 15] == 0);
        CHECK(sys[0x10 + 14] == 1);
        free(sys);
        ogs2_engine_free(e);
    }
    /* start 失败不毁当前状态 */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_start_script(e, "NOPE") != OGS2_OK);
        CHECK(strcmp(ogs2_engine_script_name(e), "MAIN") == 0);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        CHECK(ogs2_engine_msg_active(e));
        ogs2_engine_free(e);
    }
    /* TITLE 内 JUMP 重入：backlog 重置不累积 */
    {
        ogs2_engine *e = ogs2_engine_new();
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "TITLE") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_backlog_count(e) == 1);
        ogs2_engine_tap(e, 400, 300); /* 推进 -> JUMP TITLE -> MSG */
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        CHECK(ogs2_engine_backlog_count(e) == 1); /* 重入已清 */
        ogs2_engine_free(e);
    }
    /* orig 读档切已读表：恢复 MSG 推进不误标读档前脚本 */
    {
        ogs2_engine *e = ogs2_engine_new();
        size_t sz = 0, written = 0, need = 0;
        uint8_t *save, *buf;
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16); /* MAIN MSG idx1 等待 */
        CHECK(ogs2_engine_save(e, NULL, 0, &sz) == OGS2_OK);
        save = (uint8_t *)malloc(sz);
        CHECK(ogs2_engine_save(e, save, sz, &written) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "OTHER") == OGS2_OK);
        ogs2_engine_update(e, 16); /* OTHER MSG idx2 等待 */
        CHECK(ogs2_engine_load(e, save, written) == OGS2_OK);
        free(save);
        CHECK(ogs2_engine_msg_active(e)); /* backlog 末条恢复 */
        ogs2_engine_tap(e, 400, 300);     /* 推进恢复 MSG */
        CHECK(ogs2_engine_msrf_save(e, NULL, 0, &need) == OGS2_OK);
        buf = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_msrf_save(e, buf, need, &need) == OGS2_OK);
        CHECK(msrf_bit(buf, "OTHER", 2) == 0); /* 不误标 */
        CHECK(msrf_bit(buf, "MAIN", 1) == 0);  /* 索引未知不标 */
        free(buf);
        ogs2_engine_free(e);
    }
    /* TITLE_A 存档同时写 System */
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_set_save_write_cb(e, test_save_write);
        ogs2_engine_set_system_write_cb(e, test_system_write);
        CHECK(ogs2_engine_start_script(e, "MAIN") == OGS2_OK);
        ogs2_engine_update(e, 16);
        test_write_count = 0; test_sys_write_count = 0;
        CHECK(ogs2_engine_command(e, 1) == 1); /* 存档画面 */
        settle_sys(e);
        ogs2_engine_tap(e, 200, 165);          /* 空槽存 */
        CHECK(test_write_count == 1);
        CHECK(test_sys_write_count == 1);
        ogs2_engine_free(e);
    }
    free(scw_title); free(scw_main); free(scw_other);
    free(bg); free(atlas); free(pak);
}

/* ---------- 特效第三轮A：震动步长/opt3速度表/即时2/4/
   BG_FADE mode!=0矩形/加载失败/S变量镜像 ---------- */
static void test_effect3a(void)
{
    const char *strs[] = {"BGIMG", "BG2", "OVER", "NOPE"};
    uint32_t ops[32];
    tbuf bodies[32];
    int n, i, k;
    uint8_t *scw[8];
    size_t ls[8];
    uint8_t *bg, *bg2, *over, *pak;
    size_t lbg, lbg2, lover, lpak;
    pak_entry_in entries[12];
    memset(bodies, 0, sizeof(bodies));
#define E3_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define E3_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_EFFECT(ty, o3) do { ops[n] = 126; \
    tb_arg_int(&bodies[n], ty); tb_arg_int(&bodies[n], 1); \
    tb_arg_omit(&bodies[n]); \
    if ((o3) >= 0) { tb_arg_int(&bodies[n], o3); } \
    else { tb_arg_omit(&bodies[n]); } n++; } while (0)
#define E3_PAUSE() do { ops[n] = 89; n++; } while (0)
#define E3_END() do { ops[n] = 2; n++; } while (0)

    /* A0 震动105: 64帧（旧步长-2 只32帧）/ A1 震动100: 32帧 */
    for (k = 0; k < 2; k++) {
        n = 0; E3_BG(0); E3_PAUSE(); E3_BG(1);
        E3_EFFECT(k ? 100 : 105, -1); E3_PAUSE(); E3_END();
        scw[k] = make_scw(ops, bodies, n, strs, 4, &ls[k]); E3_RESET();
    }
    /* A2 opt3=3: EFFECT19 步长16 共16帧 / A3 opt3省略: 步长4 共64帧 */
    for (k = 0; k < 2; k++) {
        n = 0; E3_BG(0); E3_PAUSE(); E3_BG(1);
        E3_EFFECT(19, k ? -1 : 3); E3_PAUSE(); E3_END();
        scw[2 + k] = make_scw(ops, bodies, n, strs, 4, &ls[2 + k]);
        E3_RESET();
    }
    /* A4 即时type2 no-op 保留旧蓝面 */
    n = 0; E3_BG(0); E3_PAUSE(); E3_BG(1); E3_EFFECT(2, -1);
    E3_PAUSE(); E3_END();
    scw[4] = make_scw(ops, bodies, n, strs, 4, &ls[4]); E3_RESET();
    /* A5 即时type4 只贴 BG 面，overlay 黄消失 */
    n = 0; E3_BG(0);
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_omit(&bodies[n]); n++;
    E3_PAUSE(); E3_EFFECT(4, -1); E3_PAUSE(); E3_END();
    scw[5] = make_scw(ops, bodies, n, strs, 4, &ls[5]); E3_RESET();
    /* A6 BG_FADE mode1: 矩形=BG 全帧，overlay 外也蓝->绿转场 */
    n = 0; E3_BG(0); E3_PAUSE(); E3_BG(1);
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 19);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_int(&bodies[n], 1); n++;
    E3_PAUSE(); E3_END();
    scw[6] = make_scw(ops, bodies, n, strs, 4, &ls[6]); E3_RESET();
    /* A7 BG_FADE 加载失败不转场 + S镜像（BG/BG_FADE/EFFECT2） */
    n = 0; E3_BG(0); E3_PAUSE();
    ops[n] = 128; tb_arg_str(&bodies[n], 3); tb_arg_int(&bodies[n], 19);
    tb_arg_int(&bodies[n], 1); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    E3_PAUSE(); E3_END();
    scw[7] = make_scw(ops, bodies, n, strs, 4, &ls[7]); E3_RESET();
#undef E3_BG
#undef E3_EFFECT
#undef E3_PAUSE
#undef E3_END
#undef E3_RESET

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    over = make_grp_solid(200, 200, 32, 255, 255, 0, 255, &lover);
    { static const char *anames[8] =
        {"A0", "A1", "A2", "A3", "A4", "A5", "A6", "A7"};
      for (k = 0; k < 8; k++)
        entries[k] = (pak_entry_in){anames[k], scw[k], ls[k]}; }
    entries[8] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[9] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[10] = (pak_entry_in){"OVER", over, lover};
    pak = make_pak(entries, 11, &lpak);

    for (k = 0; k < 2; k++) { /* A0 40帧未完 / A1 40帧已完到 PAUSE */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "A1" : "A0") == OGS2_OK);
        ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 40; i++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_done(e) == k);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 2; k++) { /* A2 20帧已完 / A3 20帧未完 */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "A3" : "A2") == OGS2_OK);
        ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 20; i++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_done(e) == !k);
        ogs2_engine_free(e);
    }
    {   /* A4 即时2 保留旧蓝面，不贴新绿 BG */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A4") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A5 即时4 只贴 BG：overlay 黄区回蓝，S3 镜像 OVER */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        const uint8_t *sp; size_t sl;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A5") == OGS2_OK);
        for (i = 0; i < 30; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        CHECK(ogs2_engine_get_str_var(e, 0, &sp, &sl) == OGS2_OK &&
              sl == 5 && memcmp(sp, "BGIMG", 5) == 0);
        CHECK(ogs2_engine_get_str_var(e, 3, &sp, &sl) == OGS2_OK &&
              sl == 4 && memcmp(sp, "OVER", 4) == 0);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* A6 mode1 矩形外（400,300）转场中绿分量已升 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A6") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 300) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 10; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) > 4);
        CHECK((px_at(fb, 400, 300) & 31) < 28);
        for (i = 0; i < 100; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        CHECK(px_at(fb, 400, 300) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* A7 加载失败：不转场、旧蓝面、失败计数、S3 不登记 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        const uint8_t *sp; size_t sl;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "A7") == OGS2_OK);
        ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        CHECK(ogs2_engine_image_fail_count(e) >= 1);
        CHECK(ogs2_engine_get_str_var(e, 3, &sp, &sl) == OGS2_OK &&
              sl == 0);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> END，无转场挡 */
        ogs2_engine_update(e, 25);
        CHECK(ogs2_engine_done(e));
        ogs2_engine_free(e);
    }
    for (k = 0; k < 8; k++) free(scw[k]);
    free(bg); free(bg2); free(over); free(pak);
}

/* ---------- 第三轮: present 节拍/债务追赶/快照终态/BG_FADE 预合成/
   脸图层序/SPRITE displayed copy ---------- */
static void test_effect3c(void)
{
    const char *strs[] = {"BGIMG", "BG2", "OVER", "CHARA", "RED", "GRN"};
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i, k;
    uint8_t *scw[6];
    size_t ls[6], lbg, lbg2, lover, lchara, lred, lgrn, lpak;
    uint8_t *bg, *bg2, *over, *chara, *red, *grn, *pak;
    pak_entry_in entries[12];
#define E3_RESET() do { memset(bodies, 0, sizeof(bodies)); n = 0; } while (0)
#define E3_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_PAUSE() do { ops[n] = 89; n++; } while (0)
#define E3_EFF(t, f) do { ops[n] = 126; tb_arg_int(&bodies[n], t); \
    tb_arg_int(&bodies[n], f); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_END() do { ops[n] = 2; n++; } while (0)
#define E3_SAVE(idx) do { scw[idx] = make_scw(ops, bodies, n, strs, 6, \
    &ls[idx]); for (i = 0; i < n; i++) free(bodies[i].d); } while (0)

    /* S1 节拍/债务: BG蓝 PAUSE BG绿 EFFECT19,0 PAUSE */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BG(1); E3_EFF(19, 0);
    E3_PAUSE(); E3_END(); E3_SAVE(0);
    /* S2 BG_FADE 预合成: BG蓝 PAUSE BG_FADE 半透白19,1 PAUSE */
    E3_RESET(); E3_BG(0); E3_PAUSE();
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 19);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_omit(&bodies[n]); n++;
    E3_PAUSE(); E3_END(); E3_SAVE(1);
    /* S3 脸图 flag0: BG蓝 CHARA红 PAUSE BG绿 EFFECT19,0 PAUSE */
    E3_RESET(); E3_BG(0);
    ops[n] = 131; tb_arg_str(&bodies[n], 3); tb_arg_omit(&bodies[n]); n++;
    E3_PAUSE(); E3_BG(1); E3_EFF(19, 0); E3_PAUSE(); E3_END(); E3_SAVE(2);
    /* S4 displayed copy: BG蓝 PAUSE SPRITE2红 ANIM5 PAUSE
       SPRITE2绿 PAUSE ANIM5 PAUSE */
    E3_RESET(); E3_BG(0); E3_PAUSE();
    ops[n] = 119; tb_arg_int(&bodies[n], 2); tb_arg_str(&bodies[n], 4);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1); n++;
    E3_PAUSE();
    ops[n] = 119; tb_arg_int(&bodies[n], 2); tb_arg_str(&bodies[n], 5);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    E3_PAUSE();
    ops[n] = 244; tb_arg_int(&bodies[n], 5); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1); n++;
    E3_PAUSE(); E3_END(); E3_SAVE(3);
    /* S5 ANIM终态快照: BG蓝 PAUSE BG绿 ANIM4淡入 PAUSE BG蓝 EFFECT19,0 */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BG(1);
    ops[n] = 244; tb_arg_int(&bodies[n], 4); tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    E3_PAUSE(); E3_BG(0); E3_EFF(19, 0); E3_PAUSE(); E3_END(); E3_SAVE(4);
    /* S6 EFFECT终态快照: BG蓝 PAUSE BG绿 EFFECT19,0 PAUSE BG蓝 EFFECT19,0 */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BG(1); E3_EFF(19, 0);
    E3_PAUSE(); E3_BG(0); E3_EFF(19, 0); E3_PAUSE(); E3_END(); E3_SAVE(5);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    over = make_grp_solid(200, 100, 32, 255, 255, 255, 128, &lover);
    chara = make_grp_solid(100, 100, 32, 255, 0, 0, 255, &lchara);
    red = make_grp_solid(200, 100, 32, 255, 0, 0, 255, &lred);
    grn = make_grp_solid(200, 100, 32, 0, 255, 0, 255, &lgrn);
    entries[0] = (pak_entry_in){"S1", scw[0], ls[0]};
    entries[1] = (pak_entry_in){"S2", scw[1], ls[1]};
    entries[2] = (pak_entry_in){"S3", scw[2], ls[2]};
    entries[3] = (pak_entry_in){"S4", scw[3], ls[3]};
    entries[4] = (pak_entry_in){"S5", scw[4], ls[4]};
    entries[5] = (pak_entry_in){"S6", scw[5], ls[5]};
    entries[6] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[7] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[8] = (pak_entry_in){"OVER", over, lover};
    entries[9] = (pak_entry_in){"CHARA", chara, lchara};
    entries[10] = (pak_entry_in){"RED", red, lred};
    entries[11] = (pak_entry_in){"GRN", grn, lgrn};
    pak = make_pak(entries, 12, &lpak);

    {   /* S1: 无步进 update 不脏标记; 大 dt 后债务逐帧追赶 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        uint32_t gen;
        int g0, g1, g2, g3;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S1") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 300) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG绿+EFFECT19 */
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        gen = ogs2_engine_frame_gen(e);
        g0 = (px_at(fb, 400, 300) >> 5) & 63;
        ogs2_engine_update(e, 16); /* accum16<25 无步进 */
        fb = ogs2_engine_frame(e);
        CHECK(ogs2_engine_frame_gen(e) == gen); /* 不重合成/present */
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) == g0);
        ogs2_engine_update(e, 250); /* 大跳只推一步, 债务保留 */
        fb = ogs2_engine_frame(e);
        g1 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g1 > g0 && g1 - g0 <= 4);
        ogs2_engine_update(e, 16); /* 债务追赶: 16ms 仍步进 */
        fb = ogs2_engine_frame(e);
        g2 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g2 > g1);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        g3 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g3 > g2);
        ogs2_engine_free(e);
    }
    {   /* S2: 第一段无 overlay ghost; 终态半透像素底=压暗蓝 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r, b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S2") == OGS2_OK);
        ogs2_engine_update(e, 16);
        (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0);
        for (k = 0; k < 10; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e); /* 84 压暗段中 */
        CHECK(((px_at(fb, 30, 30) >> 11) & 31) <= 1); /* 无白 ghost（抖动<=1） */
        for (k = 0; k < 300; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        r = (px_at(fb, 30, 30) >> 11) & 31;
        b = px_at(fb, 30, 30) & 31;
        CHECK(r >= 13 && r <= 17);
        CHECK(b >= 20 && b <= 26); /* 底压暗蓝 b~23, 全亮底 b=31 */
        b = px_at(fb, 400, 300) & 31;
        CHECK(b >= 13 && b <= 17); /* 矩形外压暗保留 */
        ogs2_engine_free(e);
    }
    {   /* S3: flag0 转场期间脸图不浮在渐变上 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S3") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 30, 550) >> 11) & 31) == 31); /* 脸图红 */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0);
        for (k = 0; k < 5; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 30, 550) >> 11) & 31) <= 2); /* 无红脸 */
        ogs2_engine_free(e);
    }
    {   /* S4: SPRITE 重载显示中 slot 保留旧图, 下次 ANIM 换新图 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S4") == OGS2_OK);
        ogs2_engine_update(e, 16);
        (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> SPRITE2绿 */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0)); /* 旧图保留 */
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> ANIM5 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    {   /* S5: ANIM 终态后 BG+EFFECT 快照取 ANIM 终态绿 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S5") == OGS2_OK);
        ogs2_engine_update(e, 16);
        (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 300; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) >= 60);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG蓝+EFFECT19 */
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) >= 50); /* 从绿渐变 */
        ogs2_engine_free(e);
    }
    {   /* S6: 点按跳过 EFFECT 后下一 EFFECT 快照取终态绿 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "S6") == OGS2_OK);
        ogs2_engine_update(e, 16);
        (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0);
        for (k = 0; k < 5; k++) ogs2_engine_update(e, 25);
        ogs2_engine_tap(e, 400, 100); /* 跳过第一段到终态绿 */
        ogs2_engine_update(e, 16);
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> BG蓝+EFFECT19 */
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 300) >> 5) & 63) >= 50);
        CHECK((px_at(fb, 400, 300) & 31) <= 10);
        ogs2_engine_free(e);
    }
    for (k = 0; k < 6; k++) free(scw[k]);
    free(bg); free(bg2); free(over); free(chara); free(red); free(grn);
    free(pak);
#undef E3_RESET
#undef E3_BG
#undef E3_PAUSE
#undef E3_EFF
#undef E3_END
#undef E3_SAVE
}



/* ---------- 第三轮 GPT 复核修复: displayed copy 连续重载/失败、
   即时4/5 hold7 终态快照、BG_FADE 失败清 slot3、预合成极端
   坐标、accum 大 dt 饱和 (anim/effect/flicker/sysg) ---------- */
static void test_effect3d(void)
{
    const char *strs[] = {"BGIMG", "BG2", "OVER", "RED",
                          "GRN", "YEL", "NOPE", "HALF"};
    uint32_t ops[32];
    tbuf bodies[32];
    int n, i, k;
    uint8_t *scw[10];
    size_t ls[10], lbg, lbg2, lover, lred, lgrn, lyel, lhalf, lpak;
    uint8_t *bg, *bg2, *over, *red, *grn, *yel, *half, *pak;
    pak_entry_in entries[18];
#define E3_RESET() do { memset(bodies, 0, sizeof(bodies)); n = 0; } while (0)
#define E3_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_PAUSE() do { ops[n] = 89; n++; } while (0)
#define E3_END() do { ops[n] = 2; n++; } while (0)
#define E3_EFF(t, f) do { ops[n] = 126; tb_arg_int(&bodies[n], t); \
    tb_arg_int(&bodies[n], f); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_SPRITE(slot, si, x, y) do { ops[n] = 119; \
    tb_arg_int(&bodies[n], slot); tb_arg_str(&bodies[n], si); \
    tb_arg_int(&bodies[n], x); tb_arg_int(&bodies[n], y); \
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++; } while (0)
#define E3_ANIM(t, p2, p3, p4) do { ops[n] = 244; \
    tb_arg_int(&bodies[n], t); tb_arg_int(&bodies[n], p2); \
    tb_arg_int(&bodies[n], p3); tb_arg_int(&bodies[n], p4); n++; } while (0)
#define E3_BGFADE(si, t, f, x, y) do { ops[n] = 128; \
    tb_arg_str(&bodies[n], si); tb_arg_int(&bodies[n], t); \
    tb_arg_int(&bodies[n], f); tb_arg_int(&bodies[n], x); \
    tb_arg_int(&bodies[n], y); tb_arg_omit(&bodies[n]); n++; } while (0)
#define E3_SAVE(idx) do { scw[idx] = make_scw(ops, bodies, n, strs, 8, \
    &ls[idx]); for (i = 0; i < n; i++) free(bodies[i].d); } while (0)

    /* D0 A->B->C: disp 保留 A 与其坐标, C 不上屏 (末尾全帧
       EFFECT 清 ANIM hold6 保留面, 强制以 disp 重合成断言) */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_SPRITE(2, 3, 100, 100);
    E3_ANIM(5, 0, 2, 1); E3_PAUSE(); E3_SPRITE(2, 4, 100, 100);
    E3_PAUSE(); E3_SPRITE(2, 5, 400, 100); E3_PAUSE();
    E3_EFF(19, 1); E3_PAUSE(); E3_END();
    E3_SAVE(0);
    /* D1 A->B->失败: disp 保留 A; ANIM 显示 B 后失败不丢 B
       (失败后全帧 EFFECT 清 hold6 强制以 disp/img 重合成) */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_SPRITE(2, 3, 100, 100);
    E3_ANIM(5, 0, 2, 1); E3_PAUSE(); E3_SPRITE(2, 4, 100, 100);
    E3_PAUSE(); E3_SPRITE(2, 6, 400, 100); E3_PAUSE();
    E3_EFF(19, 1); E3_PAUSE();
    E3_ANIM(5, 0, 2, 1); E3_PAUSE(); E3_SPRITE(2, 6, 400, 100);
    E3_PAUSE(); E3_EFF(19, 1); E3_PAUSE(); E3_END(); E3_SAVE(1);
    /* D2/D3 即时4/5 同 update 紧接 BG+EFFECT: 快照取纯 BG */
    for (k = 0; k < 2; k++) {
        E3_RESET(); E3_BG(0); E3_PAUSE(); E3_SPRITE(2, 3, 100, 100);
        E3_ANIM(5, 0, 2, 1); E3_PAUSE(); E3_EFF(4 + k, 1); E3_BG(1);
        E3_EFF(19, 0); E3_PAUSE(); E3_END(); E3_SAVE(2 + k);
    }
    /* D4 BG_FADE 失败清 slot3 surface/visible/disp, S3 镜像保留
       (失败前全帧 EFFECT 清 BG_FADE 两段式 hold6 保留面) */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BGFADE(2, 0, 1, 25, 20);
    E3_PAUSE(); E3_ANIM(5, 0, 3, 1); E3_PAUSE();
    E3_SPRITE(3, 3, 100, 100); E3_PAUSE(); E3_EFF(19, 1); E3_PAUSE();
    E3_BGFADE(6, 19, 1, 0, 0);
    E3_PAUSE(); E3_ANIM(5, 0, 3, 1); E3_PAUSE(); E3_END(); E3_SAVE(4);
    /* D5 预合成极端坐标 INT_MAX: 不溢出 UB, 第二段即时4 落蓝面 */
    E3_RESET(); E3_BG(0); E3_PAUSE();
    E3_BGFADE(7, 4, 1, INT_MAX, INT_MAX); E3_PAUSE(); E3_END();
    E3_SAVE(5);
    /* D6 EFFECT accum 大 dt 饱和 + 债务逐帧追赶 */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BG(1); E3_EFF(19, 0);
    E3_PAUSE(); E3_END(); E3_SAVE(6);
    /* D7 ANIM accum 大 dt 饱和 + 债务追赶 (BG 绿淡入累积) */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_BG(1); E3_ANIM(4, 1, 0, 0);
    E3_PAUSE(); E3_END(); E3_SAVE(7);
    /* D8 flicker accum 大 dt 饱和 + 债务追赶 (表 alpha 8->24) */
    E3_RESET(); E3_BG(0); E3_PAUSE(); E3_SPRITE(7, 3, 0, 0);
    E3_ANIM(1, 1, 0, 0); E3_PAUSE(); E3_END(); E3_SAVE(8);
    /* D9 sysg accum cap: 大 dt 步进但余数不无界追赶 */
    E3_RESET(); E3_BG(0);
    ops[n] = 83; tb_arg_int(&bodies[n], 1); n++; /* BTN_EN */
    ops[n] = 103; tb32(&bodies[n], 6); tb32(&bodies[n], 0xFFFFFFFFu);
    n++; /* MSG 正文 strs[6], 无语音 */
    E3_END(); E3_SAVE(9);

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    over = make_grp_solid(200, 100, 32, 255, 255, 0, 255, &lover);
    red = make_grp_solid(200, 100, 32, 255, 0, 0, 255, &lred);
    grn = make_grp_solid(200, 100, 32, 0, 255, 0, 255, &lgrn);
    yel = make_grp_solid(200, 100, 32, 255, 255, 0, 255, &lyel);
    half = make_grp_solid(200, 100, 32, 255, 255, 255, 128, &lhalf);
    { static const char *dnames[10] =
        {"D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7", "D8", "D9"};
      for (k = 0; k < 10; k++)
        entries[k] = (pak_entry_in){dnames[k], scw[k], ls[k]}; }
    entries[10] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[11] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[12] = (pak_entry_in){"OVER", over, lover};
    entries[13] = (pak_entry_in){"RED", red, lred};
    entries[14] = (pak_entry_in){"GRN", grn, lgrn};
    entries[15] = (pak_entry_in){"YEL", yel, lyel};
    entries[16] = (pak_entry_in){"HALF", half, lhalf};
    entries[17] = (pak_entry_in){"SYSG400", bg, lbg};
    pak = make_pak(entries, 18, &lpak);

    {   /* D0: A 红显示, 载 B 仍红, 再载 C 仍红且 C 坐标无黄 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D0") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE GRN */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE YEL */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        CHECK(px_at(fb, 450, 150) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* -> EFFECT19 以 disp 重合成 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        CHECK(px_at(fb, 450, 150) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* D1: A->B->失败仍红; ANIM 显示 B 绿后失败仍绿 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D1") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE GRN */
        ogs2_engine_update(e, 16);
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE NOPE 失败 */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        CHECK(px_at(fb, 450, 150) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* -> EFFECT19 以 disp 重合成 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        CHECK(px_at(fb, 450, 150) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100); /* -> ANIM 显示 GRN */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE NOPE 失败 */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* -> EFFECT19 以 img 重合成 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(0, 255, 0));
        ogs2_engine_free(e);
    }
    for (k = 0; k < 2; k++) { /* D2/D3 hold7 终态入快照, 无红 sprite */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, k ? "D3" : "D2") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 200; i++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 150) == ogs2_rgb565(255, 0, 0));
        ogs2_engine_tap(e, 400, 100); /* EFFECT4/5+BG绿+EFFECT19 同 update */
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 150, 150) >> 11) & 31) <= 2);
        ogs2_engine_free(e);
    }
    {   /* D4: 失败后黄 overlay/disp 全清, S3 仍 OVER, ANIM 无旧 surface */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        const uint8_t *sp; size_t sl;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D4") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100); /* -> BG_FADE OVER */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* -> ANIM slot3 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        ogs2_engine_tap(e, 400, 100); /* -> SPRITE3 RED (disp=黄) */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* -> EFFECT19 全帧清 hold6 */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(255, 255, 0));
        ogs2_engine_tap(e, 400, 100); /* -> BG_FADE NOPE 失败 */
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 30, 30) == ogs2_rgb565(0, 0, 255));
        CHECK(px_at(fb, 150, 50) == ogs2_rgb565(0, 0, 255));
        CHECK(ogs2_engine_get_str_var(e, 3, &sp, &sl) == OGS2_OK &&
              sl == 4 && memcmp(sp, "OVER", 4) == 0); /* S3 镜像保留 */
        ogs2_engine_tap(e, 400, 100); /* -> ANIM slot3 无 surface */
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 150, 50) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    {   /* D5: INT_MAX 坐标预合成不溢出, 终态纯蓝面到 PAUSE/END */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D5") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (k = 0; k < 200; k++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_done(e));
        ogs2_engine_free(e);
    }
    {   /* D6: UINT32_MAX dt 只推一步且债务在 0ms update 继续追赶 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int g0, g1, g2, g3;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D6") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        g0 = (px_at(fb, 400, 300) >> 5) & 63;
        ogs2_engine_update(e, UINT32_MAX);
        fb = ogs2_engine_frame(e);
        g1 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g1 > g0);
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        g2 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g2 > g1);
        ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        g3 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g3 > g2);
        ogs2_engine_free(e);
    }
    {   /* D7: ANIM 大 dt 饱和, 0ms update 债务追赶使绿分量大涨 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int g0, g1;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D7") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0); /* BG绿+ANIM4 启动首帧 */
        fb = ogs2_engine_frame(e);
        g0 = (px_at(fb, 400, 300) >> 5) & 63;
        ogs2_engine_update(e, UINT32_MAX);
        for (k = 0; k < 10; k++) ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        g1 = (px_at(fb, 400, 300) >> 5) & 63;
        CHECK(g1 > g0 + 10);
        ogs2_engine_free(e);
    }
    {   /* D8: flicker 大 dt 饱和, 0ms 追赶跨表索引 alpha 8->24 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r0, r1;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D8") == OGS2_OK);
        ogs2_engine_update(e, 16); (void)ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 0); /* SPRITE7+后台闪烁 */
        fb = ogs2_engine_frame(e);
        r0 = (px_at(fb, 50, 50) >> 11) & 31;
        ogs2_engine_update(e, UINT32_MAX);
        for (k = 0; k < 6; k++) ogs2_engine_update(e, 0);
        fb = ogs2_engine_frame(e);
        r1 = (px_at(fb, 50, 50) >> 11) & 31;
        CHECK(r1 > r0);
        ogs2_engine_free(e);
    }
    {   /* D9: sysg 大 dt 有步进 (gen 增), cap 后 0ms 不再追赶 */
        ogs2_engine *e = ogs2_engine_new();
        uint32_t gen0, gen1;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D9") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_command(e, 10) == 1);
        CHECK(ogs2_engine_sysg400_active(e));
        for (k = 0; k < 100; k++) ogs2_engine_update(e, 25);
        (void)ogs2_engine_frame(e);
        gen0 = ogs2_engine_frame_gen(e);
        ogs2_engine_update(e, 0);
        (void)ogs2_engine_frame(e);
        CHECK(ogs2_engine_frame_gen(e) == gen0);
        ogs2_engine_update(e, UINT32_MAX);
        (void)ogs2_engine_frame(e);
        gen1 = ogs2_engine_frame_gen(e);
        CHECK(gen1 > gen0);
        ogs2_engine_update(e, 0);
        (void)ogs2_engine_frame(e);
        CHECK(ogs2_engine_frame_gen(e) == gen1); /* cap 余数 <20 */
        ogs2_engine_free(e);
    }
    for (k = 0; k < 10; k++) free(scw[k]);
    free(bg); free(bg2); free(over); free(red); free(grn); free(yel);
    free(half); free(pak);
#undef E3_RESET
#undef E3_BG
#undef E3_PAUSE
#undef E3_END
#undef E3_EFF
#undef E3_SPRITE
#undef E3_ANIM
#undef E3_BGFADE
#undef E3_SAVE
}

/* ---------- 對話框每日審計 2027-01-01 ----------
   原版 FUN_00413620 每 tick 雙流各進一字（並行非串行）、
   FUN_00413170 第二次 #B 覆蓋第二流、FUN_004041a0 case
   0x67/68 auto（cfg byte13）或 opcode104 時逐字速度強制
   level2 且不呼叫等待光標 animate FUN_00411fa0(1)；
   opcode104 打完後 2600ms 定時推進。 */
static void test_dialog_audit(void)
{
    const char *strs[5] = {"ABCD#Bxy", "AB#Bxx#By",
                           "ABCDEFGHIJ", "Hi", "Yo"};
    uint32_t ops[8];
    tbuf bodies[8];
    uint8_t *scw[5], *pak, *bg, *cur;
    size_t ls[5], lpak, lbg, lcur;
    pak_entry_in entries[8];
    int i, n;
    memset(bodies, 0, sizeof(bodies));
    for (i = 0; i < 4; i++) {
        n = 0;
        ops[n] = 103; tb32(&bodies[n], (uint32_t)i);
        tb32(&bodies[n], 0xFFFFFFFFu); n++;
        ops[n] = 2; n++;
        scw[i] = make_scw(ops, bodies, n, strs, 5, &ls[i]);
        for (n = 0; n < 8; n++) {
            free(bodies[n].d);
            bodies[n].d = NULL; bodies[n].len = bodies[n].cap = 0;
        }
    }
    n = 0;
    ops[n] = 104; tb32(&bodies[n], 3); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 103; tb32(&bodies[n], 4); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw[4] = make_scw(ops, bodies, n, strs, 5, &ls[4]);
    for (n = 0; n < 8; n++) {
        free(bodies[n].d);
        bodies[n].d = NULL; bodies[n].len = bodies[n].cap = 0;
    }
    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    cur = make_grp_solid(100, 60, 24, 255, 0, 0, 255, &lcur);
    memset(cur + 40, 0, 3); /* (0,0) 黑=色鍵，其餘紅 */
    entries[0] = (pak_entry_in){"D1", scw[0], ls[0]};
    entries[1] = (pak_entry_in){"D2", scw[1], ls[1]};
    entries[2] = (pak_entry_in){"D3", scw[2], ls[2]};
    entries[3] = (pak_entry_in){"D4", scw[3], ls[3]};
    entries[4] = (pak_entry_in){"SYSG013", cur, lcur};
    entries[5] = (pak_entry_in){"SYSG300", bg, lbg};
    entries[6] = (pak_entry_in){"SYSG301", cur, lcur};
    entries[7] = (pak_entry_in){"D5", scw[4], ls[4]};
    pak = make_pak(entries, 8, &lpak);
    {   /* #B 並行逐字：40ms 後雙流各 1 字 */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D1") == OGS2_OK);
        ogs2_engine_update(e, 16);
        ogs2_engine_update(e, 40);
        CHECK(ogs2_engine_msg_shown1(e) == 1);
        CHECK(ogs2_engine_msg_shown2(e) == 1);
        ogs2_engine_free(e);
    }
    {   /* 第二次 #B 覆蓋第二流 */
        ogs2_engine *e = ogs2_engine_new();
        const uint8_t *t2;
        size_t len2 = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "D2") == OGS2_OK);
        ogs2_engine_update(e, 16);
        t2 = ogs2_engine_msg_text2(e, &len2);
        CHECK(t2 != NULL && len2 == 1 && t2[0] == 'y');
        CHECK(ogs2_engine_msg_shown1(e) == 2);
        CHECK(ogs2_engine_msg_shown2(e) == 1);
        ogs2_engine_free(e);
    }
    {   /* auto 逐字速度強制 level2=40ms（設定 level3=60ms 不生效） */
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 3;
        CHECK(ogs2_engine_start_script(e, "D3") == OGS2_OK);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        ogs2_engine_update(e, 40);
        CHECK(ogs2_engine_msg_shown1(e) == 1);
        ogs2_engine_free(e);
    }
    {   /* 等待光標：常態顯示、auto 不顯示、TITLE_B 上不顯示 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "D4") == OGS2_OK);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 700, 550) == ogs2_rgb565(255, 0, 0));
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        ogs2_engine_update(e, 16);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 700, 550) != ogs2_rgb565(255, 0, 0));
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        CHECK(ogs2_engine_command(e, 3) == 1); /* TITLE_B */
        settle_sys(e);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 700, 550) != ogs2_rgb565(255, 0, 0));
        ogs2_engine_free(e);
    }
    {   /* opcode104: 2600分支死代码, 与auto共表(无语音等级2=1500ms) */
        ogs2_engine *e = ogs2_engine_new();
        const uint8_t *t;
        size_t tl = 0;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "D5") == OGS2_OK);
        ogs2_engine_update(e, 16);
        ogs2_engine_update(e, 80); /* level2 強制: 2字打完 */
        CHECK(ogs2_engine_msg_shown1(e) == 2);
        ogs2_engine_update(e, 1499);
        t = ogs2_engine_msg_text(e, &tl);
        CHECK(tl == 2 && t[0] == 'H');
        ogs2_engine_update(e, 2);
        ogs2_engine_update(e, 16);
        t = ogs2_engine_msg_text(e, &tl);
        CHECK(tl == 2 && t[0] == 'Y');
        ogs2_engine_free(e);
    }
    for (i = 0; i < 5; i++) free(scw[i]);
    free(bg); free(cur); free(pak);
}

/* auto+backlog: 原版 auto 定時 timeGetTime 牆鐘, backlog 期間
   計入等待 (FUN_004041a0 case0x6c/0x6d + FUN_0040c970 凍結
   畫面不重置時間戳); 待久退出即推進。 */
static void test_auto_backlog(void)
{
    const char *strs[3] = {"Hi", "Yo", "End"};
    uint32_t ops[4]; tbuf bodies[4];
    uint8_t *scw, *pak; size_t l1, lpak;
    pak_entry_in entries[1]; int n = 0, i;
    const uint8_t *t; size_t tl = 0;
    memset(bodies, 0, sizeof(bodies));
    for (i = 0; i < 3; i++) {
        ops[n] = 103; tb32(&bodies[n], (uint32_t)i);
        tb32(&bodies[n], 0xFFFFFFFFu); n++;
    }
    ops[n] = 2; n++;
    scw = make_scw(ops, bodies, n, strs, 3, &l1);
    for (i = 0; i < 4; i++) free(bodies[i].d);
    entries[0] = (pak_entry_in){"AB1", scw, l1};
    pak = make_pak(entries, 1, &lpak);
    {
        ogs2_engine *e = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        ogs2_engine_settings(e)->text_speed_level = 0;
        CHECK(ogs2_engine_start_script(e, "AB1") == OGS2_OK);
        ogs2_engine_update(e, 16); /* Hi 到達, backlog=1 */
        ogs2_engine_tap(e, 400, 300);
        ogs2_engine_update(e, 16); /* Yo 到達, backlog=2 */
        CHECK(ogs2_engine_backlog_count(e) == 2);
        CHECK(ogs2_engine_toggle_auto(e) == 1);
        ogs2_engine_update(e, 16); /* 定時啟動 armed */
        CHECK(ogs2_engine_command(e, 5) == 1); /* 進 backlog */
        CHECK(ogs2_engine_backlog_active(e));
        ogs2_engine_update(e, 2000); /* backlog 內待 2s > need1500 */
        t = ogs2_engine_msg_text(e, &tl);
        CHECK(tl == 2 && t[0] == 'Y'); /* 凍結畫面未推進 */
        ogs2_engine_cancel(e, 100, 500); /* 點空白退出（點條目=回跳） */
        CHECK(!ogs2_engine_backlog_active(e));
        ogs2_engine_update(e, 16); /* 牆鐘到期即推進到 End */
        ogs2_engine_update(e, 16);
        t = ogs2_engine_msg_text(e, &tl);
        CHECK(tl == 3 && t[0] == 'E');
        ogs2_engine_free(e);
    }
    free(scw); free(pak);
}

/* ---------- 冷门审计C组: EFFECT冷门量程/终态、ANIM未知、MASK121、
   SPRITE别名、BG_FADE mode!=0 (fix/cold-fx-20270101) ---------- */
static void test_cold_fx(void)
{
    const char *strs[] = {"BGIMG", "BG2", "MASKIMG", "OVER", "RED"};
    static const struct { int ty, frames; } cases[] = {
        {22,50},{23,50},{24,64},{25,64},{26,64},{27,64},
        {28,64},{29,64},{30,32},{31,32},{32,32},
        {33,32},{34,32},{35,32},{36,32},{37,32},
        {38,128},{39,128},{40,128},{41,128},{42,128},{43,64},
        {44,0},{45,0},
        {48,64},{49,32},{50,64},{51,32},{52,64},{53,32},{54,64},{55,32},
        {60,64},{61,64},{62,64},{63,64},{64,64},{65,64},{66,64},{67,64},
        {68,64},{69,64},
        {82,20},{83,20},{84,16},{85,20},{86,20},{87,16},{88,64},{89,32},
        {90,90},{91,90},{92,0},{93,0},{106,128}
    };
    const int ncases = (int)(sizeof(cases) / sizeof(cases[0]));
    uint32_t ops[24];
    tbuf bodies[24];
    int n, i, k;
    uint8_t *scw[64];
    size_t ls[64];
    uint8_t *bg, *bg2, *mask, *over, *red, *pak;
    size_t lbg, lbg2, lmask, lover, lred, lpak;
    pak_entry_in entries[72];
    static char names[64][8];
    memset(bodies, 0, sizeof(bodies));
#define CF_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define CF_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define CF_PAUSE() do { ops[n] = 89; n++; } while (0)
#define CF_END() do { ops[n] = 2; n++; } while (0)
#define CF_EFFECT(ty) do { ops[n] = 126; tb_arg_int(&bodies[n], ty); \
    tb_arg_int(&bodies[n], 1); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); n++; } while (0)

    for (k = 0; k < ncases; k++) {
        n = 0; CF_BG(0);
        ops[n] = 120; tb_arg_str(&bodies[n], 2); n++; /* MASK */
        CF_PAUSE(); CF_BG(1); CF_EFFECT(cases[k].ty);
        CF_PAUSE(); CF_END();
        scw[k] = make_scw(ops, bodies, n, strs, 5, &ls[k]); CF_RESET();
        snprintf(names[k], sizeof(names[k]), "C%d", cases[k].ty);
    }
    /* X0 MASK121 字节流 / X1 ANIM6 no-op / X2 SPRITE0 别名 /
       X3 BG_FADE mode1 场景减半 */
    n = 0; CF_BG(0);
    ops[n] = 121; tb_arg_str(&bodies[n], 4); n++; /* MASK121 RED */
    CF_PAUSE(); CF_BG(1); CF_EFFECT(21); CF_PAUSE(); CF_END();
    scw[ncases] = make_scw(ops, bodies, n, strs, 5, &ls[ncases]);
    CF_RESET(); snprintf(names[ncases], 8, "X0");
    n = 0; CF_BG(0); CF_EFFECT(11); CF_PAUSE();
    ops[n] = 244; tb_arg_int(&bodies[n], 6); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    CF_PAUSE(); CF_END();
    scw[ncases+1] = make_scw(ops, bodies, n, strs, 5, &ls[ncases+1]);
    CF_RESET(); snprintf(names[ncases+1], 8, "X1");
    n = 0; CF_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 0); tb_arg_str(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    CF_PAUSE();
    ops[n] = 244; tb_arg_int(&bodies[n], 4); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    CF_PAUSE(); CF_END();
    scw[ncases+2] = make_scw(ops, bodies, n, strs, 5, &ls[ncases+2]);
    CF_RESET(); snprintf(names[ncases+2], 8, "X2");
    n = 0; CF_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 4); tb_arg_str(&bodies[n], 4);
    tb_arg_int(&bodies[n], 400); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1); n++;
    CF_PAUSE();
    ops[n] = 128; tb_arg_str(&bodies[n], 3); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 25);
    tb_arg_int(&bodies[n], 20); tb_arg_int(&bodies[n], 1); n++;
    CF_PAUSE(); CF_END();
    scw[ncases+3] = make_scw(ops, bodies, n, strs, 5, &ls[ncases+3]);
    CF_RESET(); snprintf(names[ncases+3], 8, "X3");

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    bg2 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &lbg2);
    mask = make_grp_solid(800, 600, 24, 255, 255, 255, 255, &lmask);
    { int x, y; for (y = 0; y < 600; y++) for (x = 0; x < 400; x++) {
        uint8_t *px = mask + 40 + (y * 800 + x) * 3;
        px[0] = px[1] = px[2] = 0; } } /* 左半黑右半白 */
    over = make_grp_solid(200, 200, 32, 255, 255, 0, 255, &lover);
    red = make_grp_solid(800, 600, 32, 255, 0, 0, 255, &lred);
    for (k = 0; k < ncases + 4; k++)
        entries[k] = (pak_entry_in){names[k], scw[k], ls[k]};
    entries[ncases+4] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[ncases+5] = (pak_entry_in){"BG2", bg2, lbg2};
    entries[ncases+6] = (pak_entry_in){"MASKIMG", mask, lmask};
    entries[ncases+7] = (pak_entry_in){"OVER", over, lover};
    entries[ncases+8] = (pak_entry_in){"RED", red, lred};
    pak = make_pak(entries, ncases + 9, &lpak);

    for (k = 0; k < ncases; k++) {
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int steps;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, names[k]) == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e); /* 旧蓝面呈现 */
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25); /* BG绿+EFFECT 首帧/即时 */
        steps = 1;
        while (steps < cases[k].frames) {
            ogs2_engine_update(e, 25); steps++;
        }
        fb = ogs2_engine_frame(e);
        if (cases[k].ty == 60 || cases[k].ty == 61 ||
            cases[k].ty == 64 || cases[k].ty == 65) {
            /* mode5 查表恒零: 终态整面黑 (原版 bug 照抄) */
            CHECK(px_at(fb, 100, 100) == 0);
            CHECK(px_at(fb, 700, 100) == 0);
        }
        if (cases[k].ty == 62 || cases[k].ty == 63) {
            /* mode4 乘法旧蓝面: 62 alpha256->0 终态旧蓝;
               63 alpha0->256 左掩膜黑->黑, 右白->旧蓝 */
            CHECK(px_at(fb, 100, 100) ==
                  (cases[k].ty == 62 ? ogs2_rgb565(0, 0, 255) : 0));
            CHECK(px_at(fb, 700, 100) == ogs2_rgb565(0, 0, 255));
        }
        if (cases[k].ty == 66 || cases[k].ty == 67) {
            /* mode2 加算旧蓝面: 66 alpha退终态旧蓝;
               67 左黑不变旧蓝, 右白饱和 */
            CHECK(px_at(fb, 100, 100) == ogs2_rgb565(0, 0, 255));
            CHECK(px_at(fb, 700, 100) ==
                  (cases[k].ty == 66 ? ogs2_rgb565(0, 0, 255)
                                     : ogs2_rgb565(255, 255, 255)));
        }
        if (cases[k].ty == 22 || cases[k].ty == 28 ||
            cases[k].ty == 30 || cases[k].ty == 31 ||
            cases[k].ty == 33 || cases[k].ty == 35 ||
            cases[k].ty == 38 || cases[k].ty == 90)
            CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 0));
        if (cases[k].ty == 23 || cases[k].ty == 91)
            CHECK(px_at(fb, 400, 100) == 0); /* 黑百叶/黑瓷砖终态 */
        if (cases[k].ty >= 24 && cases[k].ty <= 27) {
            /* 加算终态: 24/26 旧蓝+新绿=青; 25/27 退回旧蓝 */
            if (cases[k].ty % 2 == 0)
                CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 255, 255));
            else
                CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        }
        if (cases[k].ty == 43) {
            /* 累积缩放 alpha32 绿幽灵盖旧蓝: 绿高蓝低 */
            CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 50);
            CHECK((px_at(fb, 400, 100) & 31) <= 10);
        }
        if (cases[k].ty == 69) {
            /* 累积缩放加算旧蓝: 蓝饱和、无绿 */
            CHECK((px_at(fb, 400, 100) & 31) >= 30);
            CHECK(((px_at(fb, 400, 100) >> 5) & 63) <= 2);
        }
        if (cases[k].ty == 44 || cases[k].ty == 45 ||
            cases[k].ty == 92 || cases[k].ty == 93)
            CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        if (cases[k].ty == 82 || cases[k].ty == 83) {
            int g = (px_at(fb, 400, 100) >> 5) & 63;
            CHECK(g >= 20 && g <= 26); /* 绿BG压暗160 终态保留 */
        }
        if (cases[k].ty == 84) {
            int g = (px_at(fb, 400, 100) >> 5) & 63;
            CHECK(g >= 28 && g <= 34); /* 压暗128 */
        }
        ogs2_engine_tap(e, 400, 100); /* PAUSE -> END */
        ogs2_engine_update(e, 25);
        if (!ogs2_engine_done(e))
            printf("cold type%d frames%d not done\n",
                   cases[k].ty, cases[k].frames);
        CHECK(ogs2_engine_done(e)); /* 恰 frames 步播完 */
        ogs2_engine_free(e);
    }
    {   /* X0 MASK121: RED 32bpp 字节流 B=0,G=0,R=255,A=255 循环,
           x=0 m=0 已全绿, x=2 m=255 仍旧蓝 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "X0") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 16; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 0, 100) >> 5) & 63) >= 61);
        CHECK((px_at(fb, 2, 100) & 31) >= 30 &&
              ((px_at(fb, 2, 100) >> 5) & 63) <= 1);
        ogs2_engine_free(e);
    }
    {   /* X1 ANIM6 no-op: EFFECT11 停黑不被清 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "X1") == OGS2_OK);
        for (i = 0; i < 80; i++) ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == 0);
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == 0); /* ANIM6 后仍停黑 */
        ogs2_engine_free(e);
    }
    {   /* X2 SPRITE0 别名: 只换 surface 不可见, ANIM4 后才显绿 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "X2") == OGS2_OK);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        CHECK(px_at(fb, 400, 100) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_tap(e, 400, 100);
        for (i = 0; i < 10; i++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 400, 100) >> 5) & 63) >= 40);
        ogs2_engine_free(e);
    }
    {   /* X3 BG_FADE mode1: 红 sprite 区被 alpha128 蓝 BG 减半
           (r~15,b~15), overlay 区黄, 其余蓝 */
        ogs2_engine *e = ogs2_engine_new();
        const ogs2_fb *fb;
        int r, b;
        CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
        CHECK(ogs2_engine_start_script(e, "X3") == OGS2_OK);
        for (i = 0; i < 80; i++) ogs2_engine_update(e, 20);
        fb = ogs2_engine_frame(e);
        CHECK(((px_at(fb, 500, 200) >> 11) & 31) >= 28); /* 红 sprite */
        ogs2_engine_tap(e, 400, 100);
        ogs2_engine_update(e, 25);
        fb = ogs2_engine_frame(e);
        r = (px_at(fb, 500, 200) >> 11) & 31;
        b = px_at(fb, 500, 200) & 31;
        if (!(r >= 12 && r <= 18 && b >= 12 && b <= 18))
            printf("X3 mode1 red area r%d b%d\n", r, b);
        CHECK(r >= 12 && r <= 18 && b >= 12 && b <= 18);
        CHECK(px_at(fb, 100, 100) == ogs2_rgb565(255, 255, 0));
        CHECK(px_at(fb, 100, 300) == ogs2_rgb565(0, 0, 255));
        ogs2_engine_free(e);
    }
    for (k = 0; k < ncases + 4; k++) free(scw[k]);
    free(bg); free(bg2); free(mask); free(over); free(red); free(pak);
#undef CF_RESET
#undef CF_BG
#undef CF_PAUSE
#undef CF_END
#undef CF_EFFECT
}

/* 冷门审计 D 组：BGM pak 声像 x10、SE_WAIT 完成清登记槽、
   菜单等待中存档回退 MENU_INIT 读档重演。 */
static uint8_t *cold_wav(size_t *out)
{
    size_t frames = 44100, bytes = frames * 2, i;
    uint8_t *b = (uint8_t *)calloc(1, 44 + bytes);
    memcpy(b, "RIFF", 4); memcpy(b + 8, "WAVEfmt ", 8);
    memcpy(b + 36, "data", 4);
    b[16] = 16;                         /* fmt size */
    b[20] = 1; b[22] = 1;               /* PCM mono */
    b[24] = 0x44; b[25] = 0xAC;         /* 44100 */
    b[28] = 0x88; b[29] = 0x58; b[30] = 0x01;
    b[32] = 2; b[34] = 16;
    b[40] = (uint8_t)bytes; b[41] = (uint8_t)(bytes >> 8);
    b[42] = (uint8_t)(bytes >> 16);
    b[4] = (uint8_t)(36 + bytes); b[5] = (uint8_t)((36 + bytes) >> 8);
    b[6] = (uint8_t)((36 + bytes) >> 16);
    for (i = 0; i < frames; i++) {
        int16_t s = (i % 100 < 50) ? 8000 : -8000;
        b[44 + i * 2] = (uint8_t)s; b[45 + i * 2] = (uint8_t)(s >> 8);
    }
    *out = 44 + bytes;
    return b;
}
static void test_cold_audio_save(void)
{
    const char *strs[] = {"BGMX", "SEX", "HELLO", "ATLAS", "LABEL", "DESC"};
    uint32_t ops[16];
    tbuf bodies[16];
    int n, i;
    uint8_t *scw_a, *scw_m, *wav, *pak, *atlas;
    size_t l_a, l_m, l_wav, lpak, latlas;
    pak_entry_in entries[5];
    ogs2_engine *e;
    size_t need = 0, written = 0;
    uint8_t *save;

    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 157; tb_arg_str(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 500);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 160; tb_arg_str(&bodies[n], 1); tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 159; tb_arg_int(&bodies[n], 2); n++;      /* SE_WAIT 2 */
    ops[n] = 103; tb32(&bodies[n], 2); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_a = make_scw(ops, bodies, n, strs, 6, &l_a);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL;
                              bodies[i].len = bodies[i].cap = 0; }
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++; /* MENU_INIT 矩形命中 */
    ops[n] = 175; tb_arg_str(&bodies[n], 3); n++;      /* MENU_BG atlas */
    ops[n] = 177; tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 30);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 80); tb_arg_int(&bodies[n], 0);
    tb_arg_str(&bodies[n], 4); tb_arg_str(&bodies[n], 5); n++;
    ops[n] = 173; n++;                                 /* MENU_FREE */
    ops[n] = 174; tb_arg_int(&bodies[n], 0); n++;      /* MENU_RUN */
    ops[n] = 103; tb32(&bodies[n], 2); tb32(&bodies[n], 0xFFFFFFFFu); n++;
    ops[n] = 2; n++;
    scw_m = make_scw(ops, bodies, n, strs, 6, &l_m);
    for (i = 0; i < n; i++) free(bodies[i].d);
    wav = cold_wav(&l_wav);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    entries[0] = (pak_entry_in){"CAUD", scw_a, l_a};
    entries[1] = (pak_entry_in){"CMENU", scw_m, l_m};
    entries[2] = (pak_entry_in){"BGMX", wav, l_wav};
    entries[3] = (pak_entry_in){"SEX", wav, l_wav};
    entries[4] = (pak_entry_in){"ATLAS", atlas, latlas};
    pak = make_pak(entries, 5, &lpak);

    /* BGM 声像 pak 路径 x10；SE_WAIT 点按完成清登记槽 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_BGM, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_SE, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "CAUD") == OGS2_OK);
    ogs2_engine_update(e, 16);
    CHECK(ogs2_audio_chan_pan(ogs2_engine_audio(e),
                              OGS2_AUDIO_BGM, 0) == 5000);
    CHECK(ogs2_audio_playing_chan(ogs2_engine_audio(e),
                                  OGS2_AUDIO_SE, 2));
    ogs2_engine_tap(e, 400, 300);       /* SE_WAIT 点按完成 */
    ogs2_engine_update(e, 16);
    CHECK(ogs2_engine_msg_active(e));
    CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
    save = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_save(e, save, need, &written) == OGS2_OK);
    /* SE 槽2 登记已清（名空/loop0），BGM 槽0 保留脚本 pan500 */
    CHECK(save[900 + 0x57A4 + 2 * 80] == 0);
    CHECK(save[900 + 0x57A4 + 2 * 80 + 0x14] == 0);
    CHECK(memcmp(save + 900 + 0x5704, "BGMX", 5) == 0);
    free(save);
    ogs2_engine_free(e);

    /* 菜单等待中存档 -> 读档重演菜单而非越过 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "CMENU") == OGS2_OK);
    ogs2_engine_update(e, 16);
    CHECK(ogs2_engine_menu_active(e));
    CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
    save = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_save(e, save, need, &written) == OGS2_OK);
    ogs2_engine_free(e);
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_load(e, save, written) == OGS2_OK);
    ogs2_engine_update(e, 16);
    CHECK(ogs2_engine_menu_active(e));  /* 回退 INIT 重收集 */
    { int x, y, w, h;
      ogs2_engine_menu_chip_rect(e, 0, &x, &y, &w, &h);
      ogs2_engine_hover(e, x + w / 2, y + h / 2);
      (void)ogs2_engine_frame(e);
      ogs2_engine_tap(e, x + w / 2, y + h / 2); }
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 16);
    CHECK(!ogs2_engine_menu_active(e));
    CHECK(ogs2_engine_msg_active(e));
    free(save);
    ogs2_engine_free(e);
    free(scw_a); free(scw_m); free(wav); free(atlas); free(pak);
}

/* ---------- 冷门 opcode A 组引擎侧（79/80/86/134/145/207/209/211/243） ---------- */
static void tb_node2(tbuf *b, int kind, int subkind, int32_t value,
                     uint32_t op)
{
    int i;
    uint8_t h[4] = {(uint8_t)kind, (uint8_t)(kind >> 8),
                    (uint8_t)subkind, (uint8_t)(subkind >> 8)};
    tb(b, h, 4);
    tb32(b, (uint32_t)value);
    tb32(b, op);
    for (i = 0; i < 5; i++) tb32(b, 0);
}
/* make_scw 的带标签版（79 跳标签用）：labels 为 (名, 指令下标) 对 */
static uint8_t *make_scw_l(const uint32_t *ops, tbuf *bodies, int count,
                           const char **strings, int nstr,
                           const char **label_names,
                           const int *label_instr, int nlabel,
                           size_t *out_len)
{
    tbuf raw = {0, 0, 0};
    uint32_t offs[256], str_offs[256], str_lens[256], lab_offs[16];
    size_t code_off, strings_off, names_off;
    int i;
    uint8_t *file;
    for (i = 0; i < count + nstr + nlabel; i++) {
        tb32(&raw,0); tb32(&raw,0); tb32(&raw,0); tb32(&raw,0);
    }
    code_off = raw.len;
    for (i = 0; i < count; i++) {
        offs[i] = (uint32_t)(raw.len - code_off);
        tb32(&raw, ops[i]);
        tb32(&raw, 24 + (uint32_t)bodies[i].len);
        tb32(&raw, 0); tb32(&raw, (uint32_t)i); tb32(&raw, 0); tb32(&raw, 0);
        tb(&raw, bodies[i].d, bodies[i].len);
    }
    strings_off = raw.len;
    for (i = 0; i < nstr; i++) {
        size_t l = strlen(strings[i]) + 1;
        str_offs[i] = (uint32_t)(raw.len - strings_off);
        str_lens[i] = (uint32_t)l;
        tb(&raw, strings[i], l);
    }
    names_off = raw.len;
    for (i = 0; i < nlabel; i++) {
        size_t l = strlen(label_names[i]) + 1;
        lab_offs[i] = (uint32_t)(raw.len - names_off);
        tb(&raw, label_names[i], l);
    }
    for (i = 0; i < count; i++) memcpy(raw.d + i * 16, &offs[i], 4);
    for (i = 0; i < nstr; i++) {
        memcpy(raw.d + (count + i) * 16, &str_offs[i], 4);
        memcpy(raw.d + (count + i) * 16 + 8, &str_lens[i], 4);
    }
    for (i = 0; i < nlabel; i++) {
        uint8_t *e = raw.d + (count + nstr + i) * 16;
        uint32_t target = offs[label_instr[i]];
        memcpy(e, &lab_offs[i], 4);
        memcpy(e + 4, &target, 4);
    }
    file = (uint8_t *)calloc(1, 0xC8 + raw.len);
    memcpy(file, "SCW for GswSys", 14);
    {
        uint32_t v;
        v = 0x03000003; memcpy(file + 0x10, &v, 4);
        v = 0; memcpy(file + 0x14, &v, 4);
        v = (uint32_t)raw.len; memcpy(file + 0x18, &v, 4);
        memcpy(file + 0x1C, &v, 4);
        v = 1; memcpy(file + 0x24, &v, 4);
        v = (uint32_t)count; memcpy(file + 0x28, &v, 4);
        v = (uint32_t)nstr; memcpy(file + 0x2C, &v, 4);
        v = (uint32_t)nlabel; memcpy(file + 0x30, &v, 4);
        v = (uint32_t)(strings_off - code_off); memcpy(file + 0x34, &v, 4);
        v = (uint32_t)(names_off - strings_off); memcpy(file + 0x38, &v, 4);
        v = (uint32_t)(raw.len - names_off); memcpy(file + 0x3C, &v, 4);
    }
    memcpy(file + 0xC8, raw.d, raw.len);
    free(raw.d);
    *out_len = 0xC8 + raw.len;
    return file;
}
static void cold_msg(tbuf *b, int str_idx)
{
    tb32(b, (uint32_t)str_idx);
    tb32(b, 0xFFFFFFFFu);
}
static int cold_msg_is(ogs2_engine *e, const char *want)
{
    size_t len = 0;
    const uint8_t *txt = ogs2_engine_msg_text(e, &len);
    return txt && len == strlen(want) && memcmp(txt, want, len) == 0;
}

static void test_cold_opcode(void)
{
    /* 字符串表：0 hi 1 ok 2 bad 3 BGIMG 4 SPR 5 LA */
    const char *strs[] = {"hi", "ok", "bad", "BGIMG", "SPR", "LA"};
    uint32_t ops[16];
    tbuf bodies[16];
    int n, i;
    uint8_t *scw_a, *scw_b, *scw_c, *scw_d, *scw_e, *scw_f, *scw_g;
    size_t la, lb, lc, ld, le, lf, lg;
    uint8_t *bg, *spr, *sys;
    size_t lbg, lspr, lsys;
    uint8_t *pak;
    size_t lpak;
    pak_entry_in entries[16];
    ogs2_engine *e;

    /* A: SET G51=0; MSG hi; 86 清 backlog; 80 刷时间;
          IF G51==0 -> MSG bad; MSG ok; END; MSG bad; END */
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 96;
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 8, 1, 51, 0x1D);
    tb32(&bodies[n], 0x2F);
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 1, 1, 0, 0x1D); n++;
    ops[n] = 103; cold_msg(&bodies[n], 0); n++;
    ops[n] = 86; n++;
    ops[n] = 80; n++;
    ops[n] = 152; /* IF G51==0 跳到下标 7 */
    tb32(&bodies[n], (uint32_t)n); tb32(&bodies[n], 0);
    tb32(&bodies[n], 7); tb32(&bodies[n], 0);
    tb32(&bodies[n], 0); tb32(&bodies[n], 0);
    tb32(&bodies[n], 1);
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 8, 1, 51, 0x1D);
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 1, 1, 0, 0x38); /* G51!=0 落入 ok，假跳 bad */
    tb32(&bodies[n], 1); tb32(&bodies[n], 0); n++;
    ops[n] = 103; cold_msg(&bodies[n], 1); n++; /* 5 ok */
    ops[n] = 2; n++;                            /* 6 */
    ops[n] = 103; cold_msg(&bodies[n], 2); n++; /* 7 bad */
    ops[n] = 2; n++;
    scw_a = make_scw(ops, bodies, n, strs, 6, &la);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* B: 79 已超时跳 ok；C: 79 未超时落 bad。
       77 TIMER_RST; 88 WAIT_ALT 60; 79 ms,LA; MSG bad; END; LA: MSG ok; END */
    {
        const char *lab[] = {"LA"};
        int lab_i[] = {5};
        memset(bodies, 0, sizeof(bodies)); n = 0;
        ops[n] = 77; n++;
        ops[n] = 88; tb_arg_int(&bodies[n], 60); tb_arg_omit(&bodies[n]); n++;
        ops[n] = 79; tb_arg_int(&bodies[n], 10);
        tb32(&bodies[n], 1); tb_node2(&bodies[n], 32, 32, 5, 0x1D); n++;
        ops[n] = 103; cold_msg(&bodies[n], 2); n++;
        ops[n] = 2; n++;
        ops[n] = 103; cold_msg(&bodies[n], 1); n++;
        ops[n] = 2; n++;
        scw_b = make_scw_l(ops, bodies, n, strs, 6, lab, lab_i, 1, &lb);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
        memset(bodies, 0, sizeof(bodies)); n = 0;
        ops[n] = 77; n++;
        ops[n] = 88; tb_arg_int(&bodies[n], 60); tb_arg_omit(&bodies[n]); n++;
        ops[n] = 79; tb_arg_int(&bodies[n], 100000);
        tb32(&bodies[n], 1); tb_node2(&bodies[n], 32, 32, 5, 0x1D); n++;
        ops[n] = 103; cold_msg(&bodies[n], 2); n++;
        ops[n] = 2; n++;
        ops[n] = 103; cold_msg(&bodies[n], 1); n++;
        ops[n] = 2; n++;
        scw_c = make_scw_l(ops, bodies, n, strs, 6, lab, lab_i, 1, &lc);
        for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    }

    /* D: 207 存档画面; MSG ok; END（pak 无 SYSG101，读档模式会失败） */
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 207; n++;
    ops[n] = 103; cold_msg(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    scw_d = make_scw(ops, bodies, n, strs, 6, &ld);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* E: 209 鉴赏; MSG ok; END */
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 209; n++;
    ops[n] = 103; cold_msg(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    scw_e = make_scw(ops, bodies, n, strs, 6, &le);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }
    /* F: 211 退出确认; MSG ok; END */
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 211; n++;
    ops[n] = 103; cold_msg(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    scw_f = make_scw(ops, bodies, n, strs, 6, &lf);
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    /* G: BG 蓝; SPRITE slot4 绿; 97 S[4]="SPR"; 134 清 slot4;
          243 名空 no-op; 145; SEL_ITEM ok->LA; SEL_END; LA: MSG ok; END */
    memset(bodies, 0, sizeof(bodies)); n = 0;
    ops[n] = 118; tb_arg_str(&bodies[n], 3);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]);
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 119; tb_arg_int(&bodies[n], 4); tb_arg_str(&bodies[n], 4);
    tb_arg_int(&bodies[n], 300); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 97;
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 16, 1, 4, 0x1D);
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 2, 2, 4, 0x2F); n++;
    ops[n] = 134; n++;
    ops[n] = 243; tb_arg_int(&bodies[n], 11); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 145; n++;
    ops[n] = 148; tb_arg_str(&bodies[n], 1);
    tb32(&bodies[n], 1); tb_node2(&bodies[n], 32, 32, 5, 0x1D);
    tb_arg_omit(&bodies[n]); n++;
    ops[n] = 147; n++;
    ops[n] = 103; cold_msg(&bodies[n], 1); n++;
    ops[n] = 2; n++;
    {
        const char *lab[] = {"LA"};
        int lab_i[] = {8};
        scw_g = make_scw_l(ops, bodies, n, strs, 6, lab, lab_i, 1, &lg);
    }
    for (i = 0; i < n; i++) { free(bodies[i].d); bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; }

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    spr = make_grp_solid(64, 64, 24, 0, 255, 0, 255, &lspr);
    sys = make_grp_solid(800, 600, 24, 255, 0, 0, 255, &lsys);
    entries[0] = (pak_entry_in){"COLDA", scw_a, la};
    entries[1] = (pak_entry_in){"COLDB", scw_b, lb};
    entries[2] = (pak_entry_in){"COLDC", scw_c, lc};
    entries[3] = (pak_entry_in){"COLDD", scw_d, ld};
    entries[4] = (pak_entry_in){"COLDE", scw_e, le};
    entries[5] = (pak_entry_in){"COLDF", scw_f, lf};
    entries[6] = (pak_entry_in){"COLDTG", scw_g, lg};
    entries[7] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[8] = (pak_entry_in){"SPR", spr, lspr};
    entries[9] = (pak_entry_in){"SYSG100", sys, lsys};
    entries[10] = (pak_entry_in){"SYSG102", sys, lsys};
    entries[11] = (pak_entry_in){"SYSG103", sys, lsys};
    entries[12] = (pak_entry_in){"SYSG400", sys, lsys};
    entries[13] = (pak_entry_in){"SYSG401", sys, lsys};
    entries[14] = (pak_entry_in){"SYSG402", sys, lsys};
    entries[15] = (pak_entry_in){"SYSG500", sys, lsys};
    pak = make_pak(entries, 16, &lpak);

    /* A: 86/80 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDA") == OGS2_OK);
    ogs2_engine_update(e, 0);
    CHECK(cold_msg_is(e, "hi"));
    CHECK(ogs2_engine_backlog_count(e) == 1);
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 20);
    ogs2_engine_tap(e, 400, 300);
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 20);
    CHECK(cold_msg_is(e, "ok")); /* 80 已把 G51 刷成当前月份 */
    CHECK(ogs2_engine_backlog_count(e) == 1); /* 86 清掉 hi，只剩 ok */
    ogs2_engine_free(e);

    /* B/C: 79 超时跳 / 未超时不跳 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDB") == OGS2_OK);
    ogs2_engine_update(e, 0);
    ogs2_engine_update(e, 100);
    CHECK(cold_msg_is(e, "ok"));
    ogs2_engine_free(e);
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDC") == OGS2_OK);
    ogs2_engine_update(e, 0);
    ogs2_engine_update(e, 100);
    CHECK(cold_msg_is(e, "bad"));
    ogs2_engine_free(e);

    /* D: 207 存档画面阻塞，取消后继续脚本 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDD") == OGS2_OK);
    ogs2_engine_update(e, 0);
    CHECK(ogs2_engine_title_active(e) == 1);
    CHECK(!ogs2_engine_msg_active(e));
    settle_sys(e);
    ogs2_engine_cancel(e, 400, 300);
    settle_sys(e);
    ogs2_engine_update(e, 0);
    CHECK(ogs2_engine_title_active(e) == 0);
    CHECK(cold_msg_is(e, "ok"));
    ogs2_engine_free(e);

    /* E: 209 鉴赏阻塞，取消后继续 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDE") == OGS2_OK);
    ogs2_engine_update(e, 0);
    CHECK(ogs2_engine_sysg400_active(e));
    CHECK(!ogs2_engine_msg_active(e));
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 20); /* 入场转场 */
    ogs2_engine_tap(e, 700, 573); /* 退出 chip */
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 20);
    CHECK(!ogs2_engine_sysg400_active(e));
    CHECK(cold_msg_is(e, "ok"));
    ogs2_engine_free(e);

    /* F: 211 退出确认，点否后继续 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDF") == OGS2_OK);
    ogs2_engine_update(e, 0);
    CHECK(ogs2_engine_confirm_active(e) == 2);
    CHECK(!ogs2_engine_msg_active(e));
    settle_sys(e);
    ogs2_engine_tap(e, 418 + 35, 290 + 13); /* 否按钮 */
    settle_sys(e);
    ogs2_engine_update(e, 0);
    CHECK(ogs2_engine_confirm_active(e) == 0);
    CHECK(cold_msg_is(e, "ok"));
    ogs2_engine_free(e);

    /* G: 134 清 S[4] 镜像 / 243 名空 no-op / 145 选择肢 */
    e = ogs2_engine_new();
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK);
    CHECK(ogs2_engine_start_script(e, "COLDTG") == OGS2_OK);
    ogs2_engine_update(e, 0);
    {
        const uint8_t *sv;
        size_t sv_len = 99;
        CHECK(ogs2_engine_get_str_var(e, 4, &sv, &sv_len) == OGS2_OK);
        CHECK(sv_len == 0); /* 134 已清（97 刚写入 SPR） */
    }
    CHECK(ogs2_engine_choice_count(e) == 1);
    for (i = 0; i < 60; i++) ogs2_engine_update(e, 20); /* 入场动画 */
    {
        int x, y, w, h;
        ogs2_engine_choice_rect(e, 0, &x, &y, &w, &h);
        ogs2_engine_hover(e, x + w / 2, y + h / 2);
        ogs2_engine_tap(e, x + w / 2, y + h / 2);
    }
    for (i = 0; i < 120; i++) ogs2_engine_update(e, 20);
    CHECK(cold_msg_is(e, "ok"));
    ogs2_engine_free(e);

    free(pak); free(bg); free(spr); free(sys);
    free(scw_a); free(scw_b); free(scw_c); free(scw_d);
    free(scw_e); free(scw_f); free(scw_g);
    printf("cold opcode engine: ok\n");
}

/* 冷门 opcode 参数 engine 侧（A 组子任务3）：EFFECT flag 归一化、
   BG_FADE 空名/长名、CHARA 长名、音频空名登记/pan 饱和/SE chan5、
   MOVIE dx=dy=0 与 int16 截断、ANIM 极端 p3/p4、MENU 负宽、
   BOOK 载图失败与清槽名、极端坐标不崩。 */
static void test_cold_opcode_engine(void)
{
    static char longname[80];
    const char *strs[] = {"BGIMG", "RED", "", "HELLO", "BGMX", "SEX",
                          "ATLAS", "LABEL", "DESC", "STRIP", longname};
    uint32_t ops[32];
    tbuf bodies[32];
    int n, i, k;
    uint8_t *scw[16];
    size_t ls[16];
    uint8_t *bg, *red, *atlas, *strip, *wav, *pak, *pak_book;
    uint8_t *sys610, *sys600;
    size_t lbg, lred, latlas, lstrip, lwav, lpak, lpak_book, l610, l600;
    pak_entry_in entries[24];
    static char names[16][8];
    memset(longname, 'A', 70); longname[70] = 0;
    memset(bodies, 0, sizeof(bodies)); n = 0;
#define CO_RESET() do { for (i = 0; i < n; i++) { free(bodies[i].d); \
    bodies[i].d = NULL; bodies[i].len = bodies[i].cap = 0; } n = 0; } while (0)
#define CO_BG(si) do { ops[n] = 118; tb_arg_str(&bodies[n], si); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); \
    tb_arg_omit(&bodies[n]); tb_arg_omit(&bodies[n]); n++; } while (0)
#define CO_MSG() do { ops[n] = 103; tb32(&bodies[n], 3); \
    tb32(&bodies[n], 0xFFFFFFFFu); n++; } while (0)
#define CO_PAUSE() do { ops[n] = 89; n++; } while (0)
#define CO_END() do { ops[n] = 2; n++; } while (0)
#define CO_SCRIPT(idx, nm) do { \
    scw[idx] = make_scw(ops, bodies, n, strs, 11, &ls[idx]); \
    snprintf(names[idx], 8, "%s", nm); CO_RESET(); } while (0)

    /* 0..3 EFFECT flag: 92/-1 隐藏, 92/2 隐藏, 92/1 显示, 0/1 隐藏 */
    { static const int ef[4][2] = {{92,-1},{92,2},{92,1},{0,1}};
      for (k = 0; k < 4; k++) {
        CO_BG(0); CO_MSG(); CO_PAUSE();
        ops[n] = 126; tb_arg_int(&bodies[n], ef[k][0]);
        tb_arg_int(&bodies[n], ef[k][1]); tb_arg_omit(&bodies[n]);
        tb_arg_omit(&bodies[n]); n++;
        CO_PAUSE(); CO_MSG(); CO_END();
        { char nm[8]; snprintf(nm, 8, "E%d", k); CO_SCRIPT(k, nm); }
      } }
    /* 4 BG_FADE 空名+空 slot3+BG 非 BLACK: 不起两段转场 */
    CO_BG(0);
    ops[n] = 128; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 1); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(4, "F0");
    /* 5 CHARA 长名清旧脸图 */
    CO_BG(0);
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_omit(&bodies[n]); n++;
    CO_PAUSE();
    ops[n] = 131; tb_arg_str(&bodies[n], 10); tb_arg_omit(&bodies[n]); n++;
    CO_PAUSE(); CO_END(); CO_SCRIPT(5, "F1");
    /* 6 音频空名登记 + SE chan5 不触 UI 槽 */
    ops[n] = 157; tb_arg_str(&bodies[n], 4); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 500);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 160; tb_arg_str(&bodies[n], 5); tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    CO_PAUSE();
    ops[n] = 157; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], -300);
    tb_arg_int(&bodies[n], -100); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 160; tb_arg_str(&bodies[n], 2); tb_arg_int(&bodies[n], 2);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 200);
    tb_arg_int(&bodies[n], -50); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 169; tb_arg_int(&bodies[n], 5); tb_arg_int(&bodies[n], 777);
    tb_arg_int(&bodies[n], 100); n++; /* SE_VOL_FADE chan5 */
    CO_MSG(); CO_END(); CO_SCRIPT(6, "A0");
    /* 7 BGM pan 极端饱和 */
    ops[n] = 157; tb_arg_str(&bodies[n], 4); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); tb_arg_int(&bodies[n], INT32_MAX);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    CO_PAUSE();
    ops[n] = 170; tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], INT32_MIN); tb_arg_int(&bodies[n], 100); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(7, "A1");
    /* 8 MOVIE dx=dy=0 clickSkip 阻塞 */
    CO_BG(0);
    ops[n] = 186; tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 10); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 1); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(8, "M0");
    /* 9 MOVIE 坐标 int16 截断: x0=65536->0, x1=65538->2 */
    CO_BG(9);
    ops[n] = 186; tb_arg_int(&bodies[n], 65536); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 65536); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 65538); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(9, "M1");
    /* 10 ANIM 极端 p3/p4 不挂死 */
    CO_BG(0);
    ops[n] = 119; tb_arg_int(&bodies[n], 1); tb_arg_str(&bodies[n], 1);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 244; tb_arg_int(&bodies[n], 3); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], INT32_MAX); tb_arg_int(&bodies[n], INT32_MAX); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(10, "N0");
    /* 11 MENU 负宽 chip 不命中 */
    ops[n] = 172; tb_arg_int(&bodies[n], 0x10000000); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 6); n++;
    ops[n] = 177; tb_arg_int(&bodies[n], 2); tb_arg_int(&bodies[n], 100);
    tb_arg_int(&bodies[n], 100); tb_arg_int(&bodies[n], -4);
    tb_arg_int(&bodies[n], 30); tb_arg_int(&bodies[n], 0);
    tb_arg_int(&bodies[n], 0); tb_arg_int(&bodies[n], 80);
    tb_arg_int(&bodies[n], 0); tb_arg_str(&bodies[n], 7);
    tb_arg_str(&bodies[n], 8); n++;
    ops[n] = 173; n++;
    ops[n] = 174; tb_arg_int(&bodies[n], 1); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(11, "U0");
    /* 12 BOOK: 载图失败不进入 / 成功清槽名 */
    CO_BG(0);
    ops[n] = 131; tb_arg_str(&bodies[n], 1); tb_arg_omit(&bodies[n]); n++;
    ops[n] = 212; n++;
    CO_MSG(); CO_END(); CO_SCRIPT(12, "B0");
    /* 13 极端坐标 BG/SPRITE/MASK 空名/THUMB */
    ops[n] = 118; tb_arg_str(&bodies[n], 0);
    tb_arg_int(&bodies[n], INT32_MAX); tb_arg_int(&bodies[n], INT32_MIN);
    tb_arg_int(&bodies[n], INT32_MIN); tb_arg_int(&bodies[n], INT32_MAX); n++;
    ops[n] = 119; tb_arg_int(&bodies[n], 7); tb_arg_str(&bodies[n], 1);
    tb_arg_int(&bodies[n], INT32_MIN); tb_arg_int(&bodies[n], INT32_MAX);
    tb_arg_int(&bodies[n], INT32_MAX); tb_arg_int(&bodies[n], INT32_MIN); n++;
    ops[n] = 120; tb_arg_str(&bodies[n], 2); n++;
    ops[n] = 172; tb_arg_int(&bodies[n], 0); n++;
    ops[n] = 175; tb_arg_str(&bodies[n], 6); n++;
    ops[n] = 245; tb_arg_int(&bodies[n], INT32_MAX);
    tb_arg_int(&bodies[n], INT32_MIN); tb_arg_int(&bodies[n], INT32_MAX);
    tb_arg_int(&bodies[n], INT32_MAX); tb_arg_int(&bodies[n], INT32_MIN);
    tb_arg_int(&bodies[n], INT32_MAX); n++;
    CO_MSG(); CO_END(); CO_SCRIPT(13, "X9");

    bg = make_grp_solid(800, 600, 24, 0, 0, 255, 255, &lbg);
    red = make_grp_solid(800, 600, 32, 255, 0, 0, 255, &lred);
    atlas = make_grp_solid(1000, 600, 32, 255, 0, 255, 255, &latlas);
    strip = make_grp_solid(7, 1, 24, 0, 0, 255, 255, &lstrip);
    strip[40 + 2 * 3] = 0; strip[40 + 2 * 3 + 2] = 255;
    wav = cold_wav(&lwav);
    sys610 = make_grp_solid(800, 600, 24, 0, 255, 0, 255, &l610);
    sys600 = make_grp_solid(800, 600, 32, 255, 255, 0, 255, &l600);
    for (k = 0; k < 14; k++)
        entries[k] = (pak_entry_in){names[k], scw[k], ls[k]};
    entries[14] = (pak_entry_in){"BGIMG", bg, lbg};
    entries[15] = (pak_entry_in){"RED", red, lred};
    entries[16] = (pak_entry_in){"ATLAS", atlas, latlas};
    entries[17] = (pak_entry_in){"STRIP", strip, lstrip};
    entries[18] = (pak_entry_in){"BGMX", wav, lwav};
    entries[19] = (pak_entry_in){"SEX", wav, lwav};
    entries[20] = (pak_entry_in){"SYSG610", sys610, l610};
    pak = make_pak(entries, 21, &lpak); /* 只有 610 无 600 */
    entries[21] = (pak_entry_in){"SYSG600", sys600, l600};
    pak_book = make_pak(entries, 22, &lpak_book);

#define CO_ENGINE(nm) ogs2_engine *e = ogs2_engine_new(); \
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak, lpak) == OGS2_OK); \
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_BGM, pak, lpak) == OGS2_OK); \
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_SE, pak, lpak) == OGS2_OK); \
    CHECK(ogs2_engine_start_script(e, nm) == OGS2_OK)

    for (k = 0; k < 4; k++) {
        CO_ENGINE(names[k]);
        ogs2_engine_update(e, 16);
        CHECK(ogs2_engine_msg_active(e));
        ogs2_engine_tap(e, 400, 300); /* 过 MSG */
        ogs2_engine_update(e, 16);    /* 停在 PAUSE */
        ogs2_engine_tap(e, 400, 300); /* 过 PAUSE */
        ogs2_engine_update(e, 16);    /* EFFECT 后停在 PAUSE */
        ogs2_engine_tap(e, 400, 300); /* 打字机补全多一次 */
        ogs2_engine_update(e, 16);
        if (k == 2)
            CHECK(ogs2_engine_msg_visible(e));
        else
            CHECK(!ogs2_engine_msg_visible(e));
        ogs2_engine_free(e);
    }
    { CO_ENGINE("F0");
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_msg_active(e)); /* 空名不起转场直达 MSG */
      ogs2_engine_free(e); }
    { CO_ENGINE("F1");
      ogs2_engine_update(e, 16);
      CHECK(px_at(ogs2_engine_frame(e), 400, 100) ==
            ogs2_rgb565(255, 0, 0));
      ogs2_engine_tap(e, 400, 100);
      ogs2_engine_update(e, 16);
      CHECK(px_at(ogs2_engine_frame(e), 400, 100) ==
            ogs2_rgb565(0, 0, 255)); /* 长名清脸图 */
      ogs2_engine_free(e); }
    { CO_ENGINE("A0");
      size_t need = 0, written = 0;
      uint8_t *save;
      int32_t pan, vol;
      ogs2_engine_update(e, 16);
      CHECK(ogs2_audio_playing_chan(ogs2_engine_audio(e),
                                    OGS2_AUDIO_BGM, 0));
      ogs2_engine_tap(e, 400, 300);
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_msg_active(e));
      /* 空名登记空槽但不停旧声 */
      CHECK(ogs2_audio_playing_chan(ogs2_engine_audio(e),
                                    OGS2_AUDIO_BGM, 0));
      CHECK(ogs2_audio_chan_vol(ogs2_engine_audio(e),
                                OGS2_AUDIO_SE, 5) == 0);
      CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
      save = (uint8_t *)malloc(need);
      CHECK(ogs2_engine_save(e, save, need, &written) == OGS2_OK);
      CHECK(save[900 + 0x5704] == 0);              /* BGM 名空 */
      memcpy(&pan, save + 900 + 0x5704 + 0x18, 4);
      memcpy(&vol, save + 900 + 0x5704 + 0x1C, 4);
      CHECK(pan == -300 && vol == -100);
      CHECK(save[900 + 0x57A4 + 2 * 80] == 0);     /* SE 名空 */
      memcpy(&pan, save + 900 + 0x57A4 + 2 * 80 + 0x18, 4);
      memcpy(&vol, save + 900 + 0x57A4 + 2 * 80 + 0x1C, 4);
      CHECK(pan == 200 && vol == -50);
      free(save);
      ogs2_engine_free(e); }
    { CO_ENGINE("A1");
      ogs2_engine_update(e, 16);
      CHECK(ogs2_audio_chan_pan(ogs2_engine_audio(e),
                                OGS2_AUDIO_BGM, 0) == 10000);
      ogs2_engine_tap(e, 400, 300);
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_msg_active(e));
      CHECK(ogs2_audio_chan_pan(ogs2_engine_audio(e),
                                OGS2_AUDIO_BGM, 0) == -10000);
      ogs2_engine_free(e); }
    { CO_ENGINE("M0");
      ogs2_engine_update(e, 1000);
      CHECK(!ogs2_engine_msg_active(e)); /* dx=dy=0 照常阻塞 */
      ogs2_engine_tap(e, 400, 300);
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_msg_active(e));
      ogs2_engine_free(e); }
    { CO_ENGINE("M1");
      ogs2_engine_update(e, 16);
      ogs2_engine_update(e, 100);
      CHECK(ogs2_engine_msg_active(e));
      CHECK(px_at(ogs2_engine_frame(e), 0, 0) == 0xf800);
      ogs2_engine_free(e); }
    { CO_ENGINE("N0");
      ogs2_engine_update(e, 16);
      ogs2_engine_update(e, 16); /* 首帧返回即不挂死 */
      (void)ogs2_engine_frame(e);
      ogs2_engine_free(e); }
    { CO_ENGINE("U0");
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_menu_active(e));
      ogs2_engine_tap(e, 98, 115);
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_menu_active(e)); /* 负宽不命中 */
      ogs2_engine_free(e); }
    { CO_ENGINE("B0"); /* SYSG600 缺失: 不进入 BOOK 直达 MSG */
      size_t need = 0, written = 0;
      uint8_t *save;
      ogs2_engine_update(e, 16);
      CHECK(ogs2_engine_msg_active(e));
      CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
      save = (uint8_t *)malloc(need);
      CHECK(ogs2_engine_save(e, save, need, &written) == OGS2_OK);
      CHECK(save[900 + 0x5154] == 0);              /* slot0 名空 */
      CHECK(save[900 + 0x5154 + 0xCC] == 0);       /* slot1 名空 */
      CHECK(save[900 + 0x5154 + 3 * 0xCC] == 0);   /* slot3 名空 */
      free(save);
      ogs2_engine_free(e); }
    { ogs2_engine *e = ogs2_engine_new();
      CHECK(ogs2_engine_add_pak(e, OGS2_PAK_OTHER, pak_book,
                                lpak_book) == OGS2_OK);
      CHECK(ogs2_engine_start_script(e, "B0") == OGS2_OK);
      ogs2_engine_update(e, 16);
      for (i = 0; i < 60; i++) ogs2_engine_update(e, 16);
      CHECK(!ogs2_engine_msg_active(e)); /* BOOK 等待中 */
      ogs2_engine_free(e); }
    { CO_ENGINE("X9");
      ogs2_engine_update(e, 16);
      (void)ogs2_engine_frame(e);
      CHECK(ogs2_engine_msg_active(e));
      ogs2_engine_free(e); }
#undef CO_ENGINE
#undef CO_SCRIPT
#undef CO_END
#undef CO_PAUSE
#undef CO_MSG
#undef CO_BG
#undef CO_RESET
    for (k = 0; k < 14; k++) free(scw[k]);
    free(bg); free(red); free(atlas); free(strip); free(wav);
    free(sys610); free(sys600); free(pak); free(pak_book);
}

int main(int argc, char **argv)
{
    test_cold_opcode();
    test_cold_opcode_engine();
    test_cold_audio_save();
    test_auto_backlog();
    test_dialog_audit();
    test_secondary_paths();
    test_lifecycle2();
    test_logo_system_load();
    test_text();
    test_movie();
    test_layers();
    test_window_frame();
    test_chip_alpha_mode();
    test_ghidra();
    test_button_effects();
    test_anim_effect();
    test_effect_grad();
    test_selfcheck_fx();
    test_effect_gpt();
    test_effect3a();
    test_effect3c();
    test_effect3d();
    test_cold_fx();
    test_backlog_read();
    test_ui_state_machine();
    test_input_audit();
    if (argc >= 2) {
        FILE *f = fopen(argv[1], "rb");
        long size;
        uint8_t *data;
        ogs2_engine *eng;
        int i, msgs = 0, named = 0, menus = 0, books = 0;
        CHECK(f != NULL);
        if (!f) return 1;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        data = (uint8_t *)malloc((size_t)size);
        CHECK(fread(data, 1, (size_t)size, f) == (size_t)size);
        fclose(f);
        eng = ogs2_engine_new();
        CHECK(eng != NULL);
        CHECK(ogs2_engine_add_pak(eng, OGS2_PAK_SCR, data,
                                  (size_t)size) == OGS2_OK);
        /* 入口 TITLE：logo 后脚本进 MAINLOOP 或主菜单，菜单选首项继续 */
        CHECK(ogs2_engine_start_script(eng, "TITLE") == OGS2_OK);
        ogs2_engine_settings(eng)->text_speed_level = 0;
        for (i = 0; i < 30000 && !ogs2_engine_done(eng); i++) {
            ogs2_engine_update(eng, 16);
            if (ogs2_engine_msg_active(eng)) {
                size_t nl;
                msgs++;
                if (ogs2_engine_msg_name(eng, &nl))
                    named++;
            }
            if (ogs2_engine_menu_active(eng)) {
                int x, y, w, h;
                menus++;
                ogs2_engine_menu_chip_rect(eng, 0, &x, &y, &w, &h);
                ogs2_engine_tap(eng, x + w / 2, y + h / 2);
                continue;
            }
            if (ogs2_engine_book_active(eng)) {
                books++;
                ogs2_engine_tap(eng, 400, 110);
                continue;
            }
            if (ogs2_engine_choice_count(eng) > 0) {
                int x, y, w, h;
                ogs2_engine_choice_rect(eng, 0, &x, &y, &w, &h);
                ogs2_engine_tap(eng, x + w / 2, y + h / 2);
            } else {
                ogs2_engine_tap(eng, 400, 300);
            }
            if (i % 500 == 0) (void)ogs2_engine_frame(eng);
        }
        printf("engine: msgs=%d named=%d menus=%d books=%d done=%d status=%s\n", msgs, named, menus, books,
               ogs2_engine_done(eng), ogs2_engine_status(eng));
        CHECK(msgs > 0);
        CHECK(named > 0);
        /* 首运行/二次运行：首运行 TITLE logo 后 G100==0 跳 MAINLOOP
           进正篇（不进菜单）；System.sav 落盘（G70=1/G100=1）后
           二次运行读入先清 G70..79，故先重播 logo、后进主菜单
           chip 可见可点（logo 每冷启动都播，非仅首运行）。 */
        {
            ogs2_engine *e1 = ogs2_engine_new();
            size_t sys_size = 0;
            uint8_t *sys;
            int j, saw_mainloop = 0;
            CHECK(ogs2_engine_add_pak(e1, OGS2_PAK_SCR, data,
                                      (size_t)size) == OGS2_OK);
            CHECK(ogs2_engine_start(e1) == OGS2_OK);
            for (j = 0; j < 20000 && !saw_mainloop; j++) {
                ogs2_engine_update(e1, 16);
                CHECK(!ogs2_engine_menu_active(e1)); /* 首运行无菜单 */
                if (strcmp(ogs2_engine_script_name(e1), "MAINLOOP") == 0)
                    saw_mainloop = 1;
                if (j % 30 == 0)
                    ogs2_engine_tap(e1, 400, 300);
            }
            CHECK(saw_mainloop);
            CHECK(ogs2_engine_system_save(e1, NULL, 0, &sys_size) == OGS2_OK);
            sys = (uint8_t *)malloc(sys_size);
            CHECK(ogs2_engine_system_save(e1, sys, sys_size,
                                          &sys_size) == OGS2_OK);
            CHECK(sys_g_get(sys, sys_size, 70) == 1 &&
                  sys_g_get(sys, sys_size, 100) == 1);
            ogs2_engine_free(e1);
            e1 = ogs2_engine_new();
            CHECK(ogs2_engine_add_pak(e1, OGS2_PAK_SCR, data,
                                      (size_t)size) == OGS2_OK);
            ogs2_engine_set_system_write_cb(e1, test_system_write);
            test_sys_write_count = 0;
            CHECK(ogs2_engine_system_load(e1, sys, sys_size) == OGS2_OK);
            free(sys);
            /* 读入清 G70..79、保留 G100：内存态再存出验证 */
            CHECK(ogs2_engine_system_save(e1, NULL, 0, &sys_size) == OGS2_OK);
            sys = (uint8_t *)malloc(sys_size);
            CHECK(ogs2_engine_system_save(e1, sys, sys_size,
                                          &sys_size) == OGS2_OK);
            {
                int gi;
                for (gi = 70; gi <= 79; gi++)
                    CHECK(sys_g_get(sys, sys_size, gi) == 0);
            }
            CHECK(sys_g_get(sys, sys_size, 100) == 1);
            free(sys);
            CHECK(ogs2_engine_start(e1) == OGS2_OK);
            {
                int logo_frames = 0;
                /* 不点按：logo 全程（EFFECT+WAIT+EFFECT）播完才出菜单，
                   帧数远大于无 logo 直达菜单的转场帧数 */
                for (j = 0; j < 20000 && !ogs2_engine_menu_active(e1); j++) {
                    ogs2_engine_update(e1, 16);
                    if (!ogs2_engine_menu_active(e1) &&
                        strcmp(ogs2_engine_script_name(e1), "TITLE") == 0)
                        logo_frames++; /* 先 logo：TITLE 内菜单未出 */
                }
                printf("engine: second run logo_frames=%d sys_writes=%d\n",
                       logo_frames, test_sys_write_count);
                CHECK(logo_frames >= 200); /* logo 阶段在菜单之前 */
                /* 读入不连写 + 脚本置 G70=1 落盘恰一次 */
                CHECK(test_sys_write_count == 1);
            }
            CHECK(ogs2_engine_menu_active(e1));
            CHECK(ogs2_engine_menu_visible(e1));
            CHECK(ogs2_engine_menu_chip_count(e1) == 4); /* 锁定态恰好4 */
            /* 无 GRP 包：载图失败不进入，命令返回 0 */
            CHECK(ogs2_engine_command(e1, 3) == 0);
            settle_sys(e1);
            CHECK(ogs2_engine_title_active(e1) == 0);
            CHECK(ogs2_engine_command(e1, 2) == 0);
            settle_sys(e1);
            CHECK(ogs2_engine_title_active(e1) == 0);
            {
                int x, y, w, h, k;
                ogs2_engine_menu_chip_rect(e1, 0, &x, &y, &w, &h);
                for (k = 0; k < 200; k++)
                    ogs2_engine_update(e1, 16); /* 等 MENU_RUN 转场完 */
                ogs2_engine_tap(e1, x + w / 2, y + h / 2);
                for (k = 0; k < 200; k++)
                    ogs2_engine_update(e1, 16);
                CHECK(!ogs2_engine_menu_active(e1));
                /* START -> MAINLOOP -> T001，200 帧内已离开 TITLE */
                CHECK(strcmp(ogs2_engine_script_name(e1),
                             "TITLE") != 0);
                /* PC 操作：推进数条后右键隐藏、点按恢复、滚轮上回想 */
                for (k = 0; k < 4000; k++) {
                    ogs2_engine_update(e1, 16);
                    if (k % 20 == 0) ogs2_engine_tap(e1, 400, 300);
                    if (ogs2_engine_msg_active(e1) && k > 500) break;
                }
                if (ogs2_engine_msg_active(e1)) {
                    ogs2_engine_cancel(e1, 400, 300);
                    CHECK(ogs2_engine_window_hidden(e1));
                    CHECK(!ogs2_engine_msg_visible(e1));
                    ogs2_engine_tap(e1, 400, 300);
                    CHECK(!ogs2_engine_window_hidden(e1));
                    ogs2_engine_wheel(e1, -1, 400, 300);
                    if (ogs2_engine_backlog_active(e1)) {
                        const uint8_t *bt; size_t bl;
                        CHECK(ogs2_engine_backlog_entry(e1, 0, &bt, &bl));
                        ogs2_engine_cancel(e1, 400, 300);
                        CHECK(!ogs2_engine_backlog_active(e1));
                    }
                    ogs2_engine_toggle_auto(e1);
                    CHECK(ogs2_engine_auto_mode(e1));
                    ogs2_engine_toggle_auto(e1);
                    /* deep-audit: F1存档画面取消后F2读档不得残留save_mode；
                       回标题清瞬时状态 */
                    CHECK(ogs2_engine_command(e1, 1) == 0); /* 无GRP不进入 */
                    settle_sys(e1);
                    CHECK(ogs2_engine_title_active(e1) == 0);
                    ogs2_engine_command(e1, 4);
                    CHECK(!ogs2_engine_done(e1));
                    CHECK(strcmp(ogs2_engine_script_name(e1), "TITLE") == 0);
                }
            }
            ogs2_engine_free(e1);
        }
        /* TITLE 菜单路径：MENU_INIT/BG/BTN/FREE/RUN 应等点击 */
        {
            ogs2_engine *e2 = ogs2_engine_new();
            int j, menu_seen = 0;
            CHECK(e2 != NULL);
            CHECK(ogs2_engine_add_pak(e2, OGS2_PAK_SCR, data,
                                      (size_t)size) == OGS2_OK);
            {
                /* System.sav G[100]=1：非首运行 logo 后进主菜单
                   （首运行 G100==0 去 OP）；读入清 G70 重播 logo */
                size_t sys_size = 0;
                uint8_t *sys;
                CHECK(ogs2_engine_system_save(e2, NULL, 0, &sys_size) == OGS2_OK);
                sys = (uint8_t *)malloc(sys_size);
                CHECK(ogs2_engine_system_save(e2, sys, sys_size,
                                              &sys_size) == OGS2_OK);
                {
                    size_t nsize = 0;
                    uint8_t *nsys = sys_g_set(sys, sys_size, 100, 1, &nsize);
                    CHECK(nsys != NULL);
                    free(sys);
                    sys = nsys;
                    sys_size = nsize;
                }
                CHECK(ogs2_engine_system_load(e2, sys, sys_size) == OGS2_OK);
                free(sys);
            }
            if (ogs2_engine_start_script(e2, "TITLE") == OGS2_OK) {
                for (j = 0; j < 20000 && !ogs2_engine_done(e2); j++) {
                    ogs2_engine_update(e2, 16);
                    if (ogs2_engine_menu_active(e2)) {
                        int x, y, w, h;
                        menu_seen = 1;
                        CHECK(ogs2_engine_menu_chip_count(e2) >= 1);
                        CHECK(ogs2_engine_menu_count(e2) ==
                              ogs2_engine_menu_chip_count(e2));
                        CHECK(strcmp(ogs2_engine_script_name(e2),
                                     "TITLE") == 0);
                        ogs2_engine_menu_chip_rect(e2, 0, &x, &y, &w, &h);
                        CHECK(w > 0 && h > 0);
                        CHECK(ogs2_engine_menu_visible(e2));
                        (void)ogs2_engine_frame(e2);
                        {
                            uint32_t gen = ogs2_engine_frame_gen(e2);
                            ogs2_engine_tap(e2, x + w / 2, y + h / 2);
                            if (ogs2_engine_menu_active(e2))
                                continue; /* MENU_RUN 转场期不接受点选 */
                            /* 点选后 chip 保留至下次 BG，帧更新 */
                            CHECK(ogs2_engine_menu_visible(e2));
                            CHECK(!ogs2_engine_menu_active(e2));
                            (void)ogs2_engine_frame(e2);
                            CHECK(ogs2_engine_frame_gen(e2) > gen);
                        }
                        break;
                    }
                    ogs2_engine_tap(e2, 400, 300);
                }
            }
            printf("engine: title menu_seen=%d chips=%u\n", menu_seen,
                   ogs2_engine_menu_chip_count(e2));
            CHECK(menu_seen);
            ogs2_engine_free(e2);
        }
        ogs2_engine_free(eng);
        free(data);
    }
    if (failures) {
        printf("engine_test: %d failures\n", failures);
        return 1;
    }
    printf("engine_test: ok\n");
    return 0;
}
