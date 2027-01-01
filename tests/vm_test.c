/* VM 测试：合成脚本验证语义 + 真 SCR.pak 从 MAINLOOP 跑到第一个选择肢。
   只打印 opcode 名与计数，不打印剧本文本。用法：vm_test <SCR.pak> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_pak.h"
#include "ogs2_scw.h"
#include "ogs2_vm.h"

static int fails;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
                   fails++; } \
} while (0)

/* ---------- 合成 SCW 构建（未压缩） ---------- */

typedef struct buf {
    uint8_t data[65536];
    size_t len;
} buf;

static void put32(buf *b, uint32_t v)
{
    b->data[b->len++] = (uint8_t)v;
    b->data[b->len++] = (uint8_t)(v >> 8);
    b->data[b->len++] = (uint8_t)(v >> 16);
    b->data[b->len++] = (uint8_t)(v >> 24);
}

static void put_node(buf *b, int kind, int subkind, int32_t value,
                     uint32_t op)
{
    int i;
    b->data[b->len++] = (uint8_t)kind;
    b->data[b->len++] = (uint8_t)(kind >> 8);
    b->data[b->len++] = (uint8_t)subkind;
    b->data[b->len++] = (uint8_t)(subkind >> 8);
    put32(b, (uint32_t)value);
    put32(b, op);
    for (i = 0; i < 5; i++)
        put32(b, 0);
}

/* 指令体收集：每条 opcode + body */
typedef struct synth {
    uint32_t ops[64];
    buf bodies[64];
    int count;
    const char *strings[16];
    int string_count;
    struct { const char *name; int instr; } labels[16];
    int label_count;
} synth;

static int synth_str(synth *s, const char *str)
{
    s->strings[s->string_count] = str;
    return s->string_count++;
}

static buf *synth_add(synth *s, uint32_t op)
{
    s->ops[s->count] = op;
    s->bodies[s->count].len = 0;
    return &s->bodies[s->count++];
}

/* SET V[idx] = expr（单项或两项） */
static void synth_set(synth *s, int idx, int32_t a, uint32_t op, int32_t b)
{
    buf *body = synth_add(s, 96);
    put32(body, 1);
    put_node(body, 4, 1, idx, 0x1D);
    put32(body, 0x2F);
    if (op == 0) {
        put32(body, 1);
        put_node(body, 1, 1, a, 0x1D);
    } else {
        put32(body, 2);
        put_node(body, 1, 1, a, 0x1D);
        put_node(body, 1, 1, b, op);
    }
}

static ogs2_err synth_build(synth *s, ogs2_scw *scw)
{
    static uint8_t file[131072];
    buf raw;
    size_t code_off, i;
    uint32_t offs[64];
    raw.len = 0;
    /* 指令表占位 */
    for (i = 0; i < (size_t)s->count; i++) {
        offs[i] = 0;
        put32(&raw, 0); put32(&raw, 0); put32(&raw, 0); put32(&raw, 0);
    }
    /* 字符串表占位 */
    for (i = 0; i < (size_t)s->string_count; i++) {
        put32(&raw, 0); put32(&raw, 0); put32(&raw, 0); put32(&raw, 0);
    }
    /* 标签表占位 */
    for (i = 0; i < (size_t)s->label_count; i++) {
        put32(&raw, 0); put32(&raw, 0); put32(&raw, 0); put32(&raw, 0);
    }
    code_off = raw.len;
    for (i = 0; i < (size_t)s->count; i++) {
        offs[i] = (uint32_t)(raw.len - code_off);
        put32(&raw, s->ops[i]);
        put32(&raw, 24 + (uint32_t)s->bodies[i].len);
        put32(&raw, 0); put32(&raw, (uint32_t)i);
        put32(&raw, 0); put32(&raw, 0);
        memcpy(raw.data + raw.len, s->bodies[i].data, s->bodies[i].len);
        raw.len += s->bodies[i].len;
    }
    {
        size_t code_size = raw.len - code_off;
        size_t strings_off = raw.len;
        uint32_t str_offs[16], str_lens[16];
        size_t label_names_off;
        uint32_t label_offs[16];
        for (i = 0; i < (size_t)s->string_count; i++) {
            size_t l = strlen(s->strings[i]) + 1;
            str_offs[i] = (uint32_t)(raw.len - strings_off);
            str_lens[i] = (uint32_t)l;
            memcpy(raw.data + raw.len, s->strings[i], l);
            raw.len += l;
        }
        label_names_off = raw.len;
        for (i = 0; i < (size_t)s->label_count; i++) {
            size_t l = strlen(s->labels[i].name) + 1;
            label_offs[i] = (uint32_t)(raw.len - label_names_off);
            memcpy(raw.data + raw.len, s->labels[i].name, l);
            raw.len += l;
        }
        /* 回填表 */
        for (i = 0; i < (size_t)s->count; i++)
            memcpy(raw.data + i * 16, &offs[i], 4);
        for (i = 0; i < (size_t)s->string_count; i++) {
            uint8_t *e = raw.data + (size_t)s->count * 16 + i * 16;
            memcpy(e, &str_offs[i], 4);
            memcpy(e + 8, &str_lens[i], 4);
        }
        for (i = 0; i < (size_t)s->label_count; i++) {
            uint8_t *e = raw.data +
                ((size_t)s->count + (size_t)s->string_count) * 16 + i * 16;
            uint32_t target = offs[s->labels[i].instr];
            memcpy(e, &label_offs[i], 4);
            memcpy(e + 4, &target, 4);
        }
        memset(file, 0, 0xC8);
        memcpy(file, "SCW for GswSys", 14);
        {
            uint32_t v;
            v = 0x03000003; memcpy(file + 0x10, &v, 4);
            v = 0; memcpy(file + 0x14, &v, 4); /* 未压缩 */
            v = (uint32_t)raw.len; memcpy(file + 0x18, &v, 4);
            memcpy(file + 0x1C, &v, 4);
            v = 0; memcpy(file + 0x20, &v, 4);
            v = 1; memcpy(file + 0x24, &v, 4);
            v = (uint32_t)s->count; memcpy(file + 0x28, &v, 4);
            v = (uint32_t)s->string_count; memcpy(file + 0x2C, &v, 4);
            v = (uint32_t)s->label_count; memcpy(file + 0x30, &v, 4);
            v = (uint32_t)code_size; memcpy(file + 0x34, &v, 4);
            v = (uint32_t)(label_names_off - strings_off);
            memcpy(file + 0x38, &v, 4);
            v = (uint32_t)(raw.len - label_names_off);
            memcpy(file + 0x3C, &v, 4);
        }
        memcpy(file + 0xC8, raw.data, raw.len);
        return ogs2_scw_load(file, 0xC8 + raw.len, scw);
    }
}

static void synth_if_head(buf *body, int self_idx, int target_idx)
{
    put32(body, (uint32_t)self_idx);
    put32(body, 0);
    put32(body, (uint32_t)target_idx);
    put32(body, 0); put32(body, 0); put32(body, 0);
}

static void synth_cond(buf *body, int var_idx, uint32_t cmp, int32_t value)
{
    put32(body, 1); /* 条件数 */
    put32(body, 1);
    put_node(body, 4, 1, var_idx, 0x1D);
    put32(body, 1);
    put_node(body, 1, 1, value, cmp);
    put32(body, 1);
    put32(body, 0);
}

static void synthetic_test(void)
{
    synth s;
    ogs2_scw scw;
    ogs2_vm *vm;
    ogs2_vm_status status;
    uint32_t steps = 0;
    int32_t v = 0;
    buf *body;
    int if_idx, else_idx, endif_idx;

    memset(&s, 0, sizeof(s));
    /* 0: SET V[1] = 2 + 3 (=5)
       1: IF V[1] == 5 -> ELSE 在 4
       2: SET V[2] = 1
       3: GOTO DONE(6) -- 用 ELSE 跳过语义代替：实际 ELSE 头指向 ENDIF
       4: ELSE -> ENDIF 6
       5: SET V[2] = 2
       6: ENDIF
       7: SEL_START
       8: SEL_ITEM "A", @LA, _
       9: SEL_ITEM "B", @LB, V[3]（颜色0）
       10: SEL_END
       11: LA: SET V[4] = 10
       12: GOTO FIN(15)
       13: LB: SET V[4] = 20
       14: GOTO FIN
       15: FIN: END */
    synth_set(&s, 1, 2, 0x1D, 3);
    if_idx = s.count;
    body = synth_add(&s, 152);
    synth_if_head(body, if_idx, 4);
    synth_cond(body, 1, 0x39, 5); /* sub_4094f0: 0x39= ==, 0x38= != */
    synth_set(&s, 2, 1, 0, 0);
    body = synth_add(&s, 140); /* GOTO ENDIF：跳过 ELSE 分支 */
    put32(body, 1);
    put_node(body, 32, 32, synth_str(&s, "ENDIF_L"), 0x1D);
    else_idx = s.count;
    body = synth_add(&s, 153);
    synth_if_head(body, else_idx, 6);
    synth_set(&s, 2, 2, 0, 0);
    endif_idx = s.count;
    synth_add(&s, 155);
    s.labels[s.label_count].name = "ENDIF_L";
    s.labels[s.label_count++].instr = endif_idx;
    synth_add(&s, 146);
    body = synth_add(&s, 148);
    put32(body, 1); put_node(body, 2, 2, synth_str(&s, "A"), 0x1D);
    put32(body, 1); put_node(body, 32, 32, synth_str(&s, "LA"), 0x1D);
    put32(body, 0xFFFFFFFFu);
    body = synth_add(&s, 148);
    put32(body, 1); put_node(body, 2, 2, synth_str(&s, "B"), 0x1D);
    put32(body, 1); put_node(body, 32, 32, synth_str(&s, "LB"), 0x1D);
    put32(body, 1); put_node(body, 4, 1, 3, 0x1D);
    synth_add(&s, 147);
    s.labels[s.label_count].name = "LA";
    s.labels[s.label_count++].instr = s.count;
    synth_set(&s, 4, 10, 0, 0);
    body = synth_add(&s, 140);
    put32(body, 1);
    put_node(body, 32, 32, synth_str(&s, "FIN"), 0x1D);
    s.labels[s.label_count].name = "LB";
    s.labels[s.label_count++].instr = s.count;
    synth_set(&s, 4, 20, 0, 0);
    body = synth_add(&s, 140);
    put32(body, 1);
    put_node(body, 32, 32, synth_str(&s, "FIN"), 0x1D);
    s.labels[s.label_count].name = "FIN";
    s.labels[s.label_count++].instr = s.count;
    synth_add(&s, 2);

    CHECK(synth_build(&s, &scw) == OGS2_OK);
    vm = ogs2_vm_new(NULL);
    CHECK(vm != NULL);
    CHECK(ogs2_vm_start_scw(vm, &scw) == OGS2_OK);
    status = ogs2_vm_run(vm, 1000, NULL, NULL, &steps);
    CHECK(status == OGS2_VM_CHOICE);
    CHECK(ogs2_vm_choice_count(vm) == 2);
    CHECK(ogs2_vm_choice_enabled(vm, 0) == 1);
    CHECK(ogs2_vm_choice_enabled(vm, 1) == 1); /* 第三参是颜色非禁用 */
    CHECK(ogs2_vm_choice_color(vm, 0) == 0xA2A2A2);
    CHECK(ogs2_vm_choice_color(vm, 1) == 0); /* V[3]=0 黑色仍可点 */
    CHECK(ogs2_vm_choose(vm, 0) == OGS2_OK);
    status = ogs2_vm_run(vm, 1000, NULL, NULL, &steps);
    CHECK(status == OGS2_VM_DONE);
    CHECK(ogs2_vm_get_var(vm, 4, 1, &v) == OGS2_OK && v == 5);
    CHECK(ogs2_vm_get_var(vm, 4, 2, &v) == OGS2_OK && v == 1);
    CHECK(ogs2_vm_get_var(vm, 4, 4, &v) == OGS2_OK && v == 10);
    printf("synthetic: ok (steps to choice+end counted)\n");
    ogs2_vm_free(vm);
    ogs2_scw_free(&scw);
}


/* ---------- 表达式/流程对账回归（伪 C FUN_004087a0/408820/4084a0/
   408c80/408ed0/4057a0/4058f0） ---------- */

static void put_node_full(buf *b, int kind, int subkind, int32_t value,
                          uint32_t op, uint32_t z1, uint32_t sub,
                          uint32_t child)
{
    b->data[b->len++] = (uint8_t)kind;
    b->data[b->len++] = (uint8_t)(kind >> 8);
    b->data[b->len++] = (uint8_t)subkind;
    b->data[b->len++] = (uint8_t)(subkind >> 8);
    put32(b, (uint32_t)value);
    put32(b, op);
    put32(b, z1);
    put32(b, 0);
    put32(b, sub);
    put32(b, child);
    put32(b, 0);
}

/* G[V[idx]] 两节点（真 SCR 编码：外 sub=1/child=1，内 sub=2） */
static void put_g_of_v(buf *b, int idx, uint32_t op)
{
    put_node_full(b, 8, 4, 0, op, 0, 1, 1);
    put_node_full(b, 4, 1, idx, 0x1D, 1, 2, 1);
}

static void synth_cond3(buf *body, const int vars[3], const int32_t vals[3],
                        const uint32_t logics[3])
{
    int i;
    put32(body, 3);
    for (i = 0; i < 3; i++) {
        put32(body, 1);
        put_node(body, 4, 1, vars[i], 0x1D);
        put32(body, 1);
        put_node(body, 1, 1, vals[i], 0x39); /* == */
        put32(body, 2); /* dep：多条件恒 2 */
        put32(body, logics[i]);
    }
}

static void expr_flow_test(void)
{
    static synth s;
    ogs2_scw scw;
    ogs2_vm *vm;
    ogs2_vm_status status;
    uint32_t steps = 0;
    int32_t v = 0;
    buf *body;
    int if1, else1, endif1, if2, else2, endif2;
    int if3, elif3, else3, endif3;
    const uint8_t *text;
    size_t text_len;
    static const int cvars[3] = { 1, 2, 3 };
    static const int32_t cvals1[3] = { 43, 0, 999 };
    static const uint32_t clogic1[3] = { 0x47, 0x48, 0 };
    static const int32_t cvals2[3] = { 999, 43, 999 };
    static const uint32_t clogic2[3] = { 0x48, 0x47, 0 };

    memset(&s, 0, sizeof(s));
    synth_set(&s, 15, 7, 0, 0);            /* V[15]=7 */
    body = synth_add(&s, 96);               /* G[V[15]] = 42 */
    put32(body, 2); put_g_of_v(body, 15, 0x1D);
    put32(body, 0x2F);
    put32(body, 1); put_node(body, 1, 1, 42, 0x1D);
    body = synth_add(&s, 96);               /* V[1] = G[V[15]] + 1 = 43 */
    put32(body, 1); put_node(body, 4, 1, 1, 0x1D);
    put32(body, 0x2F);
    put32(body, 3); put_g_of_v(body, 15, 0x1D);
    put_node_full(body, 1, 1, 1, 0x1D, 2, 0, 0);
    body = synth_add(&s, 96);               /* V[2] = (首项 op=*)5 = 0 */
    put32(body, 1); put_node(body, 4, 1, 2, 0x1D);
    put32(body, 0x2F);
    put32(body, 1); put_node(body, 1, 1, 5, 0x1F);
    body = synth_add(&s, 96);               /* V[3] = -5（首项 op=-） */
    put32(body, 1); put_node(body, 4, 1, 3, 0x1D);
    put32(body, 0x2F);
    put32(body, 1); put_node(body, 1, 1, 5, 0x1E);
    body = synth_add(&s, 91);               /* FILL V[4998],1,9 */
    put32(body, 1); put_node(body, 4, 1, 4998, 0x1D);
    put32(body, 1); put_node(body, 1, 1, 1, 0x1D);
    put32(body, 1); put_node(body, 1, 1, 9, 0x1D);
    /* IF (V1==43 && V2==0) || V3==999 -> V[4]=1 else 2 */
    if1 = s.count; body = synth_add(&s, 152);
    synth_if_head(body, if1, 0); synth_cond3(body, cvars, cvals1, clogic1);
    synth_set(&s, 4, 1, 0, 0);
    else1 = s.count; body = synth_add(&s, 153);
    synth_if_head(body, else1, 0);
    synth_set(&s, 4, 2, 0, 0);
    endif1 = s.count; synth_add(&s, 155);
    /* 回填 IF/ELSE 目标（body 头 +8） */
    memcpy(s.bodies[if1].data + 8, &(uint32_t){ (uint32_t)else1 }, 4);
    memcpy(s.bodies[else1].data + 8, &(uint32_t){ (uint32_t)endif1 }, 4);
    /* IF V1==999 || V2... 左结合：((F||T)&&F)=F -> V[5]=2
       （条件变量序 V1,V1,V3 值 999,43,999） */
    {
        static const int vars2[3] = { 1, 1, 3 };
        if2 = s.count; body = synth_add(&s, 152);
        synth_if_head(body, if2, 0);
        synth_cond3(body, vars2, cvals2, clogic2);
    }
    synth_set(&s, 5, 1, 0, 0);
    else2 = s.count; body = synth_add(&s, 153);
    synth_if_head(body, else2, 0);
    synth_set(&s, 5, 2, 0, 0);
    endif2 = s.count; synth_add(&s, 155);
    memcpy(s.bodies[if2].data + 8, &(uint32_t){ (uint32_t)else2 }, 4);
    memcpy(s.bodies[else2].data + 8, &(uint32_t){ (uint32_t)endif2 }, 4);
    /* IF V1==43 -> V[6]=1 ELIF V1==43 -> 2 ELSE -> 3 */
    if3 = s.count; body = synth_add(&s, 152);
    synth_if_head(body, if3, 0); synth_cond(body, 1, 0x39, 43);
    synth_set(&s, 6, 1, 0, 0);
    elif3 = s.count; body = synth_add(&s, 154);
    synth_if_head(body, elif3, 0); synth_cond(body, 1, 0x39, 43);
    synth_set(&s, 6, 2, 0, 0);
    else3 = s.count; body = synth_add(&s, 153);
    synth_if_head(body, else3, 0);
    synth_set(&s, 6, 3, 0, 0);
    endif3 = s.count; synth_add(&s, 155);
    memcpy(s.bodies[if3].data + 8, &(uint32_t){ (uint32_t)elif3 }, 4);
    memcpy(s.bodies[elif3].data + 8, &(uint32_t){ (uint32_t)else3 }, 4);
    memcpy(s.bodies[else3].data + 8, &(uint32_t){ (uint32_t)endif3 }, 4);
    /* S[0]="AB"；S[0]+="CD"（97，右参首节点 op 决定追加/覆盖） */
    body = synth_add(&s, 97);
    put32(body, 1); put_node_full(body, 16, 1, 0, 0x1D, 0, 1, 1);
    put32(body, 1);
    put_node_full(body, 2, 2, synth_str(&s, "AB"), 0x2F, 0, 0, 0);
    body = synth_add(&s, 97);
    put32(body, 1); put_node_full(body, 16, 1, 0, 0x1D, 0, 1, 1);
    put32(body, 1);
    put_node_full(body, 2, 2, synth_str(&s, "CD"), 0x1D, 0, 0, 0);
    /* GOTO_IF S[0]=="ABCD" @SKIP；V[7]=99；SKIP: V[7]=1 */
    body = synth_add(&s, 141);
    put32(body, 1); put_node_full(body, 16, 1, 0, 0x1D, 0, 1, 1);
    put32(body, 1);
    put_node_full(body, 2, 2, synth_str(&s, "ABCD"), 0x39, 0, 0, 0);
    put32(body, 1);
    put_node(body, 32, 32, synth_str(&s, "SKIP"), 0x1D);
    synth_set(&s, 7, 99, 0, 0);
    s.labels[s.label_count].name = "SKIP";
    s.labels[s.label_count++].instr = s.count;
    synth_set(&s, 7, 1, 0, 0);
    /* SEL_ITEM S[0]+"EF" 拼接文本 */
    synth_add(&s, 146);
    body = synth_add(&s, 148);
    put32(body, 2);
    put_node_full(body, 16, 1, 0, 0x1D, 0, 1, 1);
    put_node_full(body, 2, 2, synth_str(&s, "EF"), 0x1D, 1, 0, 0);
    put32(body, 1);
    put_node(body, 32, 32, synth_str(&s, "LA"), 0x1D);
    put32(body, 0xFFFFFFFFu);
    synth_add(&s, 147);
    s.labels[s.label_count].name = "LA";
    s.labels[s.label_count++].instr = s.count;
    synth_add(&s, 2);

    CHECK(synth_build(&s, &scw) == OGS2_OK);
    vm = ogs2_vm_new(NULL);
    CHECK(vm != NULL);
    CHECK(ogs2_vm_start_scw(vm, &scw) == OGS2_OK);
    status = ogs2_vm_run(vm, 1000, NULL, NULL, &steps);
    CHECK(status == OGS2_VM_CHOICE);
    CHECK(ogs2_vm_get_var(vm, 8, 7, &v) == OGS2_OK && v == 42);
    CHECK(ogs2_vm_get_var(vm, 4, 1, &v) == OGS2_OK && v == 43);
    CHECK(ogs2_vm_get_var(vm, 4, 2, &v) == OGS2_OK && v == 0);
    CHECK(ogs2_vm_get_var(vm, 4, 3, &v) == OGS2_OK && v == -5);
    CHECK(ogs2_vm_get_var(vm, 4, 4998, &v) == OGS2_OK && v == 9);
    CHECK(ogs2_vm_get_var(vm, 4, 4, &v) == OGS2_OK && v == 1);
    CHECK(ogs2_vm_get_var(vm, 4, 5, &v) == OGS2_OK && v == 2);
    CHECK(ogs2_vm_get_var(vm, 4, 6, &v) == OGS2_OK && v == 1);
    CHECK(ogs2_vm_get_var(vm, 4, 7, &v) == OGS2_OK && v == 1);
    CHECK(ogs2_vm_choice_text(vm, 0, &text, &text_len) == OGS2_OK &&
          text_len == 6 && memcmp(text, "ABCDEF", 6) == 0);
    CHECK(ogs2_vm_choose(vm, 0) == OGS2_OK);
    status = ogs2_vm_run(vm, 1000, NULL, NULL, &steps);
    CHECK(status == OGS2_VM_DONE);
    printf("expr/flow: ok\n");
    ogs2_vm_free(vm);
    ogs2_scw_free(&scw);
}

/* ---------- 真 SCR.pak ---------- */

typedef struct cache {
    ogs2_pak pak;
    ogs2_scw *scripts;
    char (*names)[33];
    uint32_t count;
} cache;

static ogs2_err cache_load(void *user, const uint8_t *name, size_t name_len,
                           const ogs2_scw **out)
{
    cache *c = (cache *)user;
    uint32_t i;
    for (i = 0; i < c->count; i++) {
        if (strlen(c->names[i]) == name_len &&
            memcmp(c->names[i], name, name_len) == 0) {
            *out = &c->scripts[i];
            return OGS2_OK;
        }
    }
    /* 大小写不敏感再试（资源名无扩展名，精确匹配优先） */
    for (i = 0; i < c->count; i++) {
        size_t j;
        if (strlen(c->names[i]) != name_len)
            continue;
        for (j = 0; j < name_len; j++) {
            char a = c->names[i][j], b = (char)name[j];
            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b)
                break;
        }
        if (j == name_len) {
            *out = &c->scripts[i];
            return OGS2_OK;
        }
    }
    return OGS2_ERR_RANGE;
}


/* ---------- 冷门 opcode A 组（70 未用中新接的 VM 侧） ---------- */
static int cold_events[8];
static int cold_event_count;
static int32_t cold79_ms;
static char cold79_label[64];
static int cold_cb(void *user, ogs2_vm_status status,
                   const ogs2_vm_event *ev)
{
    (void)user;
    if (status == OGS2_VM_EVENT && cold_event_count < 8) {
        cold_events[cold_event_count++] = (int)ev->opcode;
        if (ev->opcode == 79) {
            cold79_ms = ev->arg;
            memcpy(cold79_label, ev->text, ev->text_len);
            cold79_label[ev->text_len] = '\0';
        }
    }
    return 1;
}

static void cold_opcode_test(void)
{
    /* 脚本1：no-op 群 + 80/79 事件 + 11 停机（其后 SET 不执行） */
    {
        static synth s;
        ogs2_scw scw;
        ogs2_vm *vm;
        ogs2_vm_status status;
        uint32_t steps = 0;
        int32_t v = 0;
        buf *body;
        static const uint32_t noops[] = {
            5, 24, 142, 183, 194, 206, 223, 224, 226, 227
        };
        size_t i;
        memset(&s, 0, sizeof(s));
        for (i = 0; i < sizeof(noops) / sizeof(noops[0]); i++)
            synth_add(&s, noops[i]);
        synth_add(&s, 80);
        body = synth_add(&s, 79);
        put32(body, 1); put_node(body, 1, 1, 123, 0x1D);
        put32(body, 1); put_node(body, 32, 32, synth_str(&s, "LB"), 0x1D);
        synth_set(&s, 1, 7, 0, 0);
        synth_add(&s, 11);
        synth_set(&s, 1, 99, 0, 0);
        CHECK(synth_build(&s, &scw) == OGS2_OK);
        vm = ogs2_vm_new(NULL);
        CHECK(vm != NULL);
        CHECK(ogs2_vm_start_scw(vm, &scw) == OGS2_OK);
        cold_event_count = 0;
        status = ogs2_vm_run(vm, 1000, cold_cb, NULL, &steps);
        CHECK(status == OGS2_VM_DONE);
        CHECK(ogs2_vm_get_var(vm, 4, 1, &v) == OGS2_OK && v == 7);
        CHECK(cold_event_count == 2);
        CHECK(cold_events[0] == 80 && cold_events[1] == 79);
        CHECK(cold79_ms == 123);
        CHECK(strcmp(cold79_label, "LB") == 0);
        CHECK(ogs2_vm_unknown_count(vm) == 0);
        for (i = 0; i < sizeof(noops) / sizeof(noops[0]); i++)
            CHECK(ogs2_vm_stub_count(vm, noops[i]) == 0);
        ogs2_vm_free(vm);
        ogs2_scw_free(&scw);
    }
    /* 脚本2：145 type0 默认色 + 149 跳回 SEL_START 重收集两轮 */
    {
        static synth s;
        ogs2_scw scw;
        ogs2_vm *vm;
        ogs2_vm_status status;
        uint32_t steps = 0;
        int32_t v = 0;
        buf *body;
        int round;
        memset(&s, 0, sizeof(s));
        synth_add(&s, 145);
        body = synth_add(&s, 148);
        put32(body, 1); put_node(body, 2, 2, synth_str(&s, "A"), 0x1D);
        put32(body, 1); put_node(body, 32, 32, synth_str(&s, "LA"), 0x1D);
        put32(body, 0xFFFFFFFFu); /* 颜色省略 -> type0 默认 */
        body = synth_add(&s, 148);
        put32(body, 1); put_node(body, 2, 2, synth_str(&s, "B"), 0x1D);
        put32(body, 1); put_node(body, 32, 32, synth_str(&s, "LB"), 0x1D);
        put32(body, 1); put_node(body, 1, 1, 0x112233, 0x1D);
        synth_add(&s, 147);
        s.labels[s.label_count].name = "LA";
        s.labels[s.label_count++].instr = s.count;
        /* SET V[2] = V[2] + 1 */
        body = synth_add(&s, 96);
        put32(body, 1); put_node(body, 4, 1, 2, 0x1D);
        put32(body, 0x2F);
        put32(body, 2);
        put_node(body, 4, 1, 2, 0x1D);
        put_node(body, 1, 1, 1, 0x1D);
        /* GOTO_IF V[2] < 2 -> BACK(149) */
        body = synth_add(&s, 141);
        put32(body, 1); put_node(body, 4, 1, 2, 0x1D);
        put32(body, 1); put_node(body, 1, 1, 2, 0x36);
        put32(body, 1); put_node(body, 32, 32, synth_str(&s, "BACK"), 0x1D);
        body = synth_add(&s, 140);
        put32(body, 1); put_node(body, 32, 32, synth_str(&s, "FIN"), 0x1D);
        s.labels[s.label_count].name = "BACK";
        s.labels[s.label_count++].instr = s.count;
        synth_add(&s, 149);
        s.labels[s.label_count].name = "LB";
        s.labels[s.label_count++].instr = s.count;
        synth_set(&s, 2, 99, 0, 0);
        s.labels[s.label_count].name = "FIN";
        s.labels[s.label_count++].instr = s.count;
        synth_add(&s, 2);
        CHECK(synth_build(&s, &scw) == OGS2_OK);
        vm = ogs2_vm_new(NULL);
        CHECK(vm != NULL);
        CHECK(ogs2_vm_start_scw(vm, &scw) == OGS2_OK);
        cold_event_count = 0;
        for (round = 0; round < 2; round++) {
            status = ogs2_vm_run(vm, 1000, cold_cb, NULL, &steps);
            CHECK(status == OGS2_VM_CHOICE);
            CHECK(ogs2_vm_choice_count(vm) == 2);
            CHECK(ogs2_vm_choice_color(vm, 0) == 0xFAFAFAu);
            CHECK(ogs2_vm_choice_color(vm, 1) == 0x112233u);
            CHECK(ogs2_vm_choose(vm, 0) == OGS2_OK);
        }
        status = ogs2_vm_run(vm, 1000, cold_cb, NULL, &steps);
        CHECK(status == OGS2_VM_DONE);
        CHECK(ogs2_vm_get_var(vm, 4, 2, &v) == OGS2_OK && v == 2);
        CHECK(cold_event_count == 2); /* 两轮各一次 145 事件 */
        CHECK(cold_events[0] == 145 && cold_events[1] == 145);
        CHECK(ogs2_vm_unknown_count(vm) == 0);
        ogs2_vm_free(vm);
        ogs2_scw_free(&scw);
    }
    printf("cold opcode: ok\n");
}

static uint8_t *read_all(const char *path, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    long size;
    uint8_t *buf;
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    buf = (uint8_t *)malloc(size ? (size_t)size : 1);
    if (!buf || (size > 0 && fread(buf, 1, (size_t)size, fp) != (size_t)size)) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)size;
    return buf;
}

int main(int argc, char **argv)
{
    uint8_t *data;
    size_t size = 0;
    cache c;
    uint32_t i;
    ogs2_vm_host host;
    ogs2_vm *vm;
    ogs2_vm_status status;
    uint32_t steps = 0;

    synthetic_test();
    expr_flow_test();
    cold_opcode_test();
    if (argc != 2) {
        fprintf(stderr, "usage: %s <SCR.pak>\n", argv[0]);
        return fails ? 1 : 2;
    }
    data = read_all(argv[1], &size);
    if (!data) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    memset(&c, 0, sizeof(c));
    CHECK(ogs2_pak_open(data, size, &c.pak) == OGS2_OK);
    c.count = c.pak.count;
    c.scripts = (ogs2_scw *)calloc(c.count, sizeof(ogs2_scw));
    c.names = (char (*)[33])calloc(c.count, 33);
    for (i = 0; i < c.count; i++) {
        ogs2_pak_entry entry;
        CHECK(ogs2_pak_entry_at(&c.pak, i, &entry) == OGS2_OK);
        memcpy(c.names[i], entry.name, 33);
        CHECK(ogs2_scw_load(entry.data, entry.size, &c.scripts[i]) ==
              OGS2_OK);
    }
    host.user = &c;
    host.load_script = cache_load;
    vm = ogs2_vm_new(&host);
    CHECK(vm != NULL);
    CHECK(ogs2_vm_start(vm, "MAINLOOP") == OGS2_OK);
    /* 跑到选择肢就选第一个可用项，继续深入，最多 20 次选择 */
    {
        int rounds;
        uint32_t total_steps = 0;
        status = OGS2_VM_OK;
        for (rounds = 0; rounds < 20; rounds++) {
            uint32_t ci;
            status = ogs2_vm_run(vm, 500000, NULL, NULL, &steps);
            total_steps += steps;
            printf("run %d: status=%d steps=%u script=%s choices=%u\n",
                   rounds, (int)status, steps, ogs2_vm_script_name(vm),
                   ogs2_vm_choice_count(vm));
            if (status != OGS2_VM_CHOICE)
                break;
            for (ci = 0; ci < ogs2_vm_choice_count(vm); ci++)
                if (ogs2_vm_choice_enabled(vm, ci))
                    break;
            CHECK(ci < ogs2_vm_choice_count(vm));
            if (ci >= ogs2_vm_choice_count(vm))
                break;
            CHECK(ogs2_vm_choose(vm, ci) == OGS2_OK);
        }
        printf("total steps=%u final status=%d\n", total_steps, (int)status);
    }
    if (status == OGS2_VM_ERROR)
        printf("vm error: %s\n", ogs2_err_str(ogs2_vm_last_error(vm)));
    CHECK(status == OGS2_VM_CHOICE || status == OGS2_VM_DONE);
    {
        uint32_t op;
        unsigned long exec_total = 0, stub_total = 0;
        for (op = 0; op < 1024; op++) {
            uint32_t e = ogs2_vm_exec_count(vm, op);
            uint32_t st = ogs2_vm_stub_count(vm, op);
            if (e) {
                const char *name = ogs2_opcode_name(op);
                printf("  %-10s exec=%u stub=%u\n",
                       name ? name : "?", e, st);
                exec_total += e;
                stub_total += st;
            }
        }
        printf("exec total=%lu stub total=%lu\n", exec_total, stub_total);
    }
    ogs2_vm_free(vm);
    for (i = 0; i < c.count; i++)
        ogs2_scw_free(&c.scripts[i]);
    free(c.scripts);
    free(c.names);
    ogs2_pak_close(&c.pak);
    free(data);
    printf("vm_test: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
