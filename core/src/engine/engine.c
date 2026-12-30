#include "ogs2_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* === 系统 UI 硬编码集中区（原版 exe 写死，非脚本参数，逆向出处
   docs/fidelity-notes.md）。其余图名/坐标/状态一律脚本 opcode 参数驱动：
   BG/CHARA/SPRITE/MENU_BTN 的图名与坐标、MENU flags、BOOK_SEL 结果变量
   均来自脚本，引擎只做通用图层与状态机。 === */
#define SYSG_WIN_FRAME "SYSG001"  /* 对话框框图；SYSG001M 原版只加载不绘制 */
#define SYSG_TITLE_A "SYSG101"    /* TITLE_A 读档背景（102 图集/103 章节条） */
#define SYSG_TITLE_A_ATLAS "SYSG102"
#define SYSG_TITLE_A_STRIP "SYSG103"
#define SYSG_TITLE_B "SYSG300"    /* TITLE_B 设置背景（301 图集） */
#define SYSG_TITLE_B_ATLAS "SYSG301"
#define SYSG_BOOK_BG "SYSG610"    /* BOOK_SEL 背景 */
#define SYSG_BOOK_ATLAS "SYSG600" /* BOOK_SEL 图集；chip 矩形表 0x460350 见 book_rects */
/* 原版几何：800x600，消息窗口 y=390..600，文本 x=210（EV 背景 150）、
   y=456，字号 18pt=24px em、步进全角24/半角12、行高 26、每行 21 全角、
   每页 4 行（含名字行）、第二流 y=508、阴影 (+2,+2) 0xFF202020。
   出处 docs/fidelity-notes.md 文字几何节。 */
#define MAX_PAKS 32
#define MAX_SCRIPTS 320
#define MAX_CHIPS 64
#define WIN_Y 390
#define WIN_H 210
#define TEXT_X 210
#define TEXT_X_EV 150
#define TEXT_Y 456
#define TEXT_Y2 508

typedef struct pak_slot {
    ogs2_pak_kind kind;
    ogs2_pak pak;
} pak_slot;

typedef struct script_slot {
    char name[33];
    ogs2_scw scw;
    int loaded;
} script_slot;

typedef struct chip {
    int x, y, w, h;
    int src_x[3], src_y[3];
    int states;
    char label[64];
    const uint8_t *desc;
    size_t desc_len;
} chip;

typedef struct sprite {
    ogs2_image img;
    int has;      /* SPRITE 已加载（原版只加载不绘制） */
    int visible;  /* ANIM 已使其显示 */
    int alpha;    /* ANIM 全局 alpha 0..255 */
    int dst_x, dst_y;
    int src_x, src_y;
} sprite;

struct ogs2_engine {
    pak_slot paks[MAX_PAKS];
    int pak_count;
    script_slot scripts[MAX_SCRIPTS];
    int script_count;
    ogs2_vm *vm;
    ogs2_fb fb;
    ogs2_fb prev_fb;      /* EFFECT 转场前的画面快照 */
    ogs2_image bg;        /* slot0 */
    char bg_name[64];
    int bg_dst_x, bg_dst_y, bg_src_x, bg_src_y;
    int has_bg;
    ogs2_image chara;     /* slot1 脸图，左下对齐 */
    char chara_name[64];
    int has_chara;
    int chara_visible;
    ogs2_image overlay;   /* slot3 BG_FADE 覆盖图 */
    char overlay_name[64];
    int has_overlay;
    int overlay_x, overlay_y;
    int overlay_alpha;    /* 首次覆盖（slot3 空）原版压暗 128，后续 255 */
    ogs2_image mask;      /* slot5 掩膜，不直接绘制 */
    int has_mask;
    sprite sprites[8];    /* SPRITE slot 0..7（原版越界照写，移植开 8） */
    ogs2_image menu_atlas;
    int has_menu_atlas;
    chip chips[MAX_CHIPS];
    int chip_count;
    int32_t menu_flags;
    int hover_chip;
    ogs2_textbox box;
    const ogs2_atlas *atlas;
    ogs2_settings settings;
    ogs2_audio *audio;
    ogs2_engine_file_cb file_cb;
    void *file_user;
    uint8_t *msg_copy;      /* 读档恢复的对话框文本自有副本 */
    size_t msg_copy_len;
    uint8_t *name_copy;
    size_t name_copy_len;
    int waiting_msg;
    int waiting_choice;
    int waiting_menu;
    int menu_visible; /* chip 已初绘且未被点选/BG 覆盖 */
    int waiting_book;
    int book_hover;
    int book_alpha[6];      /* 悬停交叉淡化 0..256 */
    int book_desc_alpha[6]; /* 说明文淡入淡出 0..256 */
    int waiting_title;      /* 1=TITLE_A 2=TITLE_B */
    int title_page;         /* TITLE_A 页 0..4 */
    int title_confirm_slot; /* TITLE_A 确认框槽位，-1 无 */
    int title_hover;        /* 系统画面悬停编码，-1 无 */
    ogs2_image title_atlas; /* SYSG102 / SYSG301 */
    int has_title_atlas;
    ogs2_image title_strip; /* SYSG103 章节条 */
    int has_title_strip;
    ogs2_engine_save_info_cb save_info_cb;
    ogs2_engine_save_load_cb save_load_cb;
    void *save_user;
    int window_visible;     /* 消息窗口框显示（WIN_CLR 不关、WIN_HIDE 不关） */
    int book_chips;
    int waiting_pause;
    int32_t wait_ms;          /* WAIT_ALT 相对等待剩余 */
    int wait_click_skip;
    int64_t elapsed_ms;       /* 引擎时钟 */
    int64_t timer_base_ms;    /* TIMER_RST 基准 */
    int64_t wait_until_ms;    /* WAIT 绝对等待终点，-1 无 */
    int effect_type;          /* -1 无特效 */
    int effect_flag;          /* EFFECT flag：1 转场后恢复窗口 */
    int effect_progress;      /* 0..256 */
    int effect_step;
    int effect_accum_ms;
    /* ANIM(244) 状态（handler sub_407770 / update sub_40be70） */
    int anim_active;        /* 阻塞 VM 的动画进行中 */
    int anim_type, anim_p2, anim_p3, anim_p4;
    int anim_t, anim_step, anim_end, anim_accum_ms;
    int anim_black_mask;    /* 黑填 rect 的 slot 位图 */
    int bg_alpha;           /* ANIM type1/4/10 的 BG 全局 alpha */
    int bg_black;           /* type10 黑填 BG rect */
    int flicker_active;     /* type1 闪烁层（slot7）后台持续 */
    int flicker_frame;
    char onkey_label[64];
    int onkey_active;
    int waiting_se;
    int done;
    int frame_dirty;          /* 画面状态变化才重合成，静止帧零成本 */
    uint32_t frame_gen;       /* 每合成一帧 +1，壳层据此跳过贴屏 */
    ogs2_image win_img;       /* SYSG001 窗口框图缓存（旧版每帧解码） */
    int win_state;            /* 0 未查 1 有图 2 无图 */
    ogs2_image cursor_img;    /* SYSG013 等待光标图集 */
    int cursor_state;         /* 0 未查 1 有图 2 无图 */
    size_t last_shown;        /* 文字逐字进度，变化才脏 */
    uint32_t image_fail_count; /* 图片加载失败计数（不再静默） */
    char image_fail_name[64];  /* 最近失败图名 */
    char status[128];
};

static void set_status(ogs2_engine *eng, const char *s)
{
    snprintf(eng->status, sizeof(eng->status), "%s", s);
}

static ogs2_err find_entry(ogs2_engine *eng, ogs2_pak_kind kind,
                           const char *name, ogs2_pak_entry *out)
{
    int pass, i;
    for (pass = 0; pass < 2; pass++) {
        for (i = eng->pak_count - 1; i >= 0; i--) {
            ogs2_pak_kind k = eng->paks[i].kind;
            if (pass == 0 && k != OGS2_PAK_CHS)
                continue;
            if (pass == 1 && k != kind && k != OGS2_PAK_OTHER)
                continue;
            if (ogs2_pak_find(&eng->paks[i].pak, name, out) == OGS2_OK)
                return OGS2_OK;
        }
    }
    return OGS2_ERR_RANGE;
}

static ogs2_err load_script(void *user, const uint8_t *name, size_t name_len,
                            const ogs2_scw **out_scw)
{
    ogs2_engine *eng = (ogs2_engine *)user;
    char buf[64];
    int i;
    ogs2_pak_entry entry;
    script_slot *slot;
    if (name_len >= sizeof(buf))
        return OGS2_ERR_RANGE;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    for (i = 0; i < eng->script_count; i++) {
        if (eng->scripts[i].loaded &&
            strcmp(eng->scripts[i].name, buf) == 0) {
            *out_scw = &eng->scripts[i].scw;
            return OGS2_OK;
        }
    }
    if (find_entry(eng, OGS2_PAK_SCR, buf, &entry) != OGS2_OK)
        return OGS2_ERR_RANGE;
    if (eng->script_count >= MAX_SCRIPTS)
        return OGS2_ERR_NOMEM;
    slot = &eng->scripts[eng->script_count];
    memset(slot, 0, sizeof(*slot));
    if (name_len >= sizeof(slot->name))
        return OGS2_ERR_RANGE;
    memcpy(slot->name, buf, name_len + 1);
    if (ogs2_scw_load(entry.data, entry.size, &slot->scw) != OGS2_OK)
        return OGS2_ERR_FORMAT;
    slot->loaded = 1;
    eng->script_count++;
    *out_scw = &slot->scw;
    return OGS2_OK;
}

ogs2_engine *ogs2_engine_new(void)
{
    ogs2_engine *eng = (ogs2_engine *)calloc(1, sizeof(*eng));
    ogs2_vm_host host;
    if (!eng)
        return NULL;
    if (ogs2_fb_init(&eng->fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK ||
        ogs2_fb_init(&eng->prev_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK) {
        ogs2_fb_free(&eng->fb);
        free(eng);
        return NULL;
    }
    ogs2_settings_default(&eng->settings);
    eng->effect_type = -1;
    eng->hover_chip = -1;
    eng->book_hover = -1;
    eng->title_confirm_slot = -1;
    eng->title_hover = -1;
    eng->overlay_alpha = 255;
    eng->bg_alpha = 255;
    eng->wait_until_ms = -1;
    eng->chara_visible = 1;
    host.user = eng;
    host.load_script = load_script;
    eng->vm = ogs2_vm_new(&host);
    eng->audio = ogs2_audio_new();
    if (!eng->vm || !eng->audio) {
        ogs2_vm_free(eng->vm);
        ogs2_audio_free(eng->audio);
        ogs2_fb_free(&eng->fb);
        ogs2_fb_free(&eng->prev_fb);
        free(eng);
        return NULL;
    }
    set_status(eng, "no game data");
    return eng;
}

void ogs2_engine_free(ogs2_engine *eng)
{
    int i;
    if (!eng)
        return;
    for (i = 0; i < eng->pak_count; i++)
        ogs2_pak_close(&eng->paks[i].pak);
    for (i = 0; i < eng->script_count; i++)
        if (eng->scripts[i].loaded)
            ogs2_scw_free(&eng->scripts[i].scw);
    ogs2_vm_free(eng->vm);
    ogs2_audio_free(eng->audio);
    free(eng->msg_copy);
    free(eng->name_copy);
    ogs2_image_free(&eng->bg);
    ogs2_image_free(&eng->chara);
    ogs2_image_free(&eng->overlay);
    ogs2_image_free(&eng->mask);
    ogs2_image_free(&eng->menu_atlas);
    ogs2_image_free(&eng->title_atlas);
    ogs2_image_free(&eng->title_strip);
    ogs2_image_free(&eng->win_img);
    ogs2_image_free(&eng->cursor_img);
    for (i = 0; i < 8; i++)
        ogs2_image_free(&eng->sprites[i].img);
    ogs2_fb_free(&eng->fb);
    ogs2_fb_free(&eng->prev_fb);
    free(eng);
}

ogs2_err ogs2_engine_add_pak(ogs2_engine *eng, ogs2_pak_kind kind,
                             const uint8_t *data, size_t size)
{
    ogs2_err err;
    if (!eng || eng->pak_count >= MAX_PAKS)
        return OGS2_ERR_INVAL;
    err = ogs2_pak_open(data, size, &eng->paks[eng->pak_count].pak);
    if (err != OGS2_OK)
        return err;
    eng->paks[eng->pak_count].kind = kind;
    eng->pak_count++;
    return OGS2_OK;
}

void ogs2_engine_set_file_cb(ogs2_engine *eng, ogs2_engine_file_cb cb,
                             void *user)
{
    eng->file_cb = cb;
    eng->file_user = user;
}

ogs2_audio *ogs2_engine_audio(ogs2_engine *eng)
{
    return eng->audio;
}

void ogs2_engine_apply_volume(ogs2_engine *eng)
{
    ogs2_settings *s;
    if (!eng || !eng->audio)
        return;
    s = &eng->settings;
    ogs2_audio_set_master_volume(eng->audio, s->volume);
    ogs2_audio_set_volume(eng->audio, OGS2_AUDIO_BGM,
                          s->bgm_enabled ? s->bgm_volume * 100 / 256 : 0);
    ogs2_audio_set_volume(eng->audio, OGS2_AUDIO_SE,
                          s->se_enabled ? s->se_volume * 100 / 256 : 0);
    ogs2_audio_set_volume(eng->audio, OGS2_AUDIO_VOICE,
                          s->voice_enabled ? s->voice_volume * 100 / 256 : 0);
}

void ogs2_engine_set_save_cb(ogs2_engine *eng,
                             ogs2_engine_save_info_cb info_cb,
                             ogs2_engine_save_load_cb load_cb, void *user)
{
    if (!eng)
        return;
    eng->save_info_cb = info_cb;
    eng->save_load_cb = load_cb;
    eng->save_user = user;
}

void ogs2_engine_set_atlas(ogs2_engine *eng, const ogs2_atlas *atlas)
{
    eng->atlas = atlas;
}

ogs2_settings *ogs2_engine_settings(ogs2_engine *eng)
{
    return &eng->settings;
}

ogs2_err ogs2_engine_start_script(ogs2_engine *eng, const char *name)
{
    if (!eng || !name)
        return OGS2_ERR_INVAL;
    ogs2_audio_stop_all(eng->audio);
    eng->frame_dirty = 1;
    if (ogs2_vm_start(eng->vm, name) == OGS2_OK) {
        set_status(eng, "running");
        return OGS2_OK;
    }
    return OGS2_ERR_RANGE;
}

const char *ogs2_engine_script_name(const ogs2_engine *eng)
{
    return eng ? ogs2_vm_script_name(eng->vm) : "";
}

uint32_t ogs2_engine_menu_count(const ogs2_engine *eng)
{
    return eng && eng->waiting_menu ? (uint32_t)eng->chip_count : 0;
}

void ogs2_engine_menu_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h)
{
    if (!eng) {
        *x = *y = *w = *h = 0;
        return;
    }
    ogs2_engine_menu_chip_rect(eng, index, x, y, w, h);
}

ogs2_err ogs2_engine_start(ogs2_engine *eng)
{
    eng->frame_dirty = 1;
    ogs2_audio_stop_all(eng->audio);
    static const char *names[] = { "TITLE", "MAINLOOP", "START", "MAIN" }; /* 原版入口 TITLE */
    size_t i;
    int p;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (ogs2_vm_start(eng->vm, names[i]) == OGS2_OK) {
            set_status(eng, "running");
            return OGS2_OK;
        }
    }
    for (p = eng->pak_count - 1; p >= 0; p--) {
        ogs2_pak_entry entry;
        if (eng->paks[p].kind != OGS2_PAK_SCR &&
            eng->paks[p].kind != OGS2_PAK_OTHER)
            continue;
        if (ogs2_pak_entry_at(&eng->paks[p].pak, 0, &entry) == OGS2_OK &&
            ogs2_vm_start(eng->vm, entry.name) == OGS2_OK) {
            set_status(eng, "running (first script)");
            return OGS2_OK;
        }
    }
    set_status(eng, "SCR pak not found: copy game data to Documents/game/");
    return OGS2_ERR_RANGE;
}

/* 按名加载 GRP 到 dst；成功返回 1。BLACK/WHITE 是普通图名（原版无特殊分支）。 */
static int load_image(ogs2_engine *eng, ogs2_image *dst,
                      const uint8_t *name, size_t name_len, char *name_out)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_image img;
    if (!name || name_len >= sizeof(buf))
        return 0;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (find_entry(eng, OGS2_PAK_GRP, buf, &entry) != OGS2_OK) {
        eng->image_fail_count++;
        snprintf(eng->image_fail_name, sizeof(eng->image_fail_name),
                 "%s", buf);
        snprintf(eng->status, sizeof(eng->status),
                 "image not found: %s", buf);
        return 0;
    }
    memset(&img, 0, sizeof(img));
    if (ogs2_grp_decode(entry.data, entry.size, &img) != OGS2_OK) {
        eng->image_fail_count++;
        snprintf(eng->image_fail_name, sizeof(eng->image_fail_name),
                 "%s", buf);
        snprintf(eng->status, sizeof(eng->status),
                 "image decode failed: %s", buf);
        return 0;
    }
    ogs2_image_free(dst);
    *dst = img;
    if (name_out)
        snprintf(name_out, 64, "%s", buf);
    return 1;
}

/* 存档恢复用：按名装图并更新 has 标志（BLACK 按普通图名处理）。 */
static void set_image(ogs2_engine *eng, ogs2_image *dst, int *has,
                      char *name_store, const uint8_t *name, size_t name_len)
{
    if (load_image(eng, dst, name, name_len, name_store))
        *has = 1;
    else {
        ogs2_image_free(dst);
        *has = 0;
        name_store[0] = '\0';
    }
}

/* 按类别+名字找音频字节：CHS 包 > 同类包 > 散文件回调。 */
static void play_audio(ogs2_engine *eng, ogs2_audio_kind kind,
                       const uint8_t *name, size_t name_len, int loop)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_pak_kind pk = kind == OGS2_AUDIO_BGM ? OGS2_PAK_BGM
                       : kind == OGS2_AUDIO_SE ? OGS2_PAK_SE
                                               : OGS2_PAK_VOICE;
    if (!name || name_len == 0 || name_len >= sizeof(buf))
        return;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (find_entry(eng, pk, buf, &entry) == OGS2_OK) {
        ogs2_audio_play(eng->audio, kind, entry.data, entry.size, loop, 0);
        return;
    }
    if (eng->file_cb) {
        const uint8_t *data = NULL;
        size_t size = 0;
        if (eng->file_cb(eng->file_user, pk, buf, &data, &size) &&
            data && size > 0)
            ogs2_audio_play(eng->audio, kind, data, size, loop, 0);
    }
    /* 找不到静默跳过，不崩 */
}

/* 淡变时长参数语义未确证：首个整数参数在合理范围按毫秒用，否则默认 500ms。 */
static int fade_ms_of(const ogs2_vm_event *ev)
{
    if ((ev->arg_present & 1u) && ev->args[0] > 0 && ev->args[0] <= 10000)
        return ev->args[0];
    return 500;
}

/* EFFECT 步长：40fps，慢 4/帧、快 8/帧（原版 sub_420690 速度表）。 */
static int effect_step_for(int type)
{
    /* 原版 sub_421600：慢档步长4（19/21/89/11）、快档8（18/20/88/13）。 */
    switch (type) {
    case 11: case 19: case 21: case 89:
        return 4;
    default:
        return 8;
    }
}

static int effect_is_shake(int type)
{
    return type >= 100 && type <= 105;
}

/* 开始转场：快照当前显示帧（prev_fb）。type=0/未知瞬时不阻塞。
   flag=1 转场后恢复窗口，其余隐藏窗口并清文字（原版 sub_4075e0）。 */
static void start_effect(ogs2_engine *eng, int type, int flag)
{
    eng->effect_flag = flag;
    if (type == 0 || type < 0 || type > 106) {
        eng->effect_type = -1;
        if (flag != 1 && type == 0) {
            /* 瞬时切图同样按 flag 处理窗口；MENU_RUN 传 flag=-1 例外。 */
            if (flag >= 0) {
                eng->window_visible = 0;
                ogs2_textbox_clear(&eng->box);
            }
        }
        return;
    }
    memcpy(eng->prev_fb.px, eng->fb.px,
           (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
    eng->effect_type = type;
    eng->effect_progress = 0;
    eng->effect_step = effect_step_for(type);
    eng->effect_accum_ms = 0;
    if (flag != 1 && flag >= 0) {
        eng->window_visible = 0;
        ogs2_textbox_clear(&eng->box);
    }
}

/* 脚本省略参数（arg_present 位为 0）取原版默认值，不读 args 里的 0。
   CHARA visible 全脚本恒省略=默认显示，旧代码读成 0 使立绘全消失。 */
static int32_t arg_or(const ogs2_vm_event *ev, int idx, int32_t def)
{
    return (idx >= 0 && idx < 16 && (ev->arg_present & (1u << idx)))
               ? ev->args[idx] : def;
}

static int clamp255(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* ANIM 每帧按相位 t 设置各 slot alpha（模糊半径未实现，只做 alpha；
   原版 alpha+盒式模糊 f1+2*f3=256）。 */
static void anim_apply(ogs2_engine *eng)
{
    int t = eng->anim_t, i;
    eng->anim_black_mask = 0;
    eng->bg_black = 0;
    switch (eng->anim_type) {
    case 1:
    case 4:
    case 10:
        eng->bg_alpha = clamp255(t);
        eng->bg_black = eng->anim_type == 10;
        if (eng->anim_type == 1 && eng->sprites[7].has &&
            (eng->flicker_active || t <= 0xA0)) {
            eng->sprites[7].visible = 1;
            eng->sprites[7].alpha = 32 + (eng->flicker_frame % 6) * 12;
        }
        break;
    case 2: {
        int maxn = eng->anim_p3 > eng->anim_p4 ? eng->anim_p3 : eng->anim_p4;
        for (i = 0; i < maxn && i < 3; i++)
            eng->anim_black_mask |= 1 << (1 + i);
        for (i = 0; i < eng->anim_p3 && 1 + i < 8; i++) {
            int a_in = clamp255(256 - (t + 48 * i));
            int a_out = clamp255(t + 48 * i);
            int a = (eng->anim_p2 == 0 || eng->anim_p2 == 2) ? a_in : a_out;
            if (eng->anim_p2 == 4)
                continue;
            eng->sprites[1 + i].visible = 1;
            eng->sprites[1 + i].alpha = a;
        }
        for (i = 0; i < eng->anim_p4 && 4 + i < 8; i++) {
            int a_in = clamp255(256 - (t + 48 * i));
            int a_out = clamp255(t + 48 * i);
            int a;
            if (eng->anim_p2 == 1)
                a = a_in;
            else if (eng->anim_p2 == 2 || eng->anim_p2 == 4)
                a = a_out;
            else
                continue;
            eng->sprites[4 + i].visible = 1;
            eng->sprites[4 + i].alpha = a;
        }
        break;
    }
    case 3:
    case 5:
        for (i = 0; i < eng->anim_p4; i++) {
            int slot = eng->anim_p3 + i;
            int a;
            if (slot < 0 || slot >= 8)
                continue;
            if (eng->anim_type == 3)
                eng->anim_black_mask |= 1 << slot;
            a = eng->anim_p2 == 0 ? clamp255(256 - (t + 48 * i))
                                  : clamp255(t + 48 * i);
            eng->sprites[slot].visible = 1;
            eng->sprites[slot].alpha = a;
        }
        break;
    default:
        break;
    }
    eng->frame_dirty = 1;
}

static void anim_start(ogs2_engine *eng, int type, int p2, int p3, int p4)
{
    if (type == -1) {
        eng->flicker_active = 0;
        if (eng->sprites[7].has)
            eng->sprites[7].visible = 0;
        eng->frame_dirty = 1;
        return;
    }
    eng->anim_type = type;
    eng->anim_p2 = p2;
    eng->anim_p3 = p3;
    eng->anim_p4 = p4;
    eng->anim_accum_ms = 0;
    eng->anim_active = 1;
    switch (type) {
    case 1:
        if (p2 == 2) {
            eng->anim_t = 256; eng->anim_step = -4; eng->anim_end = 0;
        } else if (p2 == 4) {
            eng->anim_t = 0; eng->anim_step = 4; eng->anim_end = 256;
        } else {
            eng->anim_active = 0;
            eng->flicker_active = 0;
            return;
        }
        break;
    case 2: {
        int maxn = p3 > p4 ? p3 : p4;
        eng->anim_t = 256;
        eng->anim_step = -4;
        eng->anim_end = maxn <= 1 ? 0 : maxn == 2 ? -48 : -96;
        break;
    }
    case 3:
    case 5:
        eng->anim_t = 256;
        eng->anim_step = -4;
        eng->anim_end = -48 * p4;
        break;
    case 4:
        if (p2 == 0) {
            eng->anim_t = 256; eng->anim_step = -2; eng->anim_end = 0;
        } else {
            eng->anim_t = 0; eng->anim_step = 2; eng->anim_end = 256;
        }
        break;
    case 10:
        if (p2 == 0) {
            eng->anim_t = 0; eng->anim_step = 2; eng->anim_end = 256;
        } else {
            eng->anim_t = 256; eng->anim_step = -2; eng->anim_end = 0;
        }
        break;
    default:
        eng->anim_active = 0;
        return;
    }
    /* 原版执行当帧推进第一帧 */
    eng->anim_t += eng->anim_step;
    anim_apply(eng);
}

/* 推进 ANIM；返回 1 表示仍阻塞 VM。50fps 帧基准，点按不可跳过。 */
static int anim_advance(ogs2_engine *eng, uint32_t dt_ms)
{
    if (!eng->anim_active)
        return 0;
    eng->anim_accum_ms += (int)dt_ms;
    while (eng->anim_accum_ms >= 20) {
        eng->anim_accum_ms -= 20;
        eng->anim_t += eng->anim_step;
        eng->flicker_frame++;
        anim_apply(eng);
        if ((eng->anim_step < 0 && eng->anim_t <= eng->anim_end) ||
            (eng->anim_step > 0 && eng->anim_t >= eng->anim_end)) {
            eng->anim_t = eng->anim_end;
            anim_apply(eng);
            eng->anim_active = 0;
            if (eng->anim_type == 1 && eng->anim_p2 == 2)
                eng->flicker_active = 1; /* 淡出后闪烁后台持续 */
            if (eng->anim_type == 1 && eng->anim_p2 == 4) {
                eng->flicker_active = 0;
                if (eng->sprites[7].has)
                    eng->sprites[7].visible = 0;
            }
            break;
        }
    }
    return eng->anim_active;
}

static void handle_stub(ogs2_engine *eng, const ogs2_vm_event *ev)
{
    switch (ev->opcode) {
    case 118: /* BG: name,dstX,dstY,srcX,srcY（矩形固定 800x600） */
        eng->menu_visible = 0; /* 全屏 BG 重绘盖掉旧 chip */
        /* 原版 sub_410120：BG 登记前清 slot2/3（SPRITE2 与 BG_FADE
           覆盖），不清脸图 slot1、slot4、MASK slot5。旧实现不清，
           覆盖层跨场景残留（CG 叠加 bug）。 */
        eng->sprites[2].has = 0;
        eng->sprites[2].visible = 0;
        ogs2_image_free(&eng->sprites[2].img);
        eng->has_overlay = 0;
        eng->overlay_name[0] = '\0';
        ogs2_image_free(&eng->overlay);
        eng->bg_alpha = 255;
        eng->bg_black = 0;
        if (load_image(eng, &eng->bg, ev->text, ev->text_len, eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = arg_or(ev, 1, 0);
            eng->bg_dst_y = arg_or(ev, 2, 0);
            eng->bg_src_x = arg_or(ev, 3, 0);
            eng->bg_src_y = arg_or(ev, 4, 0);
        }
        break;
    case 119: { /* SPRITE: slot,name,dstX,dstY,srcX,srcY；只加载不绘制，
                   ANIM(244) 才显示（原版 sub_4065d0 无绘制） */
        int slot = ev->args[0];
        if (slot >= 0 && slot < 8 &&
            load_image(eng, &eng->sprites[slot].img, ev->text,
                       ev->text_len, NULL)) {
            eng->sprites[slot].has = 1;
            eng->sprites[slot].visible = 0;
            eng->sprites[slot].alpha = 255;
            eng->sprites[slot].dst_x = arg_or(ev, 2, 0);
            eng->sprites[slot].dst_y = arg_or(ev, 3, 0);
            eng->sprites[slot].src_x = arg_or(ev, 4, 0);
            eng->sprites[slot].src_y = arg_or(ev, 5, 0);
            /* slot surface 覆盖语义：1=脸图面、3=覆盖面、5=掩膜面 */
            if (slot == 1) {
                eng->has_chara = 0;
                eng->chara_name[0] = '\0';
                ogs2_image_free(&eng->chara);
            } else if (slot == 3) {
                eng->has_overlay = 0;
                eng->overlay_name[0] = '\0';
                ogs2_image_free(&eng->overlay);
            } else if (slot == 5) {
                eng->has_mask = 0;
                ogs2_image_free(&eng->mask);
            }
        }
        break;
    }
    case 244: /* ANIM: type,p2,p3,p4（省略=0；阻塞动画，点按不可跳） */
        anim_start(eng, arg_or(ev, 0, 0), arg_or(ev, 1, 0),
                   arg_or(ev, 2, 0), arg_or(ev, 3, 0));
        break;
    case 120: /* MASK: name，slot5 8bpp 掩膜源，不绘制 */
        if (load_image(eng, &eng->mask, ev->text, ev->text_len, NULL))
            eng->has_mask = 1;
        break;
    case 126: /* EFFECT: type,flag,opt2,opt3，阻塞到转场完成 */
        start_effect(eng, arg_or(ev, 0, 0), arg_or(ev, 1, 0));
        break;
    case 128: { /* BG_FADE: name,type,flag,x,y,mode，slot3 覆盖+转场 */
        char buf[64];
        int was_empty = !eng->has_overlay;
        if (!ev->text || ev->text_len >= sizeof(buf))
            break;
        memcpy(buf, ev->text, ev->text_len);
        buf[ev->text_len] = '\0';
        if (!eng->has_overlay || strcmp(buf, eng->overlay_name) != 0) {
            if (load_image(eng, &eng->overlay, ev->text, ev->text_len,
                           eng->overlay_name))
                eng->has_overlay = 1;
        }
        if (eng->has_overlay) {
            eng->overlay_x = arg_or(ev, 3, 0);
            eng->overlay_y = arg_or(ev, 4, 0);
            /* slot3 空且 BG 非 BLACK：原版 type84 压暗到 alpha128；
               已有覆盖时预合成后全 alpha 交叉淡化。 */
            eng->overlay_alpha =
                (was_empty && strcmp(eng->bg_name, "BLACK") != 0) ? 128 : 255;
        }
        start_effect(eng, arg_or(ev, 1, 19), arg_or(ev, 2, 0));
        break;
    }
    case 129: /* EFFECT2: 清 slot3，转场回 BG */
        eng->has_overlay = 0;
        eng->overlay_name[0] = '\0';
        ogs2_image_free(&eng->overlay);
        start_effect(eng, arg_or(ev, 0, 0), arg_or(ev, 1, 0));
        break;
    case 131: { /* CHARA: name,visible=1；同名不重载不更新 visible */
        char buf[64];
        if (!ev->text || ev->text_len >= sizeof(buf))
            break;
        memcpy(buf, ev->text, ev->text_len);
        buf[ev->text_len] = '\0';
        if (eng->has_chara && strcmp(buf, eng->chara_name) == 0)
            break;
        if (load_image(eng, &eng->chara, ev->text, ev->text_len,
                       eng->chara_name)) {
            eng->has_chara = 1;
            eng->chara_visible = arg_or(ev, 1, 1) != 0;
        }
        break;
    }
    case 132: /* WIN_HIDE: 撤脸图，不隐藏对话框 */
        eng->has_chara = 0;
        eng->chara_name[0] = '\0';
        ogs2_image_free(&eng->chara);
        break;
    case 151: /* WIN_CLR: 只清文本区（x>=140），框图/脸图保留 */
        ogs2_textbox_clear(&eng->box);
        eng->window_visible = 1;
        break;
    case 157: /* BGM_PLAY：循环 */
        play_audio(eng, OGS2_AUDIO_BGM, ev->text, ev->text_len, 1);
        break;
    case 156: /* BGM_STOP */
        ogs2_audio_stop(eng->audio, OGS2_AUDIO_BGM, 0);
        break;
    case 169: /* BGM_FADE */
        ogs2_audio_stop(eng->audio, OGS2_AUDIO_BGM, fade_ms_of(ev));
        break;
    case 160: /* SE_PLAY */
        play_audio(eng, OGS2_AUDIO_SE, ev->text, ev->text_len, 0);
        break;
    case 158: /* SE_STOP */
        ogs2_audio_stop(eng->audio, OGS2_AUDIO_SE, 0);
        break;
    case 171: /* SE_FADE */
        ogs2_audio_stop(eng->audio, OGS2_AUDIO_SE, fade_ms_of(ev));
        break;
    case 159: /* SE_WAIT：等 SE 播完，点按可跳过 */
        if (ogs2_audio_playing(eng->audio, OGS2_AUDIO_SE))
            eng->waiting_se = 1;
        break;
    case 172: /* MENU_INIT: flags，清旧 chip */
        eng->menu_flags = arg_or(ev, 0, 0);
        eng->chip_count = 0;
        eng->menu_visible = 0;
        eng->hover_chip = -1;
        break;
    case 175: /* MENU_BG: 只装按钮图集，不显示 */
        if (load_image(eng, &eng->menu_atlas, ev->text, ev->text_len, NULL))
            eng->has_menu_atlas = 1;
        break;
    case 177: { /* MENU_BTN: N,x,y,w,h,(srcX,srcY)*N,标签,[说明文] */
        chip *c;
        int n = ev->args[0], i;
        if (eng->chip_count >= MAX_CHIPS || ev->arg_count < 5)
            break;
        c = &eng->chips[eng->chip_count];
        memset(c, 0, sizeof(*c));
        c->states = n < 1 ? 1 : n > 3 ? 3 : n;
        c->x = ev->args[1];
        c->y = ev->args[2];
        c->w = ev->args[3];
        c->h = ev->args[4];
        for (i = 0; i < c->states; i++) {
            c->src_x[i] = ev->arg_count > (uint32_t)(5 + i * 2)
                              ? ev->args[5 + i * 2] : 0;
            c->src_y[i] = ev->arg_count > (uint32_t)(6 + i * 2)
                              ? ev->args[6 + i * 2] : 0;
        }
        if (ev->text && ev->text_len < sizeof(c->label)) {
            memcpy(c->label, ev->text, ev->text_len);
            c->label[ev->text_len] = '\0';
        }
        c->desc = ev->aux;
        c->desc_len = ev->aux_len;
        eng->chip_count++;
        break;
    }
    case 173: /* MENU_FREE: 按钮常态初绘到后台，不释放 */
        eng->menu_visible = 1;
        break;
    case 174: /* MENU_RUN: _G_PUT 显示+等点击跳标签 */
        start_effect(eng, arg_or(ev, 0, 0), -1);
        eng->menu_visible = 1;
        eng->waiting_menu = 1;
        break;
    case 208: /* TITLE_A 读档：SYSG101 背景+102 图集+103 章节条 */
        eng->menu_visible = 0;
        eng->window_visible = 0;
        if (load_image(eng, &eng->bg, (const uint8_t *)SYSG_TITLE_A, 7,
                       eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
        }
        if (load_image(eng, &eng->title_atlas,
                       (const uint8_t *)SYSG_TITLE_A_ATLAS, 7, NULL))
            eng->has_title_atlas = 1;
        if (load_image(eng, &eng->title_strip,
                       (const uint8_t *)SYSG_TITLE_A_STRIP, 7, NULL))
            eng->has_title_strip = 1;
        eng->title_page = 0;
        eng->title_confirm_slot = -1;
        eng->title_hover = -1;
        eng->waiting_title = 1;
        break;
    case 210: /* TITLE_B 设置：SYSG300 背景+301 图集 */
        eng->menu_visible = 0;
        eng->window_visible = 0;
        if (load_image(eng, &eng->bg, (const uint8_t *)SYSG_TITLE_B, 7,
                       eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
        }
        if (load_image(eng, &eng->title_atlas,
                       (const uint8_t *)SYSG_TITLE_B_ATLAS, 7, NULL))
            eng->has_title_atlas = 1;
        eng->title_hover = -1;
        eng->waiting_title = 2;
        break;
    case 212: { /* BOOK_SEL: V[52]=0 六书，!=0 一书；结果写 V[51] */
        int32_t mode = 0;
        int i;
        eng->menu_visible = 0;
        eng->window_visible = 0;
        ogs2_vm_get_var(eng->vm, 4, 52, &mode);
        eng->book_chips = mode == 0 ? 6 : 1;
        if (load_image(eng, &eng->bg, (const uint8_t *)SYSG_BOOK_BG, 7,
                       eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
        }
        if (load_image(eng, &eng->menu_atlas,
                       (const uint8_t *)SYSG_BOOK_ATLAS, 7, NULL))
            eng->has_menu_atlas = 1;
        eng->book_hover = -1;
        for (i = 0; i < 6; i++)
            eng->book_alpha[i] = eng->book_desc_alpha[i] = 0;
        eng->waiting_book = 1;
        break;
    }
    default:
        break; /* THUMB/MOVIE 等先打桩 */
    }
}

void ogs2_engine_update(ogs2_engine *eng, uint32_t dt_ms)
{
    int steps;
    if (!eng || eng->done)
        return;
    eng->elapsed_ms += dt_ms;
    if (eng->anim_active) {
        anim_advance(eng, dt_ms);
        return; /* ANIM 阻塞 VM，点按不可跳过 */
    }
    if (eng->flicker_active) {
        eng->flicker_frame++;
        if (eng->sprites[7].has) {
            eng->sprites[7].visible = 1;
            eng->sprites[7].alpha = 32 + (eng->flicker_frame % 6) * 12;
        }
        eng->frame_dirty = 1;
    }
    if (eng->effect_type >= 0) {
        eng->frame_dirty = 1;
        eng->effect_accum_ms += (int)dt_ms;
        while (eng->effect_accum_ms >= 25) { /* 40fps */
            eng->effect_accum_ms -= 25;
            eng->effect_progress += eng->effect_step;
        }
        if (eng->effect_progress >= 256) {
            eng->effect_type = -1;
            eng->effect_progress = 0;
            if (eng->effect_flag == 1)
                eng->window_visible = 1;
        } else {
            return; /* 转场阻塞 VM（原版 e34=0） */
        }
    }
    if (eng->waiting_msg) {
        ogs2_textbox_update(&eng->box, dt_ms, eng->settings.text_speed);
        if (eng->box.shown_chars != eng->last_shown) {
            eng->last_shown = eng->box.shown_chars;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_book) {
        /* BOOK_SEL 悬停动画：书 alpha 4/帧、说明文 8/帧（50fps 基准） */
        int i, step_book = (int)dt_ms * 200 / 1000;
        int step_desc = (int)dt_ms * 400 / 1000;
        if (step_book < 1)
            step_book = 1;
        if (step_desc < 1)
            step_desc = 1;
        for (i = 0; i < eng->book_chips; i++) {
            int target = i == eng->book_hover ? 256 : 0;
            if (eng->book_alpha[i] < target) {
                eng->book_alpha[i] += step_book;
                if (eng->book_alpha[i] > target)
                    eng->book_alpha[i] = target;
                eng->frame_dirty = 1;
            } else if (eng->book_alpha[i] > target) {
                eng->book_alpha[i] -= step_book;
                if (eng->book_alpha[i] < target)
                    eng->book_alpha[i] = target;
                eng->frame_dirty = 1;
            }
            if (eng->book_desc_alpha[i] < target) {
                eng->book_desc_alpha[i] += step_desc;
                if (eng->book_desc_alpha[i] > target)
                    eng->book_desc_alpha[i] = target;
                eng->frame_dirty = 1;
            } else if (eng->book_desc_alpha[i] > target) {
                eng->book_desc_alpha[i] -= step_desc;
                if (eng->book_desc_alpha[i] < target)
                    eng->book_desc_alpha[i] = target;
                eng->frame_dirty = 1;
            }
        }
        return;
    }
    if (eng->waiting_choice || eng->waiting_menu ||
        eng->waiting_title || eng->waiting_pause)
        return;
    if (eng->wait_until_ms >= 0) { /* WAIT 绝对时刻，点按不跳过 */
        if (eng->elapsed_ms - eng->timer_base_ms < eng->wait_until_ms)
            return;
        eng->wait_until_ms = -1;
    }
    if (eng->waiting_se) {
        if (ogs2_audio_playing(eng->audio, OGS2_AUDIO_SE))
            return;
        eng->waiting_se = 0;
    }
    if (eng->wait_ms > 0) { /* WAIT_ALT 相对时长 */
        eng->wait_ms -= (int32_t)dt_ms;
        if (eng->wait_ms > 0)
            return;
        eng->wait_ms = 0;
    }
    eng->frame_dirty = 1; /* VM 即将推进，画面可能变化 */
    for (steps = 0; steps < 100000; steps++) {
        ogs2_vm_event ev;
        ogs2_vm_status st = ogs2_vm_step(eng->vm, &ev);
        if (st == OGS2_VM_OK)
            continue;
        if (st == OGS2_VM_STUB) {
            handle_stub(eng, &ev);
            if (eng->effect_type >= 0 || eng->anim_active ||
                eng->waiting_menu ||
                eng->waiting_book || eng->waiting_title || eng->waiting_se)
                return;
            continue;
        }
        if (st == OGS2_VM_EVENT) {
            if (ev.opcode == 103) { /* MSG */
                ogs2_textbox_set(&eng->box, ev.text, ev.text_len,
                                 eng->settings.encoding);
                eng->waiting_msg = 1;
                eng->window_visible = 1;
                eng->last_shown = 0;
                if (ev.aux)
                    play_audio(eng, OGS2_AUDIO_VOICE, ev.aux, ev.aux_len, 0);
                ogs2_textbox_update(&eng->box, 0, eng->settings.text_speed);
                return;
            }
            if (ev.opcode == 77) { /* TIMER_RST */
                eng->timer_base_ms = eng->elapsed_ms;
                continue;
            }
            if (ev.opcode == 78) { /* WAIT 绝对时刻 */
                eng->wait_until_ms = ev.arg > 0 ? ev.arg : 0;
                return;
            }
            if (ev.opcode == 88) { /* WAIT_ALT 相对，arg2=clickSkip */
                eng->wait_ms = ev.arg > 0 ? ev.arg : 0;
                eng->wait_click_skip =
                    ev.arg_count > 1 ? ev.args[1] != 0 : 0;
                return;
            }
            if (ev.opcode == 87) { /* TITLE_RET：回标题停声 */
                ogs2_audio_stop_all(eng->audio);
                continue;
            }
            if (ev.opcode == 89) { /* PAUSE 等点按 */
                eng->waiting_pause = 1;
                return;
            }
            if (ev.opcode == 75) { /* ONKEY kind0 点按跳标签 */
                if (ev.arg == 0 && ev.text &&
                    ev.text_len < sizeof(eng->onkey_label)) {
                    memcpy(eng->onkey_label, ev.text, ev.text_len);
                    eng->onkey_label[ev.text_len] = '\0';
                    eng->onkey_active = 1;
                }
                continue;
            }
            if (ev.opcode == 76) { /* CLR_FLAG */
                eng->onkey_active = 0;
                continue;
            }
            continue;
        }
        if (st == OGS2_VM_CHOICE) {
            eng->waiting_choice = 1;
            return;
        }
        eng->done = 1;
        set_status(eng, st == OGS2_VM_DONE ? "ended" : "vm error");
        return;
    }
}

void ogs2_engine_choice_rect(const ogs2_engine *eng, uint32_t index,
int *x, int *y, int *w, int *h)
{
uint32_t count = ogs2_engine_choice_count(eng);
int total_h = (int)count * 52;
*x = 150;
*w = OGS2_LOGICAL_W - 300;
*h = 44;
*y = (OGS2_LOGICAL_H - total_h) / 2 + (int)index * 52;
}

/* BOOK_SEL chip 矩形（exe 静态表 0x460350 dst / 0x4603b0 src） */
static const int book_rects[6][4] = {
{295, 45, 206, 138}, {523, 132, 216, 132}, {579, 346, 176, 126},
{330, 406, 133, 140}, {35, 339, 192, 138}, {36, 118, 217, 144}
};
static const int book_src[6][2] = { /* 状态0源左上；状态1在其正上方 */
{176, 138}, {0, 432}, {0, 126}, {216, 440}, {599, 138}, {382, 144}
};

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* TITLE_A 页签 dst 左上表 0x45fe60，30x54。 */
static const int title_tab_xy[5][2] = {
{715, 114}, {717, 183}, {721, 252}, {723, 321}, {726, 390}
};

static void title_a_tap(ogs2_engine *eng, int x, int y)
{
    int i;
    if (eng->title_confirm_slot >= 0) {
        if (in_rect(x, y, 316, 290, 60, 27)) { /* 确认读档 */
            int slot = eng->title_confirm_slot;
            const uint8_t *data = NULL;
            size_t size = 0;
            eng->title_confirm_slot = -1;
            if (eng->save_load_cb &&
                eng->save_load_cb(eng->save_user, slot, &data, &size) &&
                data && size > 0 &&
                ogs2_engine_load(eng, data, size) == OGS2_OK) {
                eng->waiting_title = 0;
                ogs2_engine_apply_volume(eng);
            } else {
                set_status(eng, "load failed");
            }
        } else if (in_rect(x, y, 418, 290, 60, 27)) {
            eng->title_confirm_slot = -1; /* 取消 */
        }
        return;
    }
    for (i = 0; i < 5; i++) {
        if (i != eng->title_page &&
            in_rect(x, y, title_tab_xy[i][0], title_tab_xy[i][1], 30, 54)) {
            eng->title_page = i;
            return;
        }
    }
    if (in_rect(x, y, 626, 504, 68, 22)) { /* 返回 */
        eng->waiting_title = 0;
        return;
    }
    for (i = 0; i < 20; i++) {
        int col = i / 10, row = i % 10;
        int rx = 107 + 313 * col, ry = 150 + 34 * row;
        ogs2_save_info info;
        if (!in_rect(x, y, rx, ry, 274, 30))
            continue;
        memset(&info, 0, sizeof(info));
        info.chapter = -1;
        if (eng->save_info_cb &&
            eng->save_info_cb(eng->save_user, eng->title_page * 20 + i,
                              &info) && info.exists)
            eng->title_confirm_slot = eng->title_page * 20 + i;
        return;
    }
}

static int *title_slider_ptr(ogs2_engine *eng, int idx, int *is_master)
{
    *is_master = 0;
    switch (idx) {
    case 0: *is_master = 1; return &eng->settings.volume;
    case 1: return &eng->settings.bgm_volume;
    case 2: return &eng->settings.voice_volume;
    default: return &eng->settings.se_volume;
    }
}

static void title_b_tap(ogs2_engine *eng, int x, int y)
{
    static const int rows[4] = {119, 161, 187, 212};
    static const int switch_y[5] = {386, 416, 446, 478, 510};
    ogs2_settings *s = &eng->settings;
    int i;
    for (i = 0; i < 4; i++) { /* 滑杆 - / + / 轨道点按定位 */
        int is_master, *p, v;
        if (y < rows[i] - 3 || y >= rows[i] + 20)
            continue;
        p = title_slider_ptr(eng, i, &is_master);
        v = is_master ? *p * 256 / 100 : *p;
        if (in_rect(x, y, 316, rows[i] - 3, 30, 23))
            v -= 16;
        else if (in_rect(x, y, 604, rows[i] - 3, 30, 23))
            v += 16;
        else if (x >= 344 && x <= 586)
            v = (x - 344) * 256 / 242;
        else
            continue;
        if (v < 0)
            v = 0;
        if (v > 256)
            v = 256;
        *p = is_master ? v * 100 / 256 : v;
        ogs2_engine_apply_volume(eng);
        return;
    }
    /* 音频开关 BGM/语音/SE */
    if (in_rect(x, y, 642, 156, 74, 24)) {
        s->bgm_enabled = !s->bgm_enabled;
        if (!s->bgm_enabled)
            ogs2_audio_stop(eng->audio, OGS2_AUDIO_BGM, 0);
        ogs2_engine_apply_volume(eng);
        return;
    }
    if (in_rect(x, y, 642, 182, 74, 24)) {
        s->voice_enabled = !s->voice_enabled;
        if (!s->voice_enabled)
            ogs2_audio_stop(eng->audio, OGS2_AUDIO_VOICE, 0);
        ogs2_engine_apply_volume(eng);
        return;
    }
    if (in_rect(x, y, 642, 208, 74, 24)) {
        s->se_enabled = !s->se_enabled;
        if (!s->se_enabled)
            ogs2_audio_stop(eng->audio, OGS2_AUDIO_SE, 0);
        ogs2_engine_apply_volume(eng);
        return;
    }
    /* 全屏/窗口（壳层据 settings.fullscreen 应用，核心只记录） */
    if (in_rect(x, y, 358, 248, 104, 24) ||
        in_rect(x, y, 484, 248, 104, 24)) {
        s->fullscreen = !s->fullscreen;
        return;
    }
    /* 单选组A 值3,2,1 / 组B 值3,2,1,0 */
    {
        static const int gx[4] = {368, 450, 534, 620};
        static const int gw[4] = {64, 64, 64, 94};
        for (i = 0; i < 3; i++) {
            if (in_rect(x, y, gx[i], 292, gw[i], 24)) {
                s->text_speed_level = 3 - i;
                s->text_speed = s->text_speed_level * 20;
                return;
            }
        }
        for (i = 0; i < 4; i++) {
            if (in_rect(x, y, gx[i], 321, gw[i], 24)) {
                s->auto_speed_level = 3 - i;
                return;
            }
        }
    }
    for (i = 0; i < 5; i++) { /* 五字节开关 */
        if (in_rect(x, y, 392, switch_y[i], 50, 20) ||
            in_rect(x, y, 515, switch_y[i], 50, 20)) {
            s->switches[i] = !s->switches[i];
            return;
        }
    }
    if (in_rect(x, y, 648, 544, 68, 24)) /* 返回/确认 */
        eng->waiting_title = 0;
}

void ogs2_engine_tap(ogs2_engine *eng, int x, int y)
{
if (!eng || eng->done)
return;
eng->frame_dirty = 1;
if (eng->anim_active)
return; /* ANIM 点按不可跳过（原版无输入检查） */
if (eng->effect_type >= 0 && !eng->waiting_menu) { /* 点按跳过转场 */
eng->effect_type = -1;
eng->effect_progress = 0;
if (eng->effect_flag == 1)
eng->window_visible = 1;
return;
}
if (eng->waiting_menu) {
eng->effect_type = -1; /* 菜单转场中点选直接生效，不被跳过吞掉 */
eng->effect_progress = 0;
int i;
for (i = 0; i < eng->chip_count; i++) {
chip *c = &eng->chips[i];
if (x >= c->x && x < c->x + c->w &&
y >= c->y && y < c->y + c->h) {
eng->waiting_menu = 0;
eng->menu_visible = 0; /* 点选后菜单消失（原版跳标签后画面重绘） */
eng->hover_chip = -1;
ogs2_vm_jump_label(eng->vm, (const uint8_t *)c->label,
strlen(c->label));
return;
}
}
return;
}
if (eng->waiting_book) {
int i;
for (i = 0; i < eng->book_chips; i++) {
const int *r = book_rects[i];
if (x >= r[0] && x < r[0] + r[2] &&
y >= r[1] && y < r[1] + r[3]) {
eng->book_hover = i; /* 触屏无悬停：点按即选中（原版左键选悬停） */
ogs2_vm_set_var(eng->vm, 4, 51, i);
eng->waiting_book = 0;
return;
}
}
return;
}
if (eng->waiting_title == 1) {
title_a_tap(eng, x, y);
return;
}
if (eng->waiting_title == 2) {
title_b_tap(eng, x, y);
return;
}
if (eng->waiting_pause) {
eng->waiting_pause = 0;
return;
}
if (eng->waiting_choice) {
uint32_t i, count = ogs2_engine_choice_count(eng);
for (i = 0; i < count; i++) {
int rx, ry, rw, rh;
ogs2_engine_choice_rect(eng, i, &rx, &ry, &rw, &rh);
if (x >= rx && x < rx + rw && y >= ry && y < ry + rh &&
ogs2_vm_choice_enabled(eng->vm, i)) {
if (ogs2_vm_choose(eng->vm, i) == OGS2_OK)
eng->waiting_choice = 0;
return;
}
}
return;
}
if (eng->waiting_msg) {
if (ogs2_textbox_tap(&eng->box))
eng->waiting_msg = 0;
return;
}
if (eng->wait_ms > 0 && eng->wait_click_skip)
eng->wait_ms = 0;
eng->waiting_se = 0; /* 点按跳过 SE_WAIT */
if (eng->onkey_active) {
eng->onkey_active = 0;
ogs2_vm_jump_label(eng->vm, (const uint8_t *)eng->onkey_label,
strlen(eng->onkey_label));
}
}

/* 画一段文本（原版：18pt=24px、步进全角24/半角12、行高26、
每行21全角、每页4行、阴影(+2,+2)）。shown 只计显示字符。 */
static int draw_text_run(ogs2_engine *eng, const uint8_t *text, size_t len,
size_t shown, int x0, int y0, uint16_t color)
{
size_t pos = 0, count = 0;
int cx = 0, cy = 0;
while (pos < len && count < shown) {
size_t adv = 1;
uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
text + pos, len - pos, &adv);
pos += adv? adv: 1;
if (key == '#' && pos < len &&
(text[pos] == 'F' || text[pos] == 'B' || text[pos] == 'N')) {
pos++; /* 控制码不显示、不占逐字进度 */
continue;
}
count++;
if (key == '\n') {
cx = 0;
cy++;
continue;
}
if (key == '\r')
continue;
{
int half = key < 0x80; /* 单字节半角步进 12，双字节 24（原版固定步进） */
int step = half ? 12 : 24;
if (cx + step > 21 * 24) {
cx = 0;
cy++;
}
if (cy >= 4)
break; /* 每页 4 行（含名字行） */
ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
x0 + cx + 2, y0 + cy * 26 + 2,
step, 24, ogs2_rgb565(32, 32, 32));
ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
x0 + cx, y0 + cy * 26, step, 24, color);
cx += step;
}
}
return cy + 1;
}

/* TITLE_A 数字：SYSG102 数字图集，槽号字形13x20原点(0,30)，
   日期字形10x16原点(0,0)，均 2 位补零（槽号不补）。 */
static void draw_title_number(ogs2_engine *eng, int x, int y, int value,
                              int digits, int src_y, int gw, int gh)
{
    int i, div = 1;
    if (!eng->has_title_atlas)
        return;
    if (value < 0)
        value = 0;
    for (i = 1; i < digits; i++)
        div *= 10;
    for (i = 0; i < digits; i++) {
        int d = (value / div) % 10;
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, x + i * gw, y,
                          d * gw, src_y, gw, gh, 1);
        div /= 10;
    }
}

static void draw_title_a(ogs2_engine *eng)
{
    static const int chapter_xy[28][2] = {
        {0,0},{0,26},{0,52},{0,78},{0,104},{0,130},{0,156},
        {116,0},{116,26},{116,52},{116,78},{116,104},
        {0,182},{0,208},{0,234},{0,260},{0,286},{0,312},{0,338},
        {116,130},{116,156},{116,182},{116,208},{116,234},
        {116,260},{116,286},{116,312},{116,338}
    };
    int i;
    if (!eng->has_title_atlas)
        return;
    /* 面板 */
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 108, 145,
                      0, 70, 600, 350, 1);
    for (i = 0; i < 20; i++) {
        int slot = eng->title_page * 20 + i;
        int col = i / 10, row = i % 10;
        ogs2_save_info info;
        memset(&info, 0, sizeof(info));
        info.chapter = -1;
        draw_title_number(eng, col ? 412 : 99, 159 + 34 * row,
                          slot + 1, slot + 1 >= 100 ? 3 : slot + 1 >= 10 ? 2 : 1,
                          30, 13, 20);
        if (!eng->save_info_cb ||
            !eng->save_info_cb(eng->save_user, slot, &info) || !info.exists)
            continue;
        if (eng->has_title_strip && info.chapter >= 0 && info.chapter < 28)
            ogs2_fb_blit_rect(&eng->fb, &eng->title_strip,
                              col ? 456 : 143, 158 + 34 * row,
                              chapter_xy[info.chapter][0],
                              chapter_xy[info.chapter][1], 116, 26, 1);
        {
            int bx = col ? 580 : 264, by = 160 + 34 * row;
            int fields[5];
            static const int offs[5] = {0, 25, 50, 74, 99};
            int f;
            fields[0] = info.year % 100;
            fields[1] = info.month;
            fields[2] = info.day;
            fields[3] = info.hour;
            fields[4] = info.minute;
            for (f = 0; f < 5; f++)
                draw_title_number(eng, bx + offs[f], by, fields[f], 2,
                                  0, 10, 16);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, bx + 19, by,
                              100, 0, 9, 17, 1);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, bx + 44, by,
                              100, 0, 9, 17, 1);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, bx + 92, by,
                              109, 0, 9, 17, 1);
        }
    }
    for (i = 0; i < 5; i++) { /* 页签：当前页选中态，其余普通/悬停 */
        int state = i == eng->title_page || i == eng->title_hover ? 1 : 0;
        int sx = (state ? 330 : 150) + 30 * i;
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas,
                          title_tab_xy[i][0], title_tab_xy[i][1],
                          sx, 0, 30, 54, 1);
    }
    /* 返回按钮 */
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 626, 504,
                      eng->title_hover == 100 ? 460 : 528, 0, 68, 22, 1);
    if (eng->title_confirm_slot >= 0) { /* 确认框：压暗+面板+两按钮 */
        int xx, yy;
        for (yy = 0; yy < OGS2_LOGICAL_H; yy++)
            for (xx = 0; xx < OGS2_LOGICAL_W; xx++) {
                uint16_t px = eng->fb.px[yy * OGS2_LOGICAL_W + xx];
                int r = ((px >> 11) & 31) * 160 / 256;
                int g = ((px >> 5) & 63) * 160 / 256;
                int b = (px & 31) * 160 / 256;
                eng->fb.px[yy * OGS2_LOGICAL_W + xx] =
                    (uint16_t)((r << 11) | (g << 5) | b);
            }
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 216, 160,
                          600, 0, 368, 196, 1);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 316, 214,
                          600, 222, 185, 23, 1);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 316, 290,
                          600, eng->title_hover == 101 ? 330 : 306,
                          60, 27, 1);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 418, 290,
                          672, eng->title_hover == 102 ? 330 : 306,
                          70, 27, 1);
    }
}

static void draw_title_b(ogs2_engine *eng)
{
    static const int rows[4] = {119, 161, 187, 212};
    static const int switch_y[5] = {386, 416, 446, 478, 510};
    static const int switch_src_y[5] = {288, 308, 328, 348, 368};
    ogs2_settings *s = &eng->settings;
    int i;
    if (!eng->has_title_atlas)
        return;
    for (i = 0; i < 4; i++) { /* 滑块 20x20，knobX=344+242*v/256 */
        int is_master, *p = title_slider_ptr(eng, i, &is_master);
        int v = is_master ? *p * 256 / 100 : *p;
        if (v < 0)
            v = 0;
        if (v > 256)
            v = 256;
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas,
                          344 + 242 * v / 256, rows[i],
                          272, 0, 20, 20, 1);
    }
    /* 音频开关：开 srcX256 / 关148，悬停74 */
    {
        int enabled[3];
        enabled[0] = s->bgm_enabled;
        enabled[1] = s->voice_enabled;
        enabled[2] = s->se_enabled;
        for (i = 0; i < 3; i++) {
            int y = 156 + 26 * i;
            int sx = eng->title_hover == 10 + i ? 74
                     : enabled[i] ? 256 : 148;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 642, y,
                              sx, 24 + 24 * i, 74, 24, 1);
        }
    }
    /* 全屏/窗口：选中侧画选中图，未选侧普通/悬停 */
    if (s->fullscreen) {
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 358, 248,
                          0, 120, 104, 24, 1);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 484, 248,
                          104, eng->title_hover == 20 ? 96 : 72, 104, 24, 1);
    } else {
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 484, 248,
                          104, 120, 104, 24, 1);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 358, 248,
                          0, eng->title_hover == 20 ? 96 : 72, 104, 24, 1);
    }
    /* 单选组A/B */
    {
        static const int gx[4] = {368, 450, 534, 620};
        static const int gw[4] = {64, 64, 64, 94};
        static const int gsx[4] = {0, 64, 128, 192};
        for (i = 0; i < 3; i++) {
            int val = 3 - i;
            int sy = val == s->text_speed_level ? 192
                     : eng->title_hover == 30 + i ? 168 : 144;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, gx[i], 292,
                              gsx[i], sy, gw[i], 24, 1);
        }
        for (i = 0; i < 4; i++) {
            int val = 3 - i;
            int sy = val == s->auto_speed_level ? 264
                     : eng->title_hover == 40 + i ? 240 : 216;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, gx[i], 321,
                              gsx[i], sy, gw[i], 24, 1);
        }
    }
    for (i = 0; i < 5; i++) { /* 五字节开关 */
        int y = switch_y[i], sy = switch_src_y[i];
        if (s->switches[i]) {
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 515, y,
                              250, sy, 50, 20, 1);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 392, y,
                              eng->title_hover == 50 + i ? 100 : 50,
                              sy, 50, 20, 1);
        } else {
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 392, y,
                              100, sy, 50, 20, 1);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 515, y,
                              eng->title_hover == 50 + i ? 200 : 150,
                              sy, 50, 20, 1);
        }
    }
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 648, 544,
                      192, eng->title_hover == 60 ? 168 : 144, 68, 24, 1);
}

uint32_t ogs2_engine_frame_gen(const ogs2_engine *eng)
{
    return eng ? eng->frame_gen : 0;
}

const ogs2_fb *ogs2_engine_frame(ogs2_engine *eng)
{
int i;
if (!eng->frame_dirty && eng->frame_gen > 0)
    return &eng->fb; /* 静止画面：不重合成、不解码、不分配 */
eng->frame_dirty = 0;
eng->frame_gen++;
ogs2_fb_clear(&eng->fb, 0);
if (eng->bg_black)
ogs2_fb_fill_rect(&eng->fb, eng->bg_dst_x, eng->bg_dst_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, 0);
if (eng->has_bg)
ogs2_fb_blit_rect_alpha(&eng->fb, &eng->bg, eng->bg_dst_x, eng->bg_dst_y,
eng->bg_src_x, eng->bg_src_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, eng->bg_alpha);
for (i = 0; i < 8; i++) {
sprite *s = &eng->sprites[i];
if ((eng->anim_black_mask & (1 << i)) && s->has)
ogs2_fb_fill_rect(&eng->fb, s->dst_x, s->dst_y,
s->img.width, s->img.height, 0);
}
for (i = 0; i < 8; i++) {
sprite *s = &eng->sprites[i];
if (s->has && s->visible) /* SPRITE 只加载，ANIM 后才显示 */
ogs2_fb_blit_rect_alpha(&eng->fb, &s->img, s->dst_x, s->dst_y,
s->src_x, s->src_y,
s->img.width, s->img.height, s->alpha);
}
if (eng->has_overlay)
ogs2_fb_blit_alpha(&eng->fb, &eng->overlay,
eng->overlay_x, eng->overlay_y, eng->overlay_alpha);
if (eng->has_menu_atlas && eng->menu_visible) {
for (i = 0; i < eng->chip_count; i++) {
chip *c = &eng->chips[i];
int state = (i == eng->hover_chip && c->states > 1)? 1: 0;
ogs2_fb_blit_rect(&eng->fb, &eng->menu_atlas, c->x, c->y,
c->src_x[state], c->src_y[state],
c->w, c->h,
(eng->menu_flags & 0x10000000)? 0: 1);
}
}
if (eng->has_menu_atlas && eng->menu_visible &&
(eng->menu_flags & 0x1000) && eng->hover_chip >= 0 &&
eng->chips[eng->hover_chip].desc) {
/* MENU_BTN 悬停说明文：mode0 (235,500) / mode1 (60,525)，色 FAFafa */
int mode = (eng->menu_flags >> 1) & 1;
draw_text_run(eng, eng->chips[eng->hover_chip].desc,
eng->chips[eng->hover_chip].desc_len, (size_t)-1,
mode ? 60 : 235, mode ? 525 : 500,
ogs2_rgb565(250, 250, 250));
}
if (eng->waiting_book && eng->has_menu_atlas) {
for (i = 0; i < eng->book_chips; i++) {
const int *r = book_rects[i];
int a = eng->book_alpha[i];
if (a > 255)
a = 255;
/* 状态0普通图 + 状态1悬停图交叉淡化（源坐标见 book_src） */
ogs2_fb_blit_rect_alpha(&eng->fb, &eng->menu_atlas, r[0], r[1],
book_src[i][0], book_src[i][1], r[2], r[3], 255 - a);
if (a > 0)
ogs2_fb_blit_rect_alpha(&eng->fb, &eng->menu_atlas, r[0], r[1],
book_src[i][0], book_src[i][1] - r[3], r[2], r[3], a);
}
for (i = 0; i < eng->book_chips; i++) {
/* 说明文条图 SYSG600 内美术，dst (313,278) 220x34，淡入淡出 */
int a = eng->book_desc_alpha[i];
int q = i / 3, rr = i % 3;
if (a > 255)
a = 255;
if (a > 0)
ogs2_fb_blit_rect_alpha(&eng->fb, &eng->menu_atlas, 313, 278,
378 + 256 * q, 315 + 64 * rr, 220, 34, a);
}
}
if (eng->waiting_title == 1)
draw_title_a(eng);
else if (eng->waiting_title == 2)
draw_title_b(eng);
/* 消息窗口：框图 SYSG001 若在 GRP 包则贴，否则半透明黑底。
   WIN_CLR 后框图保留（window_visible），系统画面/菜单不画。 */
if ((eng->window_visible || eng->waiting_msg || eng->box.text) &&
!eng->waiting_title && !eng->waiting_book) {
int drew_win = 0;
if (eng->win_state == 0) {
ogs2_pak_entry entry;
eng->win_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, SYSG_WIN_FRAME, &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->win_img) == OGS2_OK)
eng->win_state = 1;
}
if (eng->win_state == 1) {
ogs2_fb_blit_alpha(&eng->fb, &eng->win_img, 0, WIN_Y, 255);
drew_win = 1;
}
if (!drew_win) {
int xx, yy;
for (yy = WIN_Y; yy < WIN_Y + WIN_H; yy++)
for (xx = 0; xx < OGS2_LOGICAL_W; xx++) {
uint16_t px = eng->fb.px[yy * OGS2_LOGICAL_W + xx];
int r = ((px >> 11) & 31) / 3;
int g = ((px >> 5) & 63) / 3;
int b = (px & 31) / 3;
eng->fb.px[yy * OGS2_LOGICAL_W + xx] =
(uint16_t)((r << 11) | (g << 5) | b);
}
}
}
if (eng->has_chara && eng->chara_visible &&
!eng->waiting_title && !eng->waiting_book) /* 脸图左下贴底，框图之上 */
ogs2_fb_blit_alpha(&eng->fb, &eng->chara, 0,
OGS2_LOGICAL_H - eng->chara.height, 255);
if (eng->box.visible && eng->box.text) {
int x0 = ogs2_engine_msg_text_x(eng);
uint32_t argb = ogs2_engine_msg_color(eng);
uint16_t color = ogs2_rgb565((argb >> 16) & 255, (argb >> 8) & 255, argb & 255);
int lines = 0;
if (eng->box.name) { /* 名字行瞬显：【名字】 */
uint8_t buf[128];
size_t n = 0;
if (eng->box.name_len + 8 < sizeof(buf)) {
/* 按编码写死 */
if (eng->settings.encoding == OGS2_ENCODING_UTF8) {
memcpy(buf, "\xE3\x80\x90", 3); n = 3;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
memcpy(buf + n, "\xE3\x80\x91", 3); n += 3;
} else if (eng->settings.encoding == OGS2_ENCODING_CP936) {
buf[n++] = 0xA1; buf[n++] = 0xBE;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
buf[n++] = 0xA1; buf[n++] = 0xBF;
} else {
buf[n++] = 0x81; buf[n++] = 0x79;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
buf[n++] = 0x81; buf[n++] = 0x7A;
}
lines = draw_text_run(eng, buf, n, (size_t)-1,
x0, TEXT_Y, color);
}
}
{
size_t len1, len2;
const uint8_t *t1 = ogs2_engine_msg_text(eng, &len1);
const uint8_t *t2 = ogs2_engine_msg_text2(eng, &len2);
draw_text_run(eng, t1, len1, ogs2_engine_msg_shown1(eng), x0,
TEXT_Y + (lines? 26: 0), color);
if (t2) { /* #B 第二流 y=508，独立颜色 */
uint32_t argb2 = ogs2_engine_msg_color2(eng);
uint16_t color2 = ogs2_rgb565((argb2 >> 16) & 255,
(argb2 >> 8) & 255, argb2 & 255);
draw_text_run(eng, t2, len2, ogs2_engine_msg_shown2(eng), x0,
TEXT_Y2, color2);
}
}
}
if (eng->waiting_msg && eng->box.shown_chars >= eng->box.total_chars) {
/* 等待光标 SYSG013：(690,540) 25x25，4 帧每 6 tick（120ms）一帧 */
if (eng->cursor_state == 0) {
ogs2_pak_entry entry;
eng->cursor_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, "SYSG013", &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->cursor_img) == OGS2_OK)
eng->cursor_state = 1;
}
if (eng->cursor_state == 1) {
int f = (int)((eng->elapsed_ms / 120) % 4);
ogs2_fb_blit_rect(&eng->fb, &eng->cursor_img, 690, 540,
25 * f, 0, 25, 25, 1);
eng->frame_dirty = 1; /* 光标动画需持续重绘 */
}
}
if (eng->waiting_choice) {
uint32_t ci, count = ogs2_engine_choice_count(eng);
for (ci = 0; ci < count; ci++) {
int rx, ry, rw, rh;
const uint8_t *text;
size_t len;
ogs2_engine_choice_rect(eng, ci, &rx, &ry, &rw, &rh);
ogs2_fb_fill_rect(&eng->fb, rx, ry, rw, rh,
ogs2_rgb565(20, 20, 60));
if (ogs2_engine_choice_text(eng, ci, &text, &len) == OGS2_OK) {
ogs2_textbox tmp;
memset(&tmp, 0, sizeof(tmp));
ogs2_textbox_set(&tmp, text, len, eng->settings.encoding);
tmp.shown_chars = tmp.total_chars;
ogs2_textbox_draw(&eng->fb, &tmp, eng->atlas,
rx, ry, rw, rh);
}
}
}
if (eng->effect_type >= 0) {
int t = eng->effect_progress;
if (t > 255)
t = 255;
if (effect_is_shake(eng->effect_type)) {
int amp = 32 - t / 8;
if (amp > 0) {
int dx = (int)(eng->elapsed_ms / 25 % (uint32_t)(amp * 2)) - amp;
ogs2_fb tmp = eng->prev_fb;
memcpy(tmp.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
ogs2_fb_clear(&eng->fb, 0);
/* 整帧水平偏移：逐行 memcpy */
{
int yy, w = OGS2_LOGICAL_W - (dx >= 0 ? dx : -dx);
if (w > 0)
for (yy = 0; yy < OGS2_LOGICAL_H; yy++)
memcpy(eng->fb.px + yy * OGS2_LOGICAL_W + (dx > 0 ? dx : 0),
tmp.px + yy * OGS2_LOGICAL_W + (dx < 0 ? -dx : 0),
(size_t)w * 2);
}
}
} else if (eng->effect_type == 11 || eng->effect_type == 13) {
/* 淡入：黑 -> 新画面（原版快照缩放，保留式等价） */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, 255 - t);
} else if (eng->effect_type == 15 || eng->effect_type == 17) {
/* 淡入：白 -> 新画面 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0xFFFF, 255 - t);
} else if (eng->effect_type == 88 || eng->effect_type == 89 ||
eng->effect_type == 14 || eng->effect_type == 16) {
/* 淡出：快照 -> 黑 */
ogs2_fb_blend_color(&eng->fb, &eng->prev_fb, 0, t);
} else if (eng->effect_type == 20 || eng->effect_type == 21) {
/* 掩膜交叉：阈值公式见 ogs2_fb_mask_blend，软边默认64。
   需新画面副本：借 prev_fb 旁的临时逻辑——先把新画面存回 fb 再混合
   会自引用，故用静态分行混合（mask_blend 逐像素读 a/b 写 dst，
   dst 与 b 同缓冲安全：每像素先读后写）。 */
ogs2_fb_mask_blend(&eng->fb, &eng->prev_fb, &eng->fb,
eng->has_mask ? &eng->mask : NULL, t, 64);
} else if (eng->effect_type == 82 || eng->effect_type == 83) {
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, t * (255 - 160) / 255);
} else if (eng->effect_type == 84) {
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, t * (255 - 128) / 255);
} else if (eng->effect_type == 69) {
ogs2_fb_blend_color(&eng->fb, &eng->prev_fb, 0xFFFF, t);
} else {
/* 交叉淡化 18/19/26 等：快照 -> 新画面 */
ogs2_fb_blend(&eng->fb, &eng->prev_fb, &eng->fb, t);
}
}
return &eng->fb;
}

int ogs2_engine_msg_active(const ogs2_engine *eng)
{
return eng->waiting_msg && eng->box.text!= NULL;
}

/* #B 分流位置（字节偏移），无 #B 返回 text_len。# 不会出现在
   CP932/CP936 尾字节（>=0x40）或 UTF-8 续字节中，字节查找安全。 */
static size_t msg_b_split(const ogs2_engine *eng)
{
    size_t i;
    if (!eng->box.text)
        return 0;
    for (i = 0; i + 1 < eng->box.text_len; i++)
        if (eng->box.text[i] == '#' && eng->box.text[i + 1] == 'B')
            return i;
    return eng->box.text_len;
}

static size_t display_count(const ogs2_engine *eng,
                            const uint8_t *text, size_t len)
{
    size_t pos = 0, count = 0;
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
                                             text + pos, len - pos, &adv);
        pos += adv ? adv : 1;
        if (key == '#' && pos < len &&
            (text[pos] == 'F' || text[pos] == 'B' || text[pos] == 'N')) {
            pos++;
            continue;
        }
        count++;
    }
    return count;
}

const uint8_t *ogs2_engine_msg_text(const ogs2_engine *eng, size_t *len)
{
if (len)
*len = msg_b_split(eng);
return eng->box.text;
}

const uint8_t *ogs2_engine_msg_text2(const ogs2_engine *eng, size_t *len)
{
    size_t split = msg_b_split(eng);
    if (!eng->box.text || split >= eng->box.text_len) {
        if (len)
            *len = 0;
        return NULL;
    }
    if (len)
        *len = eng->box.text_len - split - 2;
    return eng->box.text + split + 2;
}

size_t ogs2_engine_msg_shown1(const ogs2_engine *eng)
{
    size_t total1 = display_count(eng, eng->box.text, msg_b_split(eng));
    return eng->box.shown_chars < total1 ? eng->box.shown_chars : total1;
}

size_t ogs2_engine_msg_shown2(const ogs2_engine *eng)
{
    size_t total1 = display_count(eng, eng->box.text, msg_b_split(eng));
    return eng->box.shown_chars > total1
               ? eng->box.shown_chars - total1 : 0;
}

const uint8_t *ogs2_engine_msg_name(const ogs2_engine *eng, size_t *len)
{
if (len)
*len = eng->box.name_len;
return eng->box.name;
}

size_t ogs2_engine_msg_shown(const ogs2_engine *eng)
{
return eng->box.shown_chars;
}

uint32_t ogs2_engine_choice_count(const ogs2_engine *eng)
{
return eng->waiting_choice? ogs2_vm_choice_count(eng->vm): 0;
}

ogs2_err ogs2_engine_choice_text(const ogs2_engine *eng, uint32_t index,
const uint8_t **ptr, size_t *len)
{
return ogs2_vm_choice_text(eng->vm, index, ptr, len);
}

int ogs2_engine_done(const ogs2_engine *eng)
{
return eng->done;
}

const char *ogs2_engine_status(const ogs2_engine *eng)
{
return eng->status;
}

uint32_t ogs2_engine_image_fail_count(const ogs2_engine *eng)
{
    return eng ? eng->image_fail_count : 0;
}

const char *ogs2_engine_image_fail_name(const ogs2_engine *eng)
{
    return eng ? eng->image_fail_name : "";
}

int ogs2_engine_menu_active(const ogs2_engine *eng)
{
    return eng->waiting_menu;
}

int ogs2_engine_menu_visible(const ogs2_engine *eng)
{
    return eng ? eng->menu_visible : 0;
}

/* 原版 MSG 颜色（sub_413170 对整流 strstr 【俺】）：任意位置出现
   整流青 0xFF80F0F0，否则暖白 0xFFF0E6E6；两流独立判定。
   名字头已剥离，故名字==俺 或正文含【俺】均命中。 */
static int stream_has_ore(const ogs2_engine *eng,
                          const uint8_t *text, size_t len, int with_name)
{
    static const uint8_t pat_cp932[] = {0x81,0x79,0x89,0xB4,0x81,0x7A};
    static const uint8_t pat_cp936[] = {0xA1,0xBE,0xCE,0xD2,0xA1,0xBF};
    static const uint8_t pat_utf8[] = {0xE3,0x80,0x90,0xE4,0xBF,0xA8,
                                       0xE3,0x80,0x91};
    static const uint8_t ore_cp932[] = {0x89,0xB4};
    static const uint8_t ore_cp936[] = {0xCE,0xD2};
    static const uint8_t ore_utf8[] = {0xE4,0xBF,0xA8};
    const uint8_t *pat, *ore;
    size_t pat_len, ore_len, i;
    if (!eng)
        return 0;
    switch (eng->settings.encoding) {
    case OGS2_ENCODING_CP936:
        pat = pat_cp936; pat_len = sizeof(pat_cp936);
        ore = ore_cp936; ore_len = sizeof(ore_cp936);
        break;
    case OGS2_ENCODING_UTF8:
        pat = pat_utf8; pat_len = sizeof(pat_utf8);
        ore = ore_utf8; ore_len = sizeof(ore_utf8);
        break;
    default:
        pat = pat_cp932; pat_len = sizeof(pat_cp932);
        ore = ore_cp932; ore_len = sizeof(ore_cp932);
        break;
    }
    if (with_name && eng->box.name && eng->box.name_len == ore_len &&
        memcmp(eng->box.name, ore, ore_len) == 0)
        return 1;
    if (!text || len < pat_len)
        return 0;
    for (i = 0; i + pat_len <= len; i++)
        if (memcmp(text + i, pat, pat_len) == 0)
            return 1;
    return 0;
}

uint32_t ogs2_engine_msg_color(const ogs2_engine *eng)
{
    size_t len;
    const uint8_t *text = eng ? ogs2_engine_msg_text(eng, &len) : NULL;
    return stream_has_ore(eng, text, len, 1)
               ? 0xFF80F0F0u : 0xFFF0E6E6u;
}

uint32_t ogs2_engine_msg_color2(const ogs2_engine *eng)
{
    size_t len;
    const uint8_t *text = eng ? ogs2_engine_msg_text2(eng, &len) : NULL;
    return stream_has_ore(eng, text, len, 0)
               ? 0xFF80F0F0u : 0xFFF0E6E6u;
}

uint32_t ogs2_engine_menu_chip_count(const ogs2_engine *eng)
{
    return (uint32_t)eng->chip_count;
}

void ogs2_engine_menu_chip_rect(const ogs2_engine *eng, uint32_t index,
                                int *x, int *y, int *w, int *h)
{
    if (index >= (uint32_t)eng->chip_count) {
        *x = *y = *w = *h = 0;
        return;
    }
    *x = eng->chips[index].x;
    *y = eng->chips[index].y;
    *w = eng->chips[index].w;
    *h = eng->chips[index].h;
}

int ogs2_engine_book_active(const ogs2_engine *eng)
{
    return eng->waiting_book;
}

int ogs2_engine_book_hover(const ogs2_engine *eng)
{
    return eng ? eng->book_hover : -1;
}

void ogs2_engine_book_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h)
{
    (void)eng;
    if (index >= 6) {
        *x = *y = *w = *h = 0;
        return;
    }
    *x = book_rects[index][0];
    *y = book_rects[index][1];
    *w = book_rects[index][2];
    *h = book_rects[index][3];
}

int ogs2_engine_title_active(const ogs2_engine *eng)
{
    return eng ? eng->waiting_title : 0;
}

/* ---------- 存读档（自定格式，VM 块见 ogs2_vm_save） ----------
   "OGS2ENG2" + settings 基础4 + 等待4 + TITLE_B 设置14
   + window_visible/overlay_alpha + bg/chara/overlay/msg_name/msg 字符串
   + shown/visible + vm_len + vm 块。读档兼容旧 OGS2ENG1。 */

typedef struct eng_writer {
    uint8_t *buf;
    size_t cap, pos;
    int overflow;
} eng_writer;

static void ew_bytes(eng_writer *w, const void *data, size_t len)
{
    if (len == 0)
        ;
    else if (w->buf && w->pos + len <= w->cap)
        memcpy(w->buf + w->pos, data, len);
    else if (w->buf)
        w->overflow = 1;
    w->pos += len;
}
static void ew_u32(eng_writer *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                     (uint8_t)(v >> 24) };
    ew_bytes(w, b, 4);
}
static void ew_str(eng_writer *w, const void *data, size_t len)
{
    ew_u32(w, (uint32_t)len);
    ew_bytes(w, data, len);
}

ogs2_err ogs2_engine_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                          size_t *out_size)
{
    eng_writer w;
    size_t vm_size = 0;
    ogs2_err err;
    if (!eng || !out_size)
        return OGS2_ERR_INVAL;
    err = ogs2_vm_save(eng->vm, NULL, 0, &vm_size);
    if (err != OGS2_OK)
        return err;
    w.buf = buf;
    w.cap = cap;
    w.pos = 0;
    w.overflow = 0;
    ew_bytes(&w, "OGS2ENG2", 8);
    ew_u32(&w, (uint32_t)eng->settings.encoding);
    ew_u32(&w, (uint32_t)eng->settings.text_speed);
    ew_u32(&w, (uint32_t)eng->settings.scale);
    ew_u32(&w, (uint32_t)eng->settings.volume);
    ew_u32(&w, (uint32_t)eng->waiting_msg);
    ew_u32(&w, (uint32_t)eng->waiting_choice);
    ew_u32(&w, (uint32_t)eng->wait_ms);
    ew_u32(&w, (uint32_t)eng->done);
    ew_u32(&w, (uint32_t)eng->settings.bgm_volume);
    ew_u32(&w, (uint32_t)eng->settings.se_volume);
    ew_u32(&w, (uint32_t)eng->settings.voice_volume);
    ew_u32(&w, (uint32_t)eng->settings.bgm_enabled);
    ew_u32(&w, (uint32_t)eng->settings.se_enabled);
    ew_u32(&w, (uint32_t)eng->settings.voice_enabled);
    ew_u32(&w, (uint32_t)eng->settings.text_speed_level);
    ew_u32(&w, (uint32_t)eng->settings.auto_speed_level);
    ew_u32(&w, (uint32_t)eng->settings.fullscreen);
    {
        int i;
        for (i = 0; i < 5; i++)
            ew_u32(&w, (uint32_t)eng->settings.switches[i]);
    }
    ew_u32(&w, (uint32_t)eng->window_visible);
    ew_u32(&w, (uint32_t)eng->overlay_alpha);
    ew_str(&w, eng->bg_name, strlen(eng->bg_name));
    ew_str(&w, eng->chara_name, strlen(eng->chara_name));
    ew_str(&w, eng->overlay_name, strlen(eng->overlay_name));
    ew_str(&w, eng->box.name, eng->box.name ? eng->box.name_len : 0);
    ew_str(&w, eng->box.text, eng->box.text ? eng->box.text_len : 0);
    ew_u32(&w, (uint32_t)eng->box.shown_chars);
    ew_u32(&w, (uint32_t)eng->box.visible);
    ew_u32(&w, (uint32_t)vm_size);
    if (buf && !w.overflow && w.pos + vm_size <= cap) {
        size_t written = 0;
        err = ogs2_vm_save(eng->vm, buf + w.pos, vm_size, &written);
        if (err != OGS2_OK)
            return err;
    } else if (buf) {
        w.overflow = 1;
    }
    w.pos += vm_size;
    *out_size = w.pos;
    return w.overflow ? OGS2_ERR_RANGE : OGS2_OK;
}

typedef struct eng_reader {
    const uint8_t *p;
    size_t left;
} eng_reader;

static int er_bytes(eng_reader *r, const uint8_t **out, size_t len)
{
    if (r->left < len)
        return 0;
    *out = r->p;
    r->p += len;
    r->left -= len;
    return 1;
}
static int er_u32(eng_reader *r, uint32_t *out)
{
    const uint8_t *b;
    if (!er_bytes(r, &b, 4))
        return 0;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
    return 1;
}
static int er_str(eng_reader *r, const uint8_t **out, uint32_t *len)
{
    return er_u32(r, len) && er_bytes(r, out, *len);
}

ogs2_err ogs2_engine_load(ogs2_engine *eng, const uint8_t *buf, size_t size)
{
    eng_reader r;
    const uint8_t *magic, *str;
    uint32_t v[8], len, shown, visible, vm_len;
    int i, version;
    ogs2_err err;
    if (!eng || !buf)
        return OGS2_ERR_INVAL;
    r.p = buf;
    r.left = size;
    if (!er_bytes(&r, &magic, 8))
        return OGS2_ERR_FORMAT;
    if (memcmp(magic, "OGS2ENG2", 8) == 0)
        version = 2;
    else if (memcmp(magic, "OGS2ENG1", 8) == 0)
        version = 1;
    else
        return OGS2_ERR_FORMAT;
    for (i = 0; i < 8; i++)
        if (!er_u32(&r, &v[i]))
            return OGS2_ERR_TRUNCATED;
    if (v[0] > OGS2_ENCODING_UTF8 || v[2] > OGS2_SCALE_FIT)
        return OGS2_ERR_FORMAT;
    eng->settings.encoding = (ogs2_text_encoding)v[0];
    eng->settings.text_speed = (int32_t)v[1];
    eng->settings.scale = (ogs2_scale_mode)v[2];
    eng->settings.volume = (int32_t)v[3];
    eng->waiting_msg = v[4] != 0;
    eng->waiting_choice = v[5] != 0;
    eng->wait_ms = (int32_t)v[6];
    eng->done = v[7] != 0;
    eng->waiting_se = 0;
    eng->waiting_title = 0;
    eng->waiting_book = 0;
    eng->waiting_menu = 0;
    eng->menu_visible = 0;
    eng->effect_type = -1;
    if (version == 2) {
        uint32_t ext[16];
        for (i = 0; i < 16; i++)
            if (!er_u32(&r, &ext[i]))
                return OGS2_ERR_TRUNCATED;
        eng->settings.bgm_volume = (int32_t)ext[0];
        eng->settings.se_volume = (int32_t)ext[1];
        eng->settings.voice_volume = (int32_t)ext[2];
        eng->settings.bgm_enabled = ext[3] != 0;
        eng->settings.se_enabled = ext[4] != 0;
        eng->settings.voice_enabled = ext[5] != 0;
        eng->settings.text_speed_level = (int32_t)ext[6];
        eng->settings.auto_speed_level = (int32_t)ext[7];
        eng->settings.fullscreen = ext[8] != 0;
        for (i = 0; i < 5; i++)
            eng->settings.switches[i] = ext[9 + i] != 0;
        eng->window_visible = ext[14] != 0;
        eng->overlay_alpha = (int32_t)ext[15];
        if (eng->overlay_alpha < 0)
            eng->overlay_alpha = 0;
        if (eng->overlay_alpha > 255)
            eng->overlay_alpha = 255;
    } else {
        eng->window_visible = eng->waiting_msg;
        eng->overlay_alpha = 255;
        eng->overlay_name[0] = '\0';
    }
    if (!er_str(&r, &str, &len) || len >= sizeof(eng->bg_name))
        return OGS2_ERR_FORMAT;
    memcpy(eng->bg_name, str, len);
    eng->bg_name[len] = '\0';
    if (!er_str(&r, &str, &len) || len >= sizeof(eng->chara_name))
        return OGS2_ERR_FORMAT;
    memcpy(eng->chara_name, str, len);
    eng->chara_name[len] = '\0';
    free(eng->name_copy);
    eng->name_copy = NULL;
    eng->name_copy_len = 0;
    if (version == 2) {
        if (!er_str(&r, &str, &len) || len >= sizeof(eng->overlay_name))
            return OGS2_ERR_FORMAT;
        memcpy(eng->overlay_name, str, len);
        eng->overlay_name[len] = '\0';
        if (!er_str(&r, &str, &len) || len > 4096)
            return OGS2_ERR_FORMAT;
        eng->name_copy = (uint8_t *)malloc(len ? len : 1);
        if (!eng->name_copy)
            return OGS2_ERR_NOMEM;
        memcpy(eng->name_copy, str, len);
        eng->name_copy_len = len;
    }
    if (!er_str(&r, &str, &len) || len > 65536 ||
        !er_u32(&r, &shown) || !er_u32(&r, &visible))
        return OGS2_ERR_FORMAT;
    free(eng->msg_copy);
    eng->msg_copy = (uint8_t *)malloc(len ? len : 1);
    if (!eng->msg_copy)
        return OGS2_ERR_NOMEM;
    memcpy(eng->msg_copy, str, len);
    eng->msg_copy_len = len;
    if (!er_u32(&r, &vm_len) || r.left < vm_len)
        return OGS2_ERR_TRUNCATED;
    err = ogs2_vm_load(eng->vm, r.p, vm_len);
    if (err != OGS2_OK)
        return err;
    /* 恢复画面与对话框 */
    ogs2_audio_stop_all(eng->audio);
    ogs2_engine_apply_volume(eng);
    if (eng->bg_name[0])
        set_image(eng, &eng->bg, &eng->has_bg, eng->bg_name,
                  (const uint8_t *)eng->bg_name, strlen(eng->bg_name));
    else {
        ogs2_image_free(&eng->bg);
        eng->has_bg = 0;
    }
    eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
    if (eng->chara_name[0]) {
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name,
                  (const uint8_t *)eng->chara_name, strlen(eng->chara_name));
        eng->chara_visible = eng->has_chara;
    } else {
        ogs2_image_free(&eng->chara);
        eng->has_chara = 0;
    }
    if (eng->overlay_name[0]) {
        set_image(eng, &eng->overlay, &eng->has_overlay, eng->overlay_name,
                  (const uint8_t *)eng->overlay_name,
                  strlen(eng->overlay_name));
        eng->overlay_x = 25;
        eng->overlay_y = 20;
    } else {
        ogs2_image_free(&eng->overlay);
        eng->has_overlay = 0;
    }
    if (eng->msg_copy_len > 0) {
        ogs2_textbox_set(&eng->box, eng->msg_copy, eng->msg_copy_len,
                         eng->settings.encoding);
        if (eng->name_copy_len > 0) {
            eng->box.name = eng->name_copy;
            eng->box.name_len = eng->name_copy_len;
        }
        eng->box.shown_chars = shown <= eng->box.total_chars
                                   ? shown : eng->box.total_chars;
        eng->box.visible = visible != 0;
        eng->window_visible = 1;
    } else {
        ogs2_textbox_clear(&eng->box);
    }
    set_status(eng, eng->done ? "ended" : "running");
    eng->frame_dirty = 1;
    return OGS2_OK;
}

int ogs2_engine_msg_text_x(const ogs2_engine *eng)
{
    if (eng && (eng->bg_name[0] == 'E' || eng->bg_name[0] == 'e') &&
        (eng->bg_name[1] == 'V' || eng->bg_name[1] == 'v'))
        return TEXT_X_EV;
    return TEXT_X;
}

void ogs2_engine_hover(ogs2_engine *eng, int x, int y)
{
    int i, found = -1;
    if (!eng)
        return;
    if (eng->waiting_book) {
        for (i = 0; i < eng->book_chips; i++) {
            const int *r = book_rects[i];
            if (in_rect(x, y, r[0], r[1], r[2], r[3])) {
                found = i;
                break;
            }
        }
        if (found != eng->book_hover) {
            eng->book_hover = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_title == 1) {
        if (eng->title_confirm_slot >= 0) {
            if (in_rect(x, y, 316, 290, 60, 27))
                found = 101;
            else if (in_rect(x, y, 418, 290, 60, 27))
                found = 102;
        } else {
            for (i = 0; i < 5; i++)
                if (in_rect(x, y, title_tab_xy[i][0], title_tab_xy[i][1],
                            30, 54))
                    found = i;
            if (in_rect(x, y, 626, 504, 68, 22))
                found = 100;
        }
        if (found != eng->title_hover) {
            eng->title_hover = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_title == 2) {
        static const int switch_y[5] = {386, 416, 446, 478, 510};
        static const int gx[4] = {368, 450, 534, 620};
        static const int gw[4] = {64, 64, 64, 94};
        for (i = 0; i < 3; i++)
            if (in_rect(x, y, 642, 156 + 26 * i, 74, 24))
                found = 10 + i;
        if (in_rect(x, y, 358, 248, 208, 24))
            found = 20;
        for (i = 0; i < 3; i++)
            if (in_rect(x, y, gx[i], 292, gw[i], 24))
                found = 30 + i;
        for (i = 0; i < 4; i++)
            if (in_rect(x, y, gx[i], 321, gw[i], 24))
                found = 40 + i;
        for (i = 0; i < 5; i++)
            if (in_rect(x, y, 392, switch_y[i], 173, 20))
                found = 50 + i;
        if (in_rect(x, y, 648, 544, 68, 24))
            found = 60;
        if (found != eng->title_hover) {
            eng->title_hover = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (!eng->waiting_menu)
        return;
    for (i = 0; i < eng->chip_count; i++) {
        chip *c = &eng->chips[i];
        if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) {
            found = i;
            break;
        }
    }
    if (found != eng->hover_chip) {
        eng->hover_chip = found;
        eng->frame_dirty = 1;
    }
}

const uint8_t *ogs2_engine_menu_desc(const ogs2_engine *eng, size_t *len)
{
    if (len)
        *len = 0;
    if (!eng || !eng->waiting_menu || eng->hover_chip < 0 ||
        !(eng->menu_flags & 0x1000))
        return NULL;
    if (len)
        *len = eng->chips[eng->hover_chip].desc_len;
    return eng->chips[eng->hover_chip].desc;
}
