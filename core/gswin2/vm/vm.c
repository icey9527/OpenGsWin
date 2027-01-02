#include "ogs2_vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_endian.h"

/* 参数体格式（scw.py 与普查验证）：
   通用参数 = u32 节点数（0xFFFFFFFF/0 表示缺省）+ 节点数组，每节点 32 字节：
   kind u16、subkind u16、value i32、op u32、其余 5 个 u32（z1/保留/sub/z3/保留）。
   kind: 1=整数、2=字符串、4=V 变量、8=G 变量、16=S 字符串变量、32=标签。
   变量 subkind: 1=下标为 value，4/8/16=下标为紧随其后的子表达式（sub 个节点）。
   表达式是扁平项序列，从左到右求值；首项 op 为 0x1E 表示取负，
   条件右值首项 op 为比较运算符，其余项 op 为与前项之间的二元运算符。 */

#define OGS2_VM_VAR_COUNT 5000
#define OGS2_VM_STR_COUNT 500 /* 原版 500 槽 x 128B */
#define OGS2_VM_STR_MAX 128
#define OGS2_VM_FRAMES 16 /* 原版调用栈上限15+当前帧 */
#define OGS2_VM_IFS 127
#define OGS2_VM_CHOICES 6 /* 原版上限6项 */
#define OGS2_VM_OPCODE_SLOTS 1024
#define OGS2_VM_NAME_MAX 64

typedef struct ogs2_node {
    uint16_t kind;
    uint16_t subkind;
    int32_t value;
    uint32_t op;
    uint32_t z1;    /* +12 项序号（字符串首项=0 覆盖，FUN_00408e60） */
    uint32_t sub;   /* +20 跨度/引用标志（=1 时 4084a0 返回下标本身） */
    uint32_t child; /* +24 下标子项数（408820/4084a0/408c80 循环次数） */
} ogs2_node;

typedef struct ogs2_if_frame {
    uint32_t depth;
    int taken;
} ogs2_if_frame;

typedef struct ogs2_frame {
    const ogs2_scw *scw;
    char name[OGS2_VM_NAME_MAX];
    uint32_t ip; /* 下一条指令下标 */
    /* 每脚本上下文独立（原版1216B上下文）：IF栈/GOSUB单槽 */
    ogs2_if_frame ifs[OGS2_VM_IFS];
    uint32_t if_count;
    uint32_t gosub_ip;
    int gosub_valid;
    /* SEL_START(145/146) 记录点：149 跳回此处重收集（原版全局
       this+0x11fc 指令索引 + e4c+4 type；移植按帧存，避免跨
       脚本 CALL 后 149 跳到异脚本同索引的原版全局 bug）。 */
    uint32_t sel_ip;
    int sel_type; /* 145=0 默认色 0xfafafa，146=1 默认色 0xa2a2a2 */
} ogs2_frame;

typedef struct ogs2_choice {
    char label[128]; /* 原版 FUN_004109f0 strncpy 0x80 */
    const uint8_t *text;
    size_t text_len;
    uint32_t color; /* SEL_ITEM 第三参颜色，非启用条件 */
    uint8_t *owned_text; /* 读档恢复时自有副本，平时 NULL（text 指脚本字符串） */
} ogs2_choice;

struct ogs2_vm {
    ogs2_vm_host host;
    ogs2_err last_error;
    int32_t *vars_v;
    int32_t *vars_g;
    uint8_t *str_vars[OGS2_VM_STR_COUNT];
    size_t str_var_lens[OGS2_VM_STR_COUNT];
    ogs2_frame frames[OGS2_VM_FRAMES];
    uint32_t frame_count;
    ogs2_choice choices[OGS2_VM_CHOICES];
    uint32_t choice_count;
    int collecting;
    int pending_choice;
    int done;
    int32_t sys_flag;
    uint32_t rng;
    uint32_t exec_counts[OGS2_VM_OPCODE_SLOTS];
    uint32_t stub_counts[OGS2_VM_OPCODE_SLOTS];
    uint32_t unknown_count;
    uint32_t name_lookup_miss;
    uint32_t script_gen; /* 装载代次，见 ogs2_vm_script_gen */
};

static ogs2_err vm_fail(ogs2_vm *vm, ogs2_err err)
{
    vm->last_error = err;
    return err;
}

static ogs2_frame *vm_top(ogs2_vm *vm)
{
    return vm->frame_count ? &vm->frames[vm->frame_count - 1] : NULL;
}

static void clear_choices(ogs2_vm *vm)
{
    uint32_t i;
    /* 全槽清：SEL_ITEM 中途失败时 choice_count 未增，槽内
       owned_text 仍须释放，否则泄漏/二次收集时悬空。 */
    for (i = 0; i < OGS2_VM_CHOICES; i++) {
        free(vm->choices[i].owned_text);
        vm->choices[i].owned_text = NULL;
        vm->choices[i].text = NULL;
        vm->choices[i].text_len = 0;
    }
    vm->choice_count = 0;
}

/* ---------- 参数游标 ---------- */

typedef struct ogs2_cursor {
    const uint8_t *p;
    size_t left;
} ogs2_cursor;

static ogs2_err cur_u32(ogs2_cursor *cur, uint32_t *out)
{
    if (cur->left < 4)
        return OGS2_ERR_TRUNCATED;
    *out = ogs2_rd32(cur->p);
    cur->p += 4;
    cur->left -= 4;
    return OGS2_OK;
}

/* 读一个通用参数。缺省（0xFFFFFFFF/0）时 *count=0、*nodes=NULL。 */
static ogs2_err cur_arg(ogs2_cursor *cur, const uint8_t **nodes,
                        uint32_t *count)
{
    uint32_t n;
    ogs2_err err = cur_u32(cur, &n);
    if (err != OGS2_OK)
        return err;
    if (n == 0 || n == 0xFFFFFFFFu) {
        *nodes = NULL;
        *count = 0;
        return OGS2_OK;
    }
    if ((size_t)n > cur->left / 32)
        return OGS2_ERR_TRUNCATED;
    *nodes = cur->p;
    *count = n;
    cur->p += (size_t)n * 32;
    cur->left -= (size_t)n * 32;
    return OGS2_OK;
}

static void node_at(const uint8_t *nodes, uint32_t i, ogs2_node *node)
{
    const uint8_t *p = nodes + (size_t)i * 32;
    node->kind = ogs2_rd16(p);
    node->subkind = ogs2_rd16(p + 2);
    node->value = (int32_t)ogs2_rd32(p + 4);
    node->op = ogs2_rd32(p + 8);
    node->z1 = ogs2_rd32(p + 12);
    node->sub = ogs2_rd32(p + 20);
    node->child = ogs2_rd32(p + 24);
}

/* ---------- 变量 ---------- */

static int32_t *var_array(ogs2_vm *vm, int kind)
{
    if (kind == 4)
        return vm->vars_v;
    if (kind == 8)
        return vm->vars_g;
    return NULL;
}

static ogs2_err var_get(ogs2_vm *vm, int kind, int32_t index, int32_t *out)
{
    int32_t *arr = var_array(vm, kind);
    if (!arr)
        return OGS2_ERR_FORMAT;
    if (index < 0 || index >= OGS2_VM_VAR_COUNT) {
        *out = 0; /* 原版读不查界；移植降级 0 不停机 */
        return OGS2_OK;
    }
    *out = arr[index];
    return OGS2_OK;
}

static ogs2_err var_set(ogs2_vm *vm, int kind, int32_t index, int32_t value)
{
    int32_t *arr = var_array(vm, kind);
    if (!arr)
        return OGS2_ERR_FORMAT;
    if (index < 0 || index >= OGS2_VM_VAR_COUNT)
        return OGS2_ERR_RANGE;
    arr[index] = value;
    return OGS2_OK;
}

static ogs2_err str_var_set(ogs2_vm *vm, int32_t index,
                            const uint8_t *ptr, size_t len)
{
    uint8_t *copy;
    if (index < 0 || index >= OGS2_VM_STR_COUNT)
        return OGS2_ERR_RANGE;
    if (len > OGS2_VM_STR_MAX)
        return OGS2_ERR_RANGE;
    copy = (uint8_t *)malloc(len ? len : 1);
    if (!copy)
        return OGS2_ERR_NOMEM;
    memcpy(copy, ptr, len);
    free(vm->str_vars[index]);
    vm->str_vars[index] = copy;
    vm->str_var_lens[index] = len;
    return OGS2_OK;
}

/* ---------- 表达式求值 ----------
   对照伪 C：FUN_004087a0 整数表（累加器初值 0，逐项
   FUN_00408820 以该项 op 并入累加器）、FUN_00408a50 二元运算、
   FUN_004084a0 左值/下标解析、FUN_00408c00/408c80/408e60 字符串表、
   FUN_004094f0 比较、FUN_00408ed0/4091a0 条件链布尔栈
   （FUN_004095e0 压栈、FUN_00409660 并入、FUN_00409770 归约）。
   变量下标：节点 +24 为下标子项数，逐子项累加——子项描述先看
   变量节点自身的 subkind/value，其后描述节点与子项节点交错推进
   （原版指针推进方式照抄）；subkind=1 加字面量、0x20 按名查表
   （命名表未实现，查不到计 miss 并按 0 并入，原版返回失败）、
   其余递归求子项。真 SCR 普查：子项数恒 1，嵌套仅 G[V[n]] 10 处。 */

static ogs2_err eval_int(ogs2_vm *vm, const ogs2_scw *scw,
                         const uint8_t *nodes, uint32_t count,
                         int32_t *out);
static ogs2_err eval_term(ogs2_vm *vm, const ogs2_scw *scw,
                          const uint8_t *nodes, uint32_t count,
                          uint32_t *pos, int32_t *out);
static ogs2_err resolve_ref(ogs2_vm *vm, const ogs2_scw *scw,
                            const uint8_t *nodes, uint32_t count,
                            uint32_t *pos, int32_t *out);

static ogs2_err apply_binop(uint32_t op, int32_t lhs, int32_t rhs,
                            int32_t *out)
{
    uint32_t a = (uint32_t)lhs, b = (uint32_t)rhs;
    switch (op) {
    case 0x1d: *out = (int32_t)(a + b); return OGS2_OK;
    case 0x1e: *out = (int32_t)(a - b); return OGS2_OK;
    case 0x1f: *out = (int32_t)(a * b); return OGS2_OK;
    /* 原版除零/INT_MIN/-1 直接崩；移植降级不崩 */
    case 0x20:
        *out = rhs == 0 ? 0
             : (lhs == INT32_MIN && rhs == -1) ? INT32_MIN : lhs / rhs;
        return OGS2_OK;
    case 0x21: *out = (int32_t)(a | b); return OGS2_OK;
    case 0x22: *out = (int32_t)(a & b); return OGS2_OK;
    case 0x23: *out = (int32_t)(a ^ b); return OGS2_OK;
    case 0x33:
        *out = rhs == 0 ? 0
             : (lhs == INT32_MIN && rhs == -1) ? 0 : lhs % rhs;
        return OGS2_OK;
    case 0x3c: *out = lhs >> (rhs & 31); return OGS2_OK;
    case 0x3d: *out = (int32_t)(a << (rhs & 31)); return OGS2_OK;
    case 0x2f: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x38: case 0x39: case 0x3e: case 0x3f: case 0x40:
    case 0x41: case 0x42: case 0x43: case 0x44: case 0x45:
    case 0x46:
        *out = rhs; return OGS2_OK;
    default:
        *out = lhs; return OGS2_OK; /* 未知 op 原版 408a50 返回 0 不改累加器 */
    }
}

/* 变量下标子项循环（408820/4084a0/408c80 共用骨架）。
   nodes[*pos] 为变量节点，调用前 *pos 已越过它；返回下标，
   *pos 推进到子项节点之后。mode_ref=1 时子项递归走 resolve_ref
   （4084a0/408c80），否则走 eval_term（408820）。 */
static ogs2_err var_index(ogs2_vm *vm, const ogs2_scw *scw,
                          const uint8_t *nodes, uint32_t count,
                          uint32_t *pos, const ogs2_node *var_node,
                          int mode_ref, int32_t *out)
{
    uint32_t child = var_node->child;
    uint32_t desc = *pos - 1; /* 描述节点游标，始于变量节点自身 */
    int32_t index = 0;
    uint32_t i;
    if (child == 0) {
        /* 真数据 child>=1；合成脚本旧节点全零时按字面量下标兼容 */
        *out = var_node->subkind == 1 ? var_node->value : 0;
        return OGS2_OK;
    }
    if (child > 64)
        return OGS2_ERR_FORMAT;
    for (i = 0; i < child; i++) {
        ogs2_node d;
        if (desc >= count)
            return OGS2_ERR_FORMAT;
        node_at(nodes, desc, &d);
        if (d.subkind == 1) {
            index = (int32_t)((uint32_t)index + (uint32_t)d.value);
            desc++;
            if (i > 0)
                (*pos)++;
        } else if (d.subkind == 0x20) {
            int32_t named = 0; /* 命名表未实现：miss 按 0（原版失败） */
            vm->name_lookup_miss++;
            apply_binop(d.op, index, named, &index);
            desc++;
            if (i > 0)
                (*pos)++;
        } else {
            ogs2_node sub_node;
            int32_t term = 0;
            ogs2_err err;
            if (*pos >= count)
                return OGS2_ERR_FORMAT;
            node_at(nodes, *pos, &sub_node);
            if (mode_ref)
                err = resolve_ref(vm, scw, nodes, count, pos, &term);
            else
                err = eval_term(vm, scw, nodes, count, pos, &term);
            if (err != OGS2_OK)
                return err;
            apply_binop(sub_node.op, index, term, &index);
        }
    }
    *out = index;
    return OGS2_OK;
}

/* FUN_00408820 单项：字面量 / V/G 变量（解引用）/ 按名查表。
   返回项值；并入累加器的 op 由调用方按本项节点 op 处理。 */
static ogs2_err eval_term(ogs2_vm *vm, const ogs2_scw *scw,
                          const uint8_t *nodes, uint32_t count,
                          uint32_t *pos, int32_t *out)
{
    ogs2_node node;
    if (*pos >= count)
        return OGS2_ERR_FORMAT;
    node_at(nodes, *pos, &node);
    (*pos)++;
    switch (node.kind) {
    case 1:
        *out = node.value;
        return OGS2_OK;
    case 4:
    case 8: {
        int32_t index;
        ogs2_err err = var_index(vm, scw, nodes, count, pos, &node, 0,
                                 &index);
        if (err != OGS2_OK)
            return err;
        return var_get(vm, node.kind, index, out);
    }
    case 32: /* 按名查 int 表，命名表未实现：miss 按 0（原版失败） */
        vm->name_lookup_miss++;
        *out = 0;
        return OGS2_OK;
    default:
        return OGS2_ERR_FORMAT;
    }
}

/* FUN_004084a0：左值/引用解析。V/G 节点 sub(+20)=1 时返回下标本身，
   否则返回变量值；S 节点仅 sub=1 时返回下标；kind1 返回
   apply(累加器入参=0, 值, op)；kind32 仅 sub=1 时按名查表。 */
static ogs2_err resolve_ref(ogs2_vm *vm, const ogs2_scw *scw,
                            const uint8_t *nodes, uint32_t count,
                            uint32_t *pos, int32_t *out)
{
    ogs2_node node;
    if (*pos >= count)
        return OGS2_ERR_FORMAT;
    node_at(nodes, *pos, &node);
    (*pos)++;
    switch (node.kind) {
    case 1:
        return apply_binop(node.op, 0, node.value, out);
    case 4:
    case 8: {
        int32_t index;
        ogs2_err err = var_index(vm, scw, nodes, count, pos, &node, 1,
                                 &index);
        if (err != OGS2_OK)
            return err;
        if (node.sub == 1 || node.child == 0) {
            *out = index;
            return OGS2_OK;
        }
        return var_get(vm, node.kind, index, out);
    }
    case 16:
        if (node.sub != 1 && node.child != 0)
            return OGS2_ERR_FORMAT;
        return var_index(vm, scw, nodes, count, pos, &node, 1, out);
    case 32:
        if (node.sub != 1 && node.child != 0)
            return OGS2_ERR_FORMAT;
        vm->name_lookup_miss++;
        return apply_binop(node.op, 0, 0, out);
    default:
        return OGS2_ERR_FORMAT;
    }
}

/* FUN_004087a0：累加器初值 0，逐项以该项 op 并入（首项 op 同样
   生效：0x1e 取负、0x1f/0x20/0x22 等得 0、赋值/比较类取项值）。 */
static ogs2_err eval_int(ogs2_vm *vm, const ogs2_scw *scw,
                         const uint8_t *nodes, uint32_t count, int32_t *out)
{
    uint32_t pos = 0;
    int32_t acc = 0;
    if (!nodes || count == 0)
        return OGS2_ERR_FORMAT;
    while (pos < count) {
        ogs2_node node;
        int32_t term;
        ogs2_err err;
        node_at(nodes, pos, &node);
        err = eval_term(vm, scw, nodes, count, &pos, &term);
        if (err != OGS2_OK)
            return err;
        apply_binop(node.op, acc, term, &acc);
    }
    *out = acc;
    return OGS2_OK;
}

/* 字符串表达式（408c00/408c80/408e60）：字面量 / S 变量（下标可
   嵌套）/ 按名引用（命名表未实现，退化为字面字符串本身，与
   标签名用法一致）。拼接规则：项序号 z1=0 覆盖；其后 op
   0x1d/0x3e 追加、0x2f 覆盖、其余原版 408e60 返回 0 且调用方
   忽略——该项不并入。缓冲上限 512（原版 strncpy/strncat 0x200）。 */
static ogs2_err eval_str(ogs2_vm *vm, const ogs2_scw *scw,
                         const uint8_t *nodes, uint32_t count,
                         uint8_t *buf, size_t cap, size_t *out_len)
{
    uint32_t pos = 0;
    size_t len = 0;
    if (!nodes || count == 0)
        return OGS2_ERR_FORMAT;
    while (pos < count) {
        ogs2_node node;
        const uint8_t *ptr;
        size_t plen;
        int overwrite;
        node_at(nodes, pos, &node);
        pos++;
        if (node.kind == 2 || node.kind == 32) {
            ogs2_err err;
            if (node.value < 0)
                return OGS2_ERR_RANGE;
            err = ogs2_scw_string_at(scw, (uint32_t)node.value, &ptr, &plen);
            if (err != OGS2_OK)
                return err;
        } else if (node.kind == 16) {
            int32_t index;
            ogs2_err err = var_index(vm, scw, nodes, count, &pos, &node, 1,
                                     &index);
            if (err != OGS2_OK)
                return err;
            if (index < 0 || index >= OGS2_VM_STR_COUNT)
                return OGS2_ERR_RANGE;
            ptr = vm->str_vars[index];
            plen = vm->str_var_lens[index];
            if (!ptr) {
                ptr = (const uint8_t *)"";
                plen = 0;
            }
        } else {
            return OGS2_ERR_FORMAT;
        }
        /* 原版 408e60 strncpy/strncat：项在首个 NUL 处截断，
           S 变量/字面量内嵌 NUL 之后字节不并入。 */
        {
            size_t k = 0;
            while (k < plen && ptr[k] != 0)
                k++;
            plen = k;
        }
        if (node.z1 == 0 || node.op == 0x2F)
            overwrite = 1;
        else if (node.op == 0x1D || node.op == 0x3E)
            overwrite = 0;
        else
            continue; /* 原版不并入该项 */
        if (overwrite)
            len = 0;
        if (plen > cap - len)
            plen = cap - len; /* 原版截断到 512 */
        memcpy(buf + len, ptr, plen);
        len += plen;
    }
    *out_len = len;
    return OGS2_OK;
}

/* 条件单项比较（408ed0/405a00）：左参须 V/G/S 变量，经 4084a0
   解析下标后取值；右参整数表达式或字符串表达式；比较符取右参
   首节点 op（sub_4094f0：34> 35>= 36< 37<= 38!= 39==，
   字符串只认 ==/!=，其余恒假）。 */
static ogs2_err eval_cmp(ogs2_vm *vm, const ogs2_scw *scw,
                         const uint8_t *lnodes, uint32_t lcount,
                         const uint8_t *rnodes, uint32_t rcount, int *out)
{
    ogs2_node lfirst, rfirst;
    uint32_t cmp, pos = 0;
    int32_t index;
    ogs2_err err;
    if (!lnodes || !rnodes || lcount == 0 || rcount == 0)
        return OGS2_ERR_FORMAT;
    node_at(lnodes, 0, &lfirst);
    node_at(rnodes, 0, &rfirst);
    cmp = rfirst.op;
    if (lfirst.kind != 4 && lfirst.kind != 8 && lfirst.kind != 16)
        return OGS2_ERR_FORMAT;
    err = resolve_ref(vm, scw, lnodes, lcount, &pos, &index);
    if (err != OGS2_OK)
        return err;
    if (lfirst.kind == 16) {
        uint8_t rbuf[512];
        size_t rlen = 0, llen, min_len;
        const uint8_t *lptr;
        int c;
        if (index < 0 || index >= OGS2_VM_STR_COUNT)
            return OGS2_ERR_RANGE;
        err = eval_str(vm, scw, rnodes, rcount, rbuf, sizeof(rbuf), &rlen);
        if (err != OGS2_OK)
            return err;
        lptr = vm->str_vars[index] ? vm->str_vars[index]
                                   : (const uint8_t *)"";
        llen = vm->str_var_lens[index];
        /* 原版 strncmp(S, buf, 0x80)：逐字节比，遇 NUL 或
           128 字节停；内嵌 NUL 后差异不算，S 槽外不读。 */
        c = 0;
        for (min_len = 0; min_len < 128; min_len++) {
            uint8_t a = min_len < llen ? lptr[min_len] : 0;
            uint8_t b = min_len < rlen ? rbuf[min_len] : 0;
            if (a != b) { c = a < b ? -1 : 1; break; }
            if (a == 0)
                break;
        }
        *out = cmp == 0x39 ? c == 0 : cmp == 0x38 ? c != 0 : 0;
        return OGS2_OK;
    }
    {
        int32_t lhs, rhs;
        if (index < 0 || index >= OGS2_VM_VAR_COUNT)
            return OGS2_ERR_RANGE;
        err = var_get(vm, lfirst.kind, index, &lhs);
        if (err != OGS2_OK)
            return err;
        err = eval_int(vm, scw, rnodes, rcount, &rhs);
        if (err != OGS2_OK)
            return err;
        switch (cmp) {
        case 0x34: *out = lhs > rhs; break;
        case 0x35: *out = lhs >= rhs; break;
        case 0x36: *out = lhs < rhs; break;
        case 0x37: *out = lhs <= rhs; break;
        case 0x38: *out = lhs != rhs; break;
        case 0x39: *out = lhs == rhs; break;
        default:   *out = 0; break;
        }
        return OGS2_OK;
    }
}

/* 条件链布尔栈（FUN_004095e0/409660/409770 照抄）：栈元素位
   2=真、4=假、8=后接 &&、0x10=后接 ||。dep 变化时压 0/归约，
   每条件以其后 logic 位并入栈顶，末尾全部归约，result 位2 为真。
   真 SCR：单条件 dep=1、多条件 dep 恒 2、logic 仅 &&/||。 */
typedef struct cond_stack {
    uint32_t vals[64];
    int count;
    uint32_t result;
} cond_stack;

static void cond_merge(cond_stack *st, uint32_t x)
{
    uint32_t *top, u;
    if (st->count <= 0)
        return;
    top = &st->vals[st->count - 1];
    *top |= x & 6;
    if ((x & 2) == 0 && (x & 4) == 0) {
        *top = x;
    } else {
        u = *top;
        if ((u & 8) == 0) {
            if ((u & 0x10) == 0) {
                *top = x;
            } else {
                if ((x & 2) != 0 || (u & 2) != 0)
                    *top = (u & ~4u) | 2;
                if (x & 4) {
                    u = *top;
                    if (u & 4)
                        *top = (u & ~2u) | 4;
                }
                *top &= ~0x10u;
            }
        } else {
            if ((x & 4) != 0 || (u & 4) != 0)
                *top = (u & ~2u) | 4;
            if (x & 2) {
                u = *top;
                if (u & 2)
                    *top = (u & ~4u) | 2;
            }
            *top &= ~8u;
        }
    }
    *top |= x & 0x18;
}

static void cond_pop(cond_stack *st)
{
    uint32_t u4 = 0, u5 = 4, u6;
    int n;
    if (st->count <= 0)
        return;
    u6 = st->vals[st->count - 1];
    if ((u6 & 8) || (u6 & 0x10)) {
        if (u6 & 8) {
            if (!(u6 & 4)) {
                if (u6 & 2)
                    u5 = 2;
            } else {
                u5 = 4;
            }
            u4 = 8;
            st->vals[st->count - 1] = u6 & ~6u;
            st->vals[st->count - 1] &= ~8u;
        }
        u6 = u5;
        u5 = st->vals[st->count - 1];
        if (u5 & 0x10) {
            if (!(u5 & 2)) {
                if (u5 & 4)
                    u6 = 4;
            } else {
                u6 = 2;
            }
            u4 = 0x10;
            st->vals[st->count - 1] = u5 & ~6u;
            st->vals[st->count - 1] &= ~0x10u;
        }
    }
    n = st->count;
    st->count--;
    if (st->count == 0)
        st->result = u6;
    if (n - 2 >= 0) {
        if ((st->vals[st->count - 1] & 0x18) == 0)
            st->vals[st->count - 1] |= u4;
        st->vals[st->count - 1] |= u6;
    }
}

/* IF/ELIF 条件体：24B 头 + u32 条件数 + 每条件（左参、右参、
   dep u32、logic u32）。dep/logic 处理照 FUN_00408ed0。 */
static ogs2_err eval_conds(ogs2_vm *vm, const ogs2_scw *scw,
                           const uint8_t *body, size_t body_len, int *out)
{
    ogs2_cursor cur;
    uint32_t ncond, i, cur_dep = 0;
    cond_stack st;
    if (body_len < 24)
        return OGS2_ERR_TRUNCATED;
    cur.p = body + 24;
    cur.left = body_len - 24;
    if (cur_u32(&cur, &ncond) != OGS2_OK)
        return OGS2_ERR_TRUNCATED;
    if (ncond == 0) /* 原版无条件数上限，body 解析自然有界 */
        return OGS2_ERR_FORMAT;
    memset(&st, 0, sizeof(st));
    for (i = 0; i < ncond; i++) {
        const uint8_t *lnodes, *rnodes;
        uint32_t lcount, rcount, dep, logic, bits;
        int value;
        ogs2_err err = cur_arg(&cur, &lnodes, &lcount);
        if (err != OGS2_OK)
            return err;
        err = cur_arg(&cur, &rnodes, &rcount);
        if (err != OGS2_OK)
            return err;
        if (cur_u32(&cur, &dep) != OGS2_OK ||
            cur_u32(&cur, &logic) != OGS2_OK)
            return OGS2_ERR_TRUNCATED;
        err = eval_cmp(vm, scw, lnodes, lcount, rnodes, rcount, &value);
        if (err != OGS2_OK)
            return err;
        if (cur_dep < dep) {
            if (cur_dep < dep - cur_dep) {
                uint32_t pushes = (dep - cur_dep) - cur_dep, k;
                for (k = 0; k < pushes; k++) {
                    if (st.count >= 64)
                        return OGS2_ERR_RANGE;
                    st.vals[st.count++] = 0;
                }
            }
            cur_dep = dep;
        } else if (dep < cur_dep) {
            uint32_t pops = cur_dep - dep, k;
            for (k = 0; k < pops; k++)
                cond_pop(&st);
            cur_dep = dep;
        }
        bits = logic == 0x47 ? 8 : logic == 0x48 ? 0x10 : 0;
        cond_merge(&st, bits | (value ? 2u : 4u));
    }
    if (cur.left != 0)
        return OGS2_ERR_FORMAT;
    while (st.count > 0)
        cond_pop(&st);
    *out = (st.result & 2) != 0;
    return OGS2_OK;
}

/* ---------- 跳转与脚本栈 ---------- */

static ogs2_err jump_label(ogs2_vm *vm, const uint8_t *name, size_t name_len)
{
    ogs2_frame *frame = vm_top(vm);
    uint32_t i;
    if (!frame)
        return OGS2_ERR_INVAL;
    for (i = 0; i < frame->scw->label_count; i++) {
        const uint8_t *lname;
        size_t llen;
        uint32_t instr_off, j;
        if (ogs2_scw_label_at(frame->scw, i, &lname, &llen, &instr_off) !=
            OGS2_OK)
            continue;
        if (llen != name_len || memcmp(lname, name, name_len) != 0)
            continue;
        for (j = 0; j < frame->scw->instr_count; j++) {
            ogs2_instr instr;
            if (ogs2_scw_instr_at(frame->scw, j, &instr) == OGS2_OK &&
                instr.offset == instr_off) {
                frame->ip = j;
                return OGS2_OK;
            }
        }
        return OGS2_ERR_RANGE;
    }
    return OGS2_ERR_RANGE;
}

static int label_exists(ogs2_vm *vm, const uint8_t *name, size_t name_len)
{
    ogs2_frame *frame = vm_top(vm);
    uint32_t i;
    if (!frame)
        return 0;
    for (i = 0; i < frame->scw->label_count; i++) {
        const uint8_t *lname;
        size_t llen;
        uint32_t instr_off;
        if (ogs2_scw_label_at(frame->scw, i, &lname, &llen,
                              &instr_off) == OGS2_OK &&
            llen == name_len && memcmp(lname, name, name_len) == 0)
            return 1;
    }
    return 0;
}

/* 标签参数：单个 kind=32 节点，字符串即标签名。 */
static ogs2_err arg_label(ogs2_vm *vm, const ogs2_scw *scw,
                          const uint8_t *nodes, uint32_t count,
                          uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!nodes || count == 0)
        return OGS2_ERR_FORMAT;
    return eval_str(vm, scw, nodes, count, buf, cap, out_len);
}

static void frame_set_name(ogs2_frame *frame, const uint8_t *name, size_t len)
{
    if (len >= OGS2_VM_NAME_MAX)
        len = OGS2_VM_NAME_MAX - 1;
    memcpy(frame->name, name, len);
    frame->name[len] = '\0';
}

static ogs2_err load_named(ogs2_vm *vm, const uint8_t *name, size_t name_len,
                           const ogs2_scw **out)
{
    uint8_t norm[16];
    size_t i, n = name_len > 16 ? 16 : name_len;
    if (!vm->host.load_script)
        return OGS2_ERR_INVAL;
    for (i = 0; i < n; i++) {
        uint8_t c = name[i];
        norm[i] = (c >= 'a' && c <= 'z') ? (uint8_t)(c - 'a' + 'A') : c;
    }
    return vm->host.load_script(vm->host.user, norm, n, out);
}

static ogs2_err push_script(ogs2_vm *vm, const ogs2_scw *scw,
                            const uint8_t *name, size_t name_len)
{
    ogs2_frame *frame;
    if (vm->frame_count >= OGS2_VM_FRAMES)
        return OGS2_ERR_RANGE;
    frame = &vm->frames[vm->frame_count++];
    frame->scw = scw;
    frame->ip = 0;
    frame->if_count = 0;
    frame->gosub_ip = 0;
    frame->gosub_valid = 0;
    frame->sel_ip = 0;
    frame->sel_type = 0;
    frame_set_name(frame, name, name_len);
    vm->script_gen++;
    return OGS2_OK;
}

/* ---------- 赋值类 ---------- */

/* 解析左值变量节点，返回 kind 与下标（FUN_004084a0：sub=1 返回
   下标本身，嵌套下标如 G[V[n]] 在此正确解引用内层）。 */
static ogs2_err lhs_var(ogs2_vm *vm, const ogs2_scw *scw,
                        const uint8_t *nodes, uint32_t count,
                        int *kind, int32_t *index)
{
    ogs2_node node;
    uint32_t pos = 0;
    if (!nodes || count == 0)
        return OGS2_ERR_FORMAT;
    node_at(nodes, 0, &node);
    if (node.kind != 4 && node.kind != 8 && node.kind != 16)
        return OGS2_ERR_FORMAT;
    *kind = node.kind;
    return resolve_ref(vm, scw, nodes, count, &pos, index);
}

/* SET(96) 与字符串赋值(97，本游戏未用)：左参 + assign op + 右参。 */
static ogs2_err exec_assign(ogs2_vm *vm, const ogs2_scw *scw, uint32_t opcode,
                            const uint8_t *body, size_t body_len)
{
    ogs2_cursor cur;
    const uint8_t *lnodes, *rnodes;
    uint32_t lcount, rcount, assign_op;
    int kind;
    int32_t index;
    ogs2_err err;
    cur.p = body;
    cur.left = body_len;
    err = cur_arg(&cur, &lnodes, &lcount);
    if (err != OGS2_OK)
        return err;
    assign_op = 0x2F;
    if (opcode == 96) { /* 97 无 assign_op dword，op 取右参首节点 */
        err = cur_u32(&cur, &assign_op);
        if (err != OGS2_OK)
            return err;
    }
    err = cur_arg(&cur, &rnodes, &rcount);
    if (opcode == 97 && rcount > 0) {
        ogs2_node rn; node_at(rnodes, 0, &rn); assign_op = rn.op;
    }
    if (err != OGS2_OK)
        return err;
    if (cur.left != 0)
        return OGS2_ERR_FORMAT;
    if (lcount > 0) {
        ogs2_node ln;
        node_at(lnodes, 0, &ln);
        /* 原版 405470/4058f0：左值 kind 不合直接 return 0，
           dispatch 推进跳过，不停机。 */
        if (opcode == 96 && ln.kind != 4 && ln.kind != 8)
            return OGS2_OK;
        if (opcode == 97 && ln.kind != 16)
            return OGS2_OK;
    }
    err = lhs_var(vm, scw, lnodes, lcount, &kind, &index);
    if (err != OGS2_OK)
        return err;
    if (opcode == 96 && kind == 16)
        return OGS2_OK; /* SET 只认 V/G，字符串走 97 */
    if (kind == 16) {
        uint8_t buf[512];
        size_t len = 0;
        /* sub_4058f0: 0x1d 追加，0x2f/0x3e 覆盖，其他不写（限 128B） */
        if (assign_op != 0x1D && assign_op != 0x2F && assign_op != 0x3E)
            return OGS2_OK;
        err = eval_str(vm, scw, rnodes, rcount, buf, sizeof(buf), &len);
        if (err != OGS2_OK)
            return OGS2_OK; /* 4058f0 求值失败不写，推进跳过 */
        if (assign_op == 0x1D) {
            const uint8_t *old;
            size_t old_len;
            uint8_t joined[OGS2_VM_STR_MAX];
            size_t joined_len;
            if (index < 0 || index >= OGS2_VM_STR_COUNT)
                return OGS2_OK; /* 4058f0 下标越界不写 */
            old = vm->str_vars[index] ? vm->str_vars[index]
                                      : (const uint8_t *)"";
            old_len = vm->str_var_lens[index];
            joined_len = old_len + len;
            if (joined_len > OGS2_VM_STR_MAX)
                joined_len = OGS2_VM_STR_MAX;
            memcpy(joined, old, old_len < joined_len ? old_len : joined_len);
            if (joined_len > old_len)
                memcpy(joined + old_len, buf, joined_len - old_len);
            err = str_var_set(vm, index, joined, joined_len);
            return err == OGS2_ERR_RANGE ? OGS2_OK : err;
        }
        if (len > OGS2_VM_STR_MAX)
            len = OGS2_VM_STR_MAX;
        err = str_var_set(vm, index, buf, len);
        return err == OGS2_ERR_RANGE ? OGS2_OK : err;
    }
    {
        int32_t rhs = 0, cur_val, result;
        /* 405470 不查 4087a0 返回：右值求值失败 local_8=0
           照常赋值（省略右参同理）；下标越界在求值前 return 0
           不写。移植照抄数值语义。 */
        if (index < 0 || index >= OGS2_VM_VAR_COUNT)
            return OGS2_OK;
        (void)eval_int(vm, scw, rnodes, rcount, &rhs);
        if (assign_op == 0x2F)
            return var_set(vm, kind, index, rhs);
        err = var_get(vm, kind, index, &cur_val);
        if (err != OGS2_OK)
            return err;
        switch (assign_op) {
        case 0x3E: err = apply_binop(0x1D, cur_val, rhs, &result); break;
        case 0x3F: err = apply_binop(0x1E, cur_val, rhs, &result); break;
        case 0x40: err = apply_binop(0x1F, cur_val, rhs, &result); break;
        case 0x41: err = apply_binop(0x20, cur_val, rhs, &result); break;
        case 0x42: err = apply_binop(0x3C, cur_val, rhs, &result); break;
        case 0x43: err = apply_binop(0x3D, cur_val, rhs, &result); break;
        case 0x44: err = apply_binop(0x22, cur_val, rhs, &result); break;
        case 0x45: err = apply_binop(0x21, cur_val, rhs, &result); break;
        case 0x46: err = apply_binop(0x23, cur_val, rhs, &result); break;
        default: return OGS2_OK; /* 原版：其他运算符不写 */
        }
        if (err != OGS2_OK)
            return err;
        return var_set(vm, kind, index, result);
    }
}

/* FILL(91)：起始变量、个数、值（sub_4057a0 确证，个数<=0 不填）。 */
static ogs2_err exec_fill(ogs2_vm *vm, const ogs2_scw *scw,
                          const uint8_t *body, size_t body_len)
{
    ogs2_cursor cur;
    const uint8_t *anodes, *bnodes, *cnodes;
    uint32_t acount, bcount, ccount;
    int kind;
    int32_t start, count, value, i;
    ogs2_err err;
    cur.p = body;
    cur.left = body_len;
    if ((err = cur_arg(&cur, &anodes, &acount)) != OGS2_OK ||
        (err = cur_arg(&cur, &bnodes, &bcount)) != OGS2_OK ||
        (err = cur_arg(&cur, &cnodes, &ccount)) != OGS2_OK)
        return err;
    if (cur.left != 0)
        return OGS2_ERR_FORMAT;
    if (acount > 0) {
        ogs2_node an;
        node_at(anodes, 0, &an);
        if (an.kind != 4 && an.kind != 8)
            return OGS2_OK; /* 4057a0 左值 kind 不合不填 */
    }
    err = lhs_var(vm, scw, anodes, acount, &kind, &start);
    if (err != OGS2_OK || kind == 16)
        return err != OGS2_OK ? err : OGS2_OK;
    count = 0;
    value = 0;
    /* 4057a0 不查两次 4087a0 返回：求值失败/省略按 0 */
    (void)eval_int(vm, scw, bnodes, bcount, &count);
    (void)eval_int(vm, scw, cnodes, ccount, &value);
    /* FUN_004057a0：start 须在 [0,cap-1]，end=start+count 须在
       [0,cap-1]（差一：填满末槽整条拒绝）；count<=0 时循环不执行
       但边界仍先判。 */
    if (start < 0 || start > OGS2_VM_VAR_COUNT - 1 ||
        (int64_t)start + count < 0 ||
        (int64_t)start + count > OGS2_VM_VAR_COUNT - 1)
        return OGS2_OK; /* 越界整条不填，推进跳过（4057a0） */
    for (i = start; i < start + count; i++) {
        err = var_set(vm, kind, i, value);
        if (err != OGS2_OK)
            return err;
    }
    return OGS2_OK;
}

/* 随机赋值(92，本游戏未用)：变量、base、range（sub_405690 确证：
   range=0 时 var=base，否则 var=base+rand()%range）。 */
static ogs2_err exec_random(ogs2_vm *vm, const ogs2_scw *scw,
                            const uint8_t *body, size_t body_len)
{
    ogs2_cursor cur;
    const uint8_t *anodes, *bnodes, *cnodes;
    uint32_t acount, bcount, ccount;
    int kind;
    int32_t index, base, range;
        ogs2_err err;
    cur.p = body;
    cur.left = body_len;
    if ((err = cur_arg(&cur, &anodes, &acount)) != OGS2_OK ||
        (err = cur_arg(&cur, &bnodes, &bcount)) != OGS2_OK ||
        (err = cur_arg(&cur, &cnodes, &ccount)) != OGS2_OK)
        return err;
    if (cur.left != 0)
        return OGS2_ERR_FORMAT;
    if (acount > 0) {
        ogs2_node an;
        node_at(anodes, 0, &an);
        if (an.kind != 4 && an.kind != 8)
            return OGS2_OK; /* 405690 左值 kind 不合不写 */
    }
    err = lhs_var(vm, scw, anodes, acount, &kind, &index);
    if (err != OGS2_OK || kind == 16)
        return err != OGS2_OK ? err : OGS2_OK;
    if (index < 0 || index >= OGS2_VM_VAR_COUNT)
        return OGS2_OK; /* 越界不写 */
    base = 0;
    range = 0;
    (void)eval_int(vm, scw, bnodes, bcount, &base);
    (void)eval_int(vm, scw, cnodes, ccount, &range);
    if (range == 0)
        return var_set(vm, kind, index, base);
    vm->rng ^= vm->rng << 13;
    vm->rng ^= vm->rng >> 17;
    vm->rng ^= vm->rng << 5;
    /* 原版 CRT rand() 非负，rand()%range 符号随被除数恒非负；
       本移植 xorshift 序列与 CRT 不同（种子可复现优先）。 */
    return var_set(vm, kind, index,
                   (int32_t)((uint32_t)base +
                             vm->rng % (range < 0 ? 0u - (uint32_t)range
                                                   : (uint32_t)range)));
}

/* 读通用参数到数组（最多 max 个），返回已读个数。原版
   handler 只读固定个数参数、忽略尾部多余字节；尾巴解析
   失败就停，已读参数保留（调用方按最少个数判断）。 */
static int read_args(const uint8_t *body, size_t body_len,
                     const uint8_t **nodes, uint32_t *counts, int max)
{
    ogs2_cursor cur;
    int n = 0;
    cur.p = body;
    cur.left = body_len;
    while (cur.left > 0 && n < max) {
        if (cur_arg(&cur, &nodes[n], &counts[n]) != OGS2_OK)
            break;
        n++;
    }
    return n;
}

/* ---------- 指令执行 ---------- */

static ogs2_vm_status vm_event(ogs2_vm_event *ev, uint32_t opcode,
                               int32_t arg, const uint8_t *text,
                               size_t text_len, const uint8_t *aux,
                               size_t aux_len)
{
    if (ev) {
        ev->opcode = opcode;
        ev->arg = arg;
        ev->text = text;
        ev->text_len = text_len;
        ev->aux = aux;
        ev->aux_len = aux_len;
        memset(ev->args, 0, sizeof(ev->args));
        ev->arg_count = 0;
        ev->arg_present = 0;
        ev->text_index = -1;
    }
    return OGS2_VM_EVENT;
}

/* 已知 opcode 的字符串参数位（55 实际 + 引擎已接的未用项）。
   原版 handler 按固定类型逐参 4087a0/408c00 求值：整数位出现
   kind2/16/32 节点是整数求值（kind32 按名查 int 表），不是
   字符串；字符串位出现 kind1/4/8 是字符串求值失败。旧实现
   按首节点 kind 猜类型，MENU_BTN 坐标 kind32 会把标签挤进
   aux、说明文丢失。返回 -1=未知 opcode 走旧启发式，
   否则位掩码 bit i=第 i 参为字符串。177 的标签/说明位随
   N 变，单独算。 */
static int stub_str_mask(uint32_t opcode, int32_t n_arg0)
{
    switch (opcode) {
    case 118: case 120: case 121: case 128: case 131:
    case 157: case 160: case 163: case 175: case 179:
        return 1; /* 首参字符串 */
    case 119:
        return 2; /* SPRITE slot,name,... */
    case 177: /* MENU_BTN N,x,y,w,h,(srcX,srcY)*N,label,[desc] */
        if (n_arg0 < 0 || n_arg0 > 3)
            n_arg0 = 0;
        return (1 << (5 + 2 * n_arg0)) | (1 << (6 + 2 * n_arg0));
    case 126: case 129: case 132: case 150: case 151:
    case 156: case 158: case 159: case 161: case 162:
    case 168: case 169: case 170: case 171: case 172:
    case 173: case 174: case 176: case 180: case 181:
    case 186: case 208: case 210: case 212: case 244:
    case 245:
        return 0; /* 全整数 */
    default:
        return -1;
    }
}

static ogs2_vm_status vm_stub(ogs2_vm *vm, ogs2_vm_event *ev,
                              const ogs2_scw *scw, const ogs2_instr *instr)
{
    uint32_t opcode = instr->opcode;
    if (opcode < OGS2_VM_OPCODE_SLOTS)
        vm->stub_counts[opcode]++;
    if (ev) {
        const uint8_t *args[32];
        uint32_t counts[32];
        int argc, i, str_mask, str_slot = 0;
        int32_t preset_n = 0;
        int preset_ok = 0;
        memset(ev, 0, sizeof(*ev));
        ev->opcode = opcode;
        ev->arg = -1;
        ev->text_index = -1;
        /* 通用参数尽力解析：字符串首参进 text，整数参进 args。
           尾部 -1 填充等非通用尾巴解析失败就停，已得参数保留。 */
        argc = read_args(instr->body, instr->body_len, args, counts, 32);
        ev->arg_count = (uint32_t)argc;
        /* 177 的字符串位依赖 N，先求值首参定掩码 */
        str_mask = -1;
        if (opcode == 177) {
            if (argc > 0 && counts[0] > 0)
                preset_ok = eval_int(vm, scw, args[0], counts[0],
                                     &preset_n) == OGS2_OK;
            str_mask = stub_str_mask(opcode, preset_n);
        } else {
            str_mask = stub_str_mask(opcode, 0);
        }
        for (i = 0; i < argc; i++) {
            ogs2_node node;
            int is_str;
            if (counts[i] == 0) {
                /* 省略：present 位保持 0；字符串位仍占 text/aux
                   槽序，后续说明文不顶替标签。 */
                if (str_mask > 0 && i < 31 && (str_mask & (1 << i)))
                    str_slot++;
                continue;
            }
            node_at(args[i], 0, &node);
            if (str_mask >= 0)
                is_str = i < 31 && (str_mask & (1 << i)) != 0;
            else
                is_str = node.kind == 2 || node.kind == 16 ||
                         node.kind == 32;
            if (is_str) {
                /* 字符串表达式求值（含 S 变量/拼接），存入事件
                   自有缓冲；求值失败 present 位清（宿主按省略
                   默认走，原版 handler 失败 return/默认）。 */
                size_t len = 0;
                uint8_t *buf = str_slot == 0 ? ev->text_buf
                                             : ev->aux_buf;
                if (eval_str(vm, scw, args[i], counts[i], buf,
                             sizeof(ev->text_buf), &len) == OGS2_OK) {
                    if (str_slot == 0) {
                        ev->text = ev->text_buf;
                        ev->text_len = len;
                    } else if (str_slot == 1) {
                        ev->aux = ev->aux_buf;
                        ev->aux_len = len;
                    }
                    if (i < 32)
                        ev->arg_present |= 1u << i;
                }
                str_slot++;
            } else {
                int32_t value = 0;
                if ((i == 0 && opcode == 177)
                        ? (value = preset_n, preset_ok)
                        : eval_int(vm, scw, args[i], counts[i],
                                   &value) == OGS2_OK) {
                    ev->args[i] = value; /* 原始序号不压缩 */
                    if (i < 32)
                        ev->arg_present |= 1u << i;
                }
                /* 求值失败：args=0 且 present 清，arg_seq 后续
                   全默认（原版链式指针在失败后错位，不照抄） */
            }
        }
        if (ev->arg_count > 0)
            ev->arg = ev->args[0];
    }
    return OGS2_VM_STUB;
}

ogs2_vm_status ogs2_vm_step(ogs2_vm *vm, ogs2_vm_event *ev)
{
    ogs2_frame *frame;
    const ogs2_scw *scw;
    ogs2_instr instr;
    ogs2_err err = OGS2_OK;
    const uint8_t *args[16];
    uint32_t counts[16];
    int argc;

    if (!vm)
        return OGS2_VM_ERROR;
    if (vm->done)
        return OGS2_VM_DONE;
    if (vm->pending_choice)
        return OGS2_VM_CHOICE;
    frame = vm_top(vm);
    if (!frame) {
        vm->done = 1;
        return OGS2_VM_DONE;
    }
    scw = frame->scw;
    if (frame->ip >= scw->instr_count) {
        vm->done = 1;
        return OGS2_VM_DONE;
    }
    err = ogs2_scw_instr_at(scw, frame->ip, &instr);
    if (err != OGS2_OK) {
        vm_fail(vm, err);
        return OGS2_VM_ERROR;
    }
    if (instr.opcode >= OGS2_VM_OPCODE_SLOTS) {
        vm_fail(vm, OGS2_ERR_FORMAT);
        return OGS2_VM_ERROR;
    }
    vm->exec_counts[instr.opcode]++;
    frame->ip++; /* 默认顺序执行，跳转类再改 ip */

    switch (instr.opcode) {
    case 2: /* END */
    case 11: /* END 变体（dispatch 0xb 与 2 同落 caseD_2 停机） */
        vm->done = 1;
        return OGS2_VM_DONE;
    case 5: case 24: case 142: case 183:
    case 223: case 224: case 226: case 227:
        /* dispatch 直接 break 的纯 no-op（仅 Advance IP） */
        break;
    case 194: /* handler FUN_00406340 恒 return 1，无副作用 */
        break;
    case 206: /* FUN_004067d0 拼 "%s\\%s" 路径后丢弃恒 return 0，
                 dispatch 两种分支都 Advance：原版死代码 no-op。
                 字符串求值失败亦然，不停机。 */
        break;
    case 79: { /* elapsed>ms 跳标签（FUN_00405b90：首参 ms、次参
                  标签；now-TIMER_RST 基准>ms 才跳，严格大于）。
                  时钟在引擎侧，VM 发事件由引擎判定跳转。 */
        int32_t ms = 0;
        uint8_t label[OGS2_VM_NAME_MAX];
        size_t label_len = 0;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc != 2) {
            err = OGS2_ERR_FORMAT;
            break;
        }
        err = eval_int(vm, scw, args[0], counts[0], &ms);
        if (err == OGS2_OK)
            err = arg_label(vm, scw, args[1], counts[1],
                            label, sizeof(label) - 1, &label_len);
        if (err != OGS2_OK)
            break;
        label[label_len] = '\0';
        {
            ogs2_vm_status st =
                vm_event(ev, instr.opcode, ms, NULL, 0, NULL, 0);
            if (ev) {
                memcpy(ev->text_buf, label, label_len);
                ev->text = ev->text_buf;
                ev->text_len = label_len;
                ev->args[0] = ms;
                ev->arg_count = 1;
                ev->arg_present = 1;
            }
            return st;
        }
    }
    case 80: /* 本地时间写 G[51..55]（FUN_00401a30：月/日/时/分/
                星期，引擎已有同款 helper，发事件复用） */
        return vm_event(ev, instr.opcode, -1, NULL, 0, NULL, 0);
    case 76: /* CLR_FLAG */
        vm->sys_flag = 0;
        return vm_event(ev, instr.opcode, 0, NULL, 0, NULL, 0);
    case 77: /* TIMER_RST */
        return vm_event(ev, instr.opcode, -1, NULL, 0, NULL, 0);
    case 78: /* WAIT */
    case 88: /* WAIT_ALT */
    case 82: /* SKIP_SET */
    case 83: /* BTN_EN */
    case 85: /* AUTO_SET */ {
        int32_t value = 0;
        int value_ok = 0;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc >= 1 && counts[0] > 0)
            value_ok = eval_int(vm, scw, args[0], counts[0],
                                &value) == OGS2_OK;
        if (!value_ok)
            value = 0;
        /* 原版单参 FUN_00405420 求值失败/省略返回 0 照常应用
           （SKIP_SET 省略=关 skip，旧实现 -1 被宿主读成开）；
           唯 WAIT_ALT 首参失败 FUN_00406830 return 0 不等待。 */
        if (instr.opcode == 88 && !value_ok)
            break;
        {
            ogs2_vm_status st =
                vm_event(ev, instr.opcode, value, NULL, 0, NULL, 0);
            if (ev) { /* WAIT_ALT arg2=clickSkip（原版 FUN_00406830，
                          省略=0）；其余单参指令同走此路 */
                ev->args[0] = value;
                ev->arg_count = 1;
                if (value_ok)
                    ev->arg_present |= 1;
                if (argc >= 2 && counts[1] > 0 &&
                    eval_int(vm, scw, args[1], counts[1],
                             &ev->args[1]) == OGS2_OK) {
                    ev->arg_count = 2;
                    ev->arg_present |= 2;
                }
            }
            return st;
        }
    }
    case 87: /* TITLE_RET */
        return vm_event(ev, instr.opcode, -1, NULL, 0, NULL, 0);
    case 89: /* PAUSE */
        return vm_event(ev, instr.opcode, -1, NULL, 0, NULL, 0);
    case 75: /* ONKEY：两个整数 + 标签，事件抛给上层登记 */
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc < 3)
            break; /* 缺参不登记，推进跳过；多余参忽略 */
        {
            int32_t key = -1;
            uint8_t label[256]; /* 原版 strncpy 0x100 */
            size_t label_len = 0;
            int32_t ms = 0;
            /* FUN_00405ee0 任一参求值失败 return 0 不登记、
               推进跳过；ms 省略原版链式错位读垃圾，移植按 0。 */
            err = eval_int(vm, scw, args[0], counts[0], &key);
            if (err == OGS2_OK && counts[1] > 0)
                err = eval_int(vm, scw, args[1], counts[1], &ms);
            if (err == OGS2_OK)
                err = arg_label(vm, scw, args[2], counts[2],
                                label, sizeof(label) - 1, &label_len);
            if (err != OGS2_OK) {
                err = OGS2_OK;
                break;
            }
            label[label_len] = '\0';
            {
                /* 标签经字符串表达式求值（含拼接），拷贝进事件自有
                   缓冲；原版 FUN_00405ee0 存 kind+1/ms/标签(0x100)。 */
                ogs2_vm_status st =
                    vm_event(ev, instr.opcode, key, NULL, 0, NULL, 0);
                if (ev) {
                    memcpy(ev->text_buf, label, label_len);
                    ev->text = ev->text_buf;
                    ev->text_len = label_len;
                    ev->args[0] = key;
                    ev->args[1] = ms;
                    ev->arg_count = 2;
                    ev->arg_present = counts[1] > 0 ? 3 : 1;
                }
                return st;
            }
        }
    case 91: /* FILL */
        err = exec_fill(vm, scw, instr.body, instr.body_len);
        break;
    case 92: /* 随机赋值（未命名，本游戏未用） */
        err = exec_random(vm, scw, instr.body, instr.body_len);
        break;
    case 96: /* SET */
    case 97: /* 字符串赋值（未命名，本游戏未用） */
        err = exec_assign(vm, scw, instr.opcode, instr.body, instr.body_len);
        break;
    case 103: /* MSG */
    case 104: { /* MSG 变体（dispatch 0x67/0x68 同 handler FUN_00409860）：
                   正文字符串下标 + 语音名字符串下标（-1 无） */
        uint32_t si;
        int32_t vi;
        const uint8_t *text, *voice = NULL;
        size_t text_len, voice_len = 0;
        if (instr.body_len != 8) {
            err = OGS2_ERR_FORMAT;
            break;
        }
        si = ogs2_rd32(instr.body);
        vi = (int32_t)ogs2_rd32(instr.body + 4);
        err = ogs2_scw_string_at(scw, si, &text, &text_len);
        if (err != OGS2_OK)
            break;
        if (vi >= 0) {
            err = ogs2_scw_string_at(scw, (uint32_t)vi, &voice, &voice_len);
            if (err != OGS2_OK)
                break;
        }
        {
            ogs2_vm_status st = vm_event(ev, instr.opcode, vi, text,
                                         text_len, voice, voice_len);
            if (ev)
                ev->text_index = (int32_t)si;
            return st;
        }
    }
    case 137: /* JUMP_SCR */
    case 138: { /* CALL_SCR */
        uint8_t name[OGS2_VM_NAME_MAX];
        size_t name_len = 0;
        const ogs2_scw *target = NULL;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc < 1)
            break;
        err = eval_str(vm, scw, args[0], counts[0],
                       name, sizeof(name) - 1, &name_len);
        if (err != OGS2_OK) {
            err = OGS2_OK; /* 名字求值失败推进跳过（dispatch LAB） */
            break;
        }
        err = load_named(vm, name, name_len, &target);
        if (err != OGS2_OK || !target) {
            if (instr.opcode == 137) {
                /* JUMP_SCR 加载失败原版报错后推进（旧脚本下一条，
                   并尝试重载旧脚本）；CALL_SCR 加载失败原版
                   重执行本条无限循环，移植保留 ERROR 停机。 */
                err = OGS2_OK;
            } else if (err == OGS2_OK) {
                err = OGS2_ERR_FORMAT;
            }
            break;
        }
        if (instr.opcode == 137) {
            /* 跳 TITLE 清帧栈/GOSUB：嵌套 CALL 帧全部折叠为单帧，
               RET 不得回到旧脚本。 */
            if (name_len == 5 && memcmp(name, "TITLE", 5) == 0 &&
                vm->frame_count > 1) {
                vm->frame_count = 1;
                frame = &vm->frames[0];
            }
            frame->scw = target;
            frame->ip = 0;
            frame_set_name(frame, name, name_len);
            frame->if_count = 0;
            frame->gosub_valid = 0;
            frame->gosub_ip = 0;
            frame->sel_ip = 0;
            frame->sel_type = 0;
            clear_choices(vm);
            vm->collecting = 0;
            vm->script_gen++;
        } else if (name_len == 5 && memcmp(name, "TITLE", 5) == 0) {
            /* CALL_SCR TITLE 同样不保留调用者帧 */
            vm->frame_count = 1;
            frame = &vm->frames[0];
            frame->scw = target;
            frame->ip = 0;
            frame_set_name(frame, name, name_len);
            frame->if_count = 0;
            frame->gosub_valid = 0;
            frame->gosub_ip = 0;
            frame->sel_ip = 0;
            frame->sel_type = 0;
            clear_choices(vm);
            vm->collecting = 0;
            vm->script_gen++;
        } else if (vm->frame_count >= OGS2_VM_FRAMES) {
            /* CALL 栈满原版 FUN_0040fb40 深度钳制 15：当前帧
               被新脚本顶替，RET 回到祖父帧（父帧丢失）。 */
            frame->scw = target;
            frame->ip = 0;
            frame_set_name(frame, name, name_len);
            frame->if_count = 0;
            frame->gosub_valid = 0;
            frame->gosub_ip = 0;
            vm->script_gen++;
        } else {
            err = push_script(vm, target, name, name_len);
        }
        break;
    }
    case 139: /* RET_SCR：栈空原版报错后推进（恢复陈旧上下文
                   是垃圾行为，移植只推进不跳） */
        if (vm->frame_count <= 1)
            break;
        vm->frame_count--;
        break;
    case 140: /* GOTO */
    case 143: { /* GOSUB */
        uint8_t label[512]; /* 原版标签缓冲 0x200 */
        size_t label_len = 0;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (instr.opcode == 140)
            frame->if_count = 0; /* GOTO 先清 IF 深度（4024c0
                                    在标签求值之前） */
        if (argc < 1)
            break;
        err = arg_label(vm, scw, args[0], counts[0],
                        label, sizeof(label) - 1, &label_len);
        if (err != OGS2_OK) {
            err = OGS2_OK; /* 标签求值失败推进跳过 */
            break;
        }
        if (!label_exists(vm, label, label_len)) {
            /* 标签缺失原版 FUN_00405c20 报错后重执行本条
               （无限），移植保留 ERROR；GOTO 的 IF 已清。 */
            err = OGS2_ERR_RANGE;
            break;
        }
        if (instr.opcode == 143) {
            frame->gosub_ip = frame->ip; /* 单槽，嵌套覆盖（原版） */
            frame->gosub_valid = 1;
        }
        err = jump_label(vm, label, label_len);
        break;
    }
    case 141: { /* GOTO_IF：左参、右参、标签参 */
        int cond = 0;
        uint8_t label[512];
        size_t label_len = 0;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc < 3)
            break;
        /* FUN_00405a00 顺序：比较 -> 标签求值（假也求值）->
           真才清 IF 跳转；任一求值失败 return 0 推进跳过。 */
        err = eval_cmp(vm, scw, args[0], counts[0], args[1], counts[1],
                       &cond);
        if (err != OGS2_OK) {
            err = OGS2_OK;
            break;
        }
        err = arg_label(vm, scw, args[2], counts[2],
                        label, sizeof(label) - 1, &label_len);
        if (err != OGS2_OK) {
            err = OGS2_OK;
            break;
        }
        if (!cond)
            break;
        if (!label_exists(vm, label, label_len)) {
            err = OGS2_ERR_RANGE;
            break;
        }
        frame->if_count = 0; /* sub_405a00: 真则清 IF 栈 */
        err = jump_label(vm, label, label_len);
        break;
    }
    case 144: /* RETSUB：单槽不清，槽初值0跳首指令（原版） */
        frame->ip = frame->gosub_valid ? frame->gosub_ip : 0;
        break;
    case 145: /* SEL_START type0：默认色 0xfafafa；窗口已开清文本、
                 未开则显示（dispatch 0x91：win+0x6c4 非0 走
                 WIN_CLR 412f40，否则 4116c0 显示），引擎侧处理 */
    case 146: /* SEL_START type1：默认色 0xa2a2a2 */
        clear_choices(vm);
        vm->collecting = 1;
        frame->sel_ip = frame->ip - 1; /* 本条指令索引（149 跳回） */
        frame->sel_type = instr.opcode == 146 ? 1 : 0;
        if (instr.opcode == 145)
            return vm_event(ev, instr.opcode, 0, NULL, 0, NULL, 0);
        break;
    case 149: /* 跳回最近 SEL_START 重收集（dispatch 0x95：
                  ip=指令表[this+0x11fc]；未记录时原版初值 0
                  跳首指令，移植 sel_ip 初值同为 0） */
        frame->ip = frame->sel_ip;
        vm->collecting = 0;
        vm->pending_choice = 0;
        break;
    case 148: { /* SEL_ITEM：文本、标签、[颜色] */
        ogs2_choice *choice;
        uint8_t label[128]; /* 原版 strncpy 0x80 */
        size_t label_len = 0;
        argc = read_args(instr.body, instr.body_len, args, counts, 16);
        if (argc < 2)
            break;
        if (vm->choice_count >= OGS2_VM_CHOICES)
            break; /* 超 6 项原版报错推进，不添加（410930） */
        choice = &vm->choices[vm->choice_count];
        {
            /* 文本经字符串表达式求值（含 S 变量/拼接）后自有拷贝，
               原版 FUN_00407020 strncpy 截断 0x80；旧实现只取首段。 */
            uint8_t text_buf[512];
            size_t text_len = 0;
            err = eval_str(vm, scw, args[0], counts[0],
                           text_buf, sizeof(text_buf), &text_len);
            if (err != OGS2_OK) {
                err = OGS2_OK; /* 文本求值失败不添加，推进跳过 */
                break;
            }
            if (text_len > 128)
                text_len = 128;
            free(choice->owned_text);
            choice->owned_text = (uint8_t *)malloc(text_len ? text_len : 1);
            if (!choice->owned_text) {
                err = OGS2_ERR_NOMEM;
                break;
            }
            memcpy(choice->owned_text, text_buf, text_len);
            choice->text = choice->owned_text;
            choice->text_len = text_len;
        }
        /* ctor FUN_00410840 颜色初值 0xa2a2a2：标签/颜色求值
           失败时 FUN_00407020 直接 return，颜色停在此值，
           不走 type 默认色分支。 */
        choice->color = 0xA2A2A2u;
        err = arg_label(vm, scw, args[1], counts[1],
                        label, sizeof(label) - 1, &label_len);
        if (err != OGS2_OK) {
            /* 文本已入列后标签失败：项保留、标签为空（ctor
               清零）、颜色停 ctor 值，后续颜色参不再求值。 */
            err = OGS2_OK;
            label_len = 0;
            label[0] = '\0';
            memcpy(choice->label, label, 1);
            vm->choice_count++;
            break;
        }
        label[label_len] = '\0';
        memcpy(choice->label, label, label_len + 1);
        if (argc >= 3 && counts[2] > 0) {
            int32_t color = 0;
            /* 第三参是颜色；求值失败颜色停 ctor 0xa2a2a2。 */
            if (eval_int(vm, scw, args[2], counts[2], &color) == OGS2_OK)
                choice->color = (uint32_t)color & 0xFFFFFFu;
        } else {
            /* 第三参省略才走 type 默认：type0 0xfafafa、
               type1 0xa2a2a2（FUN_00407020）。 */
            choice->color = frame->sel_type ? 0xA2A2A2u : 0xFAFAFAu;
        }
        vm->choice_count++;
        break;
    }
    case 147: /* SEL_END */
        vm->collecting = 0;
        vm->pending_choice = 1;
        if (ev) {
            memset(ev, 0, sizeof(*ev));
            ev->opcode = instr.opcode;
            ev->arg = (int32_t)vm->choice_count;
            ev->text_index = -1;
        }
        return OGS2_VM_CHOICE;
    case 152: { /* IF：头 24 字节，f1=嵌套深度，f2=下一分支指令下标 */
        uint32_t depth, target;
        int cond = 0;
        ogs2_if_frame *iff;
        if (instr.body_len < 24) {
            err = OGS2_ERR_TRUNCATED;
            break;
        }
        depth = ogs2_rd32(instr.body + 4);
        target = ogs2_rd32(instr.body + 8);
        if (target > scw->instr_count || frame->if_count >= OGS2_VM_IFS) {
            err = OGS2_ERR_RANGE;
            break;
        }
        err = eval_conds(vm, scw, instr.body, instr.body_len, &cond);
        if (err != OGS2_OK) {
            /* dispatch 先 FUN_00402460 压 taken=0 再求值；
               求值失败报错推进落入分支体，栈上留 taken=0。 */
            err = OGS2_OK;
            iff = &frame->ifs[frame->if_count++];
            iff->depth = depth;
            iff->taken = 0;
            break;
        }
        iff = &frame->ifs[frame->if_count++];
        iff->depth = depth;
        iff->taken = cond;
        if (!cond)
            frame->ip = target;
        break;
    }
    case 154: { /* ELIF */
        uint32_t target;
        int cond = 0;
        ogs2_if_frame *iff = NULL;
        if (instr.body_len < 24) {
            err = OGS2_ERR_FORMAT;
            break;
        }
        target = ogs2_rd32(instr.body + 8);
        if (target > scw->instr_count) {
            err = OGS2_ERR_RANGE;
            break;
        }
        /* 空栈 FUN_00402430 报错返回 0=taken 假，照常求值；
           求值失败推进落入分支体，taken 不变。 */
        if (frame->if_count > 0)
            iff = &frame->ifs[frame->if_count - 1];
        if (iff && iff->taken) {
            frame->ip = target;
            break;
        }
        err = eval_conds(vm, scw, instr.body, instr.body_len, &cond);
        if (err != OGS2_OK) {
            err = OGS2_OK;
            break;
        }
        if (iff)
            iff->taken = cond;
        if (!cond)
            frame->ip = target;
        break;
    }
    case 153: { /* ELSE */
        uint32_t target;
        ogs2_if_frame *iff;
        if (instr.body_len < 24) {
            err = OGS2_ERR_FORMAT;
            break;
        }
        target = ogs2_rd32(instr.body + 8);
        if (target > scw->instr_count) {
            err = OGS2_ERR_RANGE;
            break;
        }
        if (frame->if_count == 0)
            break; /* 空栈 taken 假：落入 ELSE 体（402430/9490） */
        iff = &frame->ifs[frame->if_count - 1];
        if (iff->taken)
            frame->ip = target;
        else
            iff->taken = 1;
        break;
    }
    case 155: /* ENDIF：原版无检查，深度可变负 */
        if (frame->if_count > 0)
            frame->if_count--;
        break;
    default:
        vm->unknown_count++;
        return vm_stub(vm, ev, scw, &instr);
    }

    if (err != OGS2_OK) {
        vm_fail(vm, err);
        return OGS2_VM_ERROR;
    }
    return OGS2_VM_OK;
}

ogs2_vm_status ogs2_vm_run(ogs2_vm *vm, uint32_t max_steps,
                           ogs2_vm_event_cb cb, void *cb_user,
                           uint32_t *steps_done)
{
    uint32_t steps = 0;
    ogs2_vm_status status = OGS2_VM_OK;
    if (!vm)
        return OGS2_VM_ERROR;
    while (steps < max_steps) {
        ogs2_vm_event ev;
        status = ogs2_vm_step(vm, &ev);
        steps++;
        if (status == OGS2_VM_EVENT || status == OGS2_VM_STUB ||
            status == OGS2_VM_CHOICE) {
            if (cb && !cb(cb_user, status, &ev))
                break;
        }
        if (status == OGS2_VM_DONE || status == OGS2_VM_ERROR ||
            status == OGS2_VM_CHOICE)
            break;
    }
    if (steps_done)
        *steps_done = steps;
    return status;
}

/* ---------- 生命周期与访问器 ---------- */

ogs2_vm *ogs2_vm_new(const ogs2_vm_host *host)
{
    ogs2_vm *vm = (ogs2_vm *)calloc(1, sizeof(*vm));
    if (!vm)
        return NULL;
    if (host)
        vm->host = *host;
    vm->vars_v = (int32_t *)calloc(OGS2_VM_VAR_COUNT, sizeof(int32_t));
    vm->vars_g = (int32_t *)calloc(OGS2_VM_VAR_COUNT, sizeof(int32_t));
    if (!vm->vars_v || !vm->vars_g) {
        ogs2_vm_free(vm);
        return NULL;
    }
    vm->rng = 0x2545F491u;
    return vm;
}

void ogs2_vm_free(ogs2_vm *vm)
{
    int i;
    if (!vm)
        return;
    clear_choices(vm);
    for (i = 0; i < OGS2_VM_STR_COUNT; i++)
        free(vm->str_vars[i]);
    free(vm->vars_v);
    free(vm->vars_g);
    free(vm);
}

void ogs2_vm_set_seed(ogs2_vm *vm, uint32_t seed)
{
    if (vm)
        vm->rng = seed ? seed : 0x2545F491u;
}

static void vm_reset_run(ogs2_vm *vm)
{
    vm->frame_count = 0;
    clear_choices(vm);
    vm->collecting = 0;
    vm->pending_choice = 0;
    vm->done = 0;
    vm->last_error = OGS2_OK;
}

ogs2_err ogs2_vm_start(ogs2_vm *vm, const char *script_name)
{
    const ogs2_scw *scw = NULL;
    ogs2_err err;
    if (!vm || !script_name)
        return OGS2_ERR_INVAL;
    /* 先装载校验，失败不毁当前帧栈/选择肢（二次 start 失败
       保持原运行状态）。 */
    err = load_named(vm, (const uint8_t *)script_name, strlen(script_name),
                     &scw);
    if (err != OGS2_OK || !scw)
        return vm_fail(vm, err != OGS2_OK ? err : OGS2_ERR_FORMAT);
    vm_reset_run(vm);
    return push_script(vm, scw, (const uint8_t *)script_name,
                       strlen(script_name));
}

ogs2_err ogs2_vm_start_scw(ogs2_vm *vm, const ogs2_scw *scw)
{
    if (!vm || !scw)
        return OGS2_ERR_INVAL;
    vm_reset_run(vm);
    return push_script(vm, scw, (const uint8_t *)"", 0);
}

ogs2_err ogs2_vm_last_error(const ogs2_vm *vm)
{
    return vm ? vm->last_error : OGS2_ERR_INVAL;
}

uint32_t ogs2_vm_choice_count(const ogs2_vm *vm)
{
    return vm ? vm->choice_count : 0;
}

int ogs2_vm_choice_enabled(const ogs2_vm *vm, uint32_t index)
{
    (void)index;
    return vm != NULL; /* 原版无禁用概念，第三参是颜色 */
}

uint32_t ogs2_vm_choice_color(const ogs2_vm *vm, uint32_t index)
{
    if (!vm || index >= vm->choice_count)
        return 0xA2A2A2;
    return vm->choices[index].color;
}

ogs2_err ogs2_vm_choice_text(const ogs2_vm *vm, uint32_t index,
                             const uint8_t **ptr, size_t *len)
{
    if (!vm || !ptr || !len)
        return OGS2_ERR_INVAL;
    if (index >= vm->choice_count)
        return OGS2_ERR_RANGE;
    *ptr = vm->choices[index].text;
    *len = vm->choices[index].text_len;
    return OGS2_OK;
}

ogs2_err ogs2_vm_choose(ogs2_vm *vm, uint32_t index)
{
    ogs2_err err;
    if (!vm || !vm->pending_choice || index >= vm->choice_count)
        return OGS2_ERR_RANGE;
    err = jump_label(vm, (const uint8_t *)vm->choices[index].label,
                     strlen(vm->choices[index].label));
    if (err != OGS2_OK)
        return vm_fail(vm, err);
    vm->pending_choice = 0;
    clear_choices(vm);
    return OGS2_OK;
}

ogs2_err ogs2_vm_jump_label(ogs2_vm *vm, const uint8_t *name, size_t len)
{
    ogs2_err err;
    if (!vm || !name)
        return OGS2_ERR_INVAL;
    err = jump_label(vm, name, len);
    if (err != OGS2_OK)
        return vm_fail(vm, err);
    return OGS2_OK;
}

ogs2_err ogs2_vm_get_var(const ogs2_vm *vm, int kind, int32_t index,
                         int32_t *out)
{
    if (!vm || !out)
        return OGS2_ERR_INVAL;
    return var_get((ogs2_vm *)vm, kind, index, out);
}

ogs2_err ogs2_vm_set_var(ogs2_vm *vm, int kind, int32_t index, int32_t value)
{
    if (!vm)
        return OGS2_ERR_INVAL;
    return var_set(vm, kind, index, value);
}

ogs2_err ogs2_vm_get_str_var(const ogs2_vm *vm, int32_t index,
                             const uint8_t **ptr, size_t *len)
{
    if (!vm || !ptr || !len)
        return OGS2_ERR_INVAL;
    if (index < 0 || index >= OGS2_VM_STR_COUNT)
        return OGS2_ERR_RANGE;
    *ptr = vm->str_vars[index] ? vm->str_vars[index]
                               : (const uint8_t *)"";
    *len = vm->str_var_lens[index];
    return OGS2_OK;
}

ogs2_err ogs2_vm_set_str_var(ogs2_vm *vm, int32_t index,
                             const uint8_t *ptr, size_t len)
{
    if (!vm || !ptr)
        return OGS2_ERR_INVAL;
    return str_var_set(vm, index, ptr, len);
}

uint32_t ogs2_vm_exec_count(const ogs2_vm *vm, uint32_t opcode)
{
    if (!vm || opcode >= OGS2_VM_OPCODE_SLOTS)
        return 0;
    return vm->exec_counts[opcode];
}

uint32_t ogs2_vm_stub_count(const ogs2_vm *vm, uint32_t opcode)
{
    if (!vm || opcode >= OGS2_VM_OPCODE_SLOTS)
        return 0;
    return vm->stub_counts[opcode];
}

const char *ogs2_vm_script_name(const ogs2_vm *vm)
{
    if (!vm || vm->frame_count == 0)
        return "";
    return vm->frames[vm->frame_count - 1].name;
}

uint32_t ogs2_vm_string_count(const ogs2_vm *vm)
{
    const ogs2_frame *f;
    if (!vm || vm->frame_count == 0)
        return 0;
    f = &vm->frames[vm->frame_count - 1];
    return f->scw ? f->scw->string_count : 0;
}

/* ---------- 存读档（自定格式 v1，小端） ----------
   "OGS2SAVE" + ver u32 + rng u32 + sys_flag i32 + done/collecting/pending u8x3+pad
   V/G 稀疏变量：count u32 + (idx u32, val i32)*
   S 字符串：count u32 + (idx u32, len u32, bytes)*
   脚本栈：count u32 + (name_len u32, name, ip u32)*
   GOSUB 栈：count u32 + (frame u32, ip u32)*
   IF 栈：count u32 + (depth u32, taken u32)*
   选择肢：count u32 + (label_len u32, label, text_len u32, text, color u32)*
   v2: 脚本帧内嵌 gosub 单槽 + IF 栈；v1 全局栈读入顶帧 */

typedef struct save_writer {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int overflow;
} save_writer;

static void sw_bytes(save_writer *w, const void *data, size_t len)
{
    if (w->buf && w->pos + len <= w->cap)
        memcpy(w->buf + w->pos, data, len);
    else if (w->buf)
        w->overflow = 1;
    w->pos += len;
}
static void sw_u32(save_writer *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                     (uint8_t)(v >> 24) };
    sw_bytes(w, b, 4);
}
static void sw_str(save_writer *w, const void *data, size_t len)
{
    sw_u32(w, (uint32_t)len);
    sw_bytes(w, data, len);
}

ogs2_err ogs2_vm_save(const ogs2_vm *vm, uint8_t *buf, size_t cap,
                      size_t *out_size)
{
    save_writer w;
    uint32_t i, count;
    int s;
    if (!vm || !out_size)
        return OGS2_ERR_INVAL;
    w.buf = buf;
    w.cap = cap;
    w.pos = 0;
    w.overflow = 0;
    sw_bytes(&w, "OGS2SAVE", 8);
    sw_u32(&w, 2);
    sw_u32(&w, vm->rng);
    sw_u32(&w, (uint32_t)vm->sys_flag);
    {
        uint8_t flags[4] = { (uint8_t)vm->done, (uint8_t)vm->collecting,
                             (uint8_t)vm->pending_choice, 0 };
        sw_bytes(&w, flags, 4);
    }
    for (s = 0; s < 2; s++) {
        const int32_t *vars = s == 0 ? vm->vars_v : vm->vars_g;
        count = 0;
        for (i = 0; i < OGS2_VM_VAR_COUNT; i++)
            if (vars[i] != 0)
                count++;
        sw_u32(&w, count);
        for (i = 0; i < OGS2_VM_VAR_COUNT; i++)
            if (vars[i] != 0) {
                sw_u32(&w, i);
                sw_u32(&w, (uint32_t)vars[i]);
            }
    }
    count = 0;
    for (i = 0; i < OGS2_VM_STR_COUNT; i++)
        if (vm->str_var_lens[i] > 0)
            count++;
    sw_u32(&w, count);
    for (i = 0; i < OGS2_VM_STR_COUNT; i++)
        if (vm->str_var_lens[i] > 0) {
            sw_u32(&w, i);
            sw_str(&w, vm->str_vars[i], vm->str_var_lens[i]);
        }
    sw_u32(&w, vm->frame_count);
    for (i = 0; i < vm->frame_count; i++) {
        uint32_t j;
        sw_str(&w, vm->frames[i].name, strlen(vm->frames[i].name));
        sw_u32(&w, vm->frames[i].ip);
        sw_u32(&w, vm->frames[i].gosub_valid ? 1 : 0);
        sw_u32(&w, vm->frames[i].gosub_ip);
        sw_u32(&w, vm->frames[i].if_count);
        for (j = 0; j < vm->frames[i].if_count; j++) {
            sw_u32(&w, vm->frames[i].ifs[j].depth);
            sw_u32(&w, (uint32_t)vm->frames[i].ifs[j].taken);
        }
    }
    sw_u32(&w, vm->choice_count);
    for (i = 0; i < vm->choice_count; i++) {
        sw_str(&w, vm->choices[i].label, strlen(vm->choices[i].label));
        sw_str(&w, vm->choices[i].text, vm->choices[i].text_len);
        sw_u32(&w, vm->choices[i].color);
    }
    *out_size = w.pos;
    return w.overflow ? OGS2_ERR_RANGE : OGS2_OK;
}

typedef struct save_reader {
    const uint8_t *p;
    size_t left;
} save_reader;

static int sr_bytes(save_reader *r, const uint8_t **out, size_t len)
{
    if (r->left < len)
        return 0;
    *out = r->p;
    r->p += len;
    r->left -= len;
    return 1;
}
static int sr_u32(save_reader *r, uint32_t *out)
{
    const uint8_t *b;
    if (!sr_bytes(r, &b, 4))
        return 0;
    *out = ogs2_rd32(b);
    return 1;
}
static int sr_str(save_reader *r, const uint8_t **out, uint32_t *len)
{
    return sr_u32(r, len) && sr_bytes(r, out, *len);
}

static ogs2_err vm_load_raw(ogs2_vm *vm, const uint8_t *buf, size_t size)
{
    save_reader r;
    const uint8_t *magic;
    uint32_t ver, count, i;
    int s;
    if (!vm || !buf)
        return OGS2_ERR_INVAL;
    r.p = buf;
    r.left = size;
    if (!sr_bytes(&r, &magic, 8) || memcmp(magic, "OGS2SAVE", 8) != 0 ||
        !sr_u32(&r, &ver) || (ver != 1 && ver != 2))
        return OGS2_ERR_FORMAT;
    /* 先清运行状态，变量全清后按稀疏表恢复 */
    clear_choices(vm);
    vm->frame_count = 0;
    memset(vm->vars_v, 0, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    memset(vm->vars_g, 0, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    for (s = 0; s < OGS2_VM_STR_COUNT; s++) {
        free(vm->str_vars[s]);
        vm->str_vars[s] = NULL;
        vm->str_var_lens[s] = 0;
    }
    if (!sr_u32(&r, &vm->rng))
        return OGS2_ERR_TRUNCATED;
    {
        uint32_t flag;
        const uint8_t *flags;
        if (!sr_u32(&r, &flag) || !sr_bytes(&r, &flags, 4))
            return OGS2_ERR_TRUNCATED;
        vm->sys_flag = (int32_t)flag;
        vm->done = flags[0] != 0;
        vm->collecting = flags[1] != 0;
        vm->pending_choice = flags[2] != 0;
    }
    for (s = 0; s < 2; s++) {
        int32_t *vars = s == 0 ? vm->vars_v : vm->vars_g;
        if (!sr_u32(&r, &count) || count > OGS2_VM_VAR_COUNT)
            return OGS2_ERR_FORMAT;
        for (i = 0; i < count; i++) {
            uint32_t idx, val;
            if (!sr_u32(&r, &idx) || !sr_u32(&r, &val) ||
                idx >= OGS2_VM_VAR_COUNT)
                return OGS2_ERR_FORMAT;
            vars[idx] = (int32_t)val;
        }
    }
    if (!sr_u32(&r, &count) || count > OGS2_VM_STR_COUNT)
        return OGS2_ERR_FORMAT;
    for (i = 0; i < count; i++) {
        uint32_t idx, len;
        const uint8_t *bytes;
        if (!sr_u32(&r, &idx) || idx >= OGS2_VM_STR_COUNT ||
            !sr_str(&r, &bytes, &len) || len > OGS2_VM_STR_MAX)
            return OGS2_ERR_FORMAT;
        vm->str_vars[idx] = (uint8_t *)malloc(len ? len : 1);
        if (!vm->str_vars[idx])
            return OGS2_ERR_NOMEM;
        memcpy(vm->str_vars[idx], bytes, len);
        vm->str_var_lens[idx] = len;
    }
    if (!sr_u32(&r, &count) || count > OGS2_VM_FRAMES)
        return OGS2_ERR_FORMAT;
    for (i = 0; i < count; i++) {
        const uint8_t *name;
        uint32_t name_len, ip;
        const ogs2_scw *scw = NULL;
        ogs2_err err;
        if (!sr_str(&r, &name, &name_len) || name_len >= OGS2_VM_NAME_MAX ||
            !sr_u32(&r, &ip))
            return OGS2_ERR_FORMAT;
        err = load_named(vm, name, name_len, &scw);
        if (err != OGS2_OK || !scw || ip > scw->instr_count)
            return OGS2_ERR_FORMAT;
        err = push_script(vm, scw, name, name_len);
        if (err != OGS2_OK)
            return err;
        vm->frames[vm->frame_count - 1].ip = ip;
        if (ver == 2) {
            ogs2_frame *fr = &vm->frames[vm->frame_count - 1];
            uint32_t valid, gip, nic, j;
            if (!sr_u32(&r, &valid) || !sr_u32(&r, &gip) ||
                !sr_u32(&r, &nic) || nic > OGS2_VM_IFS)
                return OGS2_ERR_FORMAT;
            fr->gosub_valid = valid != 0;
            fr->gosub_ip = gip;
            for (j = 0; j < nic; j++) {
                uint32_t depth, taken;
                if (!sr_u32(&r, &depth) || !sr_u32(&r, &taken))
                    return OGS2_ERR_FORMAT;
                fr->ifs[fr->if_count].depth = depth;
                fr->ifs[fr->if_count].taken = taken != 0;
                fr->if_count++;
            }
        }
    }
    if (ver == 1) {
        /* v1 全局 GOSUB/IF 栈读入顶帧（取最后一条 gosub） */
        ogs2_frame *fr = vm->frame_count
                             ? &vm->frames[vm->frame_count - 1] : NULL;
        if (!sr_u32(&r, &count) || count > 64)
            return OGS2_ERR_FORMAT;
        for (i = 0; i < count; i++) {
            uint32_t frame_no, ip;
            if (!sr_u32(&r, &frame_no) || !sr_u32(&r, &ip))
                return OGS2_ERR_FORMAT;
            if (fr) {
                fr->gosub_valid = 1;
                fr->gosub_ip = ip;
            }
        }
        if (!sr_u32(&r, &count) || count > OGS2_VM_IFS)
            return OGS2_ERR_FORMAT;
        for (i = 0; i < count; i++) {
            uint32_t depth, taken;
            if (!sr_u32(&r, &depth) || !sr_u32(&r, &taken))
                return OGS2_ERR_FORMAT;
            if (fr) {
                fr->ifs[fr->if_count].depth = depth;
                fr->ifs[fr->if_count].taken = taken != 0;
                fr->if_count++;
            }
        }
    }
    if (!sr_u32(&r, &count) || count > OGS2_VM_CHOICES)
        return OGS2_ERR_FORMAT;
    for (i = 0; i < count; i++) {
        const uint8_t *label, *text;
        uint32_t label_len, text_len, color;
        ogs2_choice *choice;
        if (!sr_str(&r, &label, &label_len) ||
            label_len >= sizeof(vm->choices[0].label) ||
            !sr_str(&r, &text, &text_len) ||
            text_len > 4096 || !sr_u32(&r, &color))
            return OGS2_ERR_FORMAT;
        choice = &vm->choices[vm->choice_count];
        memset(choice, 0, sizeof(*choice));
        memcpy(choice->label, label, label_len);
        choice->label[label_len] = '\0';
        choice->owned_text = (uint8_t *)malloc(text_len ? text_len : 1);
        if (!choice->owned_text)
            return OGS2_ERR_NOMEM;
        memcpy(choice->owned_text, text, text_len);
        choice->text = choice->owned_text;
        choice->text_len = text_len;
        choice->color = ver == 1 ? 0xA2A2A2 : (color & 0xFFFFFFu);
        vm->choice_count++;
    }
    vm->last_error = OGS2_OK;
    return OGS2_OK;
}

ogs2_err ogs2_vm_load(ogs2_vm *vm, const uint8_t *buf, size_t size)
{
    ogs2_vm *tmp;
    ogs2_vm swap;
    ogs2_err err;
    if (!vm || !buf)
        return OGS2_ERR_INVAL;
    tmp = ogs2_vm_new(&vm->host);
    if (!tmp)
        return OGS2_ERR_NOMEM;
    err = vm_load_raw(tmp, buf, size);
    if (err != OGS2_OK) {
        ogs2_vm_free(tmp);
        return err; /* 原子：失败不破坏当前状态 */
    }
    {
        uint32_t gen = vm->script_gen + tmp->script_gen;
        swap = *vm;
        *vm = *tmp;
        *tmp = swap;
        vm->script_gen = gen; /* 代次单调，读档装帧可检测 */
    }
    ogs2_vm_free(tmp);
    return OGS2_OK;
}

uint32_t ogs2_vm_script_gen(const ogs2_vm *vm)
{
    return vm ? vm->script_gen : 0;
}
uint32_t ogs2_vm_unknown_count(const ogs2_vm *vm) { return vm ? vm->unknown_count : 0; }
uint32_t ogs2_vm_name_lookup_miss(const ogs2_vm *vm) { return vm ? vm->name_lookup_miss : 0; }

/* ---------- 原版存档全量状态快照（见 ogs2_vm.h） ---------- */

uint32_t ogs2_vm_top_instr_offset(const ogs2_vm *vm, uint32_t ip)
{
    ogs2_instr ins;
    if (!vm || vm->frame_count == 0)
        return 0;
    if (ogs2_scw_instr_at(vm->frames[vm->frame_count - 1].scw, ip,
                          &ins) != OGS2_OK)
        return 0;
    return ins.offset;
}

ogs2_err ogs2_vm_export_state(const ogs2_vm *vm, int32_t *v5000,
                              int32_t *g5000, uint8_t *s500x128,
                              ogs2_vm_frame_state *frames,
                              uint32_t *frame_count)
{
    uint32_t i, j;
    if (!vm)
        return OGS2_ERR_INVAL;
    if (v5000)
        memcpy(v5000, vm->vars_v, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    if (g5000)
        memcpy(g5000, vm->vars_g, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    if (s500x128) {
        memset(s500x128, 0, OGS2_VM_STR_COUNT * OGS2_VM_STR_MAX);
        for (i = 0; i < OGS2_VM_STR_COUNT; i++) {
            size_t len = vm->str_var_lens[i];
            if (len > OGS2_VM_STR_MAX - 1)
                len = OGS2_VM_STR_MAX - 1;
            if (len && vm->str_vars[i])
                memcpy(s500x128 + i * OGS2_VM_STR_MAX, vm->str_vars[i], len);
        }
    }
    if (frames) {
        if (!frame_count)
            return OGS2_ERR_INVAL;
        for (i = 0; i < vm->frame_count; i++) {
            const ogs2_frame *fr = &vm->frames[i];
            ogs2_vm_frame_state *out = &frames[i];
            memset(out, 0, sizeof(*out));
            snprintf(out->name, sizeof(out->name), "%s", fr->name);
            out->ip = fr->ip;
            {   /* 帧 +4/+0x14 字节偏移（原版 ctx FUN_0040fac0/8f） */
                ogs2_instr ins;
                if (ogs2_scw_instr_at(fr->scw, fr->ip, &ins) == OGS2_OK)
                    out->ip_offset = ins.offset;
                if (fr->gosub_valid &&
                    ogs2_scw_instr_at(fr->scw, fr->gosub_ip, &ins) == OGS2_OK)
                    out->gosub_offset = ins.offset;
            }
            out->gosub_ip = fr->gosub_ip;
            out->gosub_valid = fr->gosub_valid;
            out->if_count = fr->if_count;
            for (j = 0; j < fr->if_count && j < OGS2_VM_STATE_IFS; j++) {
                out->if_depth[j] = fr->ifs[j].depth;
                out->if_taken[j] = (uint8_t)(fr->ifs[j].taken != 0);
            }
        }
        /* 选择肢等待/收集中：顶帧 ip 回退到 SEL_START(145/146)，读档后
           重新收集（原版结构体无选择肢状态）。找不到则保持原 ip。 */
        if ((vm->pending_choice || vm->collecting) && vm->frame_count > 0) {
            const ogs2_frame *fr = &vm->frames[vm->frame_count - 1];
            uint32_t ip = fr->ip;
            while (ip > 0) {
                ogs2_instr instr;
                ip--;
                if (ogs2_scw_instr_at(fr->scw, ip, &instr) != OGS2_OK)
                    break;
                if (instr.opcode == 145 || instr.opcode == 146) {
                    frames[vm->frame_count - 1].ip = ip;
                    frames[vm->frame_count - 1].ip_offset = instr.offset;
                    break;
                }
                if (instr.opcode == 147)
                    continue; /* SEL_END 本身 */
                /* 选择肢块内只有 SEL_ITEM(148)/条件等，跨过其它
                   阻塞类指令说明不在块内，放弃回退 */
                if (instr.opcode == 103 || instr.opcode == 104 ||
                    instr.opcode == 78 || instr.opcode == 88)
                    break;
            }
        }
        *frame_count = vm->frame_count;
    }
    return OGS2_OK;
}

static ogs2_err vm_import_raw(ogs2_vm *vm, const int32_t *v5000,
                              const int32_t *g5000,
                              const uint8_t *s500x128,
                              const ogs2_vm_frame_state *frames,
                              uint32_t frame_count)
{
    uint32_t i, j;
    if (v5000)
        memcpy(vm->vars_v, v5000, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    if (g5000)
        memcpy(vm->vars_g, g5000, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    if (s500x128) {
        for (i = 0; i < OGS2_VM_STR_COUNT; i++) {
            const uint8_t *slot = s500x128 + i * OGS2_VM_STR_MAX;
            size_t len = 0;
            while (len < OGS2_VM_STR_MAX && slot[len])
                len++;
            free(vm->str_vars[i]);
            vm->str_vars[i] = NULL;
            vm->str_var_lens[i] = 0;
            if (len) {
                vm->str_vars[i] = (uint8_t *)malloc(len);
                if (!vm->str_vars[i])
                    return OGS2_ERR_NOMEM;
                memcpy(vm->str_vars[i], slot, len);
                vm->str_var_lens[i] = len;
            }
        }
    }
    if (frames) {
        if (frame_count == 0 || frame_count > OGS2_VM_FRAMES)
            return OGS2_ERR_FORMAT;
        clear_choices(vm);
        vm->collecting = 0;
        vm->pending_choice = 0;
        vm->done = 0;
        vm->frame_count = 0;
        for (i = 0; i < frame_count; i++) {
            const ogs2_vm_frame_state *in = &frames[i];
            const ogs2_scw *scw = NULL;
            ogs2_frame *fr;
            ogs2_err err;
            size_t name_len = strlen(in->name);
            if (name_len == 0 || name_len >= OGS2_VM_NAME_MAX ||
                in->if_count > OGS2_VM_IFS)
                return OGS2_ERR_FORMAT;
            err = load_named(vm, (const uint8_t *)in->name, name_len, &scw);
            if (err != OGS2_OK || !scw || in->ip > scw->instr_count ||
                (in->gosub_valid && in->gosub_ip > scw->instr_count))
                return OGS2_ERR_FORMAT;
            err = push_script(vm, scw, (const uint8_t *)in->name, name_len);
            if (err != OGS2_OK)
                return err;
            fr = &vm->frames[vm->frame_count - 1];
            fr->ip = in->ip;
            fr->gosub_valid = in->gosub_valid != 0;
            fr->gosub_ip = in->gosub_ip;
            fr->if_count = in->if_count;
            for (j = 0; j < in->if_count; j++) {
                fr->ifs[j].depth = in->if_depth[j];
                fr->ifs[j].taken = in->if_taken[j] != 0;
            }
        }
    }
    vm->last_error = OGS2_OK;
    return OGS2_OK;
}

ogs2_err ogs2_vm_import_state(ogs2_vm *vm, const int32_t *v5000,
                              const int32_t *g5000,
                              const uint8_t *s500x128,
                              const ogs2_vm_frame_state *frames,
                              uint32_t frame_count)
{
    ogs2_vm *tmp;
    ogs2_vm swap;
    ogs2_err err;
    if (!vm)
        return OGS2_ERR_INVAL;
    /* 原子提交：先在副本上导入（副本深拷贝变量/字符串/帧），
       全部成功才与当前 VM 交换。 */
    tmp = ogs2_vm_new(&vm->host);
    if (!tmp)
        return OGS2_ERR_NOMEM;
    tmp->rng = vm->rng;
    tmp->script_gen = vm->script_gen;
    tmp->sys_flag = vm->sys_flag;
    tmp->done = vm->done;
    tmp->collecting = vm->collecting;
    tmp->pending_choice = vm->pending_choice;
    memcpy(tmp->vars_v, vm->vars_v, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    memcpy(tmp->vars_g, vm->vars_g, OGS2_VM_VAR_COUNT * sizeof(int32_t));
    {
        uint32_t i;
        for (i = 0; i < OGS2_VM_STR_COUNT; i++) {
            if (vm->str_var_lens[i] && vm->str_vars[i]) {
                tmp->str_vars[i] =
                    (uint8_t *)malloc(vm->str_var_lens[i]);
                if (!tmp->str_vars[i]) {
                    ogs2_vm_free(tmp);
                    return OGS2_ERR_NOMEM;
                }
                memcpy(tmp->str_vars[i], vm->str_vars[i],
                       vm->str_var_lens[i]);
                tmp->str_var_lens[i] = vm->str_var_lens[i];
            }
        }
        tmp->frame_count = vm->frame_count;
        memcpy(tmp->frames, vm->frames,
               vm->frame_count * sizeof(ogs2_frame));
        tmp->choice_count = vm->choice_count;
        for (i = 0; i < vm->choice_count && i < OGS2_VM_CHOICES; i++) {
            tmp->choices[i] = vm->choices[i];
            tmp->choices[i].owned_text = NULL;
            if (vm->choices[i].owned_text) {
                /* 空文本 owned 亦须深拷贝，否则 text 指向旧 VM
                   释放后的 owned_text（悬空）。 */
                tmp->choices[i].owned_text = (uint8_t *)malloc(
                    vm->choices[i].text_len ? vm->choices[i].text_len : 1);
                if (!tmp->choices[i].owned_text) {
                    ogs2_vm_free(tmp);
                    return OGS2_ERR_NOMEM;
                }
                memcpy(tmp->choices[i].owned_text,
                       vm->choices[i].owned_text,
                       vm->choices[i].text_len);
                tmp->choices[i].text = tmp->choices[i].owned_text;
            }
        }
    }
    err = vm_import_raw(tmp, v5000, g5000, s500x128, frames, frame_count);
    if (err != OGS2_OK) {
        ogs2_vm_free(tmp);
        return err;
    }
    swap = *vm;
    *vm = *tmp;
    *tmp = swap;
    ogs2_vm_free(tmp);
    return OGS2_OK;
}
