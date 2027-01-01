/* 原版存档格式逐字节对照测试：手工构造 System.sav/data%02d.sav
   字节流读入断言，写出后按审计布局逐字段断言，旧自定格式迁移读取。
   布局见 docs/format-notes.md。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_engine.h"
#include "ogs2_lzss.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

/* 段编码（测试侧独立实现路径：LZSS 后可选 XOR） */
static uint8_t *enc_seg(const uint8_t *plain, size_t len, int xor_it,
                        size_t *out_len)
{
    size_t need = 0, written = 0;
    uint8_t *buf;
    CHECK(ogs2_lzss_compress(plain, len, NULL, 0, &need) == OGS2_OK);
    buf = (uint8_t *)malloc(need ? need : 1);
    CHECK(ogs2_lzss_compress(plain, len, buf, need, &written) == OGS2_OK);
    CHECK(written == need);
    if (xor_it)
        ogs2_xor_inplace(buf, need);
    *out_len = need;
    return buf;
}
static void dec_seg(const uint8_t *seg, size_t seg_len, int xor_it,
                    uint8_t *plain, size_t plain_len)
{
    uint8_t *tmp = (uint8_t *)malloc(seg_len ? seg_len : 1);
    size_t out = 0;
    memcpy(tmp, seg, seg_len);
    if (xor_it)
        ogs2_xor_inplace(tmp, seg_len);
    CHECK(ogs2_lzss_decompress(tmp, seg_len, plain, plain_len, &out) ==
          OGS2_OK);
    CHECK(out == plain_len);
    free(tmp);
}

/* ---------- 合成 SCW/PAK（同 engine_test 构造法） ---------- */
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
static uint8_t *make_scw(const uint32_t *ops, tbuf *bodies, int count,
                         const char **strings, int nstr, size_t *out_len)
{
    tbuf raw = {0, 0, 0};
    uint32_t offs[32];
    size_t code_off, strings_off;
    uint32_t str_offs[32], str_lens[32];
    int i;
    uint8_t *file;
    for (i = 0; i < count + nstr; i++) {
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
typedef struct pak_entry_in {
    const char *name; const uint8_t *data; size_t len;
} pak_entry_in;
static uint8_t *make_pak(const pak_entry_in *entries, int count,
                         size_t *out_len)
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
        memcpy(file + data_off + rel, entries[i].data, entries[i].len);
        rel += entries[i].len;
    }
    *out_len = total;
    return file;
}

/* TMAIN: MSG "HELLO" / MSG "WORLD" / END */
static uint8_t *g_pak;
static size_t g_pak_len;
static ogs2_scw g_scw;
static uint8_t *g_scw_bytes;
static void build_game(void)
{
    const char *strs[] = {"HELLO", "WORLD"};
    uint32_t ops[3] = {103, 103, 2};
    tbuf bodies[3];
    uint8_t *scw;
    size_t lscw;
    pak_entry_in entries[1];
    int i;
    memset(bodies, 0, sizeof(bodies));
    tb32(&bodies[0], 0); tb32(&bodies[0], 0xFFFFFFFFu);
    tb32(&bodies[1], 1); tb32(&bodies[1], 0xFFFFFFFFu);
    scw = make_scw(ops, bodies, 3, strs, 2, &lscw);
    for (i = 0; i < 3; i++) free(bodies[i].d);
    CHECK(ogs2_scw_load(scw, lscw, &g_scw) == OGS2_OK);
    entries[0] = (pak_entry_in){"TMAIN", scw, lscw};
    g_pak = make_pak(entries, 1, &g_pak_len);
    g_scw_bytes = scw; /* g_scw 借用，main 末尾释放 */
}
static ogs2_engine *new_engine(void)
{
    ogs2_engine *e = ogs2_engine_new();
    CHECK(e != NULL);
    CHECK(ogs2_engine_add_pak(e, OGS2_PAK_SCR, g_pak, g_pak_len) == OGS2_OK);
    return e;
}

/* ---------- LZSS 编码器 ---------- */
static void test_lzss(void)
{
    /* 已知向量："AAAA" = 字面量 A + 距离1 长度3 匹配，
       p=(0xFEE+1-1)=0xFEE -> EE F0，标志 01 */
    const uint8_t aaaa[4] = {'A', 'A', 'A', 'A'};
    uint8_t comp[64], dec[90000];
    size_t out = 0, back = 0;
    CHECK(ogs2_lzss_compress(aaaa, 4, comp, sizeof(comp), &out) == OGS2_OK);
    CHECK(out == 4 && comp[0] == 0x01 && comp[1] == 'A' &&
          comp[2] == 0xEE && comp[3] == 0xF0);
    /* 原版编码器指纹：18 零字节首匹配引用 0xFDC（距离18，窗口
       初值全零+奥村树搜索），标志 00 + DC FF（真实档段首同） */
    {
        uint8_t zeros[18] = {0};
        CHECK(ogs2_lzss_compress(zeros, sizeof(zeros), comp,
                                 sizeof(comp), &out) == OGS2_OK);
        CHECK(out == 3 && comp[0] == 0x00 && comp[1] == 0xDC &&
              comp[2] == 0xFF);
    }
    /* 空输入 */
    CHECK(ogs2_lzss_compress(aaaa, 0, comp, sizeof(comp), &out) == OGS2_OK);
    CHECK(out == 0);
    /* 缓冲不足报 RANGE 且给出所需大小 */
    {
        uint8_t src[1000];
        size_t need = 0;
        memset(src, 'x', sizeof(src));
        CHECK(ogs2_lzss_compress(src, sizeof(src), comp, 4, &out) ==
              OGS2_ERR_RANGE);
        CHECK(ogs2_lzss_compress(src, sizeof(src), NULL, 0, &need) ==
              OGS2_OK);
        CHECK(out == need && need < 200);
    }
    /* 确定性伪随机往返（零串/随机/周期/混合，含存档段量级） */
    {
        static uint8_t src[84804];
        static uint8_t cbuf[84804 + 84804 / 8 + 16];
        unsigned rng = 99991;
        int trial;
        for (trial = 0; trial < 12; trial++) {
            size_t n = trial < 4 ? (size_t)(trial * 37)
                                 : 20000 + (size_t)trial * 5000;
            if (trial == 1) n = 1;
            if (trial == 2) n = 17;
            if (trial == 3) n = 19;
            size_t i;
            if (n > sizeof(src)) n = sizeof(src);
            for (i = 0; i < n; i++) {
                rng = rng * 1103515245u + 12345u;
                switch (trial % 4) {
                case 0: src[i] = 0; break;
                case 1: src[i] = (uint8_t)(rng >> 16); break;
                case 2: src[i] = (uint8_t)(i % 7); break;
                default: src[i] = (i / 100) % 3 ? (uint8_t)('A' + i % 5) : 0;
                }
            }
            CHECK(ogs2_lzss_compress(src, n, cbuf, sizeof(cbuf), &out) ==
                  OGS2_OK);
            if (n == 0) {
                CHECK(out == 0);
                continue;
            }
            CHECK(ogs2_lzss_decompress(cbuf, out, dec, sizeof(dec),
                                       &back) == OGS2_OK);
            CHECK(back == n && memcmp(src, dec, n) == 0);
        }
    }
    printf("orig_save: lzss ok\n");
}

/* ---------- System.sav 写出逐字段 ---------- */
static void test_system_write(void)
{
    ogs2_engine *e = new_engine();
    size_t need = 0, written = 0;
    uint8_t *sys, *plain;
    const uint8_t *cfg;
    ogs2_settings *s = ogs2_engine_settings(e);
    s->switches[0] = 0;          /* 字节16 应写 1（极性相反） */
    s->switches[2] = 0;          /* 字节5 */
    s->text_shadow = 0;          /* 字节9 */
    s->bgm_enabled = 0;          /* 字节24 */
    s->se_enabled = 1;           /* 字节25（原版 25=SE） */
    s->voice_enabled = 0;        /* 字节26（26=VOICE） */
    s->text_speed_level = 3;     /* 260 */
    s->auto_speed_level = 1;     /* 264 */
    s->volume = 75;              /* 268 直值: 75*256/100 = 192 */
    s->bgm_volume = 200;         /* 280: -56 */
    s->se_volume = 256;          /* 284: 0 */
    s->voice_volume = 100;       /* 288: -156 */
    CHECK(ogs2_engine_system_save(e, NULL, 0, &need) == OGS2_OK);
    sys = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_system_save(e, sys, need, &written) == OGS2_OK);
    CHECK(written == need);
    CHECK(ogs2_engine_system_save(e, sys, 100, &written) == OGS2_ERR_RANGE);

    CHECK(memcmp(sys, "Yami SAVE\0\0\0\0\0\0\0", 16) == 0);
    cfg = sys + 0x10;
    /* 默认开关字节 */
    CHECK(cfg[0] == 0 && cfg[1] == 1 && cfg[2] == 1 && cfg[3] == 0 &&
          cfg[4] == 0 && cfg[13] == 0 && cfg[14] == 0 && cfg[15] == 0 &&
          cfg[28] == 0 && cfg[32] == 0 && cfg[36] == 0 && cfg[37] == 1);
    CHECK(cfg[127] == 1 && cfg[128] == 1 && cfg[151] == 0 && cfg[255] == 1);
    /* 映射开关 */
    CHECK(cfg[16] == 1 && cfg[12] == 1 && cfg[5] == 0 && cfg[6] == 1 &&
          cfg[11] == 1 && cfg[9] == 0 && cfg[24] == 0 && cfg[25] == 1 &&
          cfg[26] == 0);
    /* i32 字段 */
    CHECK((int32_t)rd32(cfg + 256) == 180);
    CHECK((int32_t)rd32(cfg + 260) == 3);
    CHECK((int32_t)rd32(cfg + 264) == 1);
    CHECK((int32_t)rd32(cfg + 268) == 192);
    CHECK((int32_t)rd32(cfg + 280) == -56);
    CHECK((int32_t)rd32(cfg + 284) == 0);
    CHECK((int32_t)rd32(cfg + 288) == -156);
    CHECK((int32_t)rd32(cfg + 336) == 2 && (int32_t)rd32(cfg + 340) == 0 &&
          (int32_t)rd32(cfg + 344) == 1);
    CHECK((int32_t)rd32(cfg + 348) == 99 &&
          (int32_t)rd32(cfg + 368) == 99);
    CHECK((int32_t)rd32(cfg + 404) == 1);
    CHECK(memcmp(cfg + 608, "Default", 8) == 0);
    CHECK(memcmp(cfg + 640, "Default", 8) == 0);
    /* 头尾：extra 长 0，G 段长字段 XOR 0xFF 且与文件长一致 */
    CHECK(rd32(sys + 0x33C) == 0);
    CHECK((rd32(sys + 0x338) ^ 0xFFu) == need - 900);
    plain = (uint8_t *)malloc(20000);
    dec_seg(sys + 900, need - 900, 1, plain, 20000);
    CHECK(rd32(plain) == 0 && rd32(plain + 70 * 4) == 0); /* G 全零 */
    free(plain);
    free(sys);
    ogs2_engine_free(e);
    printf("orig_save: system write ok\n");
}

/* ---------- System.sav 手工构造读入 + 保留区回写 ---------- */
static void test_system_read(void)
{
    uint8_t *plain = (uint8_t *)calloc(1, 20000);
    uint8_t *seg, *sys, *sys2;
    size_t seg_len = 0, total, need = 0, written = 0;
    const uint8_t extra[13] = {0xDE, 0xAD, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    ogs2_engine *e;
    ogs2_settings *s;
    int i;

    wr32(plain + 70 * 4, 1);
    wr32(plain + 100 * 4, 1);
    wr32(plain + 4999 * 4, (uint32_t)-12345);
    seg = enc_seg(plain, 20000, 1, &seg_len);
    total = 900 + sizeof(extra) + seg_len;
    sys = (uint8_t *)calloc(1, total);
    memcpy(sys, "Yami SAVE", 9);
    /* config：未知字节哨兵 + 已定位字段 */
    sys[0x10 + 40] = 0x5A;               /* 未知开关字节 */
    sys[0x10 + 200] = 0xA5;
    sys[0x10 + 16] = 0;                  /* switches[0]=1 */
    sys[0x10 + 12] = 0;                  /* switches[1]=0 */
    sys[0x10 + 5] = 1;
    sys[0x10 + 6] = 0;
    sys[0x10 + 11] = 1;
    sys[0x10 + 9] = 1;
    sys[0x10 + 24] = 1;
    sys[0x10 + 25] = 0;
    sys[0x10 + 26] = 1;
    wr32(sys + 0x10 + 260, 0);           /* 文字速度档 0 */
    wr32(sys + 0x10 + 264, 3);           /* 自动等待档 3 */
    wr32(sys + 0x10 + 268, 192);         /* 主音量直值 75% */
    wr32(sys + 0x10 + 272, 777);         /* 混音未知，原样保留 */
    wr32(sys + 0x10 + 280, (uint32_t)-40);
    wr32(sys + 0x10 + 284, (uint32_t)-20);
    wr32(sys + 0x10 + 288, 0);
    wr32(sys + 0x10 + 408, 3);           /* TITLE_A 页码 */
    memcpy(sys + 0x10 + 544, "SENTINEL64", 10);
    /* 头未知区哨兵 */
    for (i = 0; i < 8; i++) sys[0x330 + i] = (uint8_t)(0xA0 + i);
    for (i = 0; i < 68; i++) sys[0x340 + i] = (uint8_t)(0x50 + i);
    wr32(sys + 0x338, (uint32_t)seg_len ^ 0xFFu);
    wr32(sys + 0x33C, sizeof(extra));
    memcpy(sys + 900, extra, sizeof(extra));
    memcpy(sys + 900 + sizeof(extra), seg, seg_len);

    e = new_engine();
    CHECK(ogs2_engine_system_load(e, sys, total) == OGS2_OK);
    s = ogs2_engine_settings(e);
    CHECK(s->switches[0] == 1 && s->switches[1] == 0 &&
          s->switches[2] == 1 && s->switches[3] == 0 &&
          s->switches[4] == 1);
    CHECK(s->text_shadow == 1 && s->bgm_enabled == 1 &&
          s->se_enabled == 0 && s->voice_enabled == 1);
    CHECK(s->text_speed_level == 0 && s->auto_speed_level == 3);
    CHECK(s->volume == 75 && s->bgm_volume == 216 &&
          s->se_volume == 236 && s->voice_volume == 256);

    /* 回写：未知字节/头尾/extra 逐字节保留；G 除读入清零的
       G[70..79]（logo 每冷启动重播，原版 exe 初始化行为）外保留，
       故整文件不再与读入前逐字节一致，头+extra 段一致 */
    CHECK(ogs2_engine_system_save(e, NULL, 0, &need) == OGS2_OK);
    sys2 = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_system_save(e, sys2, need, &written) == OGS2_OK);
    CHECK(written == need);
    /* 头+extra 一致，唯 0x338 G 段长随读入清 G70..79 与
       写 G51-55 本地时间后的压缩长度变化（下另行断言）。 */
    CHECK(memcmp(sys2, sys, 0x338) == 0);
    CHECK(memcmp(sys2 + 0x33C, sys + 0x33C,
                 900 + sizeof(extra) - 0x33C) == 0);
    CHECK(sys2[0x10 + 40] == 0x5A && sys2[0x10 + 200] == 0xA5);
    CHECK((int32_t)rd32(sys2 + 0x10 + 272) == 777);
    CHECK((int32_t)rd32(sys2 + 0x10 + 408) == 3);
    CHECK(memcmp(sys2 + 0x10 + 544, "SENTINEL64", 10) == 0);
    CHECK(memcmp(sys2 + 0x330, sys + 0x330, 8) == 0);
    CHECK(memcmp(sys2 + 0x340, sys + 0x340, 68) == 0);
    CHECK(rd32(sys2 + 0x33C) == sizeof(extra));
    CHECK(memcmp(sys2 + 900, extra, sizeof(extra)) == 0);
    CHECK((rd32(sys2 + 0x338) ^ 0xFFu) == need - 900 - sizeof(extra));
    {
        uint8_t *p2 = (uint8_t *)malloc(20000);
        dec_seg(sys2 + 900 + sizeof(extra), need - 900 - sizeof(extra), 1,
                p2, 20000);
        CHECK((int32_t)rd32(p2 + 70 * 4) == 0); /* 读入清 G70..79 */
        CHECK((int32_t)rd32(p2 + 100 * 4) == 1); /* G100 首运行保留 */
        CHECK((int32_t)rd32(p2 + 4999 * 4) == -12345);
        free(p2);
    }
    /* magic 不校验：改掉 magic 仍可读（原版行为） */
    memcpy(sys, "XXXXXXXXX", 9);
    CHECK(ogs2_engine_system_load(e, sys, total) == OGS2_OK);
    /* 截断/坏段被拒 */
    CHECK(ogs2_engine_system_load(e, sys, 500) == OGS2_ERR_FORMAT);
    CHECK(ogs2_engine_system_load(e, sys, total - 5) != OGS2_OK);
    free(sys2);
    free(sys);
    free(seg);
    free(plain);
    ogs2_engine_free(e);
    printf("orig_save: system read ok\n");
}

/* ---------- data 写出逐字段 ---------- */
static void test_data_write(void)
{
    ogs2_engine *e = new_engine();
    size_t need = 0, written = 0;
    uint8_t *buf, *vs, *bl;
    const uint8_t *st;
    ogs2_save_info info;
    CHECK(ogs2_engine_start_script(e, "TMAIN") == OGS2_OK);
    ogs2_engine_update(e, 16);
    CHECK(ogs2_engine_msg_active(e));
    CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
    buf = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_save(e, buf, need, &written) == OGS2_OK);
    CHECK(written == need);
    CHECK(ogs2_engine_save(e, buf, 100, &written) == OGS2_ERR_RANGE);

    CHECK(memcmp(buf, "LOCALDATA\0\0\0\0\0\0\0", 16) == 0);
    {
        size_t i;
        int zero = 1;
        for (i = 16; i < 900; i++)
            if (i < 0x33C || i >= 0x344)
                if (buf[i] != 0) zero = 0;
        CHECK(zero); /* 头余清零（长度字段除外，0x338 恒 0） */
    }
    CHECK(rd32(buf + 0x338) == 0);
    CHECK(900 + 0x5AC4 + rd32(buf + 0x33C) + rd32(buf + 0x340) == need);
    st = buf + 900;
    CHECK(rd16(st) == 0 && rd16(st + 2) == 0xFFFF); /* BTN_EN 未开 */
    CHECK(rd16(st + 4) >= 2026 && rd16(st + 6) >= 1 && rd16(st + 6) <= 12);
    CHECK((int32_t)rd32(st + 0x10) == 0);       /* 章节 V50 */
    CHECK(rd32(st + 0x94) == 1);                /* 当前帧 ip=MSG 后 */
    CHECK(memcmp(st + 0x94 + 0x470, "TMAIN\0", 6) == 0);
    CHECK((int32_t)rd32(st + 0x561C) == 0);     /* GOSUB 深度 */
    CHECK(st[0x56A4] == 0 && st[0x56A4 + 16] == 0); /* 字体名空（真实档） */
    /* V/S 段只 LZSS 不 XOR */
    vs = (uint8_t *)malloc(84000);
    dec_seg(buf + 900 + 0x5AC4, rd32(buf + 0x33C), 0, vs, 84000);
    CHECK(rd32(vs + 50 * 4) == 0);
    free(vs);
    /* backlog 段 LZSS+XOR：环索引=最新条槽号 0，槽0 HELLO */
    bl = (uint8_t *)malloc(84804);
    dec_seg(buf + 900 + 0x5AC4 + rd32(buf + 0x33C), rd32(buf + 0x340), 1,
            bl, 84804);
    CHECK(rd32(bl) == 0);
    CHECK(memcmp(bl + 4, "HELLO", 6) == 0);
    free(bl);
    /* info 解析 */
    memset(&info, 0, sizeof(info));
    CHECK(ogs2_engine_save_info_parse(buf, need, &info) == 1);
    CHECK(info.exists == 1 && info.chapter == 0 && info.year >= 2026);
    free(buf);
    ogs2_engine_free(e);
    printf("orig_save: data write ok\n");
}

/* ---------- data 手工构造读入 ---------- */
static uint8_t *build_data_file(size_t *out_len)
{
    uint8_t *st = (uint8_t *)calloc(1, 0x5AC4);
    uint8_t *vs = (uint8_t *)calloc(1, 84000);
    uint8_t *bl = (uint8_t *)calloc(1, 84804);
    uint8_t *vs_seg, *bl_seg, *file;
    size_t vs_len = 0, bl_len = 0;
    /* 结构体 */
    wr16(st, 0xFFFF); wr16(st + 2, 0xFFFF);
    wr16(st + 4, 2026); wr16(st + 6, 12); wr16(st + 8, 30);
    wr16(st + 10, 9); wr16(st + 12, 51); wr16(st + 14, 7);
    wr32(st + 0x10, 7);                          /* 章节 */
    /* 调用者帧（GOSUB 栈槽0）: TMAIN ip0 */
    wr32(st + 0x554 + 0, 0);
    memcpy(st + 0x554 + 0x470, "TMAIN", 5);
    /* 当前帧: TMAIN ip1（首条 MSG 后），IF 深度 1，GOSUB 单槽 ip2 */
    wr32(st + 0x94 + 0, 1);
    wr32(st + 0x94 + 0x10, 2);
    wr32(st + 0x94 + 0x14, 64); /* GOSUB 返回字节偏移（指令2） */
    wr32(st + 0x94 + 0x28, 2);
    wr32(st + 0x94 + 0x2C, 1);  /* IF 栈项=taken（外层命中） */
    wr32(st + 0x94 + 0x30, 0);  /* 内层未命中 */
    memcpy(st + 0x94 + 0x470, "TMAIN", 5);
    wr32(st + 0x561C, 1);                        /* GOSUB 深度 */
    /* 未知区哨兵：帧 +4 字节偏移/+0x480 文本、窗口状态、过期
       GOSUB 槽、字体名——模板保留回写断言 */
    wr32(st + 0x94 + 4, 32);     /* ip 字节偏移（指令1） */
    wr32(st + 0x94 + 8, 14);
    wr32(st + 0x94 + 0xC, 1016);
    memcpy(st + 0x94 + 0x480, "FRAMETEXT", 10);
    memcpy(st + 0x554 + 0x480, "CALLERTEXT", 11);
    memcpy(st + 0x554 + 0x4C0 + 0x470, "STALE", 6); /* 深度外过期槽 */
    memcpy(st + 0x5624, "WINSTATE", 9);
    memcpy(st + 0x56A4, "FONTX", 6);
    /* 图层槽0 BG 名（无 GRP 包，加载失败保留登记名）+ 模式/RECT */
    memcpy(st + 0x5154, "BGIMG", 5);
    wr32(st + 0x5154 + 0x28, 800);
    wr32(st + 0x5154 + 0x2C, 600);
    wr32(st + 0x5154 + 0x38, 800);
    wr32(st + 0x5154 + 0x3C, 600);
    /* 音频槽：BGM0 loop 恢复；SE0 loop 但 flags 0x1000 不恢复；
       VOICE0 不恢复（登记供回写断言） */
    memcpy(st + 0x5704, "BGMX", 4);
    wr32(st + 0x5704 + 0x14, 1);
    wr32(st + 0x5704 + 0x18, -300);
    wr32(st + 0x5704 + 0x1C, 500);
    wr32(st + 0x5704 + 0x20, 44100);
    memcpy(st + 0x57A4, "SEX", 3);
    wr32(st + 0x57A4 + 0x10, 0x1000);
    wr32(st + 0x57A4 + 0x14, 1);
    memcpy(st + 0x5934, "VOX", 3);
    wr32(st + 0x5934 + 0x14, 1);
    wr32(st + 0x5704 + 0x2C, 13422);             /* 音频未知 dword */
    wr32(st + 0x5704 + 0x44, 5000);
    wr32(st + 0x5704 + 0x4C, 8608695);
    /* V/S */
    wr32(vs + 50 * 4, 7);
    wr32(vs + 123 * 4, (uint32_t)-999);
    memcpy(vs + 20000 + 3 * 128, "STRVAL", 7);
    /* backlog：2 条在槽4/5（环=5，前有空洞），读档压实到 0/1 */
    wr32(bl, 5);
    memcpy(bl + 4 + 4 * 424, "FIRST", 6);
    memcpy(bl + 4 + 4 * 424 + 384, "NAME1", 6);
    memcpy(bl + 4 + 5 * 424, "SECOND", 7);
    vs_seg = enc_seg(vs, 84000, 0, &vs_len);
    bl_seg = enc_seg(bl, 84804, 1, &bl_len);
    file = (uint8_t *)calloc(1, 900 + 0x5AC4 + vs_len + bl_len);
    memcpy(file, "LOCALDATA", 9);
    wr32(file + 0x33C, (uint32_t)vs_len);       /* 0x338 恒 0 */
    wr32(file + 0x340, (uint32_t)bl_len);
    memcpy(file + 900, st, 0x5AC4);
    memcpy(file + 900 + 0x5AC4, vs_seg, vs_len);
    memcpy(file + 900 + 0x5AC4 + vs_len, bl_seg, bl_len);
    *out_len = 900 + 0x5AC4 + vs_len + bl_len;
    free(st); free(vs); free(bl); free(vs_seg); free(bl_seg);
    return file;
}

static void test_data_read(void)
{
    size_t len = 0, need = 0, written = 0;
    uint8_t *file = build_data_file(&len);
    uint8_t *buf, *vs, *bl;
    const uint8_t *st;
    ogs2_save_info info;
    ogs2_engine *e = new_engine();
    const uint8_t *text;
    size_t text_len = 0;

    memset(&info, 0, sizeof(info));
    CHECK(ogs2_engine_save_info_parse(file, len, &info) == 1);
    CHECK(info.chapter == 7 && info.year == 2026 && info.month == 12 &&
          info.day == 30 && info.hour == 9 && info.minute == 51);

    CHECK(ogs2_engine_load(e, file, len) == OGS2_OK);
    CHECK(strcmp(ogs2_engine_script_name(e), "TMAIN") == 0);
    /* backlog 末条作当前 MSG 等待 */
    CHECK(ogs2_engine_msg_active(e));
    text = ogs2_engine_msg_text(e, &text_len);
    CHECK(text && text_len == 6 && memcmp(text, "SECOND", 6) == 0);
    /* backlog 两条都在（最新条 SECOND） */
    {
        const uint8_t *bt;
        size_t bl2;
        ogs2_engine_wheel(e, -1, 400, 300); /* 激活回想 */
        CHECK(ogs2_engine_backlog_active(e));
        CHECK(ogs2_engine_backlog_entry(e, 1, &bt, &bl2));
        CHECK(bl2 == 5 && memcmp(bt, "FIRST", 5) == 0); /* 上旧下新 */
        CHECK(ogs2_engine_backlog_entry(e, 2, &bt, &bl2));
        CHECK(bl2 == 6 && memcmp(bt, "SECOND", 6) == 0);
        ogs2_engine_cancel(e, 400, 300);
        CHECK(!ogs2_engine_backlog_active(e));
    }

    /* 回写断言 V/S/帧/音频登记/章节 */
    CHECK(ogs2_engine_save(e, NULL, 0, &need) == OGS2_OK);
    buf = (uint8_t *)malloc(need);
    CHECK(ogs2_engine_save(e, buf, need, &written) == OGS2_OK);
    st = buf + 900;
    CHECK((int32_t)rd32(st + 0x10) == 7);
    CHECK(rd32(st + 0x94) == 1);
    CHECK(rd32(st + 0x94 + 0x28) == 2 && rd32(st + 0x94 + 0x2C) == 1 &&
          rd32(st + 0x94 + 0x30) == 0);
    CHECK((int32_t)rd32(st + 0x561C) == 1);
    CHECK(memcmp(st + 0x554 + 0x470, "TMAIN", 5) == 0);
    CHECK(memcmp(st + 0x5704, "BGMX", 5) == 0);
    CHECK(rd32(st + 0x5704 + 0x14) == 1);
    CHECK((int32_t)rd32(st + 0x5704 + 0x18) == -300);
    CHECK((int32_t)rd32(st + 0x5704 + 0x1C) == 500);
    CHECK((int32_t)rd32(st + 0x5704 + 0x20) == 44100);
    CHECK(memcmp(st + 0x57A4, "SEX", 4) == 0);
    CHECK(memcmp(st + 0x5934, "VOX", 4) == 0);
    CHECK(rd32(buf + 0x338) == 0);
    /* 头+结构体逐字节一致（标志/日期 16B 除外：读档清 BTN_EN、
       回写当前时间）；backlog 读档压实后段内容与原文件不同 */
    CHECK(rd16(st) == 0 && rd16(st + 2) == 0xFFFF);
    CHECK(memcmp(buf, file, 0x338) == 0 &&
          memcmp(buf + 0x344, file + 0x344, 900 - 0x344) == 0);
    CHECK(memcmp(buf + 900 + 16, file + 900 + 16, 0x5AC4 - 16) == 0);
    CHECK(rd32(st + 0x94 + 4) == 32);            /* 帧字节偏移 */
    CHECK(memcmp(st + 0x94 + 0x480, "FRAMETEXT", 10) == 0);
    CHECK(memcmp(st + 0x5624, "WINSTATE", 9) == 0);
    CHECK(memcmp(st + 0x5154, "BGIMG", 6) == 0); /* 加载失败不丢名 */
    CHECK(rd32(st + 0x5704 + 0x2C) == 13422);
    vs = (uint8_t *)malloc(84000);
    dec_seg(buf + 900 + 0x5AC4, rd32(buf + 0x33C), 0, vs, 84000);
    CHECK((int32_t)rd32(vs + 123 * 4) == -999);
    CHECK(memcmp(vs + 20000 + 3 * 128, "STRVAL", 7) == 0);
    free(vs);
    bl = (uint8_t *)malloc(84804);
    dec_seg(buf + 900 + 0x5AC4 + rd32(buf + 0x33C), rd32(buf + 0x340), 1,
            bl, 84804);
    CHECK(rd32(bl) == 1);                        /* 环=最新槽号 */
    CHECK(memcmp(bl + 4, "FIRST", 6) == 0);
    CHECK(memcmp(bl + 4 + 384, "NAME1", 6) == 0); /* voice32 原样 */
    CHECK(memcmp(bl + 4 + 424, "SECOND", 7) == 0);
    free(bl);
    free(buf);

    /* 点按推进到 WORLD */
    ogs2_engine_tap(e, 400, 300);
    ogs2_engine_update(e, 16);
    CHECK(ogs2_engine_msg_active(e));
    text = ogs2_engine_msg_text(e, &text_len);
    CHECK(text && text_len == 5 && memcmp(text, "WORLD", 5) == 0);

    /* 坏档被拒不崩、状态不破坏 */
    CHECK(ogs2_engine_load(e, file, len - 10) != OGS2_OK);
    {
        uint8_t junk[16] = {0};
        CHECK(ogs2_engine_load(e, junk, sizeof(junk)) == OGS2_ERR_FORMAT);
    }
    CHECK(strcmp(ogs2_engine_script_name(e), "TMAIN") == 0);
    /* 旧版移植误写头偏移（0x338/0x33C）兼容读入 */
    {
        uint32_t vs_len = rd32(file + 0x33C), bl_len = rd32(file + 0x340);
        wr32(file + 0x338, vs_len);
        wr32(file + 0x33C, bl_len);
        wr32(file + 0x340, 0);
        CHECK(ogs2_engine_load(e, file, len) == OGS2_OK);
        CHECK(strcmp(ogs2_engine_script_name(e), "TMAIN") == 0);
        CHECK(ogs2_engine_msg_active(e));
    }
    free(file);
    ogs2_engine_free(e);
    printf("orig_save: data read ok\n");
}

/* ---------- 旧自定格式迁移读取 ---------- */
static ogs2_err host_load(void *user, const uint8_t *name, size_t name_len,
                          const ogs2_scw **out)
{
    (void)user; (void)name; (void)name_len;
    *out = &g_scw;
    return OGS2_OK;
}
static void test_legacy(void)
{
    /* OGS2SYS1: magic + 18 u32 设置 + G[5000] + OGS2SYS2 尾 */
    {
        size_t total = 8 + 18 * 4 + 20000 + 8 + 12 + 32768;
        uint8_t *buf = (uint8_t *)calloc(1, total);
        uint8_t *p = buf;
        ogs2_engine *e = new_engine();
        size_t need = 0, written = 0;
        uint8_t *sys, *plain;
        int i;
        memcpy(p, "OGS2SYS1", 8); p += 8;
        wr32(p, 0); p += 4;          /* encoding */
        wr32(p, 40); p += 4;         /* text_speed */
        wr32(p, 1); p += 4;          /* scale */
        wr32(p, 55); p += 4;         /* volume */
        wr32(p, 200); p += 4;        /* bgm_volume */
        wr32(p, 210); p += 4;
        wr32(p, 220); p += 4;
        wr32(p, 1); p += 4;
        wr32(p, 0); p += 4;          /* se_enabled */
        wr32(p, 1); p += 4;
        wr32(p, 3); p += 4;          /* auto level */
        wr32(p, 1); p += 4;          /* text level */
        wr32(p, 1); p += 4;          /* fullscreen */
        for (i = 0; i < 5; i++) { wr32(p, i != 2); p += 4; }
        wr32(p + 3 * 4, 42);         /* G[3] */
        p += 20000;
        memcpy(p, "OGS2SYS2", 8); p += 8;
        wr32(p, 2); p += 4;          /* title_page */
        wr32(p, 0); p += 4;          /* text_shadow */
        wr32(p, 32768); p += 4;
        CHECK(ogs2_engine_system_load(e, buf, total) == OGS2_OK);
        CHECK(ogs2_engine_settings(e)->volume == 55);
        CHECK(ogs2_engine_settings(e)->se_enabled == 0);
        CHECK(ogs2_engine_settings(e)->switches[2] == 0);
        CHECK(ogs2_engine_settings(e)->text_shadow == 0);
        /* 迁移后回写原版格式，G[3] 与设置映射保留 */
        CHECK(ogs2_engine_system_save(e, NULL, 0, &need) == OGS2_OK);
        sys = (uint8_t *)malloc(need);
        CHECK(ogs2_engine_system_save(e, sys, need, &written) == OGS2_OK);
        CHECK(memcmp(sys, "Yami SAVE", 9) == 0);
        CHECK(sys[0x10 + 5] == 0);   /* switches[2]=0 -> 字节5 */
        CHECK(sys[0x10 + 25] == 0);  /* se_enabled=0 -> 字节25 */
        CHECK((int32_t)rd32(sys + 0x10 + 408) == 2);
        plain = (uint8_t *)malloc(20000);
        dec_seg(sys + 900, need - 900, 1, plain, 20000);
        CHECK((int32_t)rd32(plain + 3 * 4) == 42);
        free(plain);
        free(sys);
        free(buf);
        ogs2_engine_free(e);
    }
    /* OGS2ENG1: magic + 8 u32 + bg/chara/msg 串 + shown/visible
       + vm_len + VM 块（ogs2_vm_save 生成） */
    {
        ogs2_vm_host host;
        ogs2_vm *vm;
        ogs2_vm_event ev;
        size_t vm_size = 0;
        uint8_t *vm_buf, *buf, *p;
        ogs2_engine *e;
        host.user = NULL;
        host.load_script = host_load;
        vm = ogs2_vm_new(&host);
        CHECK(vm != NULL);
        CHECK(ogs2_vm_start(vm, "TMAIN") == OGS2_OK);
        CHECK(ogs2_vm_step(vm, &ev) == OGS2_VM_EVENT); /* MSG HELLO */
        CHECK(ogs2_vm_save(vm, NULL, 0, &vm_size) == OGS2_OK);
        vm_buf = (uint8_t *)malloc(vm_size);
        CHECK(ogs2_vm_save(vm, vm_buf, vm_size, &vm_size) == OGS2_OK);
        buf = (uint8_t *)calloc(1, 8 + 8 * 4 + 4 + 4 + 4 + 5 + 8 + 4 +
                                       vm_size);
        p = buf;
        memcpy(p, "OGS2ENG1", 8); p += 8;
        wr32(p, 0); p += 4;          /* encoding */
        wr32(p, 40); p += 4;
        wr32(p, 1); p += 4;          /* scale */
        wr32(p, 66); p += 4;         /* volume */
        wr32(p, 1); p += 4;          /* waiting_msg */
        wr32(p, 0); p += 4;
        wr32(p, 0); p += 4;
        wr32(p, 0); p += 4;          /* done */
        wr32(p, 0); p += 4;          /* bg "" */
        wr32(p, 0); p += 4;          /* chara "" */
        wr32(p, 5); p += 4;          /* msg */
        memcpy(p, "HELLO", 5); p += 5;
        wr32(p, 5); p += 4;          /* shown */
        wr32(p, 1); p += 4;          /* visible */
        wr32(p, (uint32_t)vm_size); p += 4;
        memcpy(p, vm_buf, vm_size); p += vm_size;
        e = new_engine();
        CHECK(ogs2_engine_load(e, buf, (size_t)(p - buf)) == OGS2_OK);
        CHECK(ogs2_engine_settings(e)->volume == 66);
        CHECK(strcmp(ogs2_engine_script_name(e), "TMAIN") == 0);
        CHECK(ogs2_engine_msg_active(e));
        free(buf);
        free(vm_buf);
        ogs2_vm_free(vm);
        ogs2_engine_free(e);
    }
    printf("orig_save: legacy ok\n");
}

/* ---------- MSRF 格式层 ---------- */
static void test_msrf(void)
{
    const uint8_t bits1[3] = {0xFF, 0x01, 0x80};
    const uint8_t bits2[1] = {0x55};
    ogs2_msrf_entry in[2], out[2];
    uint8_t *buf;
    size_t need = 0, written = 0;
    uint32_t count = 0;
    memset(in, 0, sizeof(in));
    strcpy(in[0].name, "TMAIN");
    in[0].bits = bits1;
    in[0].bits_len = 3;
    strcpy(in[1].name, "OTHER");
    in[1].bits = bits2;
    in[1].bits_len = 1;
    CHECK(ogs2_msrf_encode(in, 2, NULL, 0, &need) == OGS2_OK);
    CHECK(need == 8 + 48 + 4);
    buf = (uint8_t *)malloc(need);
    CHECK(ogs2_msrf_encode(in, 2, buf, need, &written) == OGS2_OK);
    CHECK(rd32(buf) == 2 && rd32(buf + 4) == 8); /* 头第二字恒 8 */
    CHECK(memcmp(buf + 8, "TMAIN", 6) == 0);
    /* 偏移相对 bitset 区首（真实档确证） */
    CHECK(rd32(buf + 8 + 16) == 3 && rd32(buf + 8 + 20) == 0);
    CHECK(rd32(buf + 8 + 24 + 16) == 1 && rd32(buf + 8 + 24 + 20) == 3);
    CHECK(memcmp(buf + 56, bits1, 3) == 0 && buf[59] == 0x55);
    memset(out, 0, sizeof(out));
    CHECK(ogs2_msrf_decode(buf, need, out, 2, &count) == OGS2_OK);
    CHECK(count == 2 && strcmp(out[0].name, "TMAIN") == 0 &&
          out[0].bits_len == 3 && memcmp(out[0].bits, bits1, 3) == 0);
    CHECK(strcmp(out[1].name, "OTHER") == 0 && out[1].bits_len == 1);
    CHECK(ogs2_msrf_decode(buf, need - 1, out, 2, &count) != OGS2_OK);
    CHECK(ogs2_msrf_decode(buf, 4, out, 2, &count) == OGS2_ERR_FORMAT);
    free(buf);
    printf("orig_save: msrf ok\n");
}

int main(void)
{
    build_game();
    test_lzss();
    test_system_write();
    test_system_read();
    test_data_write();
    test_data_read();
    test_legacy();
    test_msrf();
    ogs2_scw_free(&g_scw);
    free(g_scw_bytes);
    free(g_pak);
    if (failures) {
        printf("orig_save_test: %d failures\n", failures);
        return 1;
    }
    printf("orig_save_test: ok\n");
    return 0;
}
