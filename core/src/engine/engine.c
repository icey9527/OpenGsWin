#include "ogs2_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* === 系统 UI 硬编码集中区（原版 exe 写死，非脚本参数，逆向出处
   docs/fidelity-notes.md）。其余图名/坐标/状态一律脚本 opcode 参数驱动：
   BG/CHARA/SPRITE/MENU_BTN 的图名与坐标、MENU flags、BOOK_SEL 结果变量
   均来自脚本，引擎只做通用图层与状态机。 === */
#define SYSG_WIN_FRAME "SYSG001"  /* 对话框框图（遮罩 SYSG001M/光标 SYSG013 未用） */
#define SYSG_TITLE_A "SYSG101"    /* TITLE_A 读档主图（102/103 为内部 chip，未实现） */
#define SYSG_TITLE_B "SYSG300"    /* TITLE_B 设置主图（301 为内部 chip，未实现） */
#define SYSG_BOOK_BG "SYSG610"    /* BOOK_SEL 背景 */
#define SYSG_BOOK_ATLAS "SYSG600" /* BOOK_SEL 图集；chip 矩形表 0x460350 见 book_rects */
/* 原版几何：800x600，消息窗口 y=390..600，文本 x=210（EV 背景 150）、
   y=456，字号 18、行高 20、每行 21 全角。 */
#define MAX_PAKS 32
#define MAX_SCRIPTS 320
#define MAX_CHIPS 64
#define WIN_Y 390
#define WIN_H 210
#define TEXT_X 210
#define TEXT_X_EV 150
#define TEXT_Y 456
#define TEXT_Y2 496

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
    int has;
    int dst_x, dst_y;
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
    int has_overlay;
    int overlay_x, overlay_y;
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
    int waiting_msg;
    int waiting_choice;
    int waiting_menu;
    int menu_visible; /* chip 已初绘且未被点选/BG 覆盖 */
    int waiting_book;
    int waiting_title;
    int book_chips;
    int waiting_pause;
    int32_t wait_ms;          /* WAIT_ALT 相对等待剩余 */
    int wait_click_skip;
    int64_t elapsed_ms;       /* 引擎时钟 */
    int64_t timer_base_ms;    /* TIMER_RST 基准 */
    int64_t wait_until_ms;    /* WAIT 绝对等待终点，-1 无 */
    int effect_type;          /* -1 无特效 */
    int effect_progress;      /* 0..256 */
    int effect_step;
    int effect_accum_ms;
    char onkey_label[64];
    int onkey_active;
    int waiting_se;
    int done;
    int frame_dirty;          /* 画面状态变化才重合成，静止帧零成本 */
    uint32_t frame_gen;       /* 每合成一帧 +1，壳层据此跳过贴屏 */
    ogs2_image win_img;       /* SYSG001 窗口框图缓存（旧版每帧解码） */
    int win_state;            /* 0 未查 1 有图 2 无图 */
    size_t last_shown;        /* 文字逐字进度，变化才脏 */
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
    ogs2_image_free(&eng->bg);
    ogs2_image_free(&eng->chara);
    ogs2_image_free(&eng->overlay);
    ogs2_image_free(&eng->mask);
    ogs2_image_free(&eng->menu_atlas);
    ogs2_image_free(&eng->win_img);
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
    ogs2_audio_set_master_volume(eng->audio, eng->settings.volume);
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
    if (find_entry(eng, OGS2_PAK_GRP, buf, &entry) != OGS2_OK)
        return 0;
    memset(&img, 0, sizeof(img));
    if (ogs2_grp_decode(entry.data, entry.size, &img) != OGS2_OK)
        return 0;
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
    if (ev->arg_count > 0 && ev->args[0] > 0 && ev->args[0] <= 10000)
        return ev->args[0];
    return 500;
}

/* EFFECT 步长：40fps，慢 4/帧、快 8/帧（原版 sub_420690 速度表）。 */
static int effect_step_for(int type)
{
    switch (type) {
    case 11: case 14: case 15: case 19: case 21: case 30: case 31:
    case 69: case 88:
        return 4;
    default:
        return 8;
    }
}

static int effect_is_shake(int type)
{
    return type >= 100 && type <= 105;
}

/* 开始转场：快照当前帧。type=0 或未知类型瞬时完成不阻塞（原版返回 0/4）。 */
static void start_effect(ogs2_engine *eng, int type)
{
    if (type == 0 || type < 0 || type > 106) {
        eng->effect_type = -1;
        return;
    }
    memcpy(eng->prev_fb.px, eng->fb.px,
           (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
    eng->effect_type = type;
    eng->effect_progress = 0;
    eng->effect_step = effect_step_for(type);
    eng->effect_accum_ms = 0;
}

static void handle_stub(ogs2_engine *eng, const ogs2_vm_event *ev)
{
    switch (ev->opcode) {
    case 118: /* BG: name,dstX,dstY,srcX,srcY（矩形固定 800x600） */
        eng->menu_visible = 0; /* 全屏 BG 重绘盖掉旧 chip */
        if (load_image(eng, &eng->bg, ev->text, ev->text_len, eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = ev->arg_count > 1 ? ev->args[1] : 0;
            eng->bg_dst_y = ev->arg_count > 2 ? ev->args[2] : 0;
            eng->bg_src_x = ev->arg_count > 3 ? ev->args[3] : 0;
            eng->bg_src_y = ev->arg_count > 4 ? ev->args[4] : 0;
        }
        break;
    case 119: { /* SPRITE: slot,name,dstX,dstY,srcX,srcY */
        int slot = ev->args[0];
        if (slot >= 0 && slot < 8 &&
            load_image(eng, &eng->sprites[slot].img, ev->text,
                       ev->text_len, NULL)) {
            eng->sprites[slot].has = 1;
            eng->sprites[slot].dst_x = ev->arg_count > 2 ? ev->args[2] : 0;
            eng->sprites[slot].dst_y = ev->arg_count > 3 ? ev->args[3] : 0;
        }
        break;
    }
    case 120: /* MASK: name，slot5 8bpp 掩膜源，不绘制 */
        if (load_image(eng, &eng->mask, ev->text, ev->text_len, NULL))
            eng->has_mask = 1;
        break;
    case 126: /* EFFECT: type,flag,opt2,opt3，阻塞到转场完成 */
        start_effect(eng, ev->args[0]);
        break;
    case 128: /* BG_FADE: name,type,flag,x,y，slot3 覆盖图+转场 */
        if (load_image(eng, &eng->overlay, ev->text, ev->text_len, NULL)) {
            eng->has_overlay = 1;
            eng->overlay_x = ev->arg_count > 3 ? ev->args[3] : 0;
            eng->overlay_y = ev->arg_count > 4 ? ev->args[4] : 0;
        }
        start_effect(eng, ev->arg_count > 1 ? ev->args[1] : 19);
        break;
    case 129: /* EFFECT2: 清 slot3，转场回 BG */
        eng->has_overlay = 0;
        ogs2_image_free(&eng->overlay);
        start_effect(eng, ev->args[0]);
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
            eng->chara_visible =
                ev->arg_count > 1 ? ev->args[1] != 0 : 1;
        }
        break;
    }
    case 132: /* WIN_HIDE: 撤脸图，不隐藏对话框 */
        eng->has_chara = 0;
        eng->chara_name[0] = '\0';
        ogs2_image_free(&eng->chara);
        break;
    case 151: /* WIN_CLR: 清文本层，不关窗口 */
        ogs2_textbox_clear(&eng->box);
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
        eng->menu_flags = ev->args[0];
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
        start_effect(eng, ev->args[0]);
        eng->menu_visible = 1;
        eng->waiting_menu = 1;
        break;
    case 208: /* TITLE_A 读档画面（硬编码系统画面，先出主图+点按退出） */
        eng->menu_visible = 0;
        if (load_image(eng, &eng->bg, (const uint8_t *)SYSG_TITLE_A, 7,
                       eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
        }
        eng->waiting_title = 1;
        break;
    case 210: /* TITLE_B 设置画面（同上，SYSG300） */
        eng->menu_visible = 0;
        if (load_image(eng, &eng->bg, (const uint8_t *)SYSG_TITLE_B, 7,
                       eng->bg_name)) {
            eng->has_bg = 1;
            eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
        }
        eng->waiting_title = 1;
        break;
    case 212: { /* BOOK_SEL: V[52]=0 六书，!=0 一书；结果写 V[51] */
        int32_t mode = 0;
        eng->menu_visible = 0;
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
        eng->waiting_book = 1;
        break;
    }
    default:
        break; /* ANIM/THUMB/MOVIE 等先打桩 */
    }
}

void ogs2_engine_update(ogs2_engine *eng, uint32_t dt_ms)
{
    int steps;
    if (!eng || eng->done)
        return;
    eng->elapsed_ms += dt_ms;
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
    if (eng->waiting_choice || eng->waiting_menu || eng->waiting_book ||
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
    eng->waiting_menu = eng->menu_visible = 0;
    eng->waiting_book = eng->waiting_title = 0;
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
            if (eng->effect_type >= 0 || eng->waiting_menu ||
                eng->waiting_book || eng->waiting_title || eng->waiting_se)
                return;
            continue;
        }
        if (st == OGS2_VM_EVENT) {
            if (ev.opcode == 103) { /* MSG */
                ogs2_textbox_set(&eng->box, ev.text, ev.text_len,
                                 eng->settings.encoding);
                eng->waiting_msg = 1;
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

/* BOOK_SEL chip 矩形（exe 静态表 0x460350） */
static const int book_rects[6][4] = {
{295, 45, 206, 138}, {523, 132, 216, 132}, {579, 346, 176, 126},
{330, 406, 133, 140}, {35, 339, 192, 138}, {36, 118, 217, 144}
};

void ogs2_engine_tap(ogs2_engine *eng, int x, int y)
{
if (!eng || eng->done)
return;
eng->frame_dirty = 1;
if (eng->effect_type >= 0 && !eng->waiting_menu) { /* 点按跳过转场 */
eng->effect_type = -1;
eng->effect_progress = 0;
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
ogs2_vm_set_var(eng->vm, 4, 51, i);
eng->waiting_book = 0;
return;
}
}
return;
}
if (eng->waiting_title) {
eng->waiting_title = 0;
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

/* 画一段文本（原版：18px、行高 20、每行 21 全角、名字行瞬显由调用方保证）。
shown 为已显示字符数；返回画到的行数。 */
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
count++;
if (key == '\n') {
cx = 0;
cy++;
continue;
}
if (key == '\r')
continue;
if (key == '#' && pos < len &&
(text[pos] == 'F' || text[pos] == 'B')) {
pos++; /* 控制码不显示 */
continue;
}
if (cx >= 21) {
cx = 0;
cy++;
}
if (cy >= 4)
break; /* 每页 4 行 */
ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
x0 + cx * 18 + 2, y0 + cy * 20 + 2,
16, 16, ogs2_rgb565(32, 32, 32));
ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
x0 + cx * 18, y0 + cy * 20, 16, 16, color);
cx++;
}
return cy + 1;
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
if (eng->has_bg)
ogs2_fb_blit_rect(&eng->fb, &eng->bg, eng->bg_dst_x, eng->bg_dst_y,
eng->bg_src_x, eng->bg_src_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, 0);
for (i = 0; i < 8; i++) {
sprite *s = &eng->sprites[i];
if (s->has) /* SPRITE 开窗：源左上含 dst 偏移 */
ogs2_fb_blit_rect(&eng->fb, &s->img, s->dst_x, s->dst_y,
eng->bg_src_x + s->dst_x,
eng->bg_src_y + s->dst_y,
s->img.width, s->img.height, 1);
}
if (eng->has_overlay)
ogs2_fb_blit_alpha(&eng->fb, &eng->overlay,
eng->overlay_x, eng->overlay_y, 255);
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
if (eng->waiting_book && eng->has_menu_atlas) {
for (i = 0; i < eng->book_chips; i++) {
const int *r = book_rects[i];
ogs2_fb_blit_rect(&eng->fb, &eng->menu_atlas, r[0], r[1],
r[0], r[1], r[2], r[3], 1);
}
}
/* 消息窗口：框图 SYSG001 若在 GRP 包则贴，否则半透明黑底 */
if (eng->waiting_msg || eng->box.text) {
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
if (eng->has_chara && eng->chara_visible) /* 脸图左下对齐贴底 */
ogs2_fb_blit_alpha(&eng->fb, &eng->chara, 0,
OGS2_LOGICAL_H - eng->chara.height, 255);
if (eng->box.visible && eng->box.text) {
int x0 = (eng->bg_name[0] == 'E' && eng->bg_name[1] == 'V') ||
(eng->bg_name[0] == 'e' && eng->bg_name[1] == 'v')
? TEXT_X_EV: TEXT_X;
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
draw_text_run(eng, eng->box.text, eng->box.text_len,
eng->box.shown_chars, x0,
TEXT_Y + (lines? 20: 0), color);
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
} else if (eng->effect_type == 10 || eng->effect_type == 12 ||
eng->effect_type == 14 || eng->effect_type == 16 ||
eng->effect_type == 88 || eng->effect_type == 89) {
/* 淡出：旧画面 alpha 256->0 盖在新画面上 */
ogs2_fb_blend(&eng->fb, &eng->prev_fb, &eng->fb, t);
} else {
/* 淡入/交叉淡化/掩膜（掩膜阈值近似为交叉）：旧->新 */
ogs2_fb_blend(&eng->fb, &eng->prev_fb, &eng->fb, t);
}
}
return &eng->fb;
}

int ogs2_engine_msg_active(const ogs2_engine *eng)
{
return eng->waiting_msg && eng->box.text!= NULL;
}

const uint8_t *ogs2_engine_msg_text(const ogs2_engine *eng, size_t *len)
{
if (len)
*len = eng->box.text_len;
return eng->box.text;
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

int ogs2_engine_menu_active(const ogs2_engine *eng)
{
    return eng->waiting_menu;
}

int ogs2_engine_menu_visible(const ogs2_engine *eng)
{
    return eng ? eng->menu_visible : 0;
}

/* 原版 MSG 颜色（exe 0x4132e1 起 strstr 【俺】）：含【俺】整条青
   0xFF80F0F0，否则暖白 0xFFF0E6E6；名字与正文同色。 */
uint32_t ogs2_engine_msg_color(const ogs2_engine *eng)
{
    static const uint8_t ore[][3] = {
        {0x89, 0xB4, 0}, {0xCE, 0xD2, 0}, {0xE4, 0xBF, 0xA8}
    };
    size_t i;
    if (eng && eng->box.name) {
        for (i = 0; i < 3; i++) {
            size_t n = ore[i][2] ? 3 : 2;
            if (eng->box.name_len == n &&
                memcmp(eng->box.name, ore[i], n) == 0)
                return 0xFF80F0F0u;
        }
    }
    return 0xFFF0E6E6u;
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

/* ---------- 存读档（自定格式，VM 块见 ogs2_vm_save） ----------
   "OGS2ENG1" + settings(enc/speed/scale/volume i32x4)
   + waiting_msg/waiting_choice/wait_ms/done i32x4
   + bg_name/chara_name (len u32+bytes) + msg (len u32+bytes, shown u32, visible u32)
   + vm_len u32 + vm 块 */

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
    ew_bytes(&w, "OGS2ENG1", 8);
    ew_u32(&w, (uint32_t)eng->settings.encoding);
    ew_u32(&w, (uint32_t)eng->settings.text_speed);
    ew_u32(&w, (uint32_t)eng->settings.scale);
    ew_u32(&w, (uint32_t)eng->settings.volume);
    ew_u32(&w, (uint32_t)eng->waiting_msg);
    ew_u32(&w, (uint32_t)eng->waiting_choice);
    ew_u32(&w, (uint32_t)eng->wait_ms);
    ew_u32(&w, (uint32_t)eng->done);
    ew_str(&w, eng->bg_name, strlen(eng->bg_name));
    ew_str(&w, eng->chara_name, strlen(eng->chara_name));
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
    int i;
    ogs2_err err;
    if (!eng || !buf)
        return OGS2_ERR_INVAL;
    r.p = buf;
    r.left = size;
    if (!er_bytes(&r, &magic, 8) || memcmp(magic, "OGS2ENG1", 8) != 0)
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
    if (!er_str(&r, &str, &len) || len >= sizeof(eng->bg_name))
        return OGS2_ERR_FORMAT;
    memcpy(eng->bg_name, str, len);
    eng->bg_name[len] = '\0';
    if (!er_str(&r, &str, &len) || len >= sizeof(eng->chara_name))
        return OGS2_ERR_FORMAT;
    memcpy(eng->chara_name, str, len);
    eng->chara_name[len] = '\0';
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
    if (eng->msg_copy_len > 0) {
        ogs2_textbox_set(&eng->box, eng->msg_copy, eng->msg_copy_len,
                         eng->settings.encoding);
        eng->box.shown_chars = shown <= eng->box.total_chars
                                   ? shown : eng->box.total_chars;
        eng->box.visible = visible != 0;
    } else {
        ogs2_textbox_clear(&eng->box);
    }
    set_status(eng, eng->done ? "ended" : "running");
    eng->frame_dirty = 1;
    return OGS2_OK;
}
