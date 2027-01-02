#include "ogs_gswin5.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* GsWin5 VM 骨架：表达式逆波兰求值 + 流程 opcode 内部处理，
   其余 99 opcode 以事件抛给壳层（渲染/音频/菜单接线后续）。
   语义出处见 ogs_gswin5.h VM 段注释。 */

static int32_t *var_array(ogs5_vm *vm, int kind)
{
    return kind == 2 ? vm->var2 : kind == 4 ? vm->var4 : NULL;
}
static char *str_slot(ogs5_vm *vm, int kind, int index)
{
    char *base = kind == 0x20 ? vm->str20 : kind == 0x40 ? vm->str40 : NULL;
    if (!base || index < 0 || index >= OGS5_STR_COUNT)
        return NULL;
    return base + (size_t)index * OGS5_STR_SIZE;
}

static int value_int(ogs5_vm *vm, const ogs5_value *v, int32_t *out)
{
    int32_t *arr;
    if (v->var_kind == 2 || v->var_kind == 4) {
        arr = var_array(vm, v->var_kind);
        if (!arr || v->var_index < 0 || v->var_index >= OGS5_VAR_COUNT)
            return 0;
        *out = arr[v->var_index];
        return 1;
    }
    if (v->type == 1) {
        *out = v->i;
        return 1;
    }
    return 0;
}

/* variant 类型即 token kind：左字符串类走字符串语义
   （FUN_00451fb0 拼接、比较 strcmp、&&/|| 非空为真）。 */
static int is_str_class(const ogs5_value *v)
{
    return v->type == 2 || v->type == 3 ||
           v->var_kind == 0x20 || v->var_kind == 0x40;
}
static const char *value_str(ogs5_vm *vm, const ogs5_value *v,
                             char *tmp, size_t cap)
{
    int32_t i;
    if (v->s)
        return v->s;
    if (value_int(vm, v, &i)) {
        /* int 转字符串（原版 FUN_00451b30 反向转换的对应物） */
        char rev[16];
        int n = 0, neg = i < 0;
        uint32_t u = neg ? 0u - (uint32_t)i : (uint32_t)i;
        size_t k = 0;
        do { rev[n++] = (char)('0' + u % 10); u /= 10; } while (u);
        if (neg && k + 1 < cap) tmp[k++] = '-';
        while (n > 0 && k + 1 < cap) tmp[k++] = rev[--n];
        tmp[k] = 0;
        return tmp;
    }
    tmp[0] = 0;
    return tmp;
}
static int value_truthy(ogs5_vm *vm, const ogs5_value *v)
{
    int32_t i;
    if (is_str_class(v))
        return v->s && v->s[0] != 0;
    return value_int(vm, v, &i) && i != 0;
}

static int assign_value(ogs5_vm *vm, const ogs5_value *dst,
                        const ogs5_value *src)
{
    int32_t *arr;
    char *slot;
    int32_t v;
    if (dst->var_kind == 2 || dst->var_kind == 4) {
        arr = var_array(vm, dst->var_kind);
        if (!arr || dst->var_index < 0 || dst->var_index >= OGS5_VAR_COUNT)
            return 0;
        if (!value_int(vm, src, &v))
            v = 0; /* 字符串转 int 原版为 0 */
        arr[dst->var_index] = v;
        return 1;
    }
    slot = str_slot(vm, dst->var_kind, dst->var_index);
    if (slot) {
        char tmp[32];
        const char *src_s = value_str(vm, src, tmp, sizeof(tmp));
        if (src_s != slot) {
            strncpy(slot, src_s, OGS5_STR_SIZE - 1);
            slot[OGS5_STR_SIZE - 1] = 0;
        }
        return 1;
    }
    return 0;
}

ogs2_err ogs5_vm_eval(ogs5_vm *vm, const ogs5_scw *scw,
                      const ogs5_inst *inst, int arg, ogs5_value *out)
{
    ogs5_value stack[OGS5_MAX_TOKENS];
    int sp = 0, t, n;

    if (!vm || !scw || !inst || !out || arg < 0 || arg >= inst->arg_count)
        return OGS2_ERR_INVAL;
    memset(out, 0, sizeof(*out));
    if (inst->arg_omitted[arg])
        return OGS2_OK;
    n = inst->arg_tok_count[arg];
    for (t = 0; t < n; t++) {
        uint32_t kind = inst->args[arg][t].kind;
        int32_t val = inst->args[arg][t].val;
        if (kind == 1) {
            if (sp >= OGS5_MAX_TOKENS) return OGS2_ERR_RANGE;
            memset(&stack[sp], 0, sizeof(stack[sp]));
            stack[sp].type = 1;
            stack[sp].i = val;
            sp++;
        } else if (kind == 2 || kind == 4 || kind == 0x20 || kind == 0x40) {
            int32_t idx;
            if (sp < 1 || !value_int(vm, &stack[sp - 1], &idx))
                return OGS2_ERR_FORMAT;
            memset(&stack[sp - 1], 0, sizeof(stack[sp - 1]));
            stack[sp - 1].var_kind = (int)kind;
            stack[sp - 1].var_index = idx;
            if (kind == 0x20 || kind == 0x40) {
                stack[sp - 1].type = 2;
                stack[sp - 1].s = str_slot(vm, (int)kind, idx);
            } else {
                int32_t v = 0;
                stack[sp - 1].type = 1;
                value_int(vm, &stack[sp - 1], &v);
                stack[sp - 1].i = v;
            }
        } else if (kind == 0x10 || kind == 0x100) {
            if (sp >= OGS5_MAX_TOKENS) return OGS2_ERR_RANGE;
            memset(&stack[sp], 0, sizeof(stack[sp]));
            stack[sp].type = kind == 0x10 ? 2 : 3;
            stack[sp].s = ogs5_scw_str(scw, (uint32_t)val);
            if (!stack[sp].s)
                return OGS2_ERR_FORMAT;
            sp++;
        } else if (kind == 0x1000) {
            int32_t a = 0, b = 0, r = 0;
            ogs5_value lhs, rhs;
            if (val == 22 || val == 44) { /* 一元 - / ~ */
                if (sp < 1)
                    return OGS2_ERR_FORMAT;
                if (!value_int(vm, &stack[sp - 1], &a))
                    a = 0; /* 字符串转 int 为 0 */
                stack[sp - 1].var_kind = 0;
                stack[sp - 1].type = 1;
                stack[sp - 1].s = NULL;
                stack[sp - 1].i = val == 22 ? (int32_t)(0u - (uint32_t)a)
                                             : ~a;
                continue;
            }
            if (sp < 2)
                return OGS2_ERR_FORMAT;
            rhs = stack[--sp];
            lhs = stack[sp - 1];
            if (val == 39) { /* = */
                if (!assign_value(vm, &lhs, &rhs))
                    return OGS2_ERR_FORMAT;
                if (lhs.var_kind == 0x20 || lhs.var_kind == 0x40) {
                    stack[sp - 1].type = 2;
                    stack[sp - 1].s =
                        str_slot(vm, lhs.var_kind, lhs.var_index);
                } else {
                    value_int(vm, &lhs, &r);
                    stack[sp - 1].i = r;
                    stack[sp - 1].type = 1;
                    stack[sp - 1].s = NULL;
                }
                continue;
            }
            if (is_str_class(&lhs) && (val == 20 || val == 53)) {
                /* 字符串拼接（53 为 += 并写回字符串变量） */
                char lbuf[OGS5_STR_SIZE], tmp[32];
                const char *ls = value_str(vm, &lhs, tmp, sizeof(tmp));
                const char *rs = value_str(vm, &rhs, tmp, sizeof(tmp));
                size_t ll, rl;
                strncpy(lbuf, ls, sizeof(lbuf) - 1);
                lbuf[sizeof(lbuf) - 1] = 0;
                if (rs == tmp) { /* rhs 已格式化进 tmp，ls 在 lbuf 安全 */ }
                ll = strlen(lbuf);
                rl = strlen(rs);
                if (ll + rl >= OGS5_STR_SIZE)
                    rl = OGS5_STR_SIZE - 1 - ll;
                memset(&stack[sp - 1], 0, sizeof(stack[sp - 1]));
                memcpy(stack[sp - 1].buf, lbuf, ll);
                memcpy(stack[sp - 1].buf + ll, rs, rl);
                stack[sp - 1].buf[ll + rl] = 0;
                stack[sp - 1].type = 2;
                stack[sp - 1].s = stack[sp - 1].buf;
                if (val == 53)
                    assign_value(vm, &lhs, &stack[sp - 1]);
                continue;
            }
            if (is_str_class(&lhs) && val >= 45 && val <= 50) {
                char tmp[32];
                const char *ls = value_str(vm, &lhs, tmp, sizeof(tmp));
                char lbuf[OGS5_STR_SIZE];
                const char *rs;
                int cmp;
                strncpy(lbuf, ls, sizeof(lbuf) - 1);
                lbuf[sizeof(lbuf) - 1] = 0;
                rs = value_str(vm, &rhs, tmp, sizeof(tmp));
                cmp = strcmp(lbuf, rs);
                /* 45> 46>= 47< 48<=：伪C 比较 helper 以栈顶(rhs)
                   为 ESI 做 rhs<lhs 等，脚本 NEXT/PREV 回绕逻辑
                   亦确证（此前大小号反，CG 鉴赏 NEXT 翻不了页） */
                r = val == 45 ? cmp > 0 : val == 46 ? cmp >= 0 :
                    val == 47 ? cmp < 0 : val == 48 ? cmp <= 0 :
                    val == 49 ? cmp != 0 : cmp == 0;
                memset(&stack[sp - 1], 0, sizeof(stack[sp - 1]));
                stack[sp - 1].type = 1;
                stack[sp - 1].i = r;
                continue;
            }
            if (val == 62 || val == 63) {
                r = val == 62 ? (value_truthy(vm, &lhs) &&
                                 value_truthy(vm, &rhs))
                              : (value_truthy(vm, &lhs) ||
                                 value_truthy(vm, &rhs));
                memset(&stack[sp - 1], 0, sizeof(stack[sp - 1]));
                stack[sp - 1].type = 1;
                stack[sp - 1].i = r;
                continue;
            }
            if (!value_int(vm, &lhs, &a))
                a = 0;
            if (!value_int(vm, &rhs, &b))
                b = 0;
            switch (val) {
            case 20: r = (int32_t)((uint32_t)a + (uint32_t)b); break;
            case 21: r = (int32_t)((uint32_t)a - (uint32_t)b); break;
            case 23: r = (int32_t)((uint32_t)a * (uint32_t)b); break;
            case 24: r = b == 0 ? a : (a == INT32_MIN && b == -1)
                                         ? INT32_MIN : a / b; break;
            case 25: r = a | b; break;
            case 26: r = a & b; break;
            case 27: r = a ^ b; break;
            case 43: r = b == 0 ? a : (a == INT32_MIN && b == -1)
                                         ? 0 : a % b; break;
            case 45: r = a > b; break;
            case 46: r = a >= b; break;
            case 47: r = a < b; break;
            case 48: r = a <= b; break;
            case 49: r = a != b; break;
            case 50: r = a == b; break;
            case 51: r = a >> (b & 31); break;
            case 52: r = (int32_t)((uint32_t)a << (b & 31)); break;
            case 53: case 54: case 55: case 56: case 57: case 58:
            case 59: case 60: case 61: {
                ogs5_value nv;
                r = val == 53 ? (int32_t)((uint32_t)a + (uint32_t)b) :
                    val == 54 ? (int32_t)((uint32_t)a - (uint32_t)b) :
                    val == 55 ? (int32_t)((uint32_t)a * (uint32_t)b) :
                    val == 56 ? (b == 0 ? a : (a == INT32_MIN && b == -1)
                                                  ? INT32_MIN : a / b) :
                    val == 57 ? a >> (b & 31) :
                    val == 58 ? (int32_t)((uint32_t)a << (b & 31)) :
                    val == 59 ? a & b : val == 60 ? a | b : a ^ b;
                memset(&nv, 0, sizeof(nv));
                nv.type = 1;
                nv.i = r;
                assign_value(vm, &lhs, &nv);
                break;
            }
            default: return OGS2_ERR_FORMAT;
            }
            memset(&stack[sp - 1], 0, sizeof(stack[sp - 1]));
            stack[sp - 1].type = 1;
            stack[sp - 1].i = r;
        } else {
            return OGS2_ERR_FORMAT;
        }
    }
    if (sp != 1)
        return OGS2_ERR_FORMAT;
    *out = stack[0];
    if (out->s == stack[0].buf)
        out->s = out->buf; /* 拼接结果自有缓冲随 out 拷贝重定位 */
    if (out->var_kind == 2 || out->var_kind == 4)
        value_int(vm, out, &out->i);
    return OGS2_OK;
}

ogs2_err ogs5_vm_init(ogs5_vm *vm, const ogs5_pak *pak)
{
    if (!vm || !pak)
        return OGS2_ERR_INVAL;
    memset(vm, 0, sizeof(*vm));
    vm->pak = pak;
    vm->str20 = (char *)calloc(OGS5_STR_COUNT, OGS5_STR_SIZE);
    vm->str40 = (char *)calloc(OGS5_STR_COUNT, OGS5_STR_SIZE);
    if (!vm->str20 || !vm->str40) {
        free(vm->str20);
        free(vm->str40);
        return OGS2_ERR_NOMEM;
    }
    return OGS2_OK;
}

void ogs5_vm_free(ogs5_vm *vm)
{
    int i;
    if (!vm)
        return;
    for (i = 0; i < vm->depth; i++)
        ogs5_scw_free(&vm->frames[i].scw);
    free(vm->str20);
    free(vm->str40);
    memset(vm, 0, sizeof(*vm));
}

static ogs2_err load_frame(ogs5_vm *vm, int slot, const char *script)
{
    ogs5_pak_entry entry;
    ogs5_scw tmp;
    ogs2_err err = ogs5_pak_find(vm->pak, script, &entry);
    if (err != OGS2_OK)
        return err;
    /* 先解析到临时 scw，成功才替换：损坏脚本不毁旧帧。 */
    memset(&tmp, 0, sizeof(tmp));
    err = ogs5_scw_load(entry.data, entry.size, &tmp);
    if (err != OGS2_OK)
        return err;
    ogs5_scw_free(&vm->frames[slot].scw);
    vm->frames[slot].scw = tmp;
    memcpy(vm->frames[slot].script, entry.name, 64);
    vm->frames[slot].script[64] = 0;
    vm->frames[slot].ip = 0;
    return OGS2_OK;
}

ogs2_err ogs5_vm_start(ogs5_vm *vm, const char *entry_script)
{
    int i;
    ogs2_err err;
    if (!vm || !entry_script)
        return OGS2_ERR_INVAL;
    /* 先装载入口帧（原子替换 frame0），失败保留旧栈/状态；
       成功后才清其余帧与会话状态。reset_pending 一并清，
       二次 start 不带上次 ENTRY/RET_RESET 的待复位。 */
    err = load_frame(vm, 0, entry_script);
    if (err != OGS2_OK)
        return err;
    for (i = 1; i < vm->depth; i++)
        ogs5_scw_free(&vm->frames[i].scw);
    vm->depth = 1;
    vm->done = 0;
    vm->sel_waiting = 0;
    vm->sel_active = 0;
    vm->sel_count = 0;
    vm->scene[0] = 0;
    vm->entry[0] = 0;
    vm->steps = 0;
    vm->if_depth = 0;
    vm->reset_pending = 0;
    return OGS2_OK;
}

static void pop_script(ogs5_vm *vm)
{
    ogs5_frame *frame = &vm->frames[--vm->depth];
    ogs5_scw_free(&frame->scw);
    vm->if_depth = vm->depth ? frame->caller_if.depth : 0;
    for (int level = 0; level < vm->if_depth; level++)
        vm->if_stack[level] = frame->caller_if.taken[level];
    vm->done = vm->depth == 0;
}

/* label 跳转同步 IF 深度（原版 FUN_00419834→FUN_0041a10c：
   深度设为目标块深度、taken 全置 1）。不做则 IF 内 GOTO
   深度 0 标签每轮泄漏 +1，存档/翻页循环约 31 轮后分支错乱。 */
static void jump_to(ogs5_vm *vm, ogs5_frame *fr, int at)
{
    int i, depth = 0;
    for (i = 0; i < at && i < (int)fr->scw.inst_count; i++) {
        ogs5_inst in;
        if (ogs5_scw_inst(&fr->scw, (uint32_t)i, &in) != OGS2_OK)
            break;
        if (in.opcode == 0x01BF) /* IF */
            depth++;
        else if (in.opcode == 0x01C2 && depth > 0) /* ENDIF */
            depth--;
    }
    if (depth > 31)
        depth = 31;
    vm->if_depth = depth;
    for (i = 0; i < depth; i++)
        vm->if_stack[i] = 1;
    fr->ip = (uint32_t)at;
}

ogs2_err ogs5_vm_step(ogs5_vm *vm, ogs5_event *ev)
{
    ogs5_frame *fr;
    ogs5_inst inst;
    const ogs5_op_info *info;
    ogs2_err err;
    unsigned remaining = 4096;
    int a;

    if (!vm || !ev)
        return OGS2_ERR_INVAL;
next_instruction:
    memset(ev, 0, sizeof(*ev));
    if (vm->done || vm->depth == 0) {
        vm->done = 1;
        return OGS2_OK;
    }
    if (!remaining)
        return OGS2_OK;
    fr = &vm->frames[vm->depth - 1];
    if (fr->ip >= fr->scw.inst_count) { /* 脚本跑完 = RET_SCR */
        pop_script(vm);
        goto next_instruction;
    }
    remaining--;
    err = ogs5_scw_inst(&fr->scw, fr->ip, &inst);
    if (err != OGS2_OK)
        return err;
    vm->steps++;
    ev->opcode = inst.opcode;
    info = ogs5_opcode_info(inst.opcode);
    ev->name = info ? info->name : NULL;
    ev->wait = info ? info->wait : 0;
    strncpy(ev->script, fr->script, 64);
    ev->inst_index = fr->ip;
    ev->arg_count = inst.arg_count;
    for (a = 0; a < inst.arg_count; a++) {
        ev->arg_omitted[a] = inst.arg_omitted[a];
        err = ogs5_vm_eval(vm, &fr->scw, &inst, a, &ev->args[a]);
        if (err != OGS2_OK)
            return err;
    }
    fr->ip++;

    switch (inst.opcode) {
    case 0x0009: /* END */
        pop_script(vm);
        goto next_instruction;
    case 0x00C8: /* SET：赋值已在表达式求值完成 */
        goto next_instruction;
    case 0x01BD: /* GOTO @label */
        if (ev->args[0].s) {
            int at = ogs5_scw_label(&fr->scw, ev->args[0].s);
            if (at < 0) return OGS2_ERR_FORMAT;
            jump_to(vm, fr, at);
        }
        goto next_instruction;
    case 0x01BE: /* GOTO_IF cond, @label */
        if (ev->arg_count >= 2 && ev->args[0].i != 0 && ev->args[1].s) {
            int at = ogs5_scw_label(&fr->scw, ev->args[1].s);
            if (at < 0) return OGS2_ERR_FORMAT;
            jump_to(vm, fr, at);
        }
        goto next_instruction;
    case 0x01BF: /* IF：压栈记录分支是否已执行（原版 sub_41A082/41A16B） */
        if (vm->if_depth < 31) /* 原版 taken 栈上限 31 */
            vm->if_stack[vm->if_depth++] =
                (ev->arg_count >= 1 && ev->args[0].i != 0) ? 1 : 0;
        if (ev->arg_count >= 1 && ev->args[0].i == 0 && inst.ctrl[2] > 0)
            fr->ip = (uint32_t)inst.ctrl[2]; /* 下一 ELIF/ELSE/ENDIF */
        goto next_instruction;
    case 0x01C0: /* ELIF：已有分支执行过则整段跳过，否则判条件 */
        if (vm->if_depth > 0 && vm->if_stack[vm->if_depth - 1]) {
            if (inst.ctrl[2] > 0)
                fr->ip = (uint32_t)inst.ctrl[2];
        } else if (ev->arg_count >= 1 && ev->args[0].i != 0) {
            if (vm->if_depth > 0)
                vm->if_stack[vm->if_depth - 1] = 1;
        } else if (inst.ctrl[2] > 0) {
            fr->ip = (uint32_t)inst.ctrl[2];
        }
        goto next_instruction;
    case 0x01C1: /* ELSE：已有分支执行过则跳 ENDIF */
        if (vm->if_depth > 0 && vm->if_stack[vm->if_depth - 1]) {
            if (inst.ctrl[2] > 0)
                fr->ip = (uint32_t)inst.ctrl[2];
        } else if (vm->if_depth > 0) {
            vm->if_stack[vm->if_depth - 1] = 1;
        }
        goto next_instruction;
    case 0x01C2: /* ENDIF */
        if (vm->if_depth > 0)
            vm->if_depth--;
        goto next_instruction;
    case 0x01C4: /* GOTO_LBL "script"：压栈调用 */
        if (vm->depth >= OGS5_CALL_MAX)
            return OGS2_ERR_RANGE;
        if (!ev->args[0].s)
            return OGS2_ERR_FORMAT;
        err = ogs5_vm_push_script(vm, ev->args[0].s);
        if (err != OGS2_OK) { /* 如 SysSceneMode02 包内缺失：容忍跳过 */
            vm->missing_scripts++;
        }
        goto next_instruction;
    case 0x01C3: /* CALL_SCR "script"：不压栈替换 */
        if (!ev->args[0].s)
            return OGS2_ERR_FORMAT;
        err = load_frame(vm, vm->depth - 1, ev->args[0].s);
        if (err != OGS2_OK)
            vm->missing_scripts++;
        goto next_instruction;
    case 0x0223: /* ENTRY_SCR "script"：登记入口（dispatch 547）后替换执行 */
        if (!ev->args[0].s)
            return OGS2_ERR_FORMAT;
        /* 先装载入口帧，失败不毁旧栈、不留 reset_pending。
           args[0].s 指向当前帧 scw 字符串表，load_frame 会释放它，
           先拷贝名字再装载（整合 ASan UAF）。 */
        {
            char entry_name[sizeof(vm->entry)];
            strncpy(entry_name, ev->args[0].s, sizeof(entry_name) - 1);
            entry_name[sizeof(entry_name) - 1] = 0;
            err = load_frame(vm, 0, entry_name);
            if (err != OGS2_OK)
                return err;
            strncpy(vm->entry, entry_name, sizeof(vm->entry) - 1);
        }
        vm->entry[sizeof(vm->entry) - 1] = 0;
        /* 原版 FUN_00424240 系统复位后新建上下文：清调用栈/IF/选择，
           只留入口帧（复位变量范围未完全确证，不清变量组） */
        {
            int i;
            for (i = 1; i < vm->depth; i++)
                ogs5_scw_free(&vm->frames[i].scw);
            vm->depth = 1;
            vm->if_depth = 0;
            vm->sel_active = 0;
            vm->sel_waiting = 0;
            vm->sel_count = 0;
            vm->reset_pending = 1; /* 后端 reset_all (418c67) */
        }
        goto next_instruction;
    case 0x01C6: /* RET_SCR：栈空原版报错后 Advance 继续，不停机 */
        if (vm->depth > 1)
            pop_script(vm);
        goto next_instruction;
    case 0x01C7: /* RET_MAIN：回根帧继续（真包 Main->SysReset->RET_MAIN
                     回 Main 下一条确证；伪 C 清深度后由根上下文恢复） */
    case 0x01C8: /* RET_RESET：清栈 + 后端 reset_all (418c67) */
        if (vm->depth > 1) {
            int i;
            for (i = 1; i < vm->depth; i++)
                ogs5_scw_free(&vm->frames[i].scw);
            vm->depth = 1;
        }
        vm->if_depth = 0;
        vm->sel_waiting = 0;
        vm->sel_active = 0;
        vm->sel_count = 0;
        if (inst.opcode == 0x01C8)
            vm->reset_pending = 1;
        goto next_instruction;
    case 0x01CC: /* SEL_START */
        vm->sel_active = 1;
        vm->sel_waiting = 0; /* 二次收集不带旧等待 */
        vm->sel_count = 0;
        goto next_instruction;
    case 0x01CE: /* SEL_ITEM "text", @label, ~：原版上限 10 项
                     （FUN_00416801 count<10），超出不收集 */
        if (vm->sel_active && vm->sel_count < 10) {
            int i = vm->sel_count++;
            strncpy(vm->sel_text[i], ev->args[0].s ? ev->args[0].s : "", 127);
            strncpy(vm->sel_label[i],
                    ev->arg_count > 1 && ev->args[1].s ? ev->args[1].s : "",
                    127);
        }
        goto next_instruction;
    case 0x01CD: /* SEL_END：等待选择；0 项直接放行不卡死 */
        vm->sel_active = 0;
        if (vm->sel_count == 0)
            goto next_instruction;
        vm->sel_waiting = 1;
        return OGS2_OK;
    case 0x00C9: { /* FLAG_FILL kind,start,count,val（dispatch 201） */
        int kind = (ev->arg_count > 0 && ev->args[0].i != 0) ? 4 : 2;
        int32_t *arr = var_array(vm, kind);
        int start = ev->arg_count > 1 ? ev->args[1].i : 0;
        int count = ev->arg_count > 2 ? ev->args[2].i : 0;
        int32_t val = ev->arg_count > 3 ? ev->args[3].i : 0;
        int i, lo, hi;
        /* 区间钳制：start/count 脚本可控，防 int 溢出与长循环 */
        lo = start < 0 ? 0 : start;
        hi = (int64_t)start + count > OGS5_VAR_COUNT
                 ? OGS5_VAR_COUNT
                 : (int)((int64_t)start + count);
        for (i = lo; i < hi; i++)
            arr[i] = val;
        goto next_instruction;
    }
    case 0x00CC: { /* STR_FILL kind,start,count：清空字符串槽（dispatch 204） */
        int kind = (ev->arg_count > 0 && ev->args[0].i != 0) ? 0x40 : 0x20;
        int start = ev->arg_count > 1 ? ev->args[1].i : 0;
        int count = ev->arg_count > 2 ? ev->args[2].i : 0;
        int i, lo, hi;
        lo = start < 0 ? 0 : start;
        hi = (int64_t)start + count > OGS5_STR_COUNT
                 ? OGS5_STR_COUNT
                 : (int)((int64_t)start + count);
        for (i = lo; i < hi; i++) {
            char *slot = str_slot(vm, kind, i);
            if (slot)
                slot[0] = 0;
        }
        goto next_instruction;
    }
    case 0x01C9: /* SCENE "标题"：记录后仍抛事件（存档标题/鉴赏用） */
        if (ev->args[0].s) {
            strncpy(vm->scene, ev->args[0].s, sizeof(vm->scene) - 1);
            vm->scene[sizeof(vm->scene) - 1] = 0;
        }
        return OGS2_OK;
    default:
        vm->stub_count++;
        return OGS2_OK;
    }
}

ogs2_err ogs5_vm_choose(ogs5_vm *vm, int index)
{
    ogs5_frame *fr;
    int at;
    if (!vm || !vm->sel_waiting || index < 0 || index >= vm->sel_count)
        return OGS2_ERR_INVAL;
    fr = &vm->frames[vm->depth - 1];
    at = ogs5_scw_label(&fr->scw, vm->sel_label[index]);
    if (at < 0)
        return OGS2_ERR_FORMAT;
    jump_to(vm, fr, at);
    vm->sel_waiting = 0;
    vm->sel_count = 0;
    return OGS2_OK;
}

ogs2_err ogs5_vm_push_script(ogs5_vm *vm, const char *script)
{
    ogs2_err err;
    ogs5_if_state *caller;
    if (!vm || !script || vm->depth >= OGS5_CALL_MAX)
        return OGS2_ERR_INVAL;
    err = load_frame(vm, vm->depth, script);
    if (err != OGS2_OK)
        return err;
    caller = &vm->frames[vm->depth].caller_if;
    caller->depth = (uint8_t)vm->if_depth;
    for (int level = 0; level < vm->if_depth; level++)
        caller->taken[level] = (uint8_t)vm->if_stack[level];
    vm->if_depth = 0;
    vm->depth++;
    vm->done = 0;
    return OGS2_OK;
}

ogs2_err ogs5_vm_pop_script(ogs5_vm *vm)
{
    if (!vm || vm->depth <= 1)
        return OGS2_ERR_RANGE;
    pop_script(vm);
    return OGS2_OK;
}

ogs2_err ogs5_vm_jump_label(ogs5_vm *vm, const char *label)
{
    ogs5_frame *fr;
    int at;
    if (!vm || !label || vm->depth == 0)
        return OGS2_ERR_INVAL;
    fr = &vm->frames[vm->depth - 1];
    at = ogs5_scw_label(&fr->scw, label);
    if (at < 0)
        return OGS2_ERR_FORMAT;
    jump_to(vm, fr, at);
    return OGS2_OK;
}
