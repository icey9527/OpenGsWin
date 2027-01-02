#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ogs_backend.h"
#include "ogs_gswin5.h"

/* GsWin5 合成测试 + 可选真实 SCR pak 普查断言（argv[1]）。
   真实包不进仓库；数字来自 2026-12-30 外传 SCR 普查。 */
static int fails;
#define CHECK(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

/* 最小 DataPack5：1 条目 "entry"，数据为最小 Scw5.x（END 一条）。
   LZSS 字面量直存：每 8 字节前加 0xFF 标志。 */
static size_t lzss_literal(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t i, o = 0;
    for (i = 0; i < n; i += 8) {
        size_t chunk = n - i < 8 ? n - i : 8;
        out[o++] = 0xFF;
        memcpy(out + o, in + i, chunk);
        o += chunk;
    }
    return o;
}

static size_t build_scw(uint8_t *out)
{
    /* 头 0x1C8 + 指令表 8 + opc 区：END 指令 24B 头 + 0xFFF0 省略参 */
    uint8_t raw[8 + 28];
    uint8_t comp[64];
    size_t comp_len, i;
    memset(raw, 0, sizeof(raw));
    put32(raw, 0);            /* 指令表：偏移 0 */
    put32(raw + 4, 28);       /* 大小 */
    raw[8] = 0x09; raw[9] = 0;         /* opcode END */
    raw[10] = 28; raw[11] = 0;         /* size */
    raw[8 + 24] = 0xF0; raw[8 + 25] = 0xFF; /* 0xFFF0 省略 */
    comp_len = lzss_literal(raw, sizeof(raw), comp);
    for (i = 0; i < comp_len; i++)
        comp[i] ^= (uint8_t)(i & 0xFF);
    memset(out, 0, 0x1C8);
    memcpy(out, "Scw5.x", 6);
    put32(out + 0x14, 0xFFFFFFFFu);
    put32(out + 0x18, sizeof(raw));
    put32(out + 0x1C, (uint32_t)comp_len);
    put32(out + 0x24, 1);     /* 指令数 */
    put32(out + 0x30, 28);    /* opc 区长 */
    memcpy(out + 0x1C8, comp, comp_len);
    return 0x1C8 + comp_len;
}

static size_t build_pak(uint8_t *out, const uint8_t *scw, size_t scw_len)
{
    uint8_t index[0x68];
    uint8_t comp[128];
    size_t comp_len;
    memset(index, 0, sizeof(index));
    memcpy(index, "entry", 6);
    put32(index + 0x40, 0);
    put32(index + 0x44, (uint32_t)scw_len);
    comp_len = lzss_literal(index, sizeof(index), comp);
    memset(out, 0, 0x48);
    memcpy(out, "DataPack5", 9);
    memcpy(out + 0x10, "TEST", 5);
    put32(out + 0x30, 0x50001);
    put32(out + 0x34, (uint32_t)comp_len);
    put32(out + 0x3C, 1);
    put32(out + 0x40, 0x48 + (uint32_t)comp_len);
    put32(out + 0x44, 0x48);
    memcpy(out + 0x48, comp, comp_len);
    memcpy(out + 0x48 + comp_len, scw, scw_len);
    return 0x48 + comp_len + scw_len;
}

/* ---- 合成脚本构建器（后端接线回归） ---- */
typedef struct {
    uint8_t opc[16384];
    size_t opc_len;
    uint32_t inst_off[64], inst_sz[64];
    int inst_count;
    char strs[64][160];
    int str_count;
    char labels[16][32];
    int label_inst[16];
    int label_count;
    size_t cur_off;
} scw_builder;

static int sb_str(scw_builder *b, const char *s)
{
    int i;
    for (i = 0; i < b->str_count; i++)
        if (strcmp(b->strs[i], s) == 0)
            return i;
    strcpy(b->strs[b->str_count], s);
    return b->str_count++;
}
static void sb_label(scw_builder *b, const char *name)
{
    strcpy(b->labels[b->label_count], name);
    b->label_inst[b->label_count] = b->inst_count;
    b->label_count++;
}
static void sb_begin(scw_builder *b, uint16_t op, int ctrl_next)
{
    b->cur_off = b->opc_len;
    b->inst_off[b->inst_count] = (uint32_t)b->opc_len;
    memset(b->opc + b->opc_len, 0, 40);
    b->opc[b->opc_len] = op & 0xFF;
    b->opc[b->opc_len + 1] = op >> 8;
    if (op == 0x01BF || op == 0x01C0 || op == 0x01C1) {
        put32(b->opc + b->opc_len + 24, (uint32_t)b->inst_count);
        put32(b->opc + b->opc_len + 32, (uint32_t)ctrl_next);
        b->opc_len += 40;
    } else {
        b->opc_len += 24;
    }
}
static void sb_arg_toks(scw_builder *b, const uint32_t *kinds,
                        const int32_t *vals, int n)
{
    int i;
    b->opc[b->opc_len] = 0x00; b->opc[b->opc_len + 1] = 0xFF;
    b->opc[b->opc_len + 2] = n & 0xFF; b->opc[b->opc_len + 3] = n >> 8;
    b->opc_len += 4;
    for (i = 0; i < n; i++) {
        put32(b->opc + b->opc_len, kinds[i]);
        put32(b->opc + b->opc_len + 4, (uint32_t)vals[i]);
        b->opc_len += 8;
    }
}
static void sb_int(scw_builder *b, int v)
{
    uint32_t k = 1; int32_t val = v;
    sb_arg_toks(b, &k, &val, 1);
}
static void sb_strarg(scw_builder *b, const char *s)
{
    uint32_t k = 0x10; int32_t val = sb_str(b, s);
    sb_arg_toks(b, &k, &val, 1);
}
static void sb_lblarg(scw_builder *b, const char *s)
{
    uint32_t k = 0x100; int32_t val = sb_str(b, s);
    sb_arg_toks(b, &k, &val, 1);
}
static void sb_omit(scw_builder *b)
{
    b->opc[b->opc_len] = 0xF0; b->opc[b->opc_len + 1] = 0xFF;
    b->opc[b->opc_len + 2] = 0; b->opc[b->opc_len + 3] = 0;
    b->opc_len += 4;
}
/* 表达式 var4[idx]==val */
static void sb_expr_eq(scw_builder *b, int idx, int val)
{
    uint32_t k[4] = {1, 4, 1, 0x1000};
    int32_t v[4] = {idx, 0, val, 50};
    sb_arg_toks(b, k, v, 4);
}
static void sb_end(scw_builder *b)
{
    size_t sz = b->opc_len - b->cur_off;
    b->opc[b->cur_off + 2] = sz & 0xFF;
    b->opc[b->cur_off + 3] = sz >> 8;
    b->opc[b->cur_off + 6] = b->inst_count & 0xFF;
    b->inst_sz[b->inst_count] = (uint32_t)sz;
    b->inst_count++;
}
static size_t sb_build(scw_builder *b, uint8_t *out)
{
    static uint8_t raw[32768], comp[40000];
    size_t p = 0, s1_len = 0, s2_len = 0, comp_len, i;
    uint32_t str_off[64], lbl_off[16];
    for (i = 0; i < (size_t)b->str_count; i++) {
        str_off[i] = (uint32_t)s1_len;
        s1_len += strlen(b->strs[i]) + 1;
    }
    for (i = 0; i < (size_t)b->label_count; i++) {
        lbl_off[i] = (uint32_t)s2_len;
        s2_len += strlen(b->labels[i]) + 1;
    }
    for (i = 0; i < (size_t)b->inst_count; i++) {
        put32(raw + p, b->inst_off[i]);
        put32(raw + p + 4, b->inst_sz[i]);
        p += 8;
    }
    for (i = 0; i < (size_t)b->str_count; i++) {
        put32(raw + p, str_off[i]);
        put32(raw + p + 4, (uint32_t)strlen(b->strs[i]) + 1);
        p += 8;
    }
    for (i = 0; i < (size_t)b->label_count; i++) {
        put32(raw + p, lbl_off[i]);
        put32(raw + p + 4, b->inst_off[b->label_inst[i]]);
        p += 8;
    }
    memcpy(raw + p, b->opc, b->opc_len);
    p += b->opc_len;
    for (i = 0; i < (size_t)b->str_count; i++) {
        memcpy(raw + p, b->strs[i], strlen(b->strs[i]) + 1);
        p += strlen(b->strs[i]) + 1;
    }
    for (i = 0; i < (size_t)b->label_count; i++) {
        memcpy(raw + p, b->labels[i], strlen(b->labels[i]) + 1);
        p += strlen(b->labels[i]) + 1;
    }
    comp_len = lzss_literal(raw, p, comp);
    for (i = 0; i < comp_len; i++)
        comp[i] ^= (uint8_t)(i & 0xFF);
    memset(out, 0, 0x1C8);
    memcpy(out, "Scw5.x", 6);
    put32(out + 0x14, 0xFFFFFFFFu);
    put32(out + 0x18, (uint32_t)p);
    put32(out + 0x1C, (uint32_t)comp_len);
    put32(out + 0x24, (uint32_t)b->inst_count);
    put32(out + 0x28, (uint32_t)b->str_count);
    put32(out + 0x2C, (uint32_t)b->label_count);
    put32(out + 0x30, (uint32_t)b->opc_len);
    put32(out + 0x34, (uint32_t)s1_len);
    put32(out + 0x38, (uint32_t)s2_len);
    memcpy(out + 0x1C8, comp, comp_len);
    return 0x1C8 + comp_len;
}


/* 表达式对账回归：字符串拼接/比较/&&||/赋值转换/溢出
   （FUN_00451fb0 等 variant 语义，本包字符串变量零使用） */
static void expr5_test(void)
{
    static ogs5_vm vm;
    ogs5_pak pak;
    ogs5_scw scw;
    ogs5_inst inst;
    ogs5_value out;
    memset(&pak, 0, sizeof(pak));
    memset(&scw, 0, sizeof(scw));
    CHECK(ogs5_vm_init(&vm, &pak) == OGS2_OK);
    strcpy(vm.str40, "AB");
    strcpy(vm.str40 + OGS5_STR_SIZE, "CD");
#define TOKS(...) do { \
    static const ogs5_token toks[] = { __VA_ARGS__ }; \
    memset(&inst, 0, sizeof(inst)); \
    inst.arg_count = 1; \
    inst.arg_tok_count[0] = (int)(sizeof(toks) / sizeof(toks[0])); \
    memcpy(inst.args[0], toks, sizeof(toks)); \
    CHECK(ogs5_vm_eval(&vm, &scw, &inst, 0, &out) == OGS2_OK); \
} while (0)
    /* S40[0] + 12 = "AB12" */
    TOKS({1,0},{0x40,0},{1,12},{0x1000,20});
    CHECK(out.type == 2 && out.s && strcmp(out.s, "AB12") == 0);
    /* 45=> 47=<（与直觉相反，鉴赏 NEXT/PREV 脚本确证）：
       S40[0] > S40[1] = 0，S40[0] < S40[1] = 1（strcmp） */
    TOKS({1,0},{0x40,0},{1,1},{0x40,0},{0x1000,45});
    CHECK(out.type == 1 && out.i == 0);
    TOKS({1,0},{0x40,0},{1,1},{0x40,0},{0x1000,47});
    CHECK(out.type == 1 && out.i == 1);
    /* "AB" && 0 = 0；"AB" || 0 = 1 */
    TOKS({1,0},{0x40,0},{1,0},{0x1000,62});
    CHECK(out.i == 0);
    TOKS({1,0},{0x40,0},{1,0},{0x1000,63});
    CHECK(out.i == 1);
    /* var4[5] = S40[0] -> 0 */
    vm.var4[5] = 99;
    TOKS({1,5},{4,0},{1,0},{0x40,0},{0x1000,39});
    CHECK(vm.var4[5] == 0);
    /* S40[2] = 123 -> "123" */
    TOKS({1,2},{0x40,0},{1,123},{0x1000,39});
    CHECK(strcmp(vm.str40 + 2 * OGS5_STR_SIZE, "123") == 0);
    /* S40[0] += S40[1] -> "ABCD" */
    TOKS({1,0},{0x40,0},{1,1},{0x40,0},{0x1000,53});
    CHECK(strcmp(vm.str40, "ABCD") == 0);
    /* 溢出回绕不 UB：INT_MAX+1、INT_MIN/-1、INT_MIN%-1 */
    TOKS({1,2147483647},{1,1},{0x1000,20});
    CHECK(out.i == -2147483647 - 1);
    TOKS({1,-2147483647 - 1},{1,-1},{0x1000,24});
    CHECK(out.i == -2147483647 - 1);
    TOKS({1,-2147483647 - 1},{1,-1},{0x1000,43});
    CHECK(out.i == 0);
#undef TOKS
    ogs5_vm_free(&vm);
    printf("expr5: ok\n");
}

static void index5_test(void)
{
    uint8_t data[512];
    ogs5_pak pak;
    ogs5_pak_entry entry;
    size_t length = build_pak(data, (const uint8_t *)"OK", 2);
    put32(data + 0x38, 0x5a);
    ogs5_save_crypt(data + 0x48, length - 0x48 - 2, 0x5a);
    CHECK(ogs5_pak_open(data, length, &pak) == OGS2_OK);
    CHECK(ogs5_pak_find(&pak, "entry", &entry) == OGS2_OK && entry.size == 2);
    ogs5_pak_close(&pak);
    for (int compact = 0; compact <= 1; compact++) {
        size_t stride = compact ? 0x48 : 0x68;
        length = 0x4a + 2 * stride;
        memset(data + 0x30, 0, sizeof(data) - 0x30);
        put32(data + 0x30, compact ? 0x40000 : 0x50001);
        put32(data + 0x3c, 2);
        put32(data + 0x40, 0x48);
        put32(data + 0x44, 0x4a);
        memcpy(data + 0x48, "OKfirst", 7);
        put32(data + 0x4a + 0x44, 1);
        memcpy(data + 0x4a + stride, "second", 6);
        put32(data + 0x4a + stride + 0x40, 1);
        put32(data + 0x4a + stride + 0x44, 1);
        CHECK(ogs5_pak_open(data, length, &pak) == OGS2_OK);
        CHECK(ogs5_pak_find(&pak, "SECOND", &entry) == OGS2_OK &&
              entry.size == 1 && entry.data[0] == 'K');
        ogs5_pak_close(&pak);
        CHECK(ogs5_pak_open(data, length - 1, &pak) == OGS2_ERR_TRUNCATED);
        ogs5_pak_close(&pak);
    }
}

static void raw_scw5_test(void)
{
    uint8_t data[0x1c8 + 42] = "Scw5.x";
    uint8_t *raw = data + 0x1c8;
    ogs5_scw script;
    ogs5_inst inst;
    put32(data + 0x18, 42);
    put32(data + 0x24, 1);
    put32(data + 0x2c, 1);
    put32(data + 0x30, 24);
    put32(data + 0x38, 2);
    put32(raw + 4, 24);
    put32(raw + 16, 9 | (24u << 16));
    raw[40] = 'L';
    for (unsigned pos = 0; pos < 42; pos++)
        raw[pos] ^= (uint8_t)pos;
    CHECK(ogs5_scw_load(data, sizeof(data) - 1, &script) == OGS2_ERR_TRUNCATED);
    CHECK(ogs5_scw_load(data, sizeof(data), &script) == OGS2_OK);
    if (!script.raw) return;
    CHECK(ogs5_scw_inst(&script, 0, &inst) == OGS2_OK && inst.opcode == 9);
    CHECK(ogs5_scw_label(&script, "L") == 0);
    put32(script.raw + 12, 24);
    CHECK(ogs5_scw_label(&script, "L") == 1);
    put32(script.raw + 12, 12);
    CHECK(ogs5_scw_label(&script, "L") == -1);
    put32(script.raw + 12, 0);
    script.str2_size = 1;
    CHECK(ogs5_scw_label(&script, "L") == -1);
    ogs5_scw_free(&script);
}

static size_t build_img5(uint8_t *data, unsigned bpp, const uint8_t *pixels,
                         size_t length, int compressed)
{
    memset(data, 0, 0x74);
    put32(data + 8, (uint32_t)length);
    put32(data + 0x0c, 0x74);
    put32(data + 0x14, 2);
    put32(data + 0x18, 1);
    put32(data + 0x1c, bpp);
    if (compressed) {
        length = lzss_literal(pixels, length, data + 0x74);
        put32(data + 4, (uint32_t)length);
    } else {
        memcpy(data + 0x74, pixels, length);
    }
    return 0x74 + length;
}

static void img5_test(void)
{
    uint8_t data[1400];
    uint8_t indexed[1026] = {0, 0, 255, 64, 255, 0, 0, 128};
    uint8_t bgr[] = {0, 0, 255, 255, 0, 0};
    uint8_t bgra[] = {0, 0, 255, 0, 255, 0, 0, 128};
    ogs2_image image;
    indexed[1025] = 1;
    for (int compressed = 0; compressed <= 1; compressed++) {
        size_t length = build_img5(data, 8, indexed, sizeof(indexed), compressed);
        CHECK(ogs5_img_is(data, length));
        CHECK(ogs5_img_decode(data, length, &image) == OGS2_OK);
        CHECK(image.index && image.index[1] == 1 && !image.alpha &&
              image.colorkey == 0xf800 && image.px[1] == 0x001f);
        ogs2_image_free(&image);
        length = build_img5(data, 24, bgr, sizeof(bgr), compressed);
        CHECK(ogs5_img_decode(data, length, &image) == OGS2_OK);
        CHECK(image.px && image.px[0] == 0xf800 && image.px[1] == 0x001f && !image.alpha);
        ogs2_image_free(&image);
        length = build_img5(data, 32, bgra, sizeof(bgra), compressed);
        CHECK(ogs5_img_decode(data, length, &image) == OGS2_OK);
        CHECK(image.has_alpha && image.alpha[0] == 0 && image.alpha[1] == 128);
        ogs2_image_free(&image);
        CHECK(ogs5_img_decode(data, length - 1, &image) == OGS2_ERR_TRUNCATED);
        put32(data + 8, 7);
        CHECK(ogs5_img_decode(data, length, &image) == OGS2_ERR_FORMAT);
    }
}

static void layer5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560], image[160], resource[512];
    const uint8_t bgra[] = {0, 0, 255, 0, 255, 0, 0, 128};
    size_t length = build_img5(image, 32, bgra, sizeof(bgra), 0);
    ogs_backend *backend = ogs_backend_new(&ogs_gswin5_ops);
    const ogs2_fb *frame;
    sb_begin(&script, 0x017F, 0); sb_int(&script, 12); sb_strarg(&script, "entry");
    sb_int(&script, 3); sb_end(&script);
    sb_begin(&script, 0x013F, 0); sb_int(&script, 12); sb_int(&script, 1);
    sb_int(&script, 1); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 0x0133, 0); sb_int(&script, 12); sb_int(&script, 4);
    sb_int(&script, 1); sb_end(&script);
    sb_begin(&script, 0x0178, 0); sb_int(&script, 12); sb_int(&script, 128); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 0x013F, 0); sb_int(&script, 12); sb_int(&script, 1);
    sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    CHECK(ogs5_backend_attach(backend->impl, data, build_pak(data, scw, sb_build(&script, scw)),
                              "entry") == OGS2_OK);
    CHECK(ogs5_backend_add_pak(backend->impl, resource, build_pak(resource, image, length)) == OGS2_OK);
    backend->ops->update(backend->impl, 0);
    frame = backend->ops->frame(backend->impl);
    CHECK(frame->px[0] == 0 && frame->px[1] >= 15 && frame->px[1] <= 16); /* 565抖动 */
    backend->ops->tap(backend->impl, 0, 0);
    backend->ops->update(backend->impl, 0);
    CHECK(frame->px[0] == 0 && frame->px[1] == 0 && frame->px[2] >= 7 && frame->px[2] <= 8 && frame->px[3] >= 7 && frame->px[3] <= 8);
    backend->ops->tap(backend->impl, 0, 0);
    backend->ops->update(backend->impl, 0);
    CHECK(frame->px[2] == 0 && frame->px[3] == 0);
    ogs_backend_free(backend);
}

static void logo5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560], image[160], resource[512];
    const uint8_t bgr[] = {0, 0, 255, 255, 0, 0};
    size_t length = build_img5(image, 24, bgr, sizeof(bgr), 0);
    sb_begin(&script, 0x0184, 0); sb_strarg(&script, "entry"); sb_end(&script);
    sb_begin(&script, 0x0168, 0); sb_int(&script, 0); sb_int(&script, 6);
    sb_int(&script, 1500); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x0156, 0); sb_int(&script, 591); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x00DF, 0); sb_int(&script, 2000); sb_end(&script);
    sb_begin(&script, 0x0154, 0); sb_int(&script, 591); sb_int(&script, 7);
    sb_int(&script, 1000); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x0156, 0); sb_int(&script, 591); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    size_t pak_len = build_pak(data, scw, sb_build(&script, scw));
    size_t res_len = build_pak(resource, image, length);
    for (int skip = 0; skip <= 1; skip++) {
        ogs_backend *backend = ogs_backend_new(&ogs_gswin5_ops);
        ogs5_backend_state state;
        CHECK(ogs5_backend_attach(backend->impl, data, pak_len, "entry") == OGS2_OK);
        CHECK(ogs5_backend_add_pak(backend->impl, resource, res_len) == OGS2_OK);
        backend->ops->update(backend->impl, 0);
        const ogs2_fb *frame = backend->ops->frame(backend->impl);
        ogs5_backend_get_state(backend->impl, &state);
        CHECK(state.events == 3 && state.wait_kind == OGS5_WAIT_TIMER && !state.missing_res);
        CHECK(frame->px[0] == 0);
        backend->ops->update(backend->impl, 750);
        CHECK(frame->px[0] > 0 && frame->px[0] < 0xf800);
        if (skip) backend->ops->tap(backend->impl, 0, 0);
        backend->ops->update(backend->impl, skip ? 0 : 750);
        CHECK(frame->px[0] == 0xf800 && frame->px[1] == 0x001f);
        backend->ops->update(backend->impl, 1999);
        CHECK(frame->px[0] == 0xf800);
        backend->ops->update(backend->impl, 1);
        CHECK(frame->px[0] == 0xf800);
        backend->ops->update(backend->impl, 500);
        CHECK(frame->px[0] > 0 && frame->px[0] < 0xf800);
        backend->ops->update(backend->impl, 500);
        ogs5_backend_get_state(backend->impl, &state);
        CHECK(frame->px[0] == 0 && state.wait_kind == OGS5_WAIT_KEY);
        ogs_backend_free(backend);
    }
}

static void config5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560];
    ogs_backend *backend = ogs_backend_new(&ogs_gswin5_ops);
    ogs5_backend_state state;
    sb_begin(&script, 0x0224, 0); sb_int(&script, 2); sb_int(&script, 11); sb_end(&script);
    sb_begin(&script, 0x0224, 0); sb_int(&script, 1); sb_int(&script, 22); sb_end(&script);
    for (int selector = 0; selector < 3; selector++) {
        sb_begin(&script, 0x0225, 0); sb_int(&script, selector); sb_int(&script, 100); sb_end(&script);
        sb_begin(&script, 0x01BF, script.inst_count + 2);
        sb_expr_eq(&script, 100, selector == 1 ? 22 : 11); sb_end(&script);
        sb_begin(&script, 0x00E1, 0); sb_end(&script);
        sb_begin(&script, 0x01C2, 0); sb_end(&script);
    }
    size_t length = build_pak(data, scw, sb_build(&script, scw));
    CHECK(ogs5_backend_attach(backend->impl, data, length, "entry") == OGS2_OK);
    for (int step = 0; step < 3; step++) {
        backend->ops->update(backend->impl, 0);
        ogs5_backend_get_state(backend->impl, &state);
        CHECK(state.wait_kind == OGS5_WAIT_KEY);
        backend->ops->tap(backend->impl, 0, 0);
    }
    ogs_backend_free(backend);
}

static void control_loop5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560];
    const uint32_t kinds[] = {1, 4, 1, 0x1000};
    const int32_t increment[] = {0, 0, 1, 53};
    const int32_t repeat[] = {0, 0, 3000, 47}; /* var4[0] < 3000（47=<） */
    ogs5_pak pak;
    ogs5_vm vm;
    ogs5_event event;
    sb_label(&script, "again");
    sb_begin(&script, 0x00C8, 0); sb_arg_toks(&script, kinds, increment, 4); sb_end(&script);
    sb_begin(&script, 0x01BE, 0); sb_arg_toks(&script, kinds, repeat, 4);
    sb_lblarg(&script, "again"); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    size_t length = build_pak(data, scw, sb_build(&script, scw));
    CHECK(ogs5_pak_open(data, length, &pak) == OGS2_OK);
    CHECK(ogs5_vm_init(&vm, &pak) == OGS2_OK);
    CHECK(ogs5_vm_start(&vm, "entry") == OGS2_OK);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && !event.opcode && !vm.done);
    CHECK(vm.steps == 4096 && vm.var4[0] == 2048);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && event.opcode == 0x00E1);
    CHECK(vm.steps == 6001 && vm.var4[0] == 3000);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && !event.opcode && vm.done);
    ogs5_vm_free(&vm);
    ogs5_pak_close(&pak);
}

static void call5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560];
    ogs5_pak pak;
    ogs5_vm vm;
    ogs5_event event;
    sb_begin(&script, 0x01BF, 3); sb_int(&script, 1); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 0x01C6, 0); sb_end(&script);
    sb_begin(&script, 0x01C2, 0); sb_end(&script);
    sb_begin(&script, 0x00DF, 0); sb_int(&script, 10); sb_end(&script);
    sb_begin(&script, 9, 0); sb_end(&script);
    size_t length = build_pak(data, scw, sb_build(&script, scw));
    CHECK(ogs5_pak_open(data, length, &pak) == OGS2_OK);
    CHECK(ogs5_vm_init(&vm, &pak) == OGS2_OK);
    CHECK(ogs5_vm_start(&vm, "entry") == OGS2_OK);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && event.opcode == 0x00E1);
    CHECK(vm.if_depth == 1 && vm.if_stack[0] == 1);
    CHECK(ogs5_vm_push_script(&vm, "missing") != OGS2_OK && vm.if_depth == 1);
    CHECK(ogs5_vm_push_script(&vm, "entry") == OGS2_OK && vm.if_depth == 0);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && event.opcode == 0x00E1);
    CHECK(vm.depth == 2 && vm.if_depth == 1);
    CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK && event.opcode == 0x00DF);
    CHECK(vm.depth == 1 && vm.if_depth == 0);
    ogs5_vm_free(&vm);
    ogs5_pak_close(&pak);
}

static void wait5_test(void)
{
    scw_builder script = {0};
    uint8_t scw[2048], data[2560], sound[512], wav[52] = {0};
    int16_t samples[16];
    ogs5_pak pak;
    ogs5_vm vm;
    ogs5_event event;
    ogs5_backend_state state;
    ogs_backend *backend = ogs_backend_new(&ogs_gswin5_ops);
    const uint16_t expected[] = {0x00E1, 0x00E4, 0x01D9, 0x01DF, 0x01E2,
                                 0x00E1, 0x01DA, 0x0156, 0x00E1};
    const int waits[] = {1, 0, 0, 0, 1, 1, 0, 1, 1};
    CHECK(backend != NULL);
    if (!backend) return;
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 0x00E4, 0); sb_int(&script, 0); sb_end(&script);
    for (int sound_type = 0; sound_type < 2; sound_type++) {
        sb_begin(&script, sound_type ? 0x01DF : 0x01D9, 0);
        sb_int(&script, 0); sb_strarg(&script, "entry");
        sb_int(&script, 0); sb_int(&script, 0);
        sb_int(&script, !sound_type); sb_int(&script, 0); sb_end(&script);
    }
    sb_begin(&script, 0x01E2, 0); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 0x01DA, 0); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x0156, 0); sb_int(&script, 591); sb_int(&script, 0); sb_end(&script);
    sb_begin(&script, 0x00E1, 0); sb_end(&script);
    sb_begin(&script, 9, 0); sb_end(&script);
    size_t length = build_pak(data, scw, sb_build(&script, scw));
    CHECK(ogs5_pak_open(data, length, &pak) == OGS2_OK);
    CHECK(ogs5_vm_init(&vm, &pak) == OGS2_OK);
    CHECK(ogs5_vm_start(&vm, "entry") == OGS2_OK);
    for (size_t index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
        CHECK(ogs5_vm_step(&vm, &event) == OGS2_OK);
        CHECK(event.opcode == expected[index]);
        CHECK(event.wait == waits[index]);
        CHECK(ogs5_opcode_info(expected[index])->wait == waits[index]);
    }
    ogs5_vm_free(&vm);
    ogs5_pak_close(&pak);

    memcpy(wav, "RIFF", 4); put32(wav + 4, sizeof(wav) - 8);
    memcpy(wav + 8, "WAVEfmt ", 8); put32(wav + 16, 16);
    put32(wav + 20, 0x00010001); put32(wav + 24, 44100);
    put32(wav + 28, 88200); put32(wav + 32, 0x00100002);
    memcpy(wav + 36, "data", 4); put32(wav + 40, 8);
    memset(wav + 44, 16, 8);
    CHECK(ogs5_backend_attach(backend->impl, data, length, "entry") == OGS2_OK);
    CHECK(ogs5_backend_add_pak(backend->impl, sound, build_pak(sound, wav, sizeof(wav))) == OGS2_OK);
    backend->ops->update(backend->impl, 16);
    backend->ops->tap(backend->impl, 0, 0);
    backend->ops->update(backend->impl, 16);
    ogs5_backend_get_state(backend->impl, &state);
    CHECK(state.wait_kind == OGS5_WAIT_SE && state.missing_res == 0);
    ogs5_backend_audio_render(backend->impl, samples, 8);
    CHECK(samples[0] > samples[14] && samples[14] > 0);
    backend->ops->update(backend->impl, 16);
    ogs5_backend_get_state(backend->impl, &state);
    CHECK(state.wait_kind == OGS5_WAIT_KEY);
    backend->ops->tap(backend->impl, 0, 0);
    backend->ops->update(backend->impl, 16);
    ogs5_backend_get_state(backend->impl, &state);
    CHECK(state.wait_kind == OGS5_WAIT_KEY && state.events == 9);
    ogs5_backend_audio_render(backend->impl, samples, 8);
    CHECK(samples[0] == 0 && samples[14] == 0);
    ogs_backend_free(backend);
}

/* 多条目 DataPack5（entry + SysSaveMode 等系统脚本） */
static size_t build_pak_multi(uint8_t *out, const char *const *names,
                              const uint8_t *const *datas,
                              const size_t *lens, int count)
{
    static uint8_t index[0x68 * 8], comp[1024];
    size_t comp_len, data_off, off = 0;
    int i;
    memset(index, 0, sizeof(index));
    for (i = 0; i < count; i++) {
        memcpy(index + i * 0x68, names[i], strlen(names[i]) + 1);
        put32(index + i * 0x68 + 0x40, (uint32_t)off);
        put32(index + i * 0x68 + 0x44, (uint32_t)lens[i]);
        off += lens[i];
    }
    comp_len = lzss_literal(index, (size_t)count * 0x68, comp);
    memset(out, 0, 0x48);
    memcpy(out, "DataPack5", 9);
    memcpy(out + 0x10, "TEST", 5);
    put32(out + 0x30, 0x50001);
    put32(out + 0x34, (uint32_t)comp_len);
    put32(out + 0x3C, (uint32_t)count);
    data_off = 0x48 + comp_len;
    put32(out + 0x40, (uint32_t)data_off);
    put32(out + 0x44, 0x48);
    memcpy(out + 0x48, comp, comp_len);
    off = data_off;
    for (i = 0; i < count; i++) {
        memcpy(out + off, datas[i], lens[i]);
        off += lens[i];
    }
    return off;
}

static void msg5(scw_builder *b, int id, const char *text)
{
    sb_begin(b, 0x01A8, 0); sb_int(b, id); sb_strarg(b, text); sb_end(b);
}

/* 可玩接线：backlog/auto/skip/系统画面/存档容器往返/系统文件 */
static void playable5_test(void)
{
    static uint8_t scw1[4096], scw2[2048], data[8192];
    scw_builder main_script = {0}, sys_script = {0};
    const char *names[2] = { "entry", "SysSaveMode" };
    const uint8_t *datas[2];
    size_t lens[2], pak_len;
    ogs_backend *be;
    ogs5_backend_state st;
    uint8_t *save = NULL, *sys = NULL;
    size_t save_len = 0, sys_len = 0;
    int i;

    msg5(&main_script, 1, "first line");
    msg5(&main_script, 2, "second line");
    msg5(&main_script, 3, "third line");
    sb_begin(&main_script, 0x00E1, 0); sb_end(&main_script);
    sb_begin(&main_script, 9, 0); sb_end(&main_script);
    sb_begin(&sys_script, 0x00E1, 0); sb_end(&sys_script);
    sb_begin(&sys_script, 0x01C6, 0); sb_end(&sys_script);
    datas[0] = scw1; lens[0] = sb_build(&main_script, scw1);
    datas[1] = scw2; lens[1] = sb_build(&sys_script, scw2);
    pak_len = build_pak_multi(data, names, datas, lens, 2);

    /* backlog + 系统画面 + 快存容器 */
    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(be != NULL);
    CHECK(ogs5_backend_attach(be->impl, data, pak_len, "entry") == OGS2_OK);
    be->ops->update(be->impl, 16);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 1);
    CHECK(st.backlog_count == 1 && !st.backlog_active);
    be->ops->wheel(be->impl, -1, 400, 300);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.backlog_active == 1);
    be->ops->tap(be->impl, 400, 300); /* 单指点任意处退出 */
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.backlog_active == 0 && st.wait_kind == OGS5_WAIT_MSG);
    CHECK(be->ops->command(be->impl, 1) == 1); /* SysSaveMode */
    be->ops->update(be->impl, 16);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.wait_kind == OGS5_WAIT_KEY);
    be->ops->tap(be->impl, 400, 300);
    be->ops->update(be->impl, 16);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 1);
    CHECK(strcmp(st.msg_text, "first line") == 0);
    be->ops->tap(be->impl, 400, 300);
    be->ops->tap(be->impl, 400, 300);
    be->ops->update(be->impl, 16);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.msg_id == 2 && st.backlog_count == 2);
    CHECK(be->ops->command(be->impl, 13) == 1); /* 快存 */
    CHECK(ogs5_backend_save_bytes(be->impl, 127, &save, &save_len) ==
          OGS2_OK);
    CHECK(save_len > 544 && memcmp(save, "LILITH LocalData", 16) == 0);
    {
        ogs5_save parsed;
        CHECK(ogs5_save_parse(save, save_len, &parsed) == OGS2_OK);
        CHECK(parsed.seg_count == 8);
        CHECK(parsed.seg_sizes[3] == 40000 &&
              parsed.seg_sizes[4] == 256000);
        ogs5_save_free(&parsed);
    }
    CHECK(ogs5_backend_sysflag_bytes(be->impl, &sys, &sys_len) == OGS2_OK);
    CHECK(sys_len > 64 && memcmp(sys, "LILITH SysData", 14) == 0);
    free(sys); sys = NULL;
    CHECK(ogs5_backend_msgflag_bytes(be->impl, &sys, &sys_len) == OGS2_OK);
    CHECK(sys_len > 0x18 && memcmp(sys, "MsgReadFlag", 11) == 0);
    ogs_backend_free(be);

    /* 新后端读回存档 + 系统文件 */
    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(ogs5_backend_attach(be->impl, data, pak_len, "entry") == OGS2_OK);
    CHECK(ogs5_backend_msgflag_load(be->impl, sys, sys_len) == OGS2_OK);
    free(sys); sys = NULL;
    CHECK(ogs5_backend_load_bytes(be->impl, 127, save, save_len) == OGS2_OK);
    free(save); save = NULL;
    CHECK(ogs5_backend_snapshot_load(be->impl, 127) == 1);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 2);
    CHECK(strcmp(st.msg_text, "second line") == 0);
    CHECK(st.backlog_count == 2 && !st.last_load_partial);
    ogs_backend_free(be);

    /* skip：SKIPLOCK 默认开（config14=0=ON），未读句停 skip */
    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(ogs5_backend_attach(be->impl, data, pak_len, "entry") == OGS2_OK);
    be->ops->update(be->impl, 16);
    CHECK(be->ops->command(be->impl, 9) == 1);
    be->ops->update(be->impl, 16);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.done == 0 && st.backlog_count == 1 && !st.skip_mode);
    ogs_backend_free(be);

    /* auto 推进 */
    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(ogs5_backend_attach(be->impl, data, pak_len, "entry") == OGS2_OK);
    be->ops->update(be->impl, 16);
    CHECK(be->ops->command(be->impl, 8) == 1);
    for (i = 0; i < 200; i++)
        be->ops->update(be->impl, 100);
    ogs5_backend_get_state(be->impl, &st);
    CHECK(st.msg_id >= 2);
    ogs_backend_free(be);
}

int main(int argc, char **argv)
{
    uint8_t scw[512], pakbuf[1024];
    size_t scw_len = build_scw(scw);
    size_t pak_len = build_pak(pakbuf, scw, scw_len);
    ogs5_pak pak;
    ogs5_pak_entry entry;
    ogs5_vm vm;
    ogs5_event ev;
    ogs_backend *be;

    expr5_test();
    index5_test();
    raw_scw5_test();
    img5_test();
    layer5_test();
    logo5_test();
    config5_test();
    control_loop5_test();
    call5_test();
    wait5_test();
    playable5_test();
    CHECK(ogs5_opcode_name(0x0009) != NULL);
    CHECK(ogs5_opcode_name(0x01A8) != NULL);
    CHECK(ogs5_pak_open(pakbuf, pak_len, &pak) == OGS2_OK);
    CHECK(pak.count == 1);
    CHECK(strcmp(pak.game_id, "TEST") == 0);
    CHECK(ogs5_pak_find(&pak, "ENTRY", &entry) == OGS2_OK);
    CHECK(ogs5_vm_init(&vm, &pak) == OGS2_OK);
    CHECK(ogs5_vm_start(&vm, "entry") == OGS2_OK);
    CHECK(ogs5_vm_step(&vm, &ev) == OGS2_OK);
    CHECK(vm.done == 1);
    ogs5_vm_free(&vm);
    ogs5_pak_close(&pak);

    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(be != NULL);
    if (be) {
        CHECK(be->ops->frame(be->impl)->width == 800);
        CHECK(ogs5_backend_attach(be->impl, pakbuf, pak_len, "entry") == OGS2_OK);
        be->ops->update(be->impl, 16);
        CHECK(be->ops->done(be->impl) == 1);
        ogs_backend_free(be);
    }

    { /* 存档：LZSS + XOR 掩码 key，往返逐字节 */
        ogs5_save sv, sv2;
        uint8_t *built = NULL, *built2 = NULL;
        size_t built_len = 0, built2_len = 0, seg_len = 0;
        const uint8_t *seg;
        int i;
        memset(&sv, 0, sizeof(sv));
        sv.seg_count = 2;
        sv.seg_sizes[0] = 5000;
        sv.seg_sizes[1] = 300;
        sv.plain_len = 5300;
        sv.plain = (uint8_t *)calloc(1, sv.plain_len);
        memcpy(sv.plain, "MainRoot", 9);
        for (i = 0; i < 300; i++)
            sv.plain[5000 + i] = (uint8_t)(i * 7);
        sv.header_len = 0x40 + 2 * 4 + 0x1C0;
        sv.header = (uint8_t *)calloc(1, sv.header_len);
        memcpy(sv.header, "LILITH LocalData", 17);
        put32(sv.header + 0x20, 2);
        put32(sv.header + 0x40, 5000);
        put32(sv.header + 0x44, 300);
        CHECK(ogs5_save_build(&sv, 0xA5, &built, &built_len) == OGS2_OK);
        CHECK(built[0x28] == 0xA5);
        CHECK(ogs5_save_parse(built, built_len, &sv2) == OGS2_OK);
        CHECK(sv2.key == 0xA5 && sv2.plain_len == sv.plain_len);
        CHECK(memcmp(sv2.plain, sv.plain, sv.plain_len) == 0);
        seg = ogs5_save_segment(&sv2, 1, &seg_len);
        CHECK(seg && seg_len == 300 && seg[1] == 7);
        CHECK(ogs5_save_build(&sv2, 0xA5, &built2, &built2_len) == OGS2_OK);
        CHECK(built2_len == built_len &&
              memcmp(built2, built, built_len) == 0);
        free(built2);
        built2 = NULL;
        sv2.seg_sizes[0]--;
        CHECK(ogs5_save_build(&sv2, 0xA5, &built2, &built2_len) == OGS2_ERR_FORMAT);
        free(built2);
        built2 = NULL;
        sv2.seg_sizes[1]++;
        CHECK(ogs5_save_build(&sv2, 0xA5, &built2, &built2_len) == OGS2_OK);
        {
            ogs5_save changed;
            CHECK(ogs5_save_parse(built2, built2_len, &changed) == OGS2_OK);
            CHECK(changed.seg_sizes[0] == 4999 && changed.seg_sizes[1] == 301);
            ogs5_save_free(&changed);
        }
        built[built_len - 1] ^= 0xFF; /* 篡改载荷应报错或内容不同 */
        {
            ogs5_save sv3;
            if (ogs5_save_parse(built, built_len, &sv3) == OGS2_OK) {
                CHECK(memcmp(sv3.plain, sv.plain, sv.plain_len) != 0);
                ogs5_save_free(&sv3);
            }
        }
        free(built);
        free(built2);
        ogs5_save_free(&sv);
        ogs5_save_free(&sv2);
    }
    { /* SysFlag 往返 */
        uint8_t hdr[0x40], hdr2[0x40];
        uint8_t plain[4000], *built = NULL, *back = NULL;
        size_t built_len = 0, back_len = 0;
        int i;
        memset(hdr, 0, sizeof(hdr));
        memcpy(hdr, "LILITH SysData", 15);
        for (i = 0; i < 4000; i++)
            plain[i] = (uint8_t)(i >> 4);
        CHECK(ogs5_sysflag_build(hdr, plain, sizeof(plain), 50,
                                 &built, &built_len) == OGS2_OK);
        CHECK(ogs5_sysflag_parse(built, built_len, &back, &back_len,
                                 hdr2) == OGS2_OK);
        CHECK(back_len == sizeof(plain) &&
              memcmp(back, plain, sizeof(plain)) == 0);
        free(built);
        free(back);
    }

    { /* SysEnv 默认/往返/项数不符默认/截断 */
        static ogs5_sysenv env, env2;
        static uint8_t buf[OGS5_SYSENV_SIZE];
        size_t n = 0;
        int defaulted = -1;
        ogs5_sysenv_defaults(&env);
        CHECK(env.config[0] == 1 && env.config[7] == 18 &&
              env.config[8] == 168 && env.config[13] == 60 &&
              env.config[29] == -21 && env.config[31] == -7 &&
              env.config[37] == -1 && env.config[46] == 0);
        env.config[3] = 12345;
        memcpy(env.fonts, "FONT", 4);
        CHECK(ogs5_sysenv_build(&env, buf, sizeof(buf), &n) == OGS2_OK);
        CHECK(n == OGS5_SYSENV_SIZE);
        CHECK(memcmp(buf, "LILITH SysData", 15) == 0);
        CHECK(ogs5_sysenv_parse(buf, n, &env2, &defaulted) == OGS2_OK);
        CHECK(defaulted == 0 && env2.config[3] == 12345 &&
              memcmp(env2.fonts, "FONT", 4) == 0);
        buf[0x20] = 46; /* 项数不符：原版用默认不报错 */
        CHECK(ogs5_sysenv_parse(buf, n, &env2, &defaulted) == OGS2_OK);
        CHECK(defaulted == 1 && env2.config[3] == 0);
        buf[0x20] = 47;
        CHECK(ogs5_sysenv_parse(buf, 100, &env2, &defaulted) ==
              OGS2_ERR_TRUNCATED);
        CHECK(ogs5_sysenv_parse(NULL, 0, &env2, &defaulted) == OGS2_OK);
        CHECK(defaulted == 1);
    }
    { /* SysMsgFlag 多记录/bitset 拼接/空 bitset/坏格式 */
        static const uint8_t bits_a[3] = {1, 2, 3};
        static const uint8_t bits_b[2] = {9, 8};
        ogs5_msgflag_entry in[3], out[3];
        uint8_t buf[256];
        size_t n = 0;
        uint32_t count = 0;
        memset(in, 0, sizeof(in));
        strcpy(in[0].name, "SysTitle");
        in[0].bits = bits_a; in[0].bits_len = 3;
        strcpy(in[1].name, "choice");
        in[1].bits = NULL; in[1].bits_len = 0;
        strcpy(in[2].name, "SysSaveMode");
        in[2].bits = bits_b; in[2].bits_len = 2;
        CHECK(ogs5_msgflag_build(in, 3, buf, sizeof(buf), &n) == OGS2_OK);
        CHECK(n == 0x18 + 3 * 36 + 5);
        CHECK(ogs5_msgflag_parse(buf, n, out, 3, &count) == OGS2_OK);
        CHECK(count == 3 && strcmp(out[0].name, "SysTitle") == 0 &&
              out[0].bits_len == 3 && memcmp(out[0].bits, bits_a, 3) == 0);
        CHECK(out[1].bits_len == 0);
        CHECK(strcmp(out[2].name, "SysSaveMode") == 0 &&
              out[2].bits_len == 2 && memcmp(out[2].bits, bits_b, 2) == 0);
        CHECK(ogs5_msgflag_parse(buf, n - 1, out, 3, &count) ==
              OGS2_ERR_TRUNCATED);
        buf[0] = 'X';
        CHECK(ogs5_msgflag_parse(buf, n, out, 3, &count) == OGS2_ERR_FORMAT);
    }

    { /* opcode 元信息表：99 个、分类/阻塞标记 */
        size_t n = 0, i;
        const ogs5_op_info *tab = ogs5_opcode_table(&n);
        CHECK(n == 99);
        for (i = 0; i < n; i++) {
            CHECK(tab[i].name != NULL);
            CHECK(ogs5_opcode_info(tab[i].opcode) == &tab[i]);
        }
        CHECK(ogs5_opcode_info(0x01A8)->wait == 1); /* MSG */
        CHECK(ogs5_opcode_info(0x0202)->category == OGS5_CAT_MENU);
        CHECK(ogs5_opcode_info(0x1234) == NULL);
    }
    { /* 壳层多包启动：最高优先含入口者作脚本包，坏包/无入口不冒充 */
        ogs_backend *be5 = ogs_backend_new(&ogs_gswin5_ops);
        const uint8_t *datas[2];
        size_t sizes[2];
        int script_idx = -2;
        static const uint8_t junk[] = "not a pak at all......";
        CHECK(be5 != NULL);
        datas[0] = pakbuf; sizes[0] = pak_len;
        datas[1] = pakbuf; sizes[1] = pak_len;
        CHECK(ogs5_backend_attach_paks(be5->impl, datas, sizes, 2,
                                       "entry", &script_idx) == OGS2_OK);
        CHECK(script_idx == 1); /* 后者高优先 */
        ogs_backend_free(be5);
        be5 = ogs_backend_new(&ogs_gswin5_ops);
        datas[0] = junk; sizes[0] = sizeof(junk) - 1;
        datas[1] = pakbuf; sizes[1] = pak_len;
        CHECK(ogs5_backend_attach_paks(be5->impl, datas, sizes, 2,
                                       "entry", &script_idx) == OGS2_OK);
        CHECK(script_idx == 1);
        be5->ops->update(be5->impl, 16);
        CHECK(be5->ops->done(be5->impl) == 1);
        CHECK(be5->ops->command(be5->impl, 13) == 0); /* done 不快存 */
        ogs5_backend_set_volume(be5->impl, 50);
        ogs5_backend_set_volume(NULL, 50); /* 不崩 */
        ogs_backend_free(be5);
        be5 = ogs_backend_new(&ogs_gswin5_ops);
        datas[0] = pakbuf; sizes[0] = pak_len;
        CHECK(ogs5_backend_attach_paks(be5->impl, datas, sizes, 1,
                                       "nope", &script_idx) ==
              OGS2_ERR_RANGE);
        CHECK(script_idx == -1);
        CHECK(be5->ops->done(be5->impl) == 0);
        CHECK(ogs5_backend_attach_paks(be5->impl, datas, sizes, 0,
                                       "entry", NULL) == OGS2_ERR_INVAL);
        CHECK(ogs5_backend_attach_paks(be5->impl, datas, sizes, 1,
                                       "", NULL) == OGS2_ERR_INVAL);
        ogs_backend_free(be5);
    }
    { /* 合成脚本：IF/ELIF/ELSE 栈、菜单、选择肢、存读快照 */
        static scw_builder b;
        static uint8_t scw2[40000], pak2[44000];
        size_t scw2_len, pak2_len;
        ogs_backend *be2;
        ogs5_backend_state st;
        int seen_msg[16], seen_n = 0, step;
        int saw_menu = 0, saw_sel = 0;
        memset(&b, 0, sizeof(b));
        sb_begin(&b, 0x01C9, 0); sb_strarg(&b, "TestScene"); sb_end(&b);
        sb_begin(&b, 0x00C9, 0); /* FLAG_FILL 1,0,10,7 */
        sb_int(&b, 1); sb_int(&b, 0); sb_int(&b, 10); sb_int(&b, 7);
        sb_end(&b);
        sb_begin(&b, 0x01BF, 4); sb_expr_eq(&b, 0, 7); sb_end(&b); /* IF */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 0);
        sb_strarg(&b, "IF-branch"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01C0, 6); sb_expr_eq(&b, 0, 7); sb_end(&b); /* ELIF */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 1);
        sb_strarg(&b, "ELIF-branch"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01C1, 8); sb_end(&b); /* ELSE */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 2);
        sb_strarg(&b, "ELSE-branch"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01C2, 0); sb_end(&b); /* ENDIF */
        sb_begin(&b, 0x01F2, 0); sb_int(&b, 64); sb_int(&b, 20); sb_end(&b);
        sb_begin(&b, 0x01F5, 0); sb_int(&b, 0); sb_int(&b, 1);
        sb_lblarg(&b, "OK"); sb_end(&b);
        sb_begin(&b, 0x01F9, 0);
        sb_int(&b, 0); sb_int(&b, 100); sb_int(&b, 100); sb_int(&b, 120);
        sb_int(&b, 40); sb_int(&b, 0); sb_int(&b, 0); sb_int(&b, 120);
        sb_int(&b, 0); sb_end(&b);
        sb_begin(&b, 0x01F5, 0); sb_int(&b, 1); sb_int(&b, 0);
        sb_lblarg(&b, "OK"); sb_end(&b);
        sb_begin(&b, 0x01F9, 0);
        sb_int(&b, 1); sb_int(&b, 100); sb_int(&b, 160); sb_int(&b, 120);
        sb_int(&b, 40); sb_int(&b, 0); sb_int(&b, 40); sb_int(&b, 120);
        sb_int(&b, 40); sb_end(&b);
        sb_begin(&b, 0x01F6, 0); sb_end(&b); /* MENU_END */
        sb_begin(&b, 0x0206, 0); sb_lblarg(&b, "OK"); sb_end(&b);
        sb_begin(&b, 0x0202, 0); /* MENU_SEL 只准备不阻塞 */
        sb_int(&b, 1); sb_int(&b, 0); sb_int(&b, 0); sb_end(&b);
        sb_begin(&b, 0x01F4, 0); /* CG_INIT 菜单等待点 */
        sb_int(&b, 0); sb_int(&b, 0); sb_end(&b);
        sb_begin(&b, 0x01BD, 0); sb_lblarg(&b, "FIN"); sb_end(&b);
        sb_label(&b, "OK");
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 3);
        sb_strarg(&b, "menu-ok"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CC, 0); sb_end(&b); /* SEL_START */
        sb_begin(&b, 0x01CE, 0); sb_strarg(&b, "first");
        sb_lblarg(&b, "S1"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CE, 0); sb_strarg(&b, "second");
        sb_lblarg(&b, "S2"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CD, 0); sb_end(&b); /* SEL_END */
        sb_begin(&b, 0x01BD, 0); sb_lblarg(&b, "FIN"); sb_end(&b);
        sb_label(&b, "S1");
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 4);
        sb_strarg(&b, "sel-first"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01BD, 0); sb_lblarg(&b, "FIN"); sb_end(&b);
        sb_label(&b, "S2");
        sb_begin(&b, 0x00D5, 0); sb_int(&b, 3); sb_end(&b); /* SAVE_SLOT 3 */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 5);
        sb_strarg(&b, "sel-second-saved"); sb_omit(&b); sb_end(&b);
        sb_label(&b, "FIN");
        /* 守卫放 cfg_opt（不在存档快照内）：CFG_VAL 载入 var4[100]，
           IF==0 { CFG_OPT 0,1; LOAD_SLOT 3 } 只读档一次 */
        sb_begin(&b, 0x0225, 0); sb_int(&b, 0); sb_int(&b, 100); sb_end(&b);
        sb_begin(&b, 0x01BF, b.inst_count + 3);
        sb_expr_eq(&b, 100, 0); sb_end(&b);
        sb_begin(&b, 0x0224, 0); sb_int(&b, 0); sb_int(&b, 1); sb_end(&b);
        sb_begin(&b, 0x00D8, 0); sb_int(&b, 3); sb_end(&b); /* LOAD_SLOT */
        sb_begin(&b, 0x01C2, 0); sb_end(&b); /* ENDIF */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 6);
        sb_strarg(&b, "fin"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x0009, 0); sb_end(&b); /* END */

        scw2_len = sb_build(&b, scw2);
        pak2_len = build_pak(pak2, scw2, scw2_len);
        be2 = ogs_backend_new(&ogs_gswin5_ops);
        CHECK(be2 != NULL);
        CHECK(ogs5_backend_attach(be2->impl, pak2, pak2_len, "entry") ==
              OGS2_OK);
        for (step = 0; step < 200; step++) {
            be2->ops->update(be2->impl, 100);
            ogs5_backend_get_state(be2->impl, &st);
            if (st.wait_kind == OGS5_WAIT_MSG) {
                if (seen_n < 16)
                    seen_msg[seen_n++] = st.msg_id;
            }
            if (st.done)
                break;
            if (st.wait_kind == OGS5_WAIT_MENU) {
                saw_menu = st.menu_buttons;
                be2->ops->tap(be2->impl, 160, 180); /* 禁用按钮：无动作 */
                ogs5_backend_get_state(be2->impl, &st);
                CHECK(st.wait_kind == OGS5_WAIT_MENU);
                be2->ops->tap(be2->impl, 160, 120); /* OK 按钮 */
            } else if (st.wait_kind == OGS5_WAIT_SEL) {
                saw_sel = st.sel_items;
                be2->ops->tap(be2->impl, 400, 318); /* 第二项 */
            } else if (st.wait_kind != OGS5_WAIT_NONE) {
                be2->ops->tap(be2->impl, 400, 300);
                be2->ops->tap(be2->impl, 400, 300);
            }
        }
        ogs5_backend_get_state(be2->impl, &st);
        printf("synthetic: done=%d seen_n=%d msgs=%d,%d,%d,%d,%d wait=%d ev=%llu\n", st.done, seen_n, seen_msg[0],seen_msg[1],seen_msg[2],seen_msg[3],seen_msg[4], st.wait_kind, (unsigned long long)st.events);
        CHECK(st.done == 1);
        CHECK(strcmp(st.scene, "TestScene") == 0);
        CHECK(saw_menu == 2);
        CHECK(saw_sel == 2);
        CHECK(st.unknown_ops == 0);
        CHECK(st.last_save_slot == 3);
        /* IF 分支 -> 菜单 -> 选择第二项存档 -> 读档重放 -> fin；
           ELIF/ELSE/第一项不得出现 */
        CHECK(seen_n == 5);
        if (seen_n == 5) {
            CHECK(seen_msg[0] == 0 && seen_msg[1] == 3 &&
                  seen_msg[2] == 5 && seen_msg[3] == 5 &&
                  seen_msg[4] == 6);
        }
        ogs_backend_free(be2);
    }

    { /* 输入对账：MSG 滚轮下推进/上不推进、cancel 不推进；
         SEL 滚轮移光标；TIMER 滚轮/cancel 不推进 */
        static uint8_t scw3[8192], pak3[16384];
        size_t scw3_len, pak3_len;
        scw_builder b;
        ogs_backend *be4;
        ogs5_backend_state st;
        memset(&b, 0, sizeof(b));
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 0);
        sb_strarg(&b, "hello"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CC, 0); sb_end(&b);
        sb_begin(&b, 0x01CE, 0); sb_strarg(&b, "first");
        sb_lblarg(&b, "S1"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CE, 0); sb_strarg(&b, "second");
        sb_lblarg(&b, "S2"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01CD, 0); sb_end(&b);
        sb_begin(&b, 0x01BD, 0); sb_lblarg(&b, "FIN"); sb_end(&b);
        sb_label(&b, "S1");
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 1);
        sb_strarg(&b, "one"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01BD, 0); sb_lblarg(&b, "FIN"); sb_end(&b);
        sb_label(&b, "S2");
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 2);
        sb_strarg(&b, "two"); sb_omit(&b); sb_end(&b);
        sb_label(&b, "FIN");
        sb_begin(&b, 0x00DF, 0); sb_int(&b, 5000); sb_end(&b); /* WAIT */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 3);
        sb_strarg(&b, "fin"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x0009, 0); sb_end(&b);
        scw3_len = sb_build(&b, scw3);
        pak3_len = build_pak(pak3, scw3, scw3_len);
        be4 = ogs_backend_new(&ogs_gswin5_ops);
        CHECK(be4 != NULL);
        CHECK(ogs5_backend_attach(be4->impl, pak3, pak3_len, "entry") ==
              OGS2_OK);
        be4->ops->update(be4->impl, 100);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 0);
        /* 折叠菜单快存/快读（进程内快照）：无快照快读被挡，
           快存后推进到选择肢，快读回到 MSG 0 重演 */
        CHECK(be4->ops->command(be4->impl, 14) == 0);
        CHECK(be4->ops->command(be4->impl, 13) == 1);
        be4->ops->tap(be4->impl, 400, 300);
        be4->ops->tap(be4->impl, 400, 300);
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_SEL);
        CHECK(be4->ops->command(be4->impl, 14) == 1);
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 0);
        be4->ops->wheel(be4->impl, -1, 400, 300); /* 上不推进 */
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 0);
        be4->ops->cancel(be4->impl, 400, 300);    /* 右键不推进 */
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 0);
        be4->ops->wheel(be4->impl, 1, 400, 300);  /* 下补全 */
        be4->ops->wheel(be4->impl, 1, 400, 300);  /* 下推进 */
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_SEL && st.sel_items == 2);
        CHECK(st.sel_hover == -1);
        be4->ops->wheel(be4->impl, 1, 400, 300);  /* -1->0 */
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.sel_hover == 0);
        be4->ops->wheel(be4->impl, 1, 400, 300);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.sel_hover == 1);
        be4->ops->wheel(be4->impl, -1, 400, 300);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.sel_hover == 0);
        be4->ops->hover(be4->impl, 400, 318);     /* hover 第二项 */
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.sel_hover == 1);
        be4->ops->tap(be4->impl, 400, 318);
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 2);
        be4->ops->tap(be4->impl, 400, 300);
        be4->ops->tap(be4->impl, 400, 300);
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_TIMER);
        be4->ops->wheel(be4->impl, 1, 400, 300);  /* TIMER 滚轮不推进 */
        be4->ops->cancel(be4->impl, 400, 300);    /* TIMER 右键不推进 */
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_TIMER);
        CHECK(be4->ops->command(be4->impl, 1) == 0); /* 不冒充 tap */
        be4->ops->update(be4->impl, 6000);
        be4->ops->update(be4->impl, 16);
        ogs5_backend_get_state(be4->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 3);
        ogs_backend_free(be4);
    }


    { /* 二次路径：attach 二次全复位、vm_start 清 sel/scene/entry/
         steps、TITLE_OPT 严格、WIN_CLR 清消息、读空档不推进 */
        static uint8_t scw4[8192], pak4[16384];
        size_t scw4_len, pak4_len;
        scw_builder b;
        ogs_backend *be5;
        ogs5_backend_state st;
        memset(&b, 0, sizeof(b));
        sb_begin(&b, 0x022A, 0); sb_int(&b, 99); sb_end(&b); /* TITLE_OPT 严格 */
        sb_begin(&b, 0x01F2, 0); sb_int(&b, 64); sb_int(&b, 20); sb_end(&b);
        sb_begin(&b, 0x01F5, 0); sb_int(&b, 0); sb_int(&b, 1);
        sb_lblarg(&b, "OK"); sb_end(&b);
        sb_begin(&b, 0x01F9, 0);
        sb_int(&b, 0); sb_int(&b, 100); sb_int(&b, 100); sb_int(&b, 120);
        sb_int(&b, 40); sb_int(&b, 0); sb_int(&b, 0); sb_int(&b, 120);
        sb_int(&b, 0); sb_end(&b);
        sb_begin(&b, 0x0202, 0);
        sb_int(&b, 1); sb_int(&b, 0); sb_int(&b, 0); sb_end(&b);
        sb_begin(&b, 0x01F4, 0);
        sb_int(&b, 0); sb_int(&b, 0); sb_end(&b);
        sb_label(&b, "OK");
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 7);
        sb_strarg(&b, "after-menu"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x01AF, 0); sb_end(&b); /* WIN_CLR */
        sb_begin(&b, 0x00D8, 0); sb_int(&b, 9); sb_end(&b); /* 空档 */
        sb_begin(&b, 0x01A8, 0); sb_int(&b, 8);
        sb_strarg(&b, "fin5"); sb_omit(&b); sb_end(&b);
        sb_begin(&b, 0x0009, 0); sb_end(&b);
        scw4_len = sb_build(&b, scw4);
        pak4_len = build_pak(pak4, scw4, scw4_len);
        be5 = ogs_backend_new(&ogs_gswin5_ops);
        CHECK(be5 != NULL);
        ogs5_backend_get_state(be5->impl, &st);
        CHECK(st.sel_hover == -1);
        CHECK(ogs5_backend_attach(be5->impl, pak4, pak4_len, "entry") ==
              OGS2_OK);
        be5->ops->update(be5->impl, 16);
        ogs5_backend_get_state(be5->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MENU && st.menu_buttons == 1);
        /* 二次 attach：菜单/事件/消息全清，重新进入 */
        CHECK(ogs5_backend_attach(be5->impl, pak4, pak4_len, "entry") ==
              OGS2_OK);
        ogs5_backend_get_state(be5->impl, &st);
        CHECK(st.menu_buttons == 0 && st.events == 0 &&
              st.sel_hover == -1 && st.msg_id == -1 &&
              st.last_save_slot == -1);
        be5->ops->update(be5->impl, 16);
        ogs5_backend_get_state(be5->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MENU && st.menu_buttons == 1);
        be5->ops->tap(be5->impl, 160, 120);
        be5->ops->update(be5->impl, 16);
        ogs5_backend_get_state(be5->impl, &st);
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 7);
        be5->ops->tap(be5->impl, 400, 300);
        be5->ops->tap(be5->impl, 400, 300);
        be5->ops->update(be5->impl, 16);
        ogs5_backend_get_state(be5->impl, &st);
        /* WIN_CLR 后空档读失败不推进到别处，正常到 fin5 */
        CHECK(st.wait_kind == OGS5_WAIT_MSG && st.msg_id == 8);
        CHECK(strcmp(st.msg_text, "fin5") == 0);
        ogs_backend_free(be5);
    }
    { /* vm_start 清 sel/scene/entry/steps（二次启动） */
        ogs5_pak pak5;
        ogs5_vm vm5;
        CHECK(ogs5_pak_open(pakbuf, pak_len, &pak5) == OGS2_OK);
        CHECK(ogs5_vm_init(&vm5, &pak5) == OGS2_OK);
        CHECK(ogs5_vm_start(&vm5, "entry") == OGS2_OK);
        vm5.sel_active = 1; vm5.sel_count = 3; vm5.sel_waiting = 1;
        strcpy(vm5.scene, "OldScene");
        strcpy(vm5.entry, "OldEntry");
        vm5.steps = 12345;
        vm5.reset_pending = 1;
        CHECK(ogs5_vm_start(&vm5, "entry") == OGS2_OK);
        CHECK(vm5.sel_active == 0 && vm5.sel_count == 0 &&
              vm5.sel_waiting == 0 && vm5.scene[0] == 0 &&
              vm5.entry[0] == 0 && vm5.steps == 0 &&
              vm5.reset_pending == 0);
        /* start 失败不毁旧栈/状态 */
        strcpy(vm5.scene, "KeepScene");
        CHECK(ogs5_vm_start(&vm5, "nope") != OGS2_OK);
        CHECK(vm5.depth == 1 && strcmp(vm5.scene, "KeepScene") == 0);
        ogs5_vm_free(&vm5);
        ogs5_pak_close(&pak5);
    }

    { /* FLAG_FILL/STR_FILL 极端 start/count 不溢出不长循环 */
        static uint8_t scw6[8192], pak6[16384];
        size_t scw6_len, pak6_len;
        scw_builder b;
        ogs_backend *be6;
        ogs5_backend_state st;
        int step;
        memset(&b, 0, sizeof(b));
        sb_begin(&b, 0x00C9, 0);
        sb_int(&b, 1); sb_int(&b, 2147483647);
        sb_int(&b, 2147483647); sb_int(&b, 7);
        sb_end(&b);
        sb_begin(&b, 0x00CC, 0);
        sb_int(&b, 1); sb_int(&b, -2147483647);
        sb_int(&b, 2147483647);
        sb_end(&b);
        sb_begin(&b, 0x0009, 0); sb_end(&b);
        scw6_len = sb_build(&b, scw6);
        pak6_len = build_pak(pak6, scw6, scw6_len);
        be6 = ogs_backend_new(&ogs_gswin5_ops);
        CHECK(be6 != NULL);
        CHECK(ogs5_backend_attach(be6->impl, pak6, pak6_len, "entry") ==
              OGS2_OK);
        for (step = 0; step < 50; step++) {
            be6->ops->update(be6->impl, 16);
            ogs5_backend_get_state(be6->impl, &st);
            if (st.done)
                break;
        }
        CHECK(st.done == 1);
        ogs_backend_free(be6);
    }

    if (argc > 1) { /* 真实外传 SCR pak 普查断言 */
        FILE *f = fopen(argv[1], "rb");
        uint8_t *data;
        long n;
        uint32_t i, total_inst = 0, total_str = 0, total_lbl = 0;
        int used[65536 / 8];
        int used_count = 0;
        CHECK(f != NULL);
        if (f) {
            fseek(f, 0, SEEK_END);
            n = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = (uint8_t *)malloc((size_t)n);
            CHECK(fread(data, 1, (size_t)n, f) == (size_t)n);
            fclose(f);
            CHECK(ogs5_pak_open(data, (size_t)n, &pak) == OGS2_OK);
            CHECK(pak.count == 63);
            memset(used, 0, sizeof(used));
            for (i = 0; i < pak.count; i++) {
                ogs5_scw s;
                uint32_t j;
                CHECK(ogs5_pak_entry_at(&pak, i, &entry) == OGS2_OK);
                CHECK(ogs5_scw_load(entry.data, entry.size, &s) == OGS2_OK);
                total_inst += s.inst_count;
                total_str += s.str_count;
                total_lbl += s.label_count;
                for (j = 0; j < s.str_count; j++)
                    CHECK(ogs5_scw_str(&s, j) != NULL);
                for (j = 0; j < s.inst_count; j++) {
                    ogs5_inst inst;
                    CHECK(ogs5_scw_inst(&s, j, &inst) == OGS2_OK);
                    if (!used[inst.opcode >> 3] ||
                        !(used[inst.opcode >> 3] & (1 << (inst.opcode & 7)))) {
                        used[inst.opcode >> 3] |= 1 << (inst.opcode & 7);
                        used_count++;
                        CHECK(ogs5_opcode_name(inst.opcode) != NULL);
                    }
                }
                ogs5_scw_free(&s);
            }
            CHECK(total_inst == 10745);
            CHECK(total_str == 8831);
            CHECK(total_lbl == 321);
            CHECK(used_count == 99);
            ogs5_pak_close(&pak);
            printf("gswin5 real pak: 63 scripts, %u inst, 99 opcodes\n",
                   total_inst);
            { /* 真实包自动游玩：SysEntry -> logo -> SysTitle 菜单
                 START -> MainRoot/opening MSG（无图/音包，占位绘制） */
                ogs_backend *be3 = ogs_backend_new(&ogs_gswin5_ops);
                ogs5_backend_state st;
                int step, saw_title_menu = 0, saw_msg = 0, menu_taps = 0;
                CHECK(be3 != NULL);
                CHECK(ogs5_backend_attach(be3->impl, data, (size_t)n,
                                          "SysEntry") == OGS2_OK);
                for (step = 0; step < 400; step++) {
                    be3->ops->update(be3->impl, 100);
                    ogs5_backend_get_state(be3->impl, &st);
                    if (st.wait_kind == OGS5_WAIT_MENU &&
                        st.menu_buttons == 5)
                        saw_title_menu = 1;
                    if (st.wait_kind == OGS5_WAIT_MSG)
                        saw_msg = 1;
                    if (saw_title_menu && saw_msg && st.events > 400)
                        break;
                    if (st.wait_kind == OGS5_WAIT_MENU) {
                        menu_taps++;
                        if (menu_taps == 1)
                            be3->ops->tap(be3->impl, 200, 268); /* START */
                        else
                            be3->ops->cancel(be3->impl, 0, 0);
                    } else if (st.wait_kind == OGS5_WAIT_SEL) {
                        be3->ops->tap(be3->impl, 400, 300);
                    } else if (st.wait_kind != OGS5_WAIT_NONE) {
                        be3->ops->tap(be3->impl, 400, 300);
                        be3->ops->tap(be3->impl, 400, 300);
                    }
                }
                ogs5_backend_get_state(be3->impl, &st);
                printf("gswin5 autoplay: events=%llu unknown=%llu "
                       "missing_res=%llu scene_len=%d\n",
                       (unsigned long long)st.events,
                       (unsigned long long)st.unknown_ops,
                       (unsigned long long)st.missing_res,
                       (int)strlen(st.scene));
                CHECK(saw_title_menu == 1);
                CHECK(saw_msg == 1);
                CHECK(st.events > 400);
                CHECK(st.unknown_ops == 0);
                CHECK(st.scene[0] != 0);
                ogs_backend_free(be3);
            }
            free(data);
        }
    }
    if (fails)
        printf("gswin5_test: %d FAIL\n", fails);
    else
        printf("gswin5_test OK\n");
    return fails != 0;
}
