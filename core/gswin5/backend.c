#include <stdlib.h>
#include <string.h>
#include "ogs_backend.h"
#include "ogs_gswin5.h"
#include "ogs2_audio.h"
#include "ogs2_text.h"

/* GsWin5 后端：99 opcode 事件接线（渲染/音频/菜单/等待）。
   语义出处：LILITH.EXE 调度器伪 C（dispatch 0x41D1B5）逐 case 对账 +
   外传 SCR 包 10,745 条指令参数普查；确证/推断分界见 docs/gswin5.md。
   画面 800x600 RGB565，图层 0..1023（原版 FUN_0040f2aa 上限 0x400），
   param[11] 为绘制优先级（小者在前：菜单 496~500、对话框 255、
   BG 槽 8096~8099、立绘事件层 65536）。资源按名在资源包中查找
   （IMG5 图 / OGG·WAVE 音），找不到时占位绘制不崩、计数上报。 */

#define LAYER_MAX 1024
#define BTN_MAX 128
#define RES_PAK_MAX 16
#define SNAP_MAX 128
#define LOOP_SLOTS 4
#define SE_SLOTS 32
#define UI_SE_CHAN (LOOP_SLOTS + SE_SLOTS - 1)

typedef struct {
    int used;
    int visible;
    int has_img;
    ogs2_image img;
    char name[65];
    int x, y, w, h;          /* 目标矩形（w/h=0 用图尺寸） */
    int sx, sy, sw, sh;      /* 源矩形（sw/sh=0 用整图） */
    int alpha;               /* 0..256 */
    int solid;               /* 无图纯色层颜色（RGB565），-1=无 */
    int param[44];           /* SPR_PARAM 1..42 */
    int anim_type;           /* 0 无，1 淡入，2 淡出，3 移动 */
    int anim_dur, anim_elapsed;
    int anim_from, anim_to;  /* alpha 起止 */
    int grid_cols, grid_rows, grid_step;
} layer5;

typedef struct {
    int used;
    int id;
    int x, y, w, h;
    int sx, sy, sx2, sy2;    /* chip 源坐标：常态/悬停 */
    int enabled;             /* MENU_ONKEY kind != 0 */
    char label[64];
    int flag3, flag11;       /* MENU_FLAG */
    int group, group_val;    /* MENU_GROUP */
    int ex_used, ex_x, ex_y, ex_w, ex_h, ex_sx, ex_sy;
    int img_sub, img_alpha, img_z; /* MENU_BTN_IMG */
} btn5;

typedef struct {
    int used;
    int depth;
    char script[OGS5_CALL_MAX][65];
    uint32_t ip[OGS5_CALL_MAX];
    ogs5_if_state caller_if[OGS5_CALL_MAX];
    int32_t *var4;          /* var2 不回滚（系统标志保留现值） */
    char *str40;            /* kind0x40 字符串 500x512 */
    int if_stack[32];
    int if_depth;
    int sel_active, sel_count, sel_waiting;
    char sel_text[OGS5_SEL_MAX][128];
    char sel_label[OGS5_SEL_MAX][128];
    char scene[128];
    char entry[65];
    char bg_name[65];
    /* MSG 等待中快存（折叠菜单快存）：ip 已越过 MSG 指令，
       不存正文读档就会跳过当前句。菜单等待不存（按钮未快照）。 */
    char msg_buf[512];
    int msg_id, msg_waiting, win_visible, ui_hidden;
} snap5;

typedef struct {
    ogs2_fb fb;
    uint16_t *pixels;
    uint32_t gen;
    ogs5_pak pak;            /* 脚本包 */
    int pak_open;
    ogs5_pak res[RES_PAK_MAX];
    int res_count;
    ogs5_vm vm;
    int vm_ready;
    ogs2_audio *audio;
    const ogs2_atlas *atlas;
    int encoding;            /* ogs2_text_encoding，默认 CP936 */
    layer5 *layers;
    btn5 btns[BTN_MAX];
    int menu_chip_layer;
    int menu_base;
    int menu_z;
    int menu_hover;          /* btn index，-1 无 */
    int sel_hover;           /* SEL 光标，-1 无（原版 +0x5a3c） */
    int menu_scroll;
    int menu_visible;
    int dirty;
    char menu_cancel[64];
    char title_se[65];
    int wait_kind;
    int wait_ms;             /* TIMER 剩余 */
    int wait_chan;
    ogs2_textbox box;
    char msg_buf[512];
    int msg_id;
    int win_visible;
    int ui_hidden;
    int cfg_opt[2];
    int config[128];         /* SysEnv 配置值（默认见下） */
    int root_flag;
    int staff_exit[2];
    char staff_label[64];
    uint64_t events, missing_res, unknown_ops;
    int last_save_slot;
    snap5 snaps[SNAP_MAX];
    ogs5_save_cb save_cb;
    void *save_user;
    char bg_name[65];
    int in_sys_title;       /* 回标题 reset_all 边沿检测 */
} impl5;


static int arg_i(const ogs5_event *ev, int idx, int def)
{
    if (idx < 0 || idx >= ev->arg_count || ev->arg_omitted[idx])
        return def;
    return ev->args[idx].i;
}
static const char *arg_s(const ogs5_event *ev, int idx)
{
    if (idx < 0 || idx >= ev->arg_count || ev->arg_omitted[idx])
        return NULL;
    return ev->args[idx].s;
}
static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static layer5 *layer_get(impl5 *im, int id)
{
    layer5 *l;
    if (id < 0 || id >= LAYER_MAX)
        return NULL;
    l = &im->layers[id];
    if (!l->used) {
        memset(l, 0, sizeof(*l));
        l->used = 1;
        l->alpha = 256;
        l->solid = -1;
        l->param[11] = 32768;
    }
    return l;
}

static int find_res(impl5 *im, const char *name, ogs5_pak_entry *entry)
{
    int i;
    if (!name || !name[0])
        return 0;
    for (i = im->res_count - 1; i >= 0; i--)
        if (ogs5_pak_find(&im->res[i], name, entry) == OGS2_OK)
            return 1;
    if (im->pak_open && ogs5_pak_find(&im->pak, name, entry) == OGS2_OK)
        return 1;
    return 0;
}

/* 把资源图载入图层；找不到/解码失败则占位（纯色）并计数，不崩。 */
static void layer_load_image(impl5 *im, layer5 *l, const char *name)
{
    ogs5_pak_entry entry;
    ogs2_image img;
    if (!l)
        return;
    if (l->has_img) {
        ogs2_image_free(&l->img);
        l->has_img = 0;
    }
    memset(&l->img, 0, sizeof(l->img));
    strncpy(l->name, name ? name : "", sizeof(l->name) - 1);
    l->name[sizeof(l->name) - 1] = 0;
    if (find_res(im, name, &entry) &&
        ((ogs5_img_is(entry.data, entry.size) &&
          ogs5_img_decode(entry.data, entry.size, &img) == OGS2_OK) ||
         ogs2_grp_decode(entry.data, entry.size, &img) == OGS2_OK)) {
        l->img = img;
        l->has_img = 1;
        l->solid = -1;
        if (l->w == 0)
            l->w = img.width;
        if (l->h == 0)
            l->h = img.height;
        return;
    }
    im->missing_res++;
    l->solid = 0x2104; /* 深灰占位 */
    if (l->w == 0)
        l->w = 800;
    if (l->h == 0)
        l->h = 600;
}

static void layer_anim(layer5 *l, int type, int dur_ms, int from, int to)
{
    if (!l)
        return;
    l->anim_type = type;
    l->anim_dur = dur_ms > 0 ? dur_ms : 0;
    l->anim_elapsed = 0;
    l->anim_from = from;
    l->anim_to = to;
    l->alpha = dur_ms > 0 ? from : to;
    if (dur_ms <= 0)
        l->anim_type = 0;
}

/* 动画类型归类（样本确证的取值）：6/25/33 淡入，7/16/23/24/27/32 淡出。 */
static int anim_is_in(int type)
{
    return type == 6 || type == 25 || type == 33 || type == 1;
}

static void play_sound(impl5 *im, ogs2_audio_kind kind, int chan,
                       const char *name, int loop, int atten,
                       int32_t loop_point)
{
    ogs5_pak_entry entry;
    if (!im->audio || !name)
        return;
    if (!find_res(im, name, &entry)) {
        im->missing_res++;
        return;
    }
    if (ogs2_audio_play_chan(im->audio, kind, chan, entry.data, entry.size,
                             loop, atten, 0, loop_point) != OGS2_OK)
        im->missing_res++;
}
static int loop_chan(int chan)
{
    return chan >= 0 && chan < LOOP_SLOTS ? chan : -1;
}

static int se_chan(int chan)
{
    return chan >= 0 && chan < SE_SLOTS ? LOOP_SLOTS + chan : -1;
}

static btn5 *btn_get(impl5 *im, int id, int create)
{
    int i;
    for (i = 0; i < BTN_MAX; i++)
        if (im->btns[i].used && im->btns[i].id == id)
            return &im->btns[i];
    if (!create)
        return NULL;
    for (i = 0; i < BTN_MAX; i++)
        if (!im->btns[i].used) {
            memset(&im->btns[i], 0, sizeof(btn5));
            im->btns[i].used = 1;
            im->btns[i].id = id;
            im->btns[i].enabled = 1;
            return &im->btns[i];
        }
    return NULL;
}

/* FUN_00418c67 reset_all 对应：清 layers/btns/audio/wait/menu/msg/
   ui/root/cfg_opt/staff，var4 只清指定下标 90/93/107/108/109，
   不清 var2/str20/config/res 包。clear_snaps 时连快照一并清
   （attach 二次全复位）；读档/回标题保留快照。 */
static void reset_var4_418c67(impl5 *im)
{
    static const int idx[] = {90, 93, 107, 108, 109};
    size_t i;
    if (!im->vm_ready && !im->vm.str20)
        return;
    for (i = 0; i < sizeof(idx) / sizeof(idx[0]); i++)
        im->vm.var4[idx[i]] = 0;
}
static void reset_backend_state(impl5 *im, int clear_snaps)
{
    int i;
    for (i = 0; i < LAYER_MAX; i++) {
        if (im->layers[i].has_img)
            ogs2_image_free(&im->layers[i].img);
        memset(&im->layers[i], 0, sizeof(layer5));
        im->layers[i].alpha = 256;
        im->layers[i].solid = -1;
        im->layers[i].param[11] = 32768;
    }
    memset(im->btns, 0, sizeof(im->btns));
    if (im->audio)
        ogs2_audio_stop_all(im->audio);
    if (clear_snaps) {
        for (i = 0; i < SNAP_MAX; i++) {
            free(im->snaps[i].var4);
            free(im->snaps[i].str40);
            memset(&im->snaps[i], 0, sizeof(snap5));
        }
    }
    im->menu_chip_layer = -1;
    im->menu_base = 0; im->menu_z = 0;
    im->menu_hover = -1; im->sel_hover = -1;
    im->menu_scroll = 0; im->menu_visible = 0;
    im->menu_cancel[0] = 0; im->title_se[0] = 0;
    im->wait_kind = OGS5_WAIT_NONE;
    im->wait_ms = 0; im->wait_chan = -1;
    ogs2_textbox_clear(&im->box);
    im->msg_buf[0] = 0; im->msg_id = -1;
    im->win_visible = 1; im->ui_hidden = 0;
    im->cfg_opt[0] = im->cfg_opt[1] = 0;
    im->root_flag = 0;
    im->staff_exit[0] = im->staff_exit[1] = 0;
    im->staff_label[0] = 0;
    im->bg_name[0] = 0;
    im->in_sys_title = 0;
    im->dirty = 1;
}

static void snapshot_save(impl5 *im, int slot)
{
    snap5 *sn;
    int i;
    if (slot < 0 || slot >= SNAP_MAX || !im->vm_ready)
        return;
    sn = &im->snaps[slot];
    if (!sn->var4 || !sn->str40) {
        int32_t *nv = sn->var4;
        char *ns = sn->str40;
        if (!nv)
            nv = (int32_t *)malloc(sizeof(im->vm.var4));
        if (!ns)
            ns = (char *)malloc((size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
        if (!nv || !ns) {
            if (nv != sn->var4) free(nv);
            if (ns != sn->str40) free(ns);
            return; /* 分配失败不提交半个快照 */
        }
        sn->var4 = nv;
        sn->str40 = ns;
    }
    memcpy(sn->var4, im->vm.var4, sizeof(im->vm.var4));
    memcpy(sn->str40, im->vm.str40,
           (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    sn->depth = im->vm.depth;
    for (i = 0; i < im->vm.depth && i < OGS5_CALL_MAX; i++) {
        strncpy(sn->script[i], im->vm.frames[i].script, 64);
        sn->script[i][64] = 0;
        sn->ip[i] = im->vm.frames[i].ip;
        sn->caller_if[i] = im->vm.frames[i].caller_if;
    }
    memcpy(sn->if_stack, im->vm.if_stack, sizeof(sn->if_stack));
    sn->if_depth = im->vm.if_depth;
    sn->sel_active = im->vm.sel_active;
    sn->sel_count = im->vm.sel_count;
    sn->sel_waiting = im->vm.sel_waiting;
    memcpy(sn->sel_text, im->vm.sel_text, sizeof(sn->sel_text));
    memcpy(sn->sel_label, im->vm.sel_label, sizeof(sn->sel_label));
    memcpy(sn->scene, im->vm.scene, sizeof(sn->scene));
    memcpy(sn->entry, im->vm.entry, sizeof(sn->entry));
    memcpy(sn->bg_name, im->bg_name, sizeof(sn->bg_name));
    memcpy(sn->msg_buf, im->msg_buf, sizeof(sn->msg_buf));
    sn->msg_id = im->msg_id;
    sn->msg_waiting = im->wait_kind == OGS5_WAIT_MSG;
    sn->win_visible = im->win_visible;
    sn->ui_hidden = im->ui_hidden;
    sn->used = 1;
}

static int snapshot_load(impl5 *im, int slot)
{
    snap5 *sn;
    int i;
    if (slot < 0 || slot >= SNAP_MAX)
        return 0;
    sn = &im->snaps[slot];
    if (!sn->used || sn->depth == 0 || sn->depth > OGS5_CALL_MAX ||
        !sn->var4 || !sn->str40)
        return 0;
    /* 先全校验脚本存在/可解析/ip 不越界，失败不推进、
       不改当前状态（reset 后才发现坏脚本会毁当前运行）。 */
    for (i = 0; i < sn->depth; i++) {
        ogs5_pak_entry entry;
        ogs5_scw tmp;
        if (!sn->script[i][0] ||
            ogs5_pak_find(&im->pak, sn->script[i], &entry) != OGS2_OK)
            return 0;
        memset(&tmp, 0, sizeof(tmp));
        if (ogs5_scw_load(entry.data, entry.size, &tmp) != OGS2_OK)
            return 0;
        if (sn->ip[i] > tmp.inst_count) {
            ogs5_scw_free(&tmp);
            return 0;
        }
        ogs5_scw_free(&tmp);
    }
    /* 图层/菜单/音频清理（保留快照本身），var2 不回滚；
       cfg_opt 是脚本守卫变量，读档不清（reset_all 才清）。 */
    {
        int keep_cfg_opt[2] = {im->cfg_opt[0], im->cfg_opt[1]};
        reset_backend_state(im, 0);
        im->cfg_opt[0] = keep_cfg_opt[0];
        im->cfg_opt[1] = keep_cfg_opt[1];
    }
    if (ogs5_vm_start(&im->vm, sn->script[0]) != OGS2_OK)
        return 0;
    for (i = 1; i < sn->depth; i++)
        if (ogs5_vm_push_script(&im->vm, sn->script[i]) != OGS2_OK)
            return 0;
    for (i = 0; i < im->vm.depth && i < sn->depth; i++) {
        im->vm.frames[i].ip = sn->ip[i]; /* 预校验已保证不越界 */
        im->vm.frames[i].caller_if = sn->caller_if[i];
    }
    memcpy(im->vm.var4, sn->var4, sizeof(im->vm.var4));
    memcpy(im->vm.str40, sn->str40,
           (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    memcpy(im->vm.if_stack, sn->if_stack, sizeof(im->vm.if_stack));
    im->vm.if_depth = sn->if_depth;
    im->vm.sel_active = sn->sel_active;
    im->vm.sel_count = sn->sel_count;
    im->vm.sel_waiting = sn->sel_waiting;
    memcpy(im->vm.sel_text, sn->sel_text, sizeof(im->vm.sel_text));
    memcpy(im->vm.sel_label, sn->sel_label, sizeof(im->vm.sel_label));
    strncpy(im->vm.scene, sn->scene, sizeof(im->vm.scene) - 1);
    im->vm.scene[sizeof(im->vm.scene) - 1] = 0;
    strncpy(im->vm.entry, sn->entry, sizeof(im->vm.entry) - 1);
    im->vm.entry[sizeof(im->vm.entry) - 1] = 0;
    if (sn->bg_name[0]) {
        layer5 *bg = layer_get(im, 591);
        layer_load_image(im, bg, sn->bg_name);
        bg->visible = 1;
        bg->param[11] = 90000;
        strncpy(im->bg_name, sn->bg_name, sizeof(im->bg_name) - 1);
    }
    im->wait_kind = sn->sel_waiting ? OGS5_WAIT_SEL : OGS5_WAIT_NONE;
    im->sel_hover = -1;
    im->wait_chan = -1;
    im->box.visible = 0;
    im->ui_hidden = sn->ui_hidden;
    if (sn->msg_waiting && sn->msg_buf[0]) {
        memcpy(im->msg_buf, sn->msg_buf, sizeof(im->msg_buf));
        im->msg_id = sn->msg_id;
        ogs2_textbox_set(&im->box, (const uint8_t *)im->msg_buf,
                         strlen(im->msg_buf),
                         (ogs2_text_encoding)im->encoding);
        im->win_visible = sn->win_visible;
        im->wait_kind = OGS5_WAIT_MSG;
    }
    im->dirty = 1;
    return 1;
}

/* 处理一个 VM 事件；返回 1 表示进入等待（本轮 update 停）。 */
static int handle_event(impl5 *im, const ogs5_event *ev)
{
    int a0 = arg_i(ev, 0, 0), a1 = arg_i(ev, 1, 0), a2 = arg_i(ev, 2, 0);
    int a3 = arg_i(ev, 3, 0), a4 = arg_i(ev, 4, 0), a5 = arg_i(ev, 5, 0);
    const char *s0 = arg_s(ev, 0), *s1 = arg_s(ev, 1);
    layer5 *l;

    im->events++;
    im->dirty = 1;
    switch (ev->opcode) {
    /* ---- 系统 ---- */
    case 0x00CE: /* CFG_SET idx,val,... */
        if (a0 >= 0 && a0 < 128)
            im->config[a0] = a1;
        break;
    case 0x00D0: /* SYS_SET cfg_idx,var_idx：配置值载入 kind4 变量 */
        if (a0 >= 0 && a0 < 128 && a1 >= 0 && a1 < OGS5_VAR_COUNT)
            im->vm.var4[a1] = im->config[a0];
        break;
    case 0x00D2: /* CG_FLAG 0：CG 鉴赏标志同步（进程内已在 var2） */
    case 0x00D3: /* SYS_RESET 0 */
        break;
    case 0x00D4: /* ROOT_SET flag：主线进行中标志 */
        im->root_flag = a0;
        break;
    case 0x00D5: /* SAVE_SLOT slot_expr */
        im->last_save_slot = a0;
        snapshot_save(im, a0);
        if (im->save_cb)
            im->save_cb(im->save_user, a0, 0);
        break;
    case 0x00D8: /* LOAD_SLOT slot_expr：恢复快照后不再返回菜单脚本 */
        im->last_save_slot = a0;
        if (im->save_cb)
            im->save_cb(im->save_user, a0, 1);
        snapshot_load(im, a0);
        break;
    case 0x00DD: /* TITLE_EXIT */
        im->vm.done = 1;
        break;
    case 0x00DE: /* CFG_APPLY 0/1：音量等配置生效 */
        if (im->audio) {
            int v;
            v = clampi(im->vm.var4[50] * 100 / 241, 0, 100);
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_BGM, v);
            v = clampi(im->vm.var4[51] * 100 / 241, 0, 100);
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_SE, v);
            v = clampi(im->vm.var4[53] * 100 / 241, 0, 100);
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_VOICE, v);
        }
        break;
    case 0x00DF: /* WAIT ms */
        if (a0 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a0;
            return 1;
        }
        break;
    case 0x00E1: /* KEY_WAIT */
        im->wait_kind = OGS5_WAIT_KEY;
        return 1;
    case 0x00E3: /* STAFF_START a,b,c,@label */
        strncpy(im->staff_label, arg_s(ev, 3) ? arg_s(ev, 3) : "",
                sizeof(im->staff_label) - 1);
        break;
    case 0x00E4: /* STAFF_WAIT */
        im->staff_label[0] = 0;
        break;
    case 0x00EB: /* CFG_LAYER 605/606：UI 图层组切换（记录+显隐对话框层） */
        l = layer_get(im, 624);
        if (l && a0 == 606)
            l->visible = 0;
        break;
    case 0x0224: /* CFG_OPT 0,val */
        im->cfg_opt[a0 == 1] = a1;
        break;
    case 0x0225: /* CFG_VAL 0,var_idx：cfg_opt 载入 kind4（dispatch 549） */
        if (a1 >= 0 && a1 < OGS5_VAR_COUNT)
            im->vm.var4[a1] = im->cfg_opt[a0 == 1];
        break;
    case 0x022A: /* TITLE_OPT arg 严格：1=读档 2=配置，其余无动作 */
        if (a0 == 1)
            ogs5_vm_push_script(&im->vm, "SysLoadMode");
        else if (a0 == 2)
            ogs5_vm_push_script(&im->vm, "SysConfigMode");
        break;

    /* ---- 精灵/图层 ---- */
    case 0x0130: /* SPR_INIT layer,x,y */
        l = layer_get(im, a0);
        if (l) { l->x = a1; l->y = a2; }
        break;
    case 0x0133: /* SPR_SIZE layer,w,h */
        l = layer_get(im, a0);
        if (l) { l->w = a1; l->h = a2; }
        break;
    case 0x0134: /* SPR_CLIP layer,w,?,expr：裁剪宽 */
        l = layer_get(im, a0);
        if (l) { l->sw = a1; }
        break;
    case 0x013A: /* SPR_RECT layer,sub,x,y,w,h */
        l = layer_get(im, a0);
        if (l) { l->sx = a2; l->sy = a3; l->sw = a4; l->sh = a5; }
        break;
    case 0x013F: /* SPR_PARAM layer,param(1..42),val */
        l = layer_get(im, a0);
        if (l && a1 >= 1 && a1 <= 42) {
            l->param[a1] = a2;
            if (a1 == 1)
                l->visible = a2 != 0;
            if (a1 == 17) /* param17=alpha，与 SPR_ALPHA 同义 */
                l->alpha = a2 < 0 ? 256 : clampi(a2, 0, 256);
            if (a1 == 6) { /* 引用另一图层的图（625->46 背景图） */
                layer5 *src = layer_get(im, a2);
                if (src && src->has_img && !l->has_img) {
                    layer_load_image(im, l, src->name);
                    if (l->w == 0) l->w = 800;
                    if (l->h == 0) l->h = 600;
                }
            }
        }
        break;
    case 0x0148: /* SPR_POS layer,w,h,ms,expr：对话框滑入/出 */
        l = layer_get(im, a0);
        if (l) {
            l->w = a1;
            l->visible = 1;
            layer_anim(l, a2 > 0 ? 1 : 2, a3, a2 > 0 ? 0 : 256,
                       a2 > 0 ? 256 : 0);
        }
        break;
    case 0x0154: /* LAYER_ANIM layer,type,ms,flag */
        l = layer_get(im, a0);
        if (l) {
            l->visible = 1;
            if (anim_is_in(a1))
                layer_anim(l, 1, a2, 0, 256);
            else
                layer_anim(l, 2, a2, l->alpha, 0);
        }
        break;
    case 0x0156: /* SPR_HIDE：等待动画，不改变显隐 */
        if (a0 < -1 || a0 >= LAYER_MAX)
            break;
        im->wait_ms = 0;
        for (int id = a0 < 0 ? 0 : a0; id < (a0 < 0 ? LAYER_MAX : a0 + 1); id++) {
            l = &im->layers[id];
            if (l->anim_type && l->anim_dur - l->anim_elapsed > im->wait_ms)
                im->wait_ms = l->anim_dur - l->anim_elapsed;
        }
        if (im->wait_ms > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            return 1;
        }
        break;
    case 0x0168: /* FADE flags,type,ms,0：启动转场，另由 156 等待 */
        l = layer_get(im, (a0 & 0x10000000) ? 1023 : 591);
        if (l) {
            l->visible = 1;
            layer_anim(l, 1, a2, 0, 256);
        }
        break;
    case 0x0169: /* UI_MODE 0 / 0x10000000 */
        im->ui_hidden = a0 != 0;
        if (im->ui_hidden)
            im->box.visible = 0;
        break;
    case 0x016C: /* SPR_GRID slot,32,64,8：BG 网格转场（近似淡入） */
        l = layer_get(im, a0 == 5 ? 589 : 590);
        if (l) {
            l->grid_cols = a1; l->grid_rows = a2; l->grid_step = a3;
            l->visible = 1;
            layer_anim(l, 1, 250, 0, 256);
        }
        break;
    case 0x0171: /* WARP_DRAW 0/1：转场绘制开关 */
        l = layer_get(im, 590);
        if (l)
            l->visible = a0 != 0 ? l->visible : 0;
        break;
    case 0x0178: /* SPR_ALPHA layer,val（param17） */
        l = layer_get(im, a0);
        if (l) {
            l->param[17] = a1;
            l->alpha = a1 < 0 ? 256 : clampi(a1, 0, 256);
        }
        break;
    case 0x017A: /* SPR_TIME layer,ms（param10） */
        l = layer_get(im, a0);
        if (l)
            l->param[10] = a1;
        break;
    case 0x017C: /* SPR_MOVE layer,type,ms,flag */
        l = layer_get(im, a0);
        if (l) {
            if (l->solid < 0 && !l->has_img)
                l->solid = 0x0000;
            l->visible = 1;
            if (anim_is_in(a1))
                layer_anim(l, 1, a2, 0, 256);
            else
                layer_anim(l, 2, a2, l->alpha, 0);
        }
        break;
    case 0x017D: /* SPR_SHOW 588,alpha,2000,type,ms,0,0：全屏闪烁层（阻塞） */
        l = layer_get(im, a0);
        if (l) {
            l->x = 0; l->y = 0; l->w = 800; l->h = 600;
            l->solid = a1 == -65536 ? 0xFFFF : 0x0000;
            l->visible = 1;
            layer_anim(l, 2, a4, 256, 0);
        }
        if (a4 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a4;
            return 1;
        }
        break;
    case 0x017F: /* SPR_LOAD layer,"name",3 */
        l = layer_get(im, a0);
        if (l) {
            int was_visible = l->visible;
            l->w = 0; l->h = 0;
            layer_load_image(im, l, s1);
            l->visible = was_visible || l->param[1] != 0;
        }
        break;
    case 0x0184: /* LOGO_LOAD "name" -> 591 */
        l = layer_get(im, 591);
        if (l) {
            l->x = 0; l->y = 0; l->w = 0; l->h = 0;
            l->sx = l->sy = l->sw = l->sh = 0;
            layer_load_image(im, l, s0);
            l->visible = 1;
            l->anim_type = 0;
            l->alpha = 256;
            l->param[11] = 60000;
        }
        break;
    case 0x0186: /* BG "name",2,6,ms,0,~：背景淡入（阻塞） */
        l = layer_get(im, 591);
        if (l) {
            l->x = 0; l->y = 0; l->w = 0; l->h = 0;
            l->sx = l->sy = l->sw = l->sh = 0;
            layer_load_image(im, l, s0);
            l->visible = 1;
            l->param[11] = 90000;
            layer_anim(l, 1, a3, 0, 256);
            strncpy(im->bg_name, s0 ? s0 : "", sizeof(im->bg_name) - 1);
        }
        if (a3 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a3;
            return 1;
        }
        break;
    case 0x0191: /* BG_FADE slot,"name",0,6,ms,0 */
        l = layer_get(im, a0 == 5 ? 589 : 590);
        if (l) {
            l->x = 0; l->y = 0; l->w = 0; l->h = 0;
            l->sx = l->sy = l->sw = l->sh = 0;
            layer_load_image(im, l, s1);
            l->visible = 1;
            l->param[11] = 80000;
            layer_anim(l, 1, a4, 0, 256);
        }
        if (a4 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a4;
            return 1;
        }
        break;
    case 0x019B: /* BG_WAIT slot,7,ms,0 */
        if (a2 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a2;
            return 1;
        }
        break;
    case 0x01A1: /* CHR_POS slot,var_idx：立绘层号写入 kind4 变量 */
        if (a1 >= 0 && a1 < OGS5_VAR_COUNT)
            im->vm.var4[a1] = 390 + a0;
        break;
    case 0x01A4: /* DLG_RECT chip,x,y,w,h,chip2,sx,sy,0：对话框部件矩形 */
        l = layer_get(im, 624);
        if (l && !l->has_img) {
            layer5 *chip = layer_get(im, a0);
            if (chip && chip->has_img)
                layer_load_image(im, l, chip->name);
            l->sx = 0; l->sy = 0; l->sw = 376; l->sh = 194;
            l->w = 376; l->h = 194;
        }
        break;

    /* ---- 消息 ---- */
    case 0x01A8: /* MSG id,"text",~ */
    case 0x01A9: /* MSG_V id,"text","voice",0,0,0,0 */
        im->msg_id = a0;
        strncpy(im->msg_buf, s1 ? s1 : "", sizeof(im->msg_buf) - 1);
        im->msg_buf[sizeof(im->msg_buf) - 1] = 0;
        ogs2_textbox_set(&im->box, (const uint8_t *)im->msg_buf,
                         strlen(im->msg_buf),
                         (ogs2_text_encoding)im->encoding);
        im->win_visible = 1;
    im->dirty = 1;
        if (ev->opcode == 0x01A9)
            play_sound(im, OGS2_AUDIO_VOICE, 0, arg_s(ev, 2), 0, 0, 0);
        im->wait_kind = OGS5_WAIT_MSG;
        return 1;
    case 0x01AF: /* WIN_CLR：清消息 + 对话框层 */
        ogs2_textbox_clear(&im->box);
        im->msg_buf[0] = 0;
        im->msg_id = -1;
        l = layer_get(im, 624);
        if (l)
            l->visible = 0;
        break;
    case 0x01B0: /* WIN_MODE 0,show */
        im->win_visible = a1 != 0;
        if (!im->win_visible)
            im->box.visible = 0;
        break;
    case 0x01B2: /* RESET_CLR */
    case 0x01B3: /* LOAD_CLR：清全部图层/菜单/消息 */
    case 0x01B5: /* WARP_CLR：清转场层+消息 */
        {
            int i;
            if (ev->opcode == 0x01B5) {
                for (i = 588; i <= 590; i++) {
                    l = layer_get(im, i);
                    if (l) l->visible = 0;
                }
            } else {
                for (i = 0; i < LAYER_MAX; i++)
                    im->layers[i].visible = 0;
                memset(im->btns, 0, sizeof(im->btns));
                im->menu_visible = 0;
                im->menu_hover = -1;
                im->sel_hover = -1;
                im->bg_name[0] = 0;
            }
            ogs2_textbox_clear(&im->box);
            im->msg_buf[0] = 0;
            im->msg_id = -1;
        }
        break;

    /* ---- 流程（VM 已处理，此处仅 SCENE/SEL） ---- */
    case 0x01C9: /* SCENE */
        break;
    case 0x01CD: /* SEL_END */
        im->sel_hover = -1;
        im->wait_kind = OGS5_WAIT_SEL;
        return 1;

    /* ---- 音频 ---- */
    case 0x01D5: /* BGM_PLAY "name",flag,1,fade,5000,0,0,1,loop_point */
        play_sound(im, OGS2_AUDIO_BGM, 0, s0, 1, 0,
                   arg_i(ev, 8, 0));
        break;
    case 0x01D6: /* BGM_FADE mode,ms */
        if (im->audio) {
            if (a0 == 0 || a1 <= 0)
                ogs2_audio_stop_chan(im->audio, OGS2_AUDIO_BGM, 0);
            else
                ogs2_audio_stop(im->audio, OGS2_AUDIO_BGM, a1);
        }
        break;
    case 0x01D9: /* SE_LOOP chan,"name",atten,pan,1,loop_point */
        play_sound(im, OGS2_AUDIO_SE, loop_chan(a0), s1, 1, a2,
                   arg_i(ev, 5, 0));
        break;
    case 0x01DA: /* SE_WAIT chan */
        ogs2_audio_stop_chan(im->audio, OGS2_AUDIO_SE, loop_chan(a0));
        break;
    case 0x01DD: /* SND_FADE chan,1,flag,target_atten,ms */
    case 0x01E3: /* SND_FADE2 */
    case 0x01E9: /* SND_FADE3 */
        ogs2_audio_fade_chan(im->audio,
                             ev->opcode == 0x01E9 ? OGS2_AUDIO_VOICE : OGS2_AUDIO_SE,
                             ev->opcode == 0x01DD ? loop_chan(a0) :
                             ev->opcode == 0x01E3 ? se_chan(a0) : a0,
                             0, a3, a4 > 0 ? a4 : 1000);
        break;
    case 0x029A: /* SND_STOP_FADE */
        break;
    case 0x01DF: /* SE_PLAY chan,"name",atten,0,0,0 */
        play_sound(im, OGS2_AUDIO_SE, se_chan(a0), s1, 0, a2, 0);
        break;
    case 0x01E0: /* SE_STOP chan */
        ogs2_audio_stop_chan(im->audio, OGS2_AUDIO_SE, se_chan(a0));
        break;
    case 0x01E6: /* SE_STOP_ALL chan */
        ogs2_audio_stop_chan(im->audio, OGS2_AUDIO_VOICE, a0);
        break;
    case 0x01E2: /* SE_WAIT_ALL */
        im->wait_chan = se_chan(a0);
        if (!im->audio || im->wait_chan < 0)
            break;
        im->wait_kind = OGS5_WAIT_SE;
        return 1;

    /* ---- 菜单 ---- */
    case 0x01F2: /* MENU_INIT base,chip_layer */
        memset(im->btns, 0, sizeof(im->btns));
        im->menu_base = a0;
        im->menu_chip_layer = a1;
        im->menu_hover = -1;
        im->menu_scroll = 0;
        im->menu_cancel[0] = 0;
        im->menu_visible = 1;
        break;
    case 0x01F3: /* SAVE_INIT 0 */
        break;
    case 0x01F4: /* CG_INIT a,0 */
        break;
    case 0x01F5: { /* MENU_ONKEY id,kind,@label */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            b->enabled = a1 != 0;
            strncpy(b->label, arg_s(ev, 2) ? arg_s(ev, 2) : "",
                    sizeof(b->label) - 1);
        }
        break;
    }
    case 0x01F6: /* MENU_END */
        break;
    case 0x01F7: { /* MENU_GROUP id,group,val */
        btn5 *b = btn_get(im, a0, 1);
        if (b) { b->group = a1; b->group_val = a2; }
        break;
    }
    case 0x01F8: { /* MENU_FLAG id,0,param,val */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            if (a2 == 3) b->flag3 = a3;
            if (a2 == 11) b->flag11 = a3;
        }
        break;
    }
    case 0x01F9: { /* MENU_BTN id,x,y,w,h,sx,sy,sx2,sy2 */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            b->x = a1; b->y = a2; b->w = a3; b->h = a4;
            b->sx = a5; b->sy = arg_i(ev, 6, 0);
            b->sx2 = arg_i(ev, 7, 0); b->sy2 = arg_i(ev, 8, 0);
        }
        break;
    }
    case 0x01FE: { /* MENU_BTN_EX id,sub,x,y,w,h,sx,sy,z,32 */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            b->ex_used = 1;
            b->ex_x = a2; b->ex_y = a3; b->ex_w = a4; b->ex_h = a5;
            b->ex_sx = arg_i(ev, 6, 0); b->ex_sy = arg_i(ev, 7, 0);
        }
        break;
    }
    case 0x01FF: { /* MENU_BTN_IMG id,sub,0,alpha,z */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            b->img_sub = a1; b->img_alpha = a3;
            b->img_z = arg_i(ev, 4, 0);
        }
        break;
    }
    case 0x0202: /* MENU_SEL a,b,0 */
        im->menu_visible = 1;
        im->wait_kind = OGS5_WAIT_MENU;
        return 1;
    case 0x0206: /* MENU_CANCEL @label */
        strncpy(im->menu_cancel, s0 ? s0 : "",
                sizeof(im->menu_cancel) - 1);
        break;
    case 0x0209: /* MENU_PARAM 0,11,z */
        if (a1 == 11)
            im->menu_z = a2;
        break;
    case 0x020B: /* TITLE_SE -1,0,"name" */
        strncpy(im->title_se, arg_s(ev, 2) ? arg_s(ev, 2) : "",
                sizeof(im->title_se) - 1);
        break;
    case 0x0213: /* MENU_SCROLL 0,0 */
        im->menu_scroll = a1;
        break;

    /* ---- 引擎 UI（函数表 651-660） ---- */
    case 0x028B: /* SAVE_DRAW slot_expr：确认对话框 SysQuerySave */
        if (ogs5_vm_push_script(&im->vm, "SysQuerySave") != OGS2_OK)
            im->vm.var2[13] = 1; /* 无对话框脚本时默认确认 */
        break;
    case 0x028C: /* LOAD_UI ~：确认对话框 SysQueryLoad */
        if (ogs5_vm_push_script(&im->vm, "SysQueryLoad") != OGS2_OK)
            im->vm.var2[13] = 1;
        break;
    case 0x028D: /* CFG_UI ~：配置生效（同 CFG_APPLY） */
        if (im->audio) {
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_BGM,
                clampi(im->vm.var4[50] * 100 / 241, 0, 100));
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_SE,
                clampi(im->vm.var4[51] * 100 / 241, 0, 100));
            ogs2_audio_set_volume(im->audio, OGS2_AUDIO_VOICE,
                clampi(im->vm.var4[53] * 100 / 241, 0, 100));
        }
        break;
    case 0x028E: /* LOAD_RUN ~：存档槽列表绘制（按钮已由脚本定义） */
        break;
    case 0x0292: /* BGM_UI ~：BGM 列表绘制（按钮已由脚本定义） */
        break;
    default:
        if (!ev->name)
            im->unknown_ops++;
        break;
    }
    return 0;
}

static void draw_text(impl5 *im, const char *text, int x, int y, int cell)
{
    size_t pos = 0, len = strlen(text);
    int cx = x;
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(
            (ogs2_text_encoding)im->encoding,
            (const uint8_t *)text + pos, len - pos, &adv);
        pos += adv ? adv : 1;
        if (key == '\n') { cx = x; y += cell + 4; continue; }
        ogs2_text_draw_glyph(&im->fb, im->atlas, key, cx, y,
                             cell - 2, cell - 2, 0xFFFF);
        cx += cell;
    }
}

static void render(impl5 *im)
{
    int order[LAYER_MAX];
    int n = 0, i, j;
    ogs2_fb_clear(&im->fb, 0x0000);
    for (i = 0; i < LAYER_MAX; i++) {
        layer5 *l = &im->layers[i];
        if (l->used && l->visible && l->alpha > 0 &&
            (l->has_img || l->solid >= 0))
            order[n++] = i;
    }
    /* param[11] 大者先画（在后），同值 id 小者先画 */
    for (i = 1; i < n; i++) {
        int v = order[i];
        j = i - 1;
        while (j >= 0 && (im->layers[order[j]].param[11] <
                              im->layers[v].param[11] ||
                          (im->layers[order[j]].param[11] ==
                               im->layers[v].param[11] &&
                           order[j] > v))) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = v;
    }
    for (i = 0; i < n; i++) {
        layer5 *l = &im->layers[order[i]];
        int alpha = clampi(l->alpha, 0, 256) * 255 / 256;
        int w = l->w > 0 ? l->w : (l->has_img ? l->img.width : 0);
        int h = l->h > 0 ? l->h : (l->has_img ? l->img.height : 0);
        if (l->has_img) {
            int sw = l->sw > 0 ? l->sw : l->img.width;
            int sh = l->sh > 0 ? l->sh : l->img.height;
            if (w == sw && h == sh)
                ogs2_fb_blit_rect_alpha(&im->fb, &l->img, l->x, l->y,
                                        l->sx, l->sy, sw, sh, alpha);
            else if (w > 0 && h > 0)
                /* 源矩形与目标尺寸不一致：原版贴图分发按矩形
                   缩放（FUN_00433830 + 缩放裁剪），不是裁剪 */
                ogs2_fb_blit_rect_scaled_alpha(&im->fb, &l->img,
                                               l->x, l->y, w, h,
                                               l->sx, l->sy, sw, sh,
                                               alpha);
        } else if (l->solid >= 0 && w > 0 && h > 0 && alpha >= 255) {
            ogs2_fb_fill_rect(&im->fb, l->x, l->y, w, h,
                              (uint16_t)l->solid);
        } else if (l->solid >= 0 && w > 0 && h > 0) {
            /* 纯色层按 alpha 与底图混合 */
            long long xx, yy, x1 = (long long)l->x + w,
                      y1 = (long long)l->y + h;
            if (x1 > im->fb.width) x1 = im->fb.width;
            if (y1 > im->fb.height) y1 = im->fb.height;
            for (yy = l->y < 0 ? 0 : l->y; yy < y1; yy++) {
                for (xx = l->x < 0 ? 0 : l->x; xx < x1; xx++) {
                    uint16_t *px, c = (uint16_t)l->solid;
                    int r, g, b;
                    px = &im->fb.px[yy * im->fb.width + xx];
                    r = ((((c >> 11) & 31) * alpha) +
                         (((*px >> 11) & 31) * (255 - alpha))) / 255;
                    g = ((((c >> 5) & 63) * alpha) +
                         (((*px >> 5) & 63) * (255 - alpha))) / 255;
                    b = (((c & 31) * alpha) +
                         ((*px & 31) * (255 - alpha))) / 255;
                    *px = (uint16_t)((r << 11) | (g << 5) | b);
                }
            }
        }
    }
    /* 菜单按钮（chip 图源矩形，常态/悬停） */
    if (!im->ui_hidden && im->menu_visible) {
        layer5 *chip = (im->menu_chip_layer >= 0 &&
                        im->menu_chip_layer < LAYER_MAX)
                           ? &im->layers[im->menu_chip_layer] : NULL;
        for (i = 0; i < BTN_MAX; i++) {
            btn5 *b = &im->btns[i];
            int hover;
            if (!b->used || b->w <= 0 || b->h <= 0)
                continue;
            hover = (i == im->menu_hover);
            if (b->ex_used && chip && chip->has_img && hover)
                ogs2_fb_blit_rect_alpha(&im->fb, &chip->img,
                                        b->ex_x, b->ex_y + im->menu_scroll,
                                        b->ex_sx, b->ex_sy,
                                        b->ex_w, b->ex_h, 255);
            if (chip && chip->has_img)
                ogs2_fb_blit_rect_alpha(&im->fb, &chip->img,
                                        b->x, b->y + im->menu_scroll,
                                        hover ? b->sx2 : b->sx,
                                        hover ? b->sy2 : b->sy,
                                        b->w, b->h, 255);
            else {
                ogs2_fb_fill_rect(&im->fb, b->x, b->y + im->menu_scroll,
                                  b->w, b->h,
                                  hover ? 0x4A69 : 0x2104);
                ogs2_fb_fill_rect(&im->fb, b->x, b->y + im->menu_scroll,
                                  b->w, 1, 0xFFFF);
            }
        }
    }
    /* 选择肢 */
    if (im->wait_kind == OGS5_WAIT_SEL && im->vm.sel_count > 0) {
        int count = im->vm.sel_count;
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2;
        for (i = 0; i < count; i++) {
            int y = y0 + i * (bh + 8);
            ogs2_fb_fill_rect(&im->fb, 200, y, 400, bh,
                              i == im->sel_hover ? 0x4A69 : 0x2104);
            ogs2_fb_fill_rect(&im->fb, 200, y, 400, 1, 0xFFFF);
            draw_text(im, im->vm.sel_text[i], 220, y + 8, 20);
        }
    }
    /* 消息窗 */
    if (im->win_visible && im->box.visible && !im->ui_hidden) {
        if (im->box.name && im->box.name_len > 0) {
            char name[64];
            size_t nl = im->box.name_len < 63 ? im->box.name_len : 63;
            memcpy(name, im->box.name, nl);
            name[nl] = 0;
            ogs2_fb_fill_rect(&im->fb, 40, 408, 160, 28, 0x2104);
            draw_text(im, name, 52, 412, 20);
        }
        ogs2_textbox_draw(&im->fb, &im->box, im->atlas, 40, 440, 720, 140);
    }
    im->gen++;
    im->dirty = 0;
}

static int detect(const uint8_t *data, size_t size)
{
    static const char magic[] = "DataPack5";
    return size >= sizeof(magic) - 1 &&
           memcmp(data, magic, sizeof(magic) - 1) == 0;
}
static void *create(void)
{
    impl5 *im = (impl5 *)calloc(1, sizeof(*im));
    int i;
    if (!im)
        return NULL;
    im->pixels = (uint16_t *)calloc(800 * 600, sizeof(uint16_t));
    im->layers = (layer5 *)calloc(LAYER_MAX, sizeof(layer5));
    im->audio = ogs2_audio_new_with_se_slots(LOOP_SLOTS + SE_SLOTS);
    if (!im->pixels || !im->layers) {
        free(im->pixels);
        free(im->layers);
        ogs2_audio_free(im->audio);
        free(im);
        return NULL;
    }
    im->fb.width = 800;
    im->fb.height = 600;
    im->fb.px = im->pixels;
    im->gen = 1;
    im->encoding = OGS2_ENCODING_CP936;
    im->msg_id = -1;
    im->last_save_slot = -1;
    im->menu_hover = -1;
    im->sel_hover = -1;
    im->wait_chan = -1;
    im->menu_chip_layer = -1;
    im->win_visible = 1;
    im->dirty = 1;
    {
        ogs5_sysenv env;
        ogs5_sysenv_defaults(&env);
        for (i = 0; i < OGS5_SYSENV_CONFIG; i++)
            im->config[i] = env.config[i];
    }
    return im;
}
static void destroy(void *p)
{
    impl5 *im = (impl5 *)p;
    int i;
    if (!im)
        return;
    if (im->vm_ready)
        ogs5_vm_free(&im->vm);
    if (im->pak_open)
        ogs5_pak_close(&im->pak);
    for (i = 0; i < im->res_count; i++)
        ogs5_pak_close(&im->res[i]);
    for (i = 0; i < LAYER_MAX; i++)
        if (im->layers[i].has_img)
            ogs2_image_free(&im->layers[i].img);
    for (i = 0; i < SNAP_MAX; i++) {
        free(im->snaps[i].var4);
        free(im->snaps[i].str40);
    }
    ogs2_audio_free(im->audio);
    free(im->layers);
    free(im->pixels);
    free(im);
}

static void advance_anims(impl5 *im, uint32_t dt_ms)
{
    int i;
    for (i = 0; i < LAYER_MAX; i++) {
        layer5 *l = &im->layers[i];
        if (!l->used || !l->anim_type)
            continue;
        im->dirty = 1;
        if (dt_ms >= (uint32_t)(l->anim_dur - l->anim_elapsed)) {
            l->anim_elapsed = l->anim_dur;
            l->alpha = l->anim_to;
            if (l->anim_type == 2 && l->anim_to == 0 &&
                i != 591 && i != 590 && i != 589)
                l->visible = 0;
            l->anim_type = 0;
        } else {
            l->anim_elapsed += (int)dt_ms;
            l->alpha = l->anim_from +
                       (int)((int64_t)(l->anim_to - l->anim_from) *
                             l->anim_elapsed / l->anim_dur);
        }
    }
}

static void update(void *p, uint32_t dt_ms)
{
    impl5 *im = (impl5 *)p;
    int i;
    if (!im->vm_ready) {
        if (im->dirty)
            render(im);
        return;
    }
    advance_anims(im, dt_ms);
    if (im->wait_kind == OGS5_WAIT_TIMER) {
        if (dt_ms >= (uint32_t)im->wait_ms)
            im->wait_kind = OGS5_WAIT_NONE;
        else
            im->wait_ms -= (int)dt_ms;
    } else if (im->wait_kind == OGS5_WAIT_MSG) {
        int speed = 30;
        int cfg = im->vm.var4[54];
        if (cfg == 0) speed = 50;
        else if (cfg == 1) speed = 30;
        else if (cfg == 2) speed = 15;
        else if (cfg >= 3) speed = 0;
        {
            size_t before = im->box.shown_chars;
            ogs2_textbox_update(&im->box, dt_ms, speed);
            if (im->box.shown_chars != before)
                im->dirty = 1;
        }
    } else if (im->wait_kind == OGS5_WAIT_SE && im->audio) {
        if (!ogs2_audio_playing_chan(im->audio, OGS2_AUDIO_SE, im->wait_chan))
            im->wait_kind = OGS5_WAIT_NONE;
    }
    if (im->wait_kind == OGS5_WAIT_NONE && !im->vm.done) {
        for (i = 0; i < 512 && !im->vm.done; i++) {
            ogs5_event ev;
            int to_title;
            if (ogs5_vm_step(&im->vm, &ev) != OGS2_OK || ev.opcode == 0)
                break;
            /* ENTRY/RET_RESET/回标题(SysTitle 边沿)：reset_all
               (418c67) 后再处理本事件，新画面不带旧层/菜单/音频 */
            to_title = strcmp(ev.script, "SysTitle") == 0 &&
                       !im->in_sys_title;
            if (im->vm.reset_pending || to_title) {
                im->vm.reset_pending = 0;
                reset_backend_state(im, 0);
                reset_var4_418c67(im);
            }
            im->in_sys_title = strcmp(ev.script, "SysTitle") == 0;
            if (handle_event(im, &ev))
                break;
        }
    }
    if (im->dirty)
        render(im);
}

static int btn_at(impl5 *im, int x, int y)
{
    int i, best = -1;
    for (i = 0; i < BTN_MAX; i++) {
        btn5 *b = &im->btns[i];
        if (!b->used || b->w <= 0 || b->h <= 0)
            continue;
        if (x >= b->x && x < b->x + b->w &&
            y >= b->y + im->menu_scroll &&
            y < b->y + im->menu_scroll + b->h)
            best = i; /* 后定义者优先（上层） */
    }
    return best;
}

static void tap(void *p, int x, int y)
{
    impl5 *im = (impl5 *)p;
    if (!im->vm_ready)
        return;
    switch (im->wait_kind) {
    case OGS5_WAIT_MSG:
        if (ogs2_textbox_tap(&im->box))
            im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_TIMER:
    case OGS5_WAIT_KEY:
    case OGS5_WAIT_STAFF:
    case OGS5_WAIT_SE:
        advance_anims(im, UINT32_MAX);
        im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_SEL: {
        int count = im->vm.sel_count;
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2;
        int i;
        for (i = 0; i < count; i++) {
            int by = y0 + i * (bh + 8);
            if (x >= 200 && x < 600 && y >= by && y < by + bh) {
                im->sel_hover = i;
                if (ogs5_vm_choose(&im->vm, i) == OGS2_OK)
                    im->wait_kind = OGS5_WAIT_NONE;
                break;
            }
        }
        break;
    }
    case OGS5_WAIT_MENU: {
        int idx = btn_at(im, x, y);
        if (idx >= 0) {
            btn5 *b = &im->btns[idx];
            im->menu_hover = idx;
            if (b->enabled && b->label[0]) {
                if (im->title_se[0])
                    play_sound(im, OGS2_AUDIO_SE, UI_SE_CHAN,
                               im->title_se, 0, 0, 0);
                if (ogs5_vm_jump_label(&im->vm, b->label) == OGS2_OK) {
                    im->wait_kind = OGS5_WAIT_NONE;
                    im->menu_visible = 0;
                }
            }
        }
        break;
    }
    default:
        break;
    }
    im->dirty = 1;
    render(im);
}
static void cancel(void *p, int x, int y)
{
    impl5 *im = (impl5 *)p;
    (void)x; (void)y;
    if (!im->vm_ready)
        return;
    if (im->wait_kind == OGS5_WAIT_MENU && im->menu_cancel[0]) {
        if (ogs5_vm_jump_label(&im->vm, im->menu_cancel) == OGS2_OK) {
            im->wait_kind = OGS5_WAIT_NONE;
            im->menu_visible = 0;
        }
    } else if (im->wait_kind == OGS5_WAIT_KEY) {
        /* KEY_WAIT 取消是独立结果（原版 arg=1），VM 无结果变量，
           只结束等待。MSG/TIMER 右键原版开系统菜单（opcode
           0x259），未实现前不推进正文。 */
        im->wait_kind = OGS5_WAIT_NONE;
    }
    im->dirty = 1;
    render(im);
}
static void wheel(void *p, int dir, int x, int y)
{
    impl5 *im = (impl5 *)p;
    (void)x; (void)y;
    if (!im->vm_ready || !dir)
        return;
    /* 原版滚轮=Up/Down 别名+自定义码（FUN_0040ec09）：MSG 只
       滚轮下推进（确认集含 wheel-down/PgDn），滚轮上回想
       （backlog 未实现，不滚动菜单）；SEL 上下移光标
       （FUN_00416cd8/16d2d：-1 时任一方向先到 0）；MENU
       上下移按钮光标（可滚动菜单的 PgUp/PgDn 滚动另见文档，
       此处不改 menu_scroll，脚本 MENU_SCROLL 设定值保留）。 */
    switch (im->wait_kind) {
    case OGS5_WAIT_MSG:
        if (dir > 0 && ogs2_textbox_tap(&im->box))
            im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_SEL: {
        int count = im->vm.sel_count;
        if (count > 0) {
            if (im->sel_hover < 0)
                im->sel_hover = 0;
            else
                im->sel_hover =
                    (im->sel_hover + (dir > 0 ? 1 : -1) + count) % count;
        }
        break;
    }
    case OGS5_WAIT_MENU: {
        int i, cur = im->menu_hover, start;
        start = cur;
        for (i = 0; i < BTN_MAX; i++) {
            cur = (cur + (dir > 0 ? 1 : -1) + BTN_MAX) % BTN_MAX;
            if (im->btns[cur].used && im->btns[cur].w > 0 &&
                im->btns[cur].h > 0 && im->btns[cur].enabled &&
                im->btns[cur].label[0])
                break;
        }
        if (i < BTN_MAX && cur != start) {
            im->menu_hover = cur;
            if (im->title_se[0])
                play_sound(im, OGS2_AUDIO_SE, UI_SE_CHAN,
                           im->title_se, 0, 0, 0);
        }
        break;
    }
    default:
        break; /* TIMER/KEY/SE/STAFF 滚轮不推进（确认集不含滚轮下） */
    }
    im->dirty = 1;
    render(im);
}
static void hover(void *p, int x, int y)
{
    impl5 *im = (impl5 *)p;
    int idx;
    if (im->wait_kind == OGS5_WAIT_SEL) {
        int count = im->vm.sel_count;
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2, i, found = -1;
        for (i = 0; i < count; i++) {
            int by = y0 + i * (bh + 8);
            if (x >= 200 && x < 600 && y >= by && y < by + bh)
                found = i;
        }
        if (found != im->sel_hover) {
            im->sel_hover = found;
            im->dirty = 1;
            render(im);
        }
        return;
    }
    if (im->wait_kind != OGS5_WAIT_MENU)
        return;
    idx = btn_at(im, x, y);
    if (idx != im->menu_hover) {
        im->menu_hover = idx;
        if (idx >= 0 && im->title_se[0] && im->btns[idx].enabled)
            play_sound(im, OGS2_AUDIO_SE, UI_SE_CHAN,
                       im->title_se, 0, 0, 0);
    }
    im->dirty = 1;
    render(im);
}
static int command(void *p, int cmd)
{
    impl5 *im = (impl5 *)p;
    /* 与 GsWin2 折叠菜单同编号；GsWin5 系统画面由脚本菜单驱动，
       存/读画面/设置/回标题等未接壳层时返回 0（不冒充 tap/
       cancel 推进）。6=隐藏窗口；13/14=快存/快读进程内快照
       （专用槽 SNAP_MAX-1，与脚本 SAVE_SLOT 槽隔离；不落盘，
       原版 data%03d.sav 段互转未实现，壳层须如实提示）。 */
    if (!im->vm_ready || im->vm.done)
        return 0;
    if (cmd == 6) {
        im->ui_hidden = !im->ui_hidden;
        im->dirty = 1;
        render(im);
        return 1;
    }
    if (cmd == 13) {
        snapshot_save(im, SNAP_MAX - 1);
        return im->snaps[SNAP_MAX - 1].used ? 1 : 0;
    }
    if (cmd == 14) {
        if (!snapshot_load(im, SNAP_MAX - 1))
            return 0;
        im->dirty = 1;
        render(im);
        return 1;
    }
    return 0;
}
static int done(void *p)
{
    impl5 *im = (impl5 *)p;
    return im->vm_ready && im->vm.done;
}
static const ogs2_fb *frame(void *p) { return &((impl5 *)p)->fb; }
static uint32_t frame_gen(void *p) { return ((impl5 *)p)->gen; }

const ogs_backend_ops ogs_gswin5_ops = {
    OGS_VERSION_GSWIN5, "GsWin5", detect, create, destroy, update,
    tap, cancel, wheel, hover, hover, command, done, frame, frame_gen
};

ogs2_err ogs5_backend_attach(void *impl, const uint8_t *pak_data,
                             size_t pak_size, const char *entry_script)
{
    impl5 *im = (impl5 *)impl;
    ogs5_pak new_pak;
    ogs5_pak_entry entry;
    ogs2_err err;
    int32_t *keep_var2 = NULL;
    char *keep_str20 = NULL;
    if (!im || !pak_data || !entry_script)
        return OGS2_ERR_INVAL;
    /* 先校验新包+入口，失败不毁旧状态、不推进 */
    memset(&new_pak, 0, sizeof(new_pak));
    err = ogs5_pak_open(pak_data, pak_size, &new_pak);
    if (err != OGS2_OK)
        return err;
    if (ogs5_pak_find(&new_pak, entry_script, &entry) != OGS2_OK) {
        ogs5_pak_close(&new_pak);
        return OGS2_ERR_RANGE;
    }
    /* 二次 attach 全复位，保留 var2/str20/config/res 包/atlas/
       encoding/save_cb；layers/btns/audio/snaps/wait/menu/msg/
       ui/root/cfg_opt 等全清（reset_backend_state+clear_snaps）。 */
    if (im->vm_ready) {
        keep_var2 = (int32_t *)malloc(sizeof(im->vm.var2));
        keep_str20 = (char *)malloc((size_t)OGS5_STR_COUNT *
                                     OGS5_STR_SIZE);
        if (!keep_var2 || !keep_str20) {
            free(keep_var2); free(keep_str20);
            ogs5_pak_close(&new_pak);
            return OGS2_ERR_NOMEM; /* 不静默丢 var2/str20 */
        }
        memcpy(keep_var2, im->vm.var2, sizeof(im->vm.var2));
        if (im->vm.str20)
            memcpy(keep_str20, im->vm.str20,
                   (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
        ogs5_vm_free(&im->vm);
        im->vm_ready = 0;
    }
    if (im->pak_open) {
        ogs5_pak_close(&im->pak);
        im->pak_open = 0;
    }
    im->pak = new_pak;
    im->pak_open = 1;
    err = ogs5_vm_init(&im->vm, &im->pak);
    if (err != OGS2_OK) {
        free(keep_var2);
        free(keep_str20);
        return err;
    }
    im->vm_ready = 1; /* start 失败时 destroy 亦能释放 VM */
    if (keep_var2)
        memcpy(im->vm.var2, keep_var2, sizeof(im->vm.var2));
    if (keep_str20 && im->vm.str20)
        memcpy(im->vm.str20, keep_str20,
               (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    free(keep_var2);
    free(keep_str20);
    reset_backend_state(im, 1);
    im->events = 0; im->missing_res = 0; im->unknown_ops = 0;
    im->last_save_slot = -1;
    err = ogs5_vm_start(&im->vm, entry_script);
    if (err != OGS2_OK)
        return err;
    im->wait_kind = OGS5_WAIT_NONE;
    im->sel_hover = -1;
    im->wait_chan = -1;
    render(im);
    return OGS2_OK;
}

ogs2_err ogs5_backend_add_pak(void *impl, const uint8_t *pak_data,
                              size_t pak_size)
{
    impl5 *im = (impl5 *)impl;
    if (!im || !pak_data || im->res_count >= RES_PAK_MAX)
        return OGS2_ERR_INVAL;
    if (ogs5_pak_open(pak_data, pak_size,
                      &im->res[im->res_count]) != OGS2_OK)
        return OGS2_ERR_FORMAT;
    im->res_count++;
    return OGS2_OK;
}

ogs2_err ogs5_backend_attach_paks(void *impl,
                                  const uint8_t *const *datas,
                                  const size_t *sizes, int count,
                                  const char *entry_script,
                                  int *script_index)
{
    impl5 *im = (impl5 *)impl;
    int i, script = -1, others, skip;
    ogs2_err err;
    if (script_index)
        *script_index = -1;
    if (!im || !datas || !sizes || count <= 0 ||
        !entry_script || !entry_script[0])
        return OGS2_ERR_INVAL;
    /* 先探全部包：含入口者取最高优先（下标最大）；坏包跳过，
       不因一个无关坏包整游戏启动失败。 */
    for (i = 0; i < count; i++) {
        ogs5_pak probe;
        ogs5_pak_entry entry;
        if (!datas[i] || sizes[i] == 0)
            continue;
        memset(&probe, 0, sizeof(probe));
        if (ogs5_pak_open(datas[i], sizes[i], &probe) != OGS2_OK)
            continue;
        if (ogs5_pak_find(&probe, entry_script, &entry) == OGS2_OK)
            script = i;
        ogs5_pak_close(&probe);
    }
    if (script < 0)
        return OGS2_ERR_RANGE; /* 无脚本包：不启动、不冒充可玩 */
    err = ogs5_backend_attach(impl, datas[script], sizes[script],
                              entry_script);
    if (err != OGS2_OK)
        return err;
    if (script_index)
        *script_index = script;
    /* 资源包按低->高追加（find_res 逆序找，后加优先）；
       超上限时跳过最低优先者，保留高优先覆盖包。 */
    others = count - 1;
    skip = others - (RES_PAK_MAX - im->res_count);
    if (skip < 0)
        skip = 0;
    for (i = 0; i < count; i++) {
        if (i == script)
            continue;
        if (skip > 0) {
            skip--;
            continue;
        }
        /* 坏资源包不拖垮已启动的脚本：缺失资源后端占位计数 */
        (void)ogs5_backend_add_pak(impl, datas[i], sizes[i]);
    }
    return OGS2_OK;
}

void ogs5_backend_set_volume(void *impl, int percent)
{
    impl5 *im = (impl5 *)impl;
    if (im && im->audio)
        ogs2_audio_set_master_volume(im->audio,
                                     clampi(percent, 0, 100));
}

void ogs5_backend_set_atlas(void *impl, const ogs2_atlas *atlas)
{
    impl5 *im = (impl5 *)impl;
    if (im && im->atlas != atlas) {
        im->atlas = atlas;
        im->dirty = 1;
        if (im->vm_ready)
            render(im); /* 壳层后设图集/切换时帧立即更新 */
    }
}
void ogs5_backend_set_encoding(void *impl, int encoding)
{
    impl5 *im = (impl5 *)impl;
    if (im && im->encoding != encoding) {
        im->encoding = encoding;
        im->dirty = 1;
        if (im->vm_ready)
            render(im);
    }
}
void ogs5_backend_audio_render(void *impl, int16_t *out, size_t frames)
{
    impl5 *im = (impl5 *)impl;
    if (!out)
        return;
    if (!im || !im->audio) {
        memset(out, 0, frames * 2 * sizeof(int16_t));
        return;
    }
    ogs2_audio_render(im->audio, out, frames);
}
void ogs5_backend_set_save_cb(void *impl, ogs5_save_cb cb, void *user)
{
    impl5 *im = (impl5 *)impl;
    if (im) {
        im->save_cb = cb;
        im->save_user = user;
    }
}
void ogs5_backend_get_state(void *impl, ogs5_backend_state *out)
{
    impl5 *im = (impl5 *)impl;
    int i, btns = 0;
    if (!im || !out)
        return;
    memset(out, 0, sizeof(*out));
    out->wait_kind = im->wait_kind;
    out->done = im->vm_ready && im->vm.done;
    for (i = 0; i < BTN_MAX; i++)
        if (im->btns[i].used && im->btns[i].w > 0)
            btns++;
    out->menu_buttons = btns;
    out->sel_items = im->vm_ready ? im->vm.sel_count : 0;
    out->sel_hover = im->sel_hover;
    out->msg_id = im->msg_id;
    if (im->vm_ready)
        memcpy(out->scene, im->vm.scene, sizeof(out->scene));
    memcpy(out->msg_text, im->msg_buf, sizeof(out->msg_text));
    out->events = im->events;
    out->missing_res = im->missing_res;
    out->unknown_ops = im->unknown_ops;
    out->last_save_slot = im->last_save_slot;
}
