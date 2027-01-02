#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ogs_backend.h"
#include "ogs2_endian.h"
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
#define BACKLOG_MAX 200
#define READ_SCRIPTS_MAX 64
#define READ_BITS_MAX 8192 /* 每脚本已读 bitset 上限字节（msg_id<65536） */

typedef struct {
    char text[512];
    char voice[65];
    int msg_id;
} backlog5;

typedef struct {
    char name[33];
    uint8_t *bits;
    uint32_t bits_len;
} read5;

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
    int img_layer;           /* MENU_GROUP 9,val：按钮图源层，-1=菜单 chip 层 */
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
    int wait_ms;             /* TIMER 剩余 / SE 等待已耗（超时兜底） */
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
    /* 回想/自动/快进（壳层 command 5/8/9 与滚轮上） */
    backlog5 backlog[BACKLOG_MAX];
    int backlog_count;      /* 有效条目数（环形，head 为最旧） */
    int backlog_head;
    int backlog_active;
    int backlog_page;       /* 0=最新页，越大越旧 */
    int auto_mode, skip_mode, ctrl_skip;
    int auto_timer_ms;
    int msg_was_read;       /* 当前句进入前是否已读（skip 锁判定） */
    /* 系统画面（存/读/设置/鉴赏脚本压栈）：返回原深度时恢复
       被打断的 MSG 等待，避免丢当前句。 */
    int sys_depth;          /* 压栈前 VM 深度，0=不在系统画面 */
    int cg_cheat_active;    /* 长按鉴赏作弊全解锁（状态内，不写存档） */
    int32_t cg_cheat_saved[2000]; /* var2[3000..4999] 原解锁集：
                                     3000.. CG、4000.. 场景回想
                                     （SysSceneModeFlag 判 var2[4000..4009]，
                                     只置 3000 段场景槽仍锁死） */
    char sys_msg_buf[512];
    int sys_msg_id, sys_msg_waiting, sys_win_visible, sys_ui_hidden;
    int hover_x, hover_y;   /* 最近悬停坐标（对话框按钮条 hover 行用） */
    uint32_t last_msg_inst; /* 当前 MSG 指令序号（系统画面返回重演） */
    int last_msg_depth;
    uint32_t last_menu_inst; /* 当前 MENU_SEL 指令（同上，菜单等待） */
    int last_menu_depth;
    btn5 sys_btns[BTN_MAX]; /* 压栈前菜单按钮快照（鉴赏等覆盖 btns） */
    int sys_menu_waiting, sys_menu_base, sys_menu_chip, sys_menu_z;
    int sys_menu_hover, sys_menu_scroll;
    char sys_menu_cancel[64];
    layer5 *sys_layers; /* 菜单等待压栈时隔离的原图层（系统脚本会清层） */
    int last_load_partial;
    read5 reads[READ_SCRIPTS_MAX];
    int read_count;
    /* 引擎 UI 图（原版 FUN_00412516 写死加载）：SYSMSGWND 对话框
       部件表 + SYSSELWND1/2 选择肢底板（常态/悬停）。懒加载，
       资源包缺失时回退纯色板。ui_tried 防每帧重复查找。 */
    ogs2_image ui_msgwnd, ui_selwnd[2];
    int ui_tried, ui_msgwnd_ok, ui_selwnd_ok[2];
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
        /* IMG 头放置偏移为默认坐标（立绘/OBG），脚本
           SPR_INIT 显式坐标随后覆盖 */
        if (img.off_x || img.off_y) {
            l->x = img.off_x;
            l->y = img.off_y;
        }
        return;
    }
    im->missing_res++;
    l->solid = 0x2104; /* 深灰占位 */
    if (l->w == 0)
        l->w = 800;
    if (l->h == 0)
        l->h = 600;
}

static void ui_images_load(impl5 *im)
{
    static const char *names[3] = { "SYSMSGWND", "SYSSELWND1",
                                    "SYSSELWND2" };
    ogs2_image *dst[3];
    int *ok[3];
    int i;
    if (im->ui_tried)
        return;
    im->ui_tried = 1;
    dst[0] = &im->ui_msgwnd; ok[0] = &im->ui_msgwnd_ok;
    dst[1] = &im->ui_selwnd[0]; ok[1] = &im->ui_selwnd_ok[0];
    dst[2] = &im->ui_selwnd[1]; ok[2] = &im->ui_selwnd_ok[1];
    for (i = 0; i < 3; i++) {
        ogs5_pak_entry entry;
        memset(dst[i], 0, sizeof(*dst[i]));
        if (find_res(im, names[i], &entry) &&
            ogs5_img_is(entry.data, entry.size) &&
            ogs5_img_decode(entry.data, entry.size, dst[i]) == OGS2_OK)
            *ok[i] = 1;
    }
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

/* 动画类型归类（FUN_00403975）：6/16/23/25/27/33 入，
   7/24/32 出。此前 16/23/27 误作淡出方向反了。32 是
   alpha128->0、33 是 0->128（查询 dim 层），不是 256。 */
static int anim_is_in(int type)
{
    return type == 6 || type == 16 || type == 23 || type == 25 ||
           type == 27 || type == 33 || type == 1;
}
static void layer_anim_type(layer5 *l, int type, int dur_ms)
{
    if (type == 33)
        layer_anim(l, 1, dur_ms, 0, 128);
    else if (type == 32)
        layer_anim(l, 2, dur_ms, 128, 0);
    else if (anim_is_in(type))
        layer_anim(l, 1, dur_ms, 0, 256);
    else
        layer_anim(l, 2, dur_ms, l->alpha, 0);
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
            im->btns[i].img_layer = -1;
            return &im->btns[i];
        }
    return NULL;
}

/* FUN_00418c67 reset_all 对应：清 layers/btns/audio/wait/menu/msg/
   ui/root/cfg_opt/staff，var4 只清指定下标 90/93/107/108/109，
   不清 var2/str20/config/res 包。clear_snaps 时连快照一并清
   （attach 二次全复位）；读档/回标题保留快照。 */
static void cg_cheat_restore(impl5 *im);
static void reset_var4_418c67(impl5 *im)
{
    static const int idx[] = {90, 93, 107, 108, 109};
    size_t i;
    if (!im->vm_ready && !im->vm.str20)
        return;
    for (i = 0; i < sizeof(idx) / sizeof(idx[0]); i++)
        im->vm.var4[idx[i]] = 0;
}
static void reset_backend_state(impl5 *im, int clear_snaps,
                                int clear_history)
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
    im->backlog_active = 0;
    im->backlog_page = 0;
    if (clear_history) {
        im->backlog_count = 0;
        im->backlog_head = 0;
    }
    im->auto_mode = 0;
    im->skip_mode = 0;
    im->ctrl_skip = 0;
    im->auto_timer_ms = 0;
    if (im->sys_depth && im->sys_layers) {
        /* 系统画面返回下层途中触发 reset：隔离的原图层/按钮
           还要换回，sys_depth 留给 update 返回处理，不在此清 */
        cg_cheat_restore(im);
        im->dirty = 1;
        return;
    }
    im->sys_depth = 0;
    im->sys_menu_waiting = 0;
    if (im->sys_layers) {
        for (i = 0; i < LAYER_MAX; i++)
            if (im->sys_layers[i].has_img)
                ogs2_image_free(&im->sys_layers[i].img);
        free(im->sys_layers);
        im->sys_layers = NULL;
    }
    cg_cheat_restore(im); /* 回标题/复位：作弊全解锁不残留 */
    im->sys_msg_waiting = 0;
    im->dirty = 1;
}

/* 回想文本去掉名字标记 #F（正文格式 #F【名】#F\n正文，
   消息窗由 textbox 解析，回想直接显示需剥标记）。 */
static void backlog_clean(const char *text, char *out, size_t cap)
{
    size_t n = 0;
    if (!cap)
        return;
    while (*text && n + 1 < cap) {
        if (text[0] == '#' && text[1] == 'F') {
            text += 2;
            continue;
        }
        out[n++] = *text++;
    }
    out[n] = 0;
}

static void backlog_push(impl5 *im, const char *text, const char *voice,
                         int msg_id)
{
    int idx;
    if (!text || !text[0])
        return;
    if (im->backlog_count < BACKLOG_MAX) {
        idx = (im->backlog_head + im->backlog_count) % BACKLOG_MAX;
        im->backlog_count++;
    } else {
        idx = im->backlog_head;
        im->backlog_head = (im->backlog_head + 1) % BACKLOG_MAX;
    }
    backlog_clean(text, im->backlog[idx].text,
                  sizeof(im->backlog[idx].text));
    strncpy(im->backlog[idx].voice, voice ? voice : "",
            sizeof(im->backlog[idx].voice) - 1);
    im->backlog[idx].voice[sizeof(im->backlog[idx].voice) - 1] = 0;
    im->backlog[idx].msg_id = msg_id;
}

/* 已读标记（SysMsgFlag）：脚本名 -> bitset，bit=msg_id。 */
static read5 *read_get(impl5 *im, const char *name, int create)
{
    int i;
    for (i = 0; i < im->read_count; i++)
        if (strcmp(im->reads[i].name, name) == 0)
            return &im->reads[i];
    if (!create || im->read_count >= READ_SCRIPTS_MAX)
        return NULL;
    memset(&im->reads[im->read_count], 0, sizeof(read5));
    strncpy(im->reads[im->read_count].name, name, 32);
    return &im->reads[im->read_count++];
}
static void read_mark(impl5 *im, const char *script, int msg_id)
{
    read5 *r;
    uint32_t need;
    if (!script || !script[0] || msg_id < 0 || msg_id >= READ_BITS_MAX * 8)
        return;
    r = read_get(im, script, 1);
    if (!r)
        return;
    need = (uint32_t)msg_id / 8 + 1;
    if (need > r->bits_len) {
        uint8_t *nb = (uint8_t *)realloc(r->bits, need);
        if (!nb)
            return;
        memset(nb + r->bits_len, 0, need - r->bits_len);
        r->bits = nb;
        r->bits_len = need;
    }
    r->bits[msg_id / 8] |= (uint8_t)(1u << (msg_id % 8));
}

static int read_is(impl5 *im, const char *script, int msg_id)
{
    read5 *r;
    if (!script || msg_id < 0 || msg_id >= READ_BITS_MAX * 8)
        return 0;
    r = read_get(im, script, 0);
    if (!r || (uint32_t)msg_id / 8 >= r->bits_len)
        return 0;
    return (r->bits[msg_id / 8] >> (msg_id % 8)) & 1;
}

/* 长按鉴赏作弊结束：恢复原解锁集并重同步 var4[2000..]，
   SysFlag 序列化期间也用原值（见 sysflag_bytes），不写存档。 */
static void cg_cheat_restore(impl5 *im)
{
    int i;
    if (!im->cg_cheat_active)
        return;
    im->cg_cheat_active = 0;
    memcpy(&im->vm.var2[3000], im->cg_cheat_saved,
           sizeof(im->cg_cheat_saved));
    for (i = 0; i < 1000; i++)
        im->vm.var4[2000 + i] = im->vm.var2[3000 + i];
}

/* 系统画面脚本压栈（存/读/设置/鉴赏/回标题/退出确认）：
   只在 MSG/KEY 等待且不在系统画面时允许；保存被打断的 MSG，
   脚本返回原深度后由 update 恢复等待。脚本缺失返回 0。 */
static int sys_push(impl5 *im, const char *script)
{
    if (im->sys_depth || im->backlog_active)
        return 0;
    if (im->wait_kind != OGS5_WAIT_MSG &&
        im->wait_kind != OGS5_WAIT_KEY &&
        im->wait_kind != OGS5_WAIT_MENU)
        return 0;
    im->sys_msg_waiting = im->wait_kind == OGS5_WAIT_MSG;
    im->sys_menu_waiting = im->wait_kind == OGS5_WAIT_MENU;
    {
        if (im->sys_menu_waiting) {
            memcpy(im->sys_btns, im->btns, sizeof(im->btns));
            im->sys_menu_base = im->menu_base;
            im->sys_menu_chip = im->menu_chip_layer;
            im->sys_menu_z = im->menu_z;
            im->sys_menu_hover = im->menu_hover;
            im->sys_menu_scroll = im->menu_scroll;
            memcpy(im->sys_menu_cancel, im->menu_cancel,
                   sizeof(im->sys_menu_cancel));
        }
        /* 系统脚本（鉴赏等）会清/覆盖图层：原图层整表隔离，
           系统画面用新表，返回时换回。MSG 等待进入同样隔离，
           否则鉴赏退出后正文背景变成鉴赏图。 */
        im->sys_layers = im->layers;
        im->layers = (layer5 *)calloc(LAYER_MAX, sizeof(layer5));
        if (!im->layers) {
            im->layers = im->sys_layers;
            im->sys_layers = NULL;
        } else {
            int i;
            for (i = 0; i < LAYER_MAX; i++) {
                im->layers[i].alpha = 256;
                im->layers[i].solid = -1;
                im->layers[i].param[11] = 32768;
            }
        }
    }
    memcpy(im->sys_msg_buf, im->msg_buf, sizeof(im->sys_msg_buf));
    im->sys_msg_id = im->msg_id;
    im->sys_win_visible = im->win_visible;
    im->sys_ui_hidden = im->ui_hidden;
    {
        int depth_before = im->vm.depth;
        if (ogs5_vm_push_script(&im->vm, script) != OGS2_OK) {
            im->sys_msg_waiting = 0;
            im->sys_menu_waiting = 0;
            if (im->sys_layers) {
                free(im->layers);
                im->layers = im->sys_layers;
                im->sys_layers = NULL;
            }
            return 0;
        }
        /* 当前句 ip 已越过 MSG：回退到 MSG 指令，系统脚本返回后
           重演当前句（backlog/语音去重见 MSG 处理），不丢句不跳句 */
        if (im->sys_msg_waiting && im->last_msg_depth == depth_before)
            im->vm.frames[depth_before - 1].ip = im->last_msg_inst;
        /* 菜单等待同理：不回退 MENU_SEL，系统脚本返回后会落到
           菜单后第一段（标题鉴赏退出误进 START 开场） */
        if (im->sys_menu_waiting && im->last_menu_depth == depth_before)
            im->vm.frames[depth_before - 1].ip = im->last_menu_inst;
    }
    im->sys_depth = im->vm.depth - 1;
    if (im->sys_depth <= 0)
        im->sys_depth = 1;
    im->wait_kind = OGS5_WAIT_NONE;
    im->menu_visible = 0;
    im->auto_mode = 0;
    im->skip_mode = 0;
    im->dirty = 1;
    return 1;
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
        reset_backend_state(im, 0, 0);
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

/* SYS_SET/CFG_SET 功能号 -> SysEnv config[] 下标
   （FUN_004235a0 字段偏移，索引=(偏移-0xDC)/4）。
   此前直用功能号当下标：消息速度读到 0、auto 速度恒 0、
   CFG_SET 27 污染音量字段。未映射返回 -1。 */
static int cfg_index(int fn)
{
    static const struct { int fn, idx; } map[] = {
        {10,4},{11,5},{12,6},{13,8},{14,17},{15,18},{16,22},
        {17,27},{18,28},{19,29},{20,31},{21,30},{22,23},{23,25},
        {24,24},{25,16},{26,15},{27,32},{30,21},{31,13},{35,14},
        {60,36},{61,35},{67,34},{68,39},{69,33},{70,41},{71,40},
        {76,42}
    };
    size_t i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (map[i].fn == fn)
            return map[i].idx;
    return -1;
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
    if (getenv("OGS5_TRACE"))
        fprintf(stderr, "[gs5] %s:%u %04X %s args %d %d %d %d %d %d %s %s depth=%d wait=%d\n",
                ev->script, ev->inst_index, ev->opcode,
                ev->name ? ev->name : "?", a0, a1, a2, a3, a4, a5,
                s0 ? s0 : "", s1 ? s1 : "", im->vm.depth, im->wait_kind);
    switch (ev->opcode) {
    /* ---- 系统 ---- */
    case 0x00CE: { /* CFG_SET fn,val,...：功能号映射 config 下标
                      （FUN_00423a86）；音量 fn17/19/20/21 的 val
                      为 0..241，存衰减 val-241 */
        int idx = cfg_index(a0);
        if (idx >= 0)
            im->config[idx] = (a0 == 17 || a0 == 19 || a0 == 20 ||
                               a0 == 21) ? a1 - 241 : a1;
        break;
    }
    case 0x00D0: { /* SYS_SET fn,var_idx：配置值载入 kind4 变量 */
        int idx = cfg_index(a0);
        if (idx >= 0 && a1 >= 0 && a1 < OGS5_VAR_COUNT)
            im->vm.var4[a1] = im->config[idx];
        break;
    }
    case 0x00D2: /* CG_FLAG 0：原版清 skip flag+复位光标
                    （FUN_0041922e）；CG 解锁判定 var4[2000+]
                    由 SysCGModeFlag 脚本自己同步 */
        im->skip_mode = 0;
        im->ctrl_skip = 0;
        break;
    case 0x00D3: /* SYS_RESET 0：原版清 auto flag（FUN_0041925c） */
        im->auto_mode = 0;
        im->auto_timer_ms = 0;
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
    case 0x00DE: /* CFG_APPLY 0/1：原版全屏/窗口切换
                    （FUN_00402034），壳层无全屏概念时无操作；
                    此前当音量生效且量纲错，点全屏清零三路音量 */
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
    case 0x00EB: /* CFG_LAYER 605/606：系统画面结束。真包结构确证：
                     SysConfigMode EXIT 段以 606 收尾且其后直接是
                     ID_MSGSPEED3 handler（无 END/RET），不弹栈就会
                     落入 handler 循环（SELECT_NEXT->EXIT 死循环，
                     Esc 退不出/点击无反应）；SysLoad/Save/Query
                     606 后跟 END（弹栈后 END 不再执行，无害）；
                     605 在 Query 的 YES 路径后 GOTO EXIT 再 606，
                     本身不返回。此处 606=藏系统层 624/625+弹栈
                     回调用方（标题 GOTO ENTRY / 正文重演当前句）。
                     605 按 cfg_opt 模式（SysQuery* 入口 CFG_OPT
                     0,5 回标题/0,6 退出，decomp FUN_0041bad9）：
                     5=reset+压 SysRetTitle，6=退出；此前空转，
                     点「是」等于「否」弹回正文。 */
        if (a0 == 605 && im->cfg_opt[0] == 5) {
            reset_backend_state(im, 0, 1);
            reset_var4_418c67(im);
            /* 截断到根帧再压 SysRetTitle，其 RET_MAIN/CALL_SCR
               Main 正常回标题流程 */
            while (im->vm.depth > 1)
                ogs5_vm_pop_script(&im->vm);
            im->sys_depth = 0;
            ogs5_vm_push_script(&im->vm, "SysRetTitle");
            return 1;
        }
        if (a0 == 605 && im->cfg_opt[0] == 6) {
            im->vm.done = 1;
            return 1;
        }
        if (a0 == 606) {
            l = layer_get(im, 624);
            if (l)
                l->visible = 0;
            l = layer_get(im, 625);
            if (l)
                l->visible = 0;
            im->menu_visible = 0;
            ogs5_vm_pop_script(&im->vm);
        }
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
            if (a1 == 6) { /* 引用另一图层的图（625->46 系统画面背景：
                              SysConfig/SysLoad/SysSave 全屏图，脚本只
                              设 param3/6/11/2 不设 param1，原版此引用
                              即显示；此前不可见导致 CONFIG/读档只剩
                              标题背景+金色圆点按钮） */
                layer5 *src = layer_get(im, a2);
                if (src && src->has_img) {
                    if (!l->has_img || strcmp(l->name, src->name) != 0)
                        layer_load_image(im, l, src->name);
                    l->x = 0; l->y = 0; l->w = 0; l->h = 0;
                    l->sx = l->sy = l->sw = l->sh = 0;
                    l->alpha = 256;
                    l->anim_type = 0;
                    l->visible = 1;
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
            layer_anim_type(l, a1, a2);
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
    case 0x0169: /* UI_MODE 0 / 0x10000000：恢复时同步 box.visible */
        im->ui_hidden = a0 != 0;
        im->box.visible = im->win_visible && !im->ui_hidden;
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
            layer_anim_type(l, a1, a2);
        }
        break;
    case 0x017D: /* SPR_SHOW 588,alpha,2000,type,ms,0,0：全屏闪烁层（阻塞） */
        l = layer_get(im, a0);
        if (l) {
            l->x = 0; l->y = 0; l->w = 800; l->h = 600;
            /* a1 是 ARGB 颜色：-1 白闪、-65536(0xFFFF0000) 红闪
               （此前反了，白闪做成黑闪、红闪做成白闪） */
            l->solid = ogs2_rgb565((a1 >> 16) & 0xFF, (a1 >> 8) & 0xFF,
                                   a1 & 0xFF);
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
            /* slot5=OBG 横幅：IMG 头偏移 (0,64) 已由
               layer_load_image 设为默认坐标（此前推断居中
               y=126 偏下 62px） */
            l->visible = 1;
            /* OBG slot5 优先级在立绘前（原版 BS8096/OBG60000，
               param11 大者先画在后）：此前同值 80000 且小 id
               先画，KEEP OUT 被立绘压住 */
            l->param[11] = a0 == 5 ? 60000 : 80000;
            layer_anim(l, 1, a4, 0, 256);
        }
        if (a4 > 0) {
            im->wait_kind = OGS5_WAIT_TIMER;
            im->wait_ms = a4;
            return 1;
        }
        break;
    case 0x019B: /* BG_WAIT slot,7,ms,0：原版 FUN_004267f4 对
                     当前 slot 可见层启动 type7 淡出再等，此前
                     纯 timer 立绘退场仍留在画面 */
        l = layer_get(im, a0 == 5 ? 589 : 590);
        if (l && l->visible)
            layer_anim(l, 2, a2 > 0 ? a2 : 250, l->alpha, 0);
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
        {
            int replay = im->sys_depth && im->sys_msg_waiting &&
                         a0 == im->sys_msg_id;
            int dup = 0;
            if (im->backlog_count > 0) {
                int last = (im->backlog_head + im->backlog_count - 1) %
                           BACKLOG_MAX;
                char clean[512];
                backlog_clean(im->msg_buf, clean, sizeof(clean));
                dup = im->backlog[last].msg_id == a0 &&
                      strcmp(im->backlog[last].text, clean) == 0;
            }
            if (!dup)
                backlog_push(im, im->msg_buf,
                             ev->opcode == 0x01A9 ? arg_s(ev, 2) : NULL,
                             a0);
            im->msg_was_read = read_is(im, ev->script, a0);
            read_mark(im, ev->script, a0);
            im->auto_timer_ms = 0;
            im->last_msg_inst = ev->inst_index;
            im->last_msg_depth = im->vm.depth;
            if (ev->opcode == 0x01A9 && !replay)
                play_sound(im, OGS2_AUDIO_VOICE, 0, arg_s(ev, 2),
                           0, 0, 0);
        }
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
    case 0x01B0: /* WIN_MODE 0,show：恢复时同步 box.visible，
                     否则 KEY 等待压栈返回后对话框不回来 */
        im->win_visible = a1 != 0;
        im->box.visible = im->win_visible && !im->ui_hidden;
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
        im->wait_ms = 0;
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
    case 0x01F4: /* CG_INIT a,0：原版菜单选择等待点（dense
                     case 150 清 running flag，update 以 opcode
                     500 为等待）。MENU_SEL 只准备按钮不阻塞，
                     中间 FADE/SET/MENU_SCROLL 须先执行。 */
        im->last_menu_inst = ev->inst_index;
        im->last_menu_depth = im->vm.depth;
        im->menu_visible = 1;
        im->wait_kind = OGS5_WAIT_MENU;
        return 1;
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
    case 0x01F7: { /* MENU_GROUP id,field,val：真包用法确证
                      field1=启用状态（CONFIG 开关 handler 只改
                      此值+按钮矩形，不重发 MENU_ONKEY）；
                      field9=按钮图源层（CG 鉴赏已解锁槽 9,8=
                      SysCGModeThumb 层8，此前忽略导致缩略图
                      从 chip 图取 rect 花屏绿块）；
                      field2=刷新/重装、4=类型（滑杆/播放）、
                      5/6=BGM 播放态，仅记录。 */
        btn5 *b = btn_get(im, a0, 1);
        if (b) {
            b->group = a1; b->group_val = a2;
            if (a1 == 1)
                b->enabled = a2 != 0;
            else if (a1 == 9)
                b->img_layer = a2;
        }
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
    case 0x0202: /* MENU_SEL a,b,0：只准备/排序按钮不阻塞
                     （原版 dense case 160），等待在 CG_INIT */
        im->menu_visible = 1;
        break;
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
    case 0x028D: /* CFG_UI ~：SysConfigMode SELECT_NEXT 标签落点，
                     开关 handler 改完按钮后 GOTO 此处再次等待
                     菜单选择（同 MENU_SEL）；此前当配置生效直接
                     穿过到 ID_OK/EXIT 段，CONFIG 一进就退/循环。
                     等待前把 var4[30..64] 按 SysConfigModeFlag
                     逆映射写回 config（开关 handler 只改 var4，
                     此前不写回，改动重进/重启全丢）。 */
        {
            static const int fn_of_var[35] = {
                27,16,30,67,10,11,22,23,24,-1,38,38,-1,-1,-1,
                -1,-1,-1,-1,-1,17,19,20,21,12,60,15,14,26,25,
                34,13,31,68,76
            };
            int vi;
            for (vi = 0; vi < 35; vi++) {
                int fn = fn_of_var[vi], idx;
                if (fn < 0)
                    continue;
                idx = cfg_index(fn);
                if (idx >= 0)
                    im->config[idx] = im->vm.var4[30 + vi];
            }
        }
        im->last_menu_inst = ev->inst_index;
        im->last_menu_depth = im->vm.depth;
        im->menu_visible = 1;
        im->wait_kind = OGS5_WAIT_MENU;
        return 1;
    case 0x028E: { /* LOAD_RUN ~：按当前页 var2[11] 扫描 20 槽，
                      置 var4[20+k] 启用判定（SysLoadMode IF
                      var4[20+k]!=0）；此前空转，LOAD 槽全禁用
                      点不了。探测经 save_cb is_load=2，进程内
                      快照也算有档。日期/标题绘制未做。 */
        int k, page = im->vm.var2[11];
        if (page < 0) page = 0;
        if (page > 4) page = 4;
        for (k = 0; k < 20; k++) {
            int slot = page * 20 + k;
            int has = slot < SNAP_MAX && im->snaps[slot].var4 != NULL;
            if (!has && im->save_cb)
                has = im->save_cb(im->save_user, slot, 2);
            im->vm.var4[20 + k] = has ? 1 : 0;
        }
        break;
    }
    case 0x0292: /* BGM_UI ~：SysBGMMode SELECT_NEXT 标签落点，
                     同 CFG_UI 再次等待菜单选择 */
        im->last_menu_inst = ev->inst_index;
        im->last_menu_depth = im->vm.depth;
        im->menu_visible = 1;
        im->wait_kind = OGS5_WAIT_MENU;
        return 1;
    default:
        if (!ev->name)
            im->unknown_ops++;
        break;
    }
    return 0;
}

static void draw_text_color(impl5 *im, const char *text, int x, int y,
                            int cell, uint16_t color)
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
                             cell - 2, cell - 2, color);
        cx += cell;
    }
}
static void draw_text(impl5 *im, const char *text, int x, int y, int cell)
{
    draw_text_color(im, text, x, y, cell, 0xFFFF);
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
            if (b->img_layer >= 0 && b->img_layer < LAYER_MAX &&
                im->layers[b->img_layer].has_img)
                chip = &im->layers[b->img_layer];
            else
                chip = (im->menu_chip_layer >= 0 &&
                        im->menu_chip_layer < LAYER_MAX)
                           ? &im->layers[im->menu_chip_layer] : NULL;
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
    /* 选择肢：原版底板 SYSSELWND1（常态深紫）/SYSSELWND2
       （悬停白）543x36 居中（FUN_00412516 加载两图），
       悬停白板上文字须深色（壳层叠字同口径）。资源缺失
       回退纯色板。几何 bh36/间隔8 与壳层叠字一致。 */
    if (im->wait_kind == OGS5_WAIT_SEL && im->vm.sel_count > 0) {
        int count = im->vm.sel_count;
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2;
        ui_images_load(im);
        for (i = 0; i < count; i++) {
            int y = y0 + i * (bh + 8);
            int hover = i == im->sel_hover;
            if (im->ui_selwnd_ok[hover ? 1 : 0]) {
                ogs2_image *plate = &im->ui_selwnd[hover ? 1 : 0];
                ogs2_fb_blit_rect_alpha(&im->fb, plate, 128, y,
                                        0, 0, plate->width,
                                        plate->height, 255);
            } else {
                ogs2_fb_fill_rect(&im->fb, 128, y, 543, bh,
                                  hover ? 0xFFFF : 0x2104);
            }
            draw_text_color(im, im->vm.sel_text[i], 220, y + 8, 20,
                            hover ? 0x2104 : 0xFFFF);
        }
    }
    /* 消息窗：原版 SYSMSGWND 部件（FUN_00412516 写死矩形）：
       左角 src(0,504,94x142)->(16,443)，右角 src(94,504)->
       (688,443)，按钮条 src(188,536,568x110)->(114,562)；
       中间半透明黑底。选择肢等待时不画（原版选择窗独立）。
       名字在正文首行【】内，不另画名字牌。 */
    if (im->win_visible && im->box.visible && !im->ui_hidden &&
        !im->sys_depth &&
        im->wait_kind != OGS5_WAIT_SEL &&
        im->wait_kind != OGS5_WAIT_MENU) { /* 系统画面不叠消息窗 */
        ui_images_load(im);
        if (im->ui_msgwnd_ok) {
            /* 原版主板 800x252 全宽渐变 (0,348) src(0,0)，
               此前整块缺失只有自创半透明黑盒 16,443 768x142 */
            ogs2_fb_blit_rect_alpha(&im->fb, &im->ui_msgwnd,
                                    0, 348, 0, 0, 800, 252, 255);
            /* 图集路径文字（PSV 等无壳层叠字）仍需画，黑盒
               只作文字底；壳层叠字时 atlas 为空不双写 */
            if (im->atlas)
                ogs2_textbox_draw(&im->fb, &im->box, im->atlas,
                                  16, 443, 768, 142);
            ogs2_fb_blit_rect_alpha(&im->fb, &im->ui_msgwnd,
                                    16, 443, 0, 504, 94, 142, 255);
            ogs2_fb_blit_rect_alpha(&im->fb, &im->ui_msgwnd,
                                    688, 443, 94, 504, 94, 142, 255);
            /* 按钮条首行常态（金），悬停按钮取第二行（蓝）切片。
               按钮 dst 坐标由 SYSMSGWND alpha 列段实测：
               ▶115 >>137 <<159 LOAD181 SAVE219 ▲258 ▼282 ●306，
               y562 h24（src 188,536 起，行距 32）。接线见 tap。 */
            /* 藤蔓饰条 src(188,504,568x32)->(114,562) 此前未画；
               按钮常态行 y536 高32（此前高24裁底8px） */
            ogs2_fb_blit_rect_alpha(&im->fb, &im->ui_msgwnd,
                                    114, 562, 188, 504, 568, 32,
                                    255);
            ogs2_fb_blit_rect_alpha(&im->fb, &im->ui_msgwnd,
                                    114, 562, 188, 536, 568, 32,
                                    255);
            {
                static const int bx[8] = {115,137,159,181,219,258,282,306};
                static const int bw[8] = {20,20,20,36,36,20,20,20};
                int bi;
                for (bi = 0; bi < 8; bi++)
                    if (im->hover_y >= 562 && im->hover_y < 586 &&
                        im->hover_x >= bx[bi] &&
                        im->hover_x < bx[bi] + bw[bi])
                        ogs2_fb_blit_rect_alpha(
                            &im->fb, &im->ui_msgwnd, bx[bi], 562,
                            188 + (bx[bi] - 114), 568, bw[bi], 32, 255); /* hover 蓝行 y568，此前 558 错位10px */
            }
        }
    }
    /* 回想覆盖层：整帧压暗 + 面板 + 每页 5 条（最新在下）。
       原版 GsWin5 回想界面未实测，此为移植呈现（不冒充原版）。 */
    if (im->backlog_active) {
        int per = 5, pages, page, start, k;
        size_t px;
        for (px = 0; px < 800u * 600u; px++) {
            uint16_t c = im->pixels[px];
            im->pixels[px] = (uint16_t)(((c >> 1) & 0x7BEF));
        }
        ogs2_fb_fill_rect(&im->fb, 40, 30, 720, 540, 0x1082);
        ogs2_fb_fill_rect(&im->fb, 40, 30, 720, 2, 0xFFFF);
        pages = (im->backlog_count + per - 1) / per;
        if (pages < 1)
            pages = 1;
        page = im->backlog_page;
        if (page >= pages)
            page = pages - 1;
        start = im->backlog_count - (page + 1) * per;
        for (k = 0; k < per; k++) {
            int logical = start + k, idx, y;
            if (logical < 0 || logical >= im->backlog_count)
                continue;
            idx = (im->backlog_head + logical) % BACKLOG_MAX;
            y = 56 + k * 102;
            draw_text(im, im->backlog[idx].text, 64, y, 20);
            if (im->backlog[idx].voice[0])
                ogs2_fb_fill_rect(&im->fb, 712, y, 28, 20, 0x4A69);
        }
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
    for (i = 0; i < im->read_count; i++)
        free(im->reads[i].bits);
    ogs2_audio_free(im->audio);
    if (im->ui_msgwnd_ok)
        ogs2_image_free(&im->ui_msgwnd);
    if (im->ui_selwnd_ok[0])
        ogs2_image_free(&im->ui_selwnd[0]);
    if (im->ui_selwnd_ok[1])
        ogs2_image_free(&im->ui_selwnd[1]);
    free(im->layers);
    if (im->sys_layers) {
        for (i = 0; i < LAYER_MAX; i++)
            if (im->sys_layers[i].has_img)
                ogs2_image_free(&im->sys_layers[i].img);
        free(im->sys_layers);
    }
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
    int i, round;
    if (!im->vm_ready) {
        if (im->dirty)
            render(im);
        return;
    }
    if (im->backlog_active) { /* 回想中暂停推进（auto 计时亦停） */
        if (im->dirty)
            render(im);
        return;
    }
    advance_anims(im, dt_ms);
    /* skip/auto 连推多轮：每轮处理一个等待点，512 轮上限防死循环；
       skip 在选择肢/菜单停，auto 只推 MSG。 */
    for (round = 0; round < 512; round++) {
        /* UI 隐藏期间 auto/skip 暂停推进；skip 总开关
           var4[56]←config15、SKIPLOCK var4[57]←config14，
           均为 0=ON（SysConfigMode 按钮选中态确证，默认
           config14/15=0 即 skip 开+未读锁开） */
        int skipping = (im->skip_mode || im->ctrl_skip) &&
                       !im->ui_hidden && im->vm.var4[56] == 0;
        if (skipping && im->wait_kind == OGS5_WAIT_MSG &&
            im->vm.var4[57] == 0 && !im->msg_was_read) {
            im->skip_mode = 0;
            skipping = 0;
        }
        if (im->wait_kind == OGS5_WAIT_TIMER) {
            if (skipping) {
                advance_anims(im, UINT32_MAX);
                im->wait_kind = OGS5_WAIT_NONE;
            } else if (dt_ms >= (uint32_t)im->wait_ms)
                im->wait_kind = OGS5_WAIT_NONE;
            else
                im->wait_ms -= (int)dt_ms;
        } else if (im->wait_kind == OGS5_WAIT_MSG) {
            /* var4[54] 消息速度（CONFIG 按钮确证）：0=NOWAIT
               瞬间全显（默认 config12=0）/1=速い/2=普通/3=遅い。
               此前映射反了，默认最慢打字，auto 也被拖住。 */
            int speed = 30;
            int cfg = im->vm.var4[54];
            if (cfg <= 0) speed = 0;
            else if (cfg == 1) speed = 15;
            else if (cfg == 2) speed = 30;
            else speed = 50;
            if (skipping) {
                ogs2_textbox_tap(&im->box);
                if (ogs2_textbox_tap(&im->box))
                    im->wait_kind = OGS5_WAIT_NONE;
            } else {
                size_t before = im->box.shown_chars;
                ogs2_textbox_update(&im->box, dt_ms, speed);
                if (im->box.shown_chars != before)
                    im->dirty = 1;
                if (im->auto_mode && !im->ui_hidden &&
                    ogs2_textbox_done(&im->box)) {
                    /* 原版 auto 延迟（伪C FUN_00412516）：
                       ((config13*200)/241)*字数+(config39*4000)/2；
                       config13 默认 60、config39 默认 1。
                       VOICEWAIT var4[58]←config26 开时等语音播完。 */
                    int delay = ((im->config[13] * 200) / 241) *
                                    (int)im->box.shown_chars +
                                (im->config[39] * 4000) / 2;
                    if (im->vm.var4[58] != 0 && im->audio &&
                        ogs2_audio_playing_chan(im->audio,
                                                OGS2_AUDIO_VOICE, 0))
                        delay += 60000; /* 语音未完不推进（超时兜底） */
                    im->auto_timer_ms += (int)dt_ms;
                    if (im->auto_timer_ms >= delay &&
                        ogs2_textbox_tap(&im->box)) {
                        im->wait_kind = OGS5_WAIT_NONE;
                        im->auto_timer_ms = 0;
                    }
                }
            }
        } else if (im->wait_kind == OGS5_WAIT_KEY && skipping) {
            im->wait_kind = OGS5_WAIT_NONE;
        } else if (im->wait_kind == OGS5_WAIT_SE && im->audio) {
            /* 超时兜底：壳层音频不渲染（无声卡/暂停）时 SE 永不
               结束，标题終了会黑屏卡死；15s 后放行。 */
            im->wait_ms += (int)dt_ms;
            if (!ogs2_audio_playing_chan(im->audio, OGS2_AUDIO_SE,
                                         im->wait_chan) ||
                im->wait_ms > 15000)
                im->wait_kind = OGS5_WAIT_NONE;
        }
        if (im->wait_kind != OGS5_WAIT_NONE || im->vm.done)
            break;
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
                reset_backend_state(im, 0, 1);
                reset_var4_418c67(im);
            }
            im->in_sys_title = strcmp(ev.script, "SysTitle") == 0;
            if (handle_event(im, &ev))
                break;
        }
        /* 系统画面返回原深度：清标记（当前句已由 ip 回退重演）；
           退出脚本 UI_MODE 0x10000000 藏起的 UI 恢复压栈前状态，
           否则正文对话框/按钮条回不来（F3 设置退出卡死根源之一） */
        if (im->sys_depth && im->vm.depth <= im->sys_depth) {
            im->sys_depth = 0;
            cg_cheat_restore(im);
            if (im->sys_menu_waiting) {
                memcpy(im->btns, im->sys_btns, sizeof(im->btns));
                im->menu_base = im->sys_menu_base;
                im->menu_chip_layer = im->sys_menu_chip;
                im->menu_z = im->sys_menu_z;
                im->menu_hover = im->sys_menu_hover;
                im->menu_scroll = im->sys_menu_scroll;
                memcpy(im->menu_cancel, im->sys_menu_cancel,
                       sizeof(im->menu_cancel));
                im->sys_menu_waiting = 0;
            }
            if (im->sys_layers) {
                int i;
                for (i = 0; i < LAYER_MAX; i++)
                    if (im->layers[i].has_img)
                        ogs2_image_free(&im->layers[i].img);
                free(im->layers);
                im->layers = im->sys_layers;
                im->sys_layers = NULL;
            }
            im->sys_msg_waiting = 0;
            /* 返回的下层若是 SysTitle 不是新进标题：别让边沿
               检测 reset 清掉刚恢复的标题图层/按钮 */
            if (im->vm.depth >= 1 &&
                strcmp(im->vm.frames[im->vm.depth - 1].script,
                       "SysTitle") == 0)
                im->in_sys_title = 1;
            im->ui_hidden = im->sys_ui_hidden;
            im->win_visible = im->sys_win_visible;
            /* 菜单等待压栈返回：MENU_SEL 重演会再置 1，先置 1
               免得返回帧标题只有背景没有菜单按钮 */
            im->menu_visible = im->last_menu_depth == im->vm.depth;
            im->dirty = 1;
        }
        if (!skipping && !im->auto_mode)
            break;
        if (im->wait_kind == OGS5_WAIT_SEL ||
            im->wait_kind == OGS5_WAIT_MENU ||
            im->wait_kind == OGS5_WAIT_SE ||
            im->wait_kind == OGS5_WAIT_STAFF)
            break;
        if (im->auto_mode && !skipping &&
            im->wait_kind != OGS5_WAIT_NONE)
            break; /* auto 每帧最多推一句 */
        dt_ms = 0;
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
    if (im->backlog_active) {
        /* 点语音钮重播；上半屏翻旧页、下半屏翻新页（最新页
           下半屏退出），触屏无滚轮也能翻（此前点任意处退出，
           iOS/Android 只能看最新 5 条） */
        int per = 5, pages, page, start, k, hit = 0;
        pages = (im->backlog_count + per - 1) / per;
        if (pages < 1)
            pages = 1;
        page = im->backlog_page < pages ? im->backlog_page : pages - 1;
        start = im->backlog_count - (page + 1) * per;
        for (k = 0; k < per; k++) {
            int logical = start + k, idx, ey;
            if (logical < 0 || logical >= im->backlog_count)
                continue;
            idx = (im->backlog_head + logical) % BACKLOG_MAX;
            ey = 56 + k * 102;
            if (im->backlog[idx].voice[0] && x >= 700 && x < 756 &&
                y >= ey && y < ey + 28) {
                play_sound(im, OGS2_AUDIO_VOICE, 0,
                           im->backlog[idx].voice, 0, 0, 0);
                hit = 1;
            }
        }
        if (!hit) {
            if (y < 260 && page < pages - 1)
                im->backlog_page = page + 1;
            else if (y >= 420 && page > 0)
                im->backlog_page = page - 1;
            else
                im->backlog_active = 0;
        }
        im->dirty = 1;
        render(im);
        return;
    }
    if (im->ui_hidden && im->wait_kind == OGS5_WAIT_MSG) {
        /* UI 隐藏中点按先恢复对话框，不推进文本 */
        im->ui_hidden = 0;
        im->box.visible = 1;
        im->dirty = 1;
        render(im);
        return;
    }
    /* 对话框按钮条（SYSMSGWND，坐标见 render）：正文等待时
       点击不推进文本，分别接自动/快进/回想/读档/存档/
       回想上翻/下翻/隐藏 UI。此前静态贴图，点 LOAD/SAVE
       只推进一句。LOAD/SAVE 走 sys_push 系统脚本，返回
       重演当前句。 */
    /* sys_depth 中（场景回想整章重放）按钮条也要能用：
       原版回想就是从章节开头重放、靠已读快进到 H 段，此前
       !sys_depth 把自动/快进/回想全堵死，只能从头慢慢看
       （真机反馈进 H 内容不对）。LOAD/SAVE 走 sys_push，
       其内部 sys_depth 守卫会拒绝，不会误入。 */
    if (im->wait_kind == OGS5_WAIT_MSG && im->win_visible &&
        im->box.visible && !im->ui_hidden &&
        y >= 562 && y < 586) {
        static const int bx[8] = {115,137,159,181,219,258,282,306};
        static const int bw[8] = {20,20,20,36,36,20,20,20};
        int bi;
        for (bi = 0; bi < 8; bi++) {
            if (x < bx[bi] || x >= bx[bi] + bw[bi])
                continue;
            switch (bi) {
            case 0: /* ▶ 自动 */
                im->auto_mode = !im->auto_mode;
                if (im->auto_mode)
                    im->skip_mode = 0;
                im->auto_timer_ms = 0;
                break;
            case 1: /* >> 快进 */
                im->skip_mode = !im->skip_mode;
                if (im->skip_mode)
                    im->auto_mode = 0;
                break;
            case 2: /* << 回想 */
            case 5: /* ▲ 回想上翻 */
                if (im->backlog_count > 0) {
                    im->backlog_active = 1;
                    im->backlog_page = 0;
                }
                break;
            case 3: sys_push(im, "SysLoadMode"); break;
            case 4: sys_push(im, "SysSaveMode"); break;
            case 6: /* ▼ 下翻：回想未开时无动作（不推进） */
                break;
            case 7: /* ● 隐藏 UI（右键/壳菜单可恢复） */
                im->ui_hidden = 1;
                im->box.visible = 0;
                break;
            }
            im->dirty = 1;
            render(im);
            return;
        }
    }
    switch (im->wait_kind) {
    case OGS5_WAIT_MSG:
        if (ogs2_textbox_tap(&im->box))
            im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_KEY:
        /* KEY_WAIT 确认：结果 var4[0]=0（取消=1，SysCGModeView
           据此判 ID_PAGECANCEL） */
        im->vm.var4[0] = 0;
        advance_anims(im, UINT32_MAX);
        im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_TIMER:
    case OGS5_WAIT_STAFF:
    case OGS5_WAIT_SE:
        advance_anims(im, UINT32_MAX);
        im->wait_kind = OGS5_WAIT_NONE;
        break;
    case OGS5_WAIT_SEL: {
        int count = im->vm.sel_count;
        if (x < 0) { /* 手柄确认：选当前 hover（无则第一项） */
            int idx = im->sel_hover >= 0 ? im->sel_hover : 0;
            if (count > 0 && ogs5_vm_choose(&im->vm, idx) == OGS2_OK)
                im->wait_kind = OGS5_WAIT_NONE;
            break;
        }
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2;
        int i;
        for (i = 0; i < count; i++) {
            int by = y0 + i * (bh + 8);
            if (x >= 128 && x < 671 && y >= by && y < by + bh) {
                im->sel_hover = i;
                if (ogs5_vm_choose(&im->vm, i) == OGS2_OK)
                    im->wait_kind = OGS5_WAIT_NONE;
                break;
            }
        }
        break;
    }
    case OGS5_WAIT_MENU: {
        int idx = x < 0 ? im->menu_hover : btn_at(im, x, y);
        if (idx >= 0) {
            btn5 *b = &im->btns[idx];
            im->menu_hover = idx;
            /* CONFIG 音量滑杆 knob/增减钮（flag3=32）：原版引擎
               内拖动处理，ONKEY 标签 ID_VOL 与 ID_OK 同落点、
               ID_*VOLUMEMIN/MAX 落 END，点按跳标签会直接退出
               设置；拖动接线未做前点按不动作（不退出）。 */
            if (b->flag3 == 32 &&
                (strcmp(b->label, "ID_VOL") == 0 ||
                 strstr(b->label, "VOLUME") != NULL))
                break;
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
    if (im->backlog_active) {
        im->backlog_active = 0;
        im->dirty = 1;
        render(im);
        return;
    }
    if (im->ui_hidden && im->wait_kind == OGS5_WAIT_MSG) {
        im->ui_hidden = 0;
        im->box.visible = 1;
    } else if (im->wait_kind == OGS5_WAIT_MENU && im->menu_cancel[0]) {
        if (ogs5_vm_jump_label(&im->vm, im->menu_cancel) == OGS2_OK) {
            im->wait_kind = OGS5_WAIT_NONE;
            im->menu_visible = 0;
        }
    } else if (im->wait_kind == OGS5_WAIT_KEY) {
        /* KEY_WAIT 取消：结果 var4[0]=1（确认=0），
           SysCGModeView 据此走 ID_PAGECANCEL。 */
        im->vm.var4[0] = 1;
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
    if (im->backlog_active) {
        int pages = (im->backlog_count + 4) / 5;
        if (dir < 0) { /* 上滚看更旧 */
            if (im->backlog_page < pages - 1)
                im->backlog_page++;
        } else if (im->backlog_page > 0)
            im->backlog_page--;
        else
            im->backlog_active = 0; /* 最新页再下滑退出 */
        im->dirty = 1;
        render(im);
        return;
    }
    switch (im->wait_kind) {
    case OGS5_WAIT_MSG:
        if (dir > 0 && ogs2_textbox_tap(&im->box))
            im->wait_kind = OGS5_WAIT_NONE;
        else if (dir < 0 && im->backlog_count > 0 &&
                 !im->sys_depth) {
            im->backlog_active = 1;
            im->backlog_page = 0;
        }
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
    if (x >= 0 && y >= 0 &&
        (im->hover_x != x || im->hover_y != y)) {
        im->hover_x = x;
        im->hover_y = y;
        if (im->wait_kind == OGS5_WAIT_MSG && y >= 562 && y < 586) {
            im->dirty = 1;
            render(im);
        }
    }
    if (x == -2 || x == -3) { /* 手柄左右：移菜单/选择肢光标 */
        wheel(p, x == -2 ? -1 : 1, 400, 300);
        return;
    }
    if (im->wait_kind == OGS5_WAIT_SEL) {
        int count = im->vm.sel_count;
        int bh = 36, total = count * (bh + 8);
        int y0 = (600 - total) / 2, i, found = -1;
        for (i = 0; i < count; i++) {
            int by = y0 + i * (bh + 8);
            if (x >= 128 && x < 671 && y >= by && y < by + bh)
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
    /* 与 GsWin2 折叠菜单同编号。GsWin5 系统画面由游戏脚本驱动：
       1存档 SysSaveMode / 2读档 SysLoadMode / 3设置 SysConfigMode /
       4回标题 SysQueryTitle / 10鉴赏 SysCGMode / 11退出 SysQueryExit，
       压栈执行、返回恢复 MSG。5回想 6隐藏 8自动 9快进（互斥）
       13/14快存快读（专用槽，不落盘文件由壳层回调另存）。
       脚本缺失/时机不对返回 0，壳层如实提示不推进。 */
    if (!im->vm_ready || im->vm.done)
        return 0;
    switch (cmd) {
    case 1: return sys_push(im, "SysSaveMode");
    case 2: return sys_push(im, "SysLoadMode");
    case 3: return sys_push(im, "SysConfigMode");
    case 4: return sys_push(im, "SysQueryTitle");
    case 10: return sys_push(im, "SysCGMode"); /* CG鉴赏短按：只看已解锁 */
    case 16: { /* 长按后门：强制进+全解锁，状态内作弊不写存档。
                  解锁集 var2[3000..4999]：3000 段 CG（SysCGModeFlag
                  判 var2[3000..]）、4000 段场景回想（SysSceneModeFlag
                  判 var2[4000..4009]），退出鉴赏恢复原值，
                  SysFlag 落盘也用原值。 */
        int i, ok;
        if (im->cg_cheat_active)
            return 0; /* 鉴赏内再长按：此前 sys_push 必失败后
                         无条件 restore，人还在鉴赏里作弊被取消 */
        {
            memcpy(im->cg_cheat_saved, &im->vm.var2[3000],
                   sizeof(im->cg_cheat_saved));
            im->cg_cheat_active = 1;
        }
        for (i = 0; i < 2000; i++)
            im->vm.var2[3000 + i] = 1;
        ok = sys_push(im, "SysCGMode");
        if (!ok)
            cg_cheat_restore(im);
        return ok;
    }
    case 18: /* 回跳：系统画面中返回（深度恢复由 update 处理） */
        return im->sys_depth ? 1 : 0;
    case 11: return sys_push(im, "SysQueryExit");
    case 5:
        if (im->backlog_active) {
            im->backlog_active = 0;
        } else if (im->backlog_count > 0 && !im->sys_depth &&
                   im->wait_kind == OGS5_WAIT_MSG) {
            im->backlog_active = 1;
            im->backlog_page = 0;
        } else
            return 0;
        im->dirty = 1;
        render(im);
        return 1;
    case 6:
        im->ui_hidden = !im->ui_hidden;
        im->dirty = 1;
        render(im);
        return 1;
    case 8:
        im->auto_mode = !im->auto_mode;
        if (im->auto_mode)
            im->skip_mode = 0;
        im->auto_timer_ms = 0;
        return 1;
    case 9:
        im->skip_mode = !im->skip_mode;
        if (im->skip_mode)
            im->auto_mode = 0;
        return 1;
    case 13: /* 快存：菜单/系统画面等待时快照不含按钮状态，
                快读会卡死/自动确认，拒绝并由壳提示 */
        if (im->wait_kind == OGS5_WAIT_MENU || im->sys_depth)
            return 0;
        snapshot_save(im, SNAP_MAX - 1);
        if (!im->snaps[SNAP_MAX - 1].used)
            return 0;
        if (im->save_cb)
            im->save_cb(im->save_user, SNAP_MAX - 1, 0);
        return 1;
    case 14:
        if (im->wait_kind == OGS5_WAIT_MENU || im->sys_depth)
            return 0;
        if (im->save_cb)
            im->save_cb(im->save_user, SNAP_MAX - 1, 1);
        if (!snapshot_load(im, SNAP_MAX - 1))
            return 0;
        im->dirty = 1;
        render(im);
        return 1;
    default:
        return 0;
    }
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
    reset_backend_state(im, 1, 1);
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
    out->backlog_active = im->backlog_active;
    out->backlog_count = im->backlog_count;
    out->auto_mode = im->auto_mode;
    out->skip_mode = im->skip_mode || im->ctrl_skip;
    out->last_load_partial = im->last_load_partial;
}

void ogs5_backend_set_ctrl_skip(void *impl, int on)
{
    impl5 *im = (impl5 *)impl;
    if (im)
        im->ctrl_skip = on != 0;
}

int ogs5_backend_snapshot_load(void *impl, int slot)
{
    impl5 *im = (impl5 *)impl;
    if (!im || !im->vm_ready)
        return 0;
    if (!snapshot_load(im, slot))
        return 0;
    im->dirty = 1;
    render(im);
    return 1;
}

/* ---- 存档落盘（data%03d.sav 原版容器）----
   段大小与原版样本一致：17412/10080/808120/40000/256000/
   150532/12..48/2176。段3=var4、段4=str40 与原版同布局；
   段0 首 128B 当前脚本名（原版同），其后移植标记+快照元数据；
   段5 回想环；段6 每帧 12B（ip 等）；段1/2/7 原版内容
   （缩略图/图层状态等）未确证，写零。原版 PC 读本档时
   var4/str40/脚本名可读，图层等段为零，行为未实测，不冒充
   完全互通；本移植读原版档为部分恢复（见 load_bytes）。 */
#define SAVE5_SEG0 17412u
#define SAVE5_SEG1 10080u
#define SAVE5_SEG2 808120u
#define SAVE5_SEG5 150532u
#define SAVE5_SEG7 2176u
#define SNAP_MARKER "OGS5SNAP"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t *p) { return ogs2_rd32(p); }

static int snap_alloc(snap5 *sn)
{
    if (!sn->var4)
        sn->var4 = (int32_t *)malloc(sizeof(int32_t) * OGS5_VAR_COUNT);
    if (!sn->str40)
        sn->str40 = (char *)malloc((size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    return sn->var4 && sn->str40;
}

ogs2_err ogs5_backend_save_bytes(void *impl, int slot,
                                 uint8_t **out, size_t *out_size)
{
    impl5 *im = (impl5 *)impl;
    snap5 *sn;
    ogs5_save save;
    uint8_t *plain = NULL, *header = NULL;
    size_t off = 0;
    uint32_t seg6;
    int i;
    ogs2_err err;
    if (!im || !out || !out_size || slot < 0 || slot >= SNAP_MAX)
        return OGS2_ERR_INVAL;
    sn = &im->snaps[slot];
    if (!sn->used || !sn->var4 || !sn->str40)
        return OGS2_ERR_RANGE;
    seg6 = (uint32_t)(sn->depth > 1 ? sn->depth * 12 : 12);
    memset(&save, 0, sizeof(save));
    save.seg_count = 8;
    save.seg_sizes[0] = SAVE5_SEG0;
    save.seg_sizes[1] = SAVE5_SEG1;
    save.seg_sizes[2] = SAVE5_SEG2;
    save.seg_sizes[3] = OGS5_VAR_COUNT * 4;
    save.seg_sizes[4] = OGS5_STR_COUNT * OGS5_STR_SIZE;
    save.seg_sizes[5] = SAVE5_SEG5;
    save.seg_sizes[6] = seg6;
    save.seg_sizes[7] = SAVE5_SEG7;
    for (i = 0; i < 8; i++)
        save.plain_len += save.seg_sizes[i];
    plain = (uint8_t *)calloc(1, save.plain_len);
    header = (uint8_t *)calloc(1, 0x40 + 8 * 4 + 0x1C0);
    if (!plain || !header) {
        free(plain); free(header);
        return OGS2_ERR_NOMEM;
    }
    /* 段0 */
    {
        uint8_t *s0 = plain;
        uint8_t *p = s0 + 128;
        const char *cur = sn->depth > 0 ? sn->script[sn->depth - 1] : "";
        memcpy(s0, cur, strlen(cur) < 127 ? strlen(cur) : 127);
        memcpy(p, SNAP_MARKER, 8); p += 8;
        put32(p, 1); p += 4;                 /* 版本 */
        put32(p, (uint32_t)sn->depth); p += 4;
        put32(p, (uint32_t)sn->if_depth); p += 4;
        put32(p, (uint32_t)sn->sel_active); p += 4;
        put32(p, (uint32_t)sn->sel_count); p += 4;
        put32(p, (uint32_t)sn->sel_waiting); p += 4;
        put32(p, (uint32_t)sn->msg_id); p += 4;
        put32(p, (uint32_t)sn->msg_waiting); p += 4;
        put32(p, (uint32_t)sn->win_visible); p += 4;
        put32(p, (uint32_t)sn->ui_hidden); p += 4;
        put32(p, (uint32_t)im->root_flag); p += 4;
        put32(p, (uint32_t)im->cfg_opt[0]); p += 4;
        put32(p, (uint32_t)im->cfg_opt[1]); p += 4;
        for (i = 0; i < OGS5_SYSENV_CONFIG; i++) {
            put32(p, (uint32_t)im->config[i]); p += 4;
        }
        memcpy(p, sn->scene, 128); p += 128;
        memcpy(p, sn->entry, 65); p += 128;
        memcpy(p, sn->bg_name, 65); p += 128;
        memcpy(p, sn->msg_buf, 512); p += 512;
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            memcpy(p, sn->script[i], 65); p += 65;
        }
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            put32(p, sn->ip[i]); p += 4;
        }
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            *p++ = sn->caller_if[i].depth;
            memcpy(p, sn->caller_if[i].taken, 31); p += 31;
        }
        for (i = 0; i < 32; i++) {
            put32(p, (uint32_t)sn->if_stack[i]); p += 4;
        }
        memcpy(p, sn->sel_text, sizeof(sn->sel_text));
        p += sizeof(sn->sel_text);
        memcpy(p, sn->sel_label, sizeof(sn->sel_label));
        p += sizeof(sn->sel_label);
        /* p 必须落在段0内（编译期尺寸固定，防御性检查） */
        if ((size_t)(p - s0) > SAVE5_SEG0) {
            free(plain); free(header);
            return OGS2_ERR_RANGE;
        }
    }
    off = SAVE5_SEG0 + SAVE5_SEG1 + SAVE5_SEG2;
    memcpy(plain + off, sn->var4, OGS5_VAR_COUNT * 4);
    off += OGS5_VAR_COUNT * 4;
    memcpy(plain + off, sn->str40,
           (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    off += (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE;
    /* 段5 回想环：count/head + 定长记录 text512+voice65+id4+pad3 */
    {
        uint8_t *s5 = plain + off;
        put32(s5, (uint32_t)im->backlog_count);
        put32(s5 + 4, (uint32_t)im->backlog_head);
        for (i = 0; i < BACKLOG_MAX; i++) {
            uint8_t *rec = s5 + 8 + (size_t)i * 584;
            memcpy(rec, im->backlog[i].text, 512);
            memcpy(rec + 512, im->backlog[i].voice, 65);
            put32(rec + 580, (uint32_t)im->backlog[i].msg_id);
        }
    }
    off += SAVE5_SEG5;
    for (i = 0; i < sn->depth && i < OGS5_CALL_MAX; i++)
        put32(plain + off + (size_t)i * 12, sn->ip[i]);
    /* 头 */
    memcpy(header, "LILITH LocalData", 16);
    put32(header + 0x20, 8);
    for (i = 0; i < 8; i++)
        put32(header + 0x40 + i * 4, save.seg_sizes[i]);
    put32(header + 0x60, 255);
    {
        time_t t = time(NULL);
        struct tm *tmv = t != (time_t)-1 ? localtime(&t) : NULL;
        if (tmv) {
            put32(header + 0xA0, (uint32_t)(tmv->tm_year + 1900));
            put32(header + 0xA4, (uint32_t)(tmv->tm_mon + 1));
            put32(header + 0xA8, (uint32_t)tmv->tm_mday);
            put32(header + 0xAC, (uint32_t)tmv->tm_wday);
            put32(header + 0xB0, (uint32_t)tmv->tm_hour);
            put32(header + 0xB4, (uint32_t)tmv->tm_min);
        }
    }
    memcpy(header + 0x120, sn->scene,
           strlen(sn->scene) < 255 ? strlen(sn->scene) : 255);
    save.header = header;
    save.header_len = 0x40 + 8 * 4 + 0x1C0;
    save.plain = plain;
    err = ogs5_save_build(&save,
                          (uint8_t)((time(NULL) ^ (slot * 37)) & 0xFF),
                          out, out_size);
    free(plain);
    free(header);
    return err;
}

ogs2_err ogs5_backend_load_bytes(void *impl, int slot,
                                 const uint8_t *data, size_t size)
{
    impl5 *im = (impl5 *)impl;
    ogs5_save save;
    snap5 *sn;
    const uint8_t *seg0, *seg3, *seg4, *seg5;
    size_t len0 = 0, len3 = 0, len4 = 0, len5 = 0;
    ogs2_err err;
    int i;
    if (!im || !data || slot < 0 || slot >= SNAP_MAX)
        return OGS2_ERR_INVAL;
    err = ogs5_save_parse(data, size, &save);
    if (err != OGS2_OK)
        return err;
    seg0 = ogs5_save_segment(&save, 0, &len0);
    seg3 = ogs5_save_segment(&save, 3, &len3);
    seg4 = ogs5_save_segment(&save, 4, &len4);
    seg5 = ogs5_save_segment(&save, 5, &len5);
    if (!seg0 || len0 < 128 || !seg3 || len3 < OGS5_VAR_COUNT * 4 ||
        !seg4 || len4 < (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE) {
        ogs5_save_free(&save);
        return OGS2_ERR_FORMAT;
    }
    sn = &im->snaps[slot];
    if (!snap_alloc(sn)) {
        ogs5_save_free(&save);
        return OGS2_ERR_NOMEM;
    }
    memset(sn->script, 0, sizeof(sn->script));
    memset(sn->ip, 0, sizeof(sn->ip));
    memcpy(sn->var4, seg3, OGS5_VAR_COUNT * 4);
    memcpy(sn->str40, seg4, (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    sn->sel_active = sn->sel_count = sn->sel_waiting = 0;
    sn->msg_waiting = 0;
    sn->msg_buf[0] = 0;
    sn->bg_name[0] = 0;
    sn->scene[0] = 0;
    sn->entry[0] = 0;
    sn->win_visible = 1;
    sn->ui_hidden = 0;
    im->last_load_partial = 0;
    if (len0 >= 128 + 8 && memcmp(seg0 + 128, SNAP_MARKER, 8) == 0) {
        const uint8_t *p = seg0 + 128 + 8;
        uint32_t version = get32(p); p += 4;
        if (version != 1) {
            ogs5_save_free(&save);
            return OGS2_ERR_FORMAT;
        }
        sn->depth = (int)get32(p); p += 4;
        sn->if_depth = (int)get32(p); p += 4;
        sn->sel_active = (int)get32(p); p += 4;
        sn->sel_count = (int)get32(p); p += 4;
        sn->sel_waiting = (int)get32(p); p += 4;
        sn->msg_id = (int)get32(p); p += 4;
        sn->msg_waiting = (int)get32(p); p += 4;
        sn->win_visible = (int)get32(p); p += 4;
        sn->ui_hidden = (int)get32(p); p += 4;
        im->root_flag = (int)get32(p); p += 4;
        im->cfg_opt[0] = (int)get32(p); p += 4;
        im->cfg_opt[1] = (int)get32(p); p += 4;
        for (i = 0; i < OGS5_SYSENV_CONFIG; i++) {
            im->config[i] = (int)get32(p); p += 4;
        }
        memcpy(sn->scene, p, 128); sn->scene[127] = 0; p += 128;
        memcpy(sn->entry, p, 65); sn->entry[64] = 0; p += 128;
        memcpy(sn->bg_name, p, 65); sn->bg_name[64] = 0; p += 128;
        memcpy(sn->msg_buf, p, 512); sn->msg_buf[511] = 0; p += 512;
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            memcpy(sn->script[i], p, 65);
            sn->script[i][64] = 0;
            p += 65;
        }
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            sn->ip[i] = get32(p); p += 4;
        }
        for (i = 0; i < OGS5_CALL_MAX; i++) {
            sn->caller_if[i].depth = *p++;
            memcpy(sn->caller_if[i].taken, p, 31); p += 31;
        }
        for (i = 0; i < 32; i++) {
            sn->if_stack[i] = (int)get32(p); p += 4;
        }
        memcpy(sn->sel_text, p, sizeof(sn->sel_text));
        p += sizeof(sn->sel_text);
        memcpy(sn->sel_label, p, sizeof(sn->sel_label));
        if (sn->depth < 1 || sn->depth > OGS5_CALL_MAX) {
            ogs5_save_free(&save);
            return OGS2_ERR_FORMAT;
        }
        if (seg5 && len5 >= 8 + (size_t)BACKLOG_MAX * 584) {
            im->backlog_count = (int)get32(seg5);
            im->backlog_head = (int)get32(seg5 + 4);
            if (im->backlog_count < 0 ||
                im->backlog_count > BACKLOG_MAX ||
                im->backlog_head < 0 ||
                im->backlog_head >= BACKLOG_MAX) {
                im->backlog_count = 0;
                im->backlog_head = 0;
            } else {
                for (i = 0; i < BACKLOG_MAX; i++) {
                    const uint8_t *rec = seg5 + 8 + (size_t)i * 584;
                    memcpy(im->backlog[i].text, rec, 512);
                    im->backlog[i].text[511] = 0;
                    memcpy(im->backlog[i].voice, rec + 512, 65);
                    im->backlog[i].voice[64] = 0;
                    im->backlog[i].msg_id = (int)get32(rec + 580);
                }
            }
        }
    } else {
        /* 原版 PC 档：段0 首 128B 脚本名 + var4/str40 部分恢复，
           从该脚本头执行（图层/调用栈/当前句无法确证恢复）。 */
        char name[65];
        size_t nl = 0;
        while (nl < 64 && seg0[nl])
            nl++;
        memcpy(name, seg0, nl);
        name[nl] = 0;
        if (!name[0]) {
            ogs5_save_free(&save);
            return OGS2_ERR_FORMAT;
        }
        sn->depth = 1;
        strncpy(sn->script[0], name, 64);
        sn->ip[0] = 0;
        sn->if_depth = 0;
        im->last_load_partial = 1;
    }
    sn->used = 1;
    ogs5_save_free(&save);
    return OGS2_OK;
}

/* ---- 系统文件 ---- */
ogs2_err ogs5_backend_sysflag_bytes(void *impl, uint8_t **out,
                                    size_t *out_size)
{
    impl5 *im = (impl5 *)impl;
    uint8_t header[0x40];
    uint8_t *plain;
    size_t plain_len = OGS5_VAR_COUNT * 4 +
                       (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE;
    ogs2_err err;
    if (!im || !im->vm_ready || !out || !out_size)
        return OGS2_ERR_INVAL;
    plain = (uint8_t *)malloc(plain_len);
    if (!plain)
        return OGS2_ERR_NOMEM;
    memcpy(plain, im->vm.var2, OGS5_VAR_COUNT * 4);
    if (im->cg_cheat_active) /* 作弊全解锁不写存档：落盘用原解锁集 */
        memcpy(plain + 3000 * 4, im->cg_cheat_saved,
               sizeof(im->cg_cheat_saved));
    memcpy(plain + OGS5_VAR_COUNT * 4, im->vm.str20,
           (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    memset(header, 0, sizeof(header));
    memcpy(header, "LILITH SysData", 15);
    err = ogs5_sysflag_build(header, plain, plain_len,
                             (uint8_t)(time(NULL) & 0xFF), out, out_size);
    free(plain);
    return err;
}

ogs2_err ogs5_backend_sysflag_load(void *impl, const uint8_t *data,
                                   size_t size)
{
    impl5 *im = (impl5 *)impl;
    uint8_t *plain = NULL;
    size_t plain_len = 0, need = OGS5_VAR_COUNT * 4 +
                       (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE;
    ogs2_err err;
    if (!im || !im->vm_ready || !data)
        return OGS2_ERR_INVAL;
    err = ogs5_sysflag_parse(data, size, &plain, &plain_len, NULL);
    if (err != OGS2_OK)
        return err;
    if (plain_len != need) {
        free(plain);
        return OGS2_ERR_FORMAT;
    }
    memcpy(im->vm.var2, plain, OGS5_VAR_COUNT * 4);
    if (im->vm.str20)
        memcpy(im->vm.str20, plain + OGS5_VAR_COUNT * 4,
               (size_t)OGS5_STR_COUNT * OGS5_STR_SIZE);
    free(plain);
    return OGS2_OK;
}

ogs2_err ogs5_backend_sysenv_bytes(void *impl, uint8_t **out,
                                   size_t *out_size)
{
    impl5 *im = (impl5 *)impl;
    ogs5_sysenv *env;
    ogs2_err err;
    int i;
    if (!im || !out || !out_size)
        return OGS2_ERR_INVAL;
    env = (ogs5_sysenv *)calloc(1, sizeof(*env));
    if (!env)
        return OGS2_ERR_NOMEM;
    ogs5_sysenv_defaults(env);
    for (i = 0; i < OGS5_SYSENV_CONFIG; i++)
        env->config[i] = im->config[i];
    *out = (uint8_t *)malloc(OGS5_SYSENV_SIZE);
    if (!*out) {
        free(env);
        return OGS2_ERR_NOMEM;
    }
    err = ogs5_sysenv_build(env, *out, OGS5_SYSENV_SIZE, out_size);
    if (err != OGS2_OK) {
        free(*out);
        *out = NULL;
    }
    free(env);
    return err;
}

ogs2_err ogs5_backend_sysenv_load(void *impl, const uint8_t *data,
                                  size_t size)
{
    impl5 *im = (impl5 *)impl;
    ogs5_sysenv *env;
    ogs2_err err;
    int i;
    if (!im || !data)
        return OGS2_ERR_INVAL;
    env = (ogs5_sysenv *)calloc(1, sizeof(*env));
    if (!env)
        return OGS2_ERR_NOMEM;
    err = ogs5_sysenv_parse(data, size, env, NULL);
    if (err == OGS2_OK)
        for (i = 0; i < OGS5_SYSENV_CONFIG; i++)
            im->config[i] = env->config[i];
    free(env);
    return err;
}

ogs2_err ogs5_backend_msgflag_bytes(void *impl, uint8_t **out,
                                    size_t *out_size)
{
    impl5 *im = (impl5 *)impl;
    ogs5_msgflag_entry entries[READ_SCRIPTS_MAX];
    int i;
    ogs2_err err;
    if (!im || !out || !out_size)
        return OGS2_ERR_INVAL;
    for (i = 0; i < im->read_count; i++) {
        memset(&entries[i], 0, sizeof(entries[i]));
        strncpy(entries[i].name, im->reads[i].name, 32);
        entries[i].bits = im->reads[i].bits;
        entries[i].bits_len = im->reads[i].bits_len;
    }
    err = ogs5_msgflag_build(entries, (uint32_t)im->read_count,
                             NULL, 0, out_size);
    if (err != OGS2_ERR_RANGE && err != OGS2_OK)
        return err;
    *out = (uint8_t *)malloc(*out_size ? *out_size : 1);
    if (!*out)
        return OGS2_ERR_NOMEM;
    err = ogs5_msgflag_build(entries, (uint32_t)im->read_count,
                             *out, *out_size, out_size);
    if (err != OGS2_OK) {
        free(*out);
        *out = NULL;
    }
    return err;
}

ogs2_err ogs5_backend_msgflag_load(void *impl, const uint8_t *data,
                                   size_t size)
{
    impl5 *im = (impl5 *)impl;
    ogs5_msgflag_entry entries[READ_SCRIPTS_MAX];
    uint32_t count = 0, i;
    ogs2_err err;
    if (!im || !data)
        return OGS2_ERR_INVAL;
    err = ogs5_msgflag_parse(data, size, entries, READ_SCRIPTS_MAX,
                             &count);
    if (err != OGS2_OK)
        return err;
    for (i = 0; i < count; i++) {
        read5 *r = read_get(im, entries[i].name, 1);
        if (!r)
            continue;
        if (entries[i].bits_len > READ_BITS_MAX)
            continue;
        free(r->bits);
        r->bits = NULL;
        r->bits_len = 0;
        if (entries[i].bits_len) {
            r->bits = (uint8_t *)malloc(entries[i].bits_len);
            if (!r->bits)
                return OGS2_ERR_NOMEM;
            memcpy(r->bits, entries[i].bits, entries[i].bits_len);
            r->bits_len = entries[i].bits_len;
        }
    }
    return OGS2_OK;
}

int ogs5_backend_backlog_entry(void *impl, int index,
                               char *text, size_t text_cap,
                               char *voice, size_t voice_cap)
{
    impl5 *im = (impl5 *)impl;
    int per = 5, pages, page, start, logical, idx;
    if (!im || index < 0 || index >= per || im->backlog_count <= 0)
        return 0;
    pages = (im->backlog_count + per - 1) / per;
    page = im->backlog_page < pages ? im->backlog_page : pages - 1;
    start = im->backlog_count - (page + 1) * per;
    logical = start + index;
    if (logical < 0 || logical >= im->backlog_count)
        return 0;
    idx = (im->backlog_head + logical) % BACKLOG_MAX;
    if (text && text_cap) {
        strncpy(text, im->backlog[idx].text, text_cap - 1);
        text[text_cap - 1] = 0;
    }
    if (voice && voice_cap) {
        strncpy(voice, im->backlog[idx].voice, voice_cap - 1);
        voice[voice_cap - 1] = 0;
    }
    return 1;
}

int ogs5_backend_sel_text(void *impl, int index, char *text,
                          size_t text_cap)
{
    impl5 *im = (impl5 *)impl;
    if (!im || !im->vm_ready || index < 0 ||
        index >= im->vm.sel_count || !text || !text_cap)
        return 0;
    strncpy(text, im->vm.sel_text[index], text_cap - 1);
    text[text_cap - 1] = 0;
    return 1;
}
