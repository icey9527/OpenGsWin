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
            free(data);
        }
    }
    if (fails)
        printf("gswin5_test: %d FAIL\n", fails);
    else
        printf("gswin5_test OK\n");
    return fails != 0;
}
