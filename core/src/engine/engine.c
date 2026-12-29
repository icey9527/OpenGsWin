#include "ogs2_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PAKS 32
#define MAX_SCRIPTS 320
#define TEXTBOX_Y 452
#define TEXTBOX_H 132

typedef struct pak_slot {
    ogs2_pak_kind kind;
    ogs2_pak pak;
} pak_slot;

typedef struct script_slot {
    char name[33];
    ogs2_scw scw;
    int loaded;
} script_slot;

struct ogs2_engine {
    pak_slot paks[MAX_PAKS];
    int pak_count;
    script_slot scripts[MAX_SCRIPTS];
    int script_count;
    ogs2_vm *vm;
    ogs2_fb fb;
    ogs2_image bg;
    ogs2_image chara;
    int has_bg;
    int has_chara;
    ogs2_textbox box;
    const ogs2_atlas *atlas;
    ogs2_settings settings;
    ogs2_engine_audio_cb audio_cb;
    void *audio_user;
    int waiting_msg;
    int waiting_choice;
    int waiting_menu;
    int menu_btns[16][4];
    int menu_count;
    int32_t wait_ms;
    int done;
    char status[128];
};

static void set_status(ogs2_engine *eng, const char *s)
{
    snprintf(eng->status, sizeof(eng->status), "%s", s);
}

/* 按类别+名字找条目：CHS 优先，其次同类包后加入优先。 */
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
    if (ogs2_fb_init(&eng->fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK) {
        free(eng);
        return NULL;
    }
    ogs2_settings_default(&eng->settings);
    host.user = eng;
    host.load_script = load_script;
    eng->vm = ogs2_vm_new(&host);
    if (!eng->vm) {
        ogs2_fb_free(&eng->fb);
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
    ogs2_image_free(&eng->bg);
    ogs2_image_free(&eng->chara);
    ogs2_fb_free(&eng->fb);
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

void ogs2_engine_set_audio_cb(ogs2_engine *eng, ogs2_engine_audio_cb cb,
                              void *user)
{
    eng->audio_cb = cb;
    eng->audio_user = user;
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
    return eng && eng->waiting_menu ? (uint32_t)eng->menu_count : 0;
}

void ogs2_engine_menu_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h)
{
    if (!eng || index >= (uint32_t)eng->menu_count) {
        *x = *y = *w = *h = 0;
        return;
    }
    *x = eng->menu_btns[index][0];
    *y = eng->menu_btns[index][1];
    *w = eng->menu_btns[index][2];
    *h = eng->menu_btns[index][3];
}

ogs2_err ogs2_engine_start(ogs2_engine *eng)
{
    static const char *names[] = { "MAINLOOP", "START", "TITLE", "MAIN" };
    size_t i;
    int p;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (ogs2_vm_start(eng->vm, names[i]) == OGS2_OK) {
            set_status(eng, "running");
            return OGS2_OK;
        }
    }
    /* 退化：SCR 包首个条目 */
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

static void set_image(ogs2_engine *eng, ogs2_image *dst, int *has,
                      const uint8_t *name, size_t name_len)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_image img;
    if (!name || name_len >= sizeof(buf))
        return;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (strcmp(buf, "BLACK") == 0 || strcmp(buf, "black") == 0) {
        ogs2_image_free(dst);
        *has = 0;
        return;
    }
    if (find_entry(eng, OGS2_PAK_GRP, buf, &entry) != OGS2_OK)
        return; /* 资源缺失保留旧画面，不崩 */
    memset(&img, 0, sizeof(img));
    if (ogs2_grp_decode(entry.data, entry.size, &img) != OGS2_OK)
        return;
    ogs2_image_free(dst);
    *dst = img;
    *has = 1;
}

static void play_audio(ogs2_engine *eng, int kind, const uint8_t *name,
                       size_t name_len, int stop)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_pak_kind pk = kind == 0 ? OGS2_PAK_BGM
                       : kind == 1 ? OGS2_PAK_SE : OGS2_PAK_VOICE;
    if (!eng->audio_cb)
        return;
    if (!name || name_len >= sizeof(buf)) {
        eng->audio_cb(eng->audio_user, kind, "", NULL, 0, stop);
        return;
    }
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (!stop && find_entry(eng, pk, buf, &entry) == OGS2_OK)
        eng->audio_cb(eng->audio_user, kind, buf, entry.data, entry.size, 0);
    else
        eng->audio_cb(eng->audio_user, kind, buf, NULL, 0, stop);
}

static void handle_stub(ogs2_engine *eng, const ogs2_vm_event *ev)
{
    switch (ev->opcode) {
    case 118: /* BG */
    case 128: /* BG_FADE：先瞬切，淡入淡出后补 */
    case 175: /* MENU_BG */
        set_image(eng, &eng->bg, &eng->has_bg, ev->text, ev->text_len);
        break;
    case 131: /* CHARA */
        set_image(eng, &eng->chara, &eng->has_chara, ev->text, ev->text_len);
        break;
    case 132: /* WIN_HIDE */
        eng->box.visible = 0;
        break;
    case 151: /* WIN_CLR */
        ogs2_textbox_clear(&eng->box);
        break;
    case 157: /* BGM_PLAY */
        play_audio(eng, 0, ev->text, ev->text_len, 0);
        break;
    case 156: /* BGM_STOP */
    case 169: /* BGM_FADE */
        play_audio(eng, 0, NULL, 0, 1);
        break;
    case 160: /* SE_PLAY */
        play_audio(eng, 1, ev->text, ev->text_len, 0);
        break;
    case 158: /* SE_STOP */
    case 171: /* SE_FADE */
        play_audio(eng, 1, NULL, 0, 1);
        break;
    case 172: /* MENU_INIT */
        eng->menu_count = 0;
        eng->waiting_menu = 0;
        break;
    case 177: /* MENU_BTN：args = 类型,x,y,w,h,图源x,图源y,... */
        if (eng->menu_count < 16 && ev->arg_count >= 5) {
            int *b = eng->menu_btns[eng->menu_count++];
            b[0] = ev->args[1]; b[1] = ev->args[2];
            b[2] = ev->args[3]; b[3] = ev->args[4];
        }
        break;
    case 174: /* MENU_RUN：暂停等待选择，点按/按键选按钮后继续 */
        if (eng->menu_count > 0)
            eng->waiting_menu = 1;
        break;
    default:
        break; /* EFFECT/SPRITE/ANIM/THUMB/MOVIE 等先打桩 */
    }
}

void ogs2_engine_update(ogs2_engine *eng, uint32_t dt_ms)
{
    int steps;
    if (!eng || eng->done)
        return;
    if (eng->waiting_msg) {
        ogs2_textbox_update(&eng->box, dt_ms, eng->settings.text_speed);
        return;
    }
    if (eng->waiting_choice || eng->waiting_menu)
        return;
    if (eng->wait_ms > 0) {
        eng->wait_ms -= (int32_t)dt_ms;
        if (eng->wait_ms > 0)
            return;
        eng->wait_ms = 0;
    }
    for (steps = 0; steps < 100000; steps++) {
        ogs2_vm_event ev;
        ogs2_vm_status st = ogs2_vm_step(eng->vm, &ev);
        if (st == OGS2_VM_OK)
            continue;
        if (st == OGS2_VM_STUB) {
            handle_stub(eng, &ev);
            if (eng->waiting_menu)
                return;
            continue;
        }
        if (st == OGS2_VM_EVENT) {
            if (ev.opcode == 103) { /* MSG */
                ogs2_textbox_set(&eng->box, ev.text, ev.text_len,
                                 eng->settings.encoding);
                eng->waiting_msg = 1;
                if (ev.aux)
                    play_audio(eng, 2, ev.aux, ev.aux_len, 0);
                ogs2_textbox_update(&eng->box, 0, eng->settings.text_speed);
                return;
            }
            if (ev.opcode == 78 || ev.opcode == 88) { /* WAIT */
                eng->wait_ms = ev.arg > 0 ? ev.arg : 0;
                return;
            }
            if (ev.opcode == 89) { /* PAUSE 等点按 */
                eng->waiting_msg = 1;
                return;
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

void ogs2_engine_tap(ogs2_engine *eng, int x, int y)
{
    if (!eng || eng->done)
        return;
    if (eng->waiting_menu) {
        int i;
        for (i = 0; i < eng->menu_count; i++) {
            int *b = eng->menu_btns[i];
            if (x >= b[0] && x < b[0] + b[2] && y >= b[1] &&
                y < b[1] + b[3]) {
                eng->waiting_menu = 0;
                return;
            }
        }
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
    eng->wait_ms = 0; /* 点按跳过等待 */
}

const ogs2_fb *ogs2_engine_frame(ogs2_engine *eng)
{
    ogs2_fb_clear(&eng->fb, 0);
    if (eng->has_bg)
        ogs2_fb_blit(&eng->fb, &eng->bg, 0, 0);
    if (eng->has_chara) {
        int x = (OGS2_LOGICAL_W - eng->chara.width) / 2;
        int y = OGS2_LOGICAL_H - eng->chara.height;
        ogs2_fb_blit_alpha(&eng->fb, &eng->chara, x, y, 255);
    }
    if (eng->box.visible && eng->box.text)
        ogs2_textbox_draw(&eng->fb, &eng->box, eng->atlas,
                          16, TEXTBOX_Y, OGS2_LOGICAL_W - 32, TEXTBOX_H);
    if (eng->waiting_choice) {
        uint32_t i, count = ogs2_engine_choice_count(eng);
        for (i = 0; i < count; i++) {
            int rx, ry, rw, rh;
            const uint8_t *text;
            size_t len;
            ogs2_engine_choice_rect(eng, i, &rx, &ry, &rw, &rh);
            ogs2_fb_fill_rect(&eng->fb, rx, ry, rw, rh,
                              ogs2_rgb565(20, 20, 60));
            if (ogs2_engine_choice_text(eng, i, &text, &len) == OGS2_OK) {
                ogs2_textbox tmp;
                memset(&tmp, 0, sizeof(tmp));
                ogs2_textbox_set(&tmp, text, len, eng->settings.encoding);
                tmp.shown_chars = tmp.total_chars;
                ogs2_textbox_draw(&eng->fb, &tmp, eng->atlas,
                                  rx, ry, rw, rh);
            }
        }
    }
    return &eng->fb;
}

int ogs2_engine_msg_active(const ogs2_engine *eng)
{
    return eng->waiting_msg && eng->box.text != NULL;
}

const uint8_t *ogs2_engine_msg_text(const ogs2_engine *eng, size_t *len)
{
    if (len)
        *len = eng->box.text_len;
    return eng->box.text;
}

size_t ogs2_engine_msg_shown(const ogs2_engine *eng)
{
    return eng->box.shown_chars;
}

uint32_t ogs2_engine_choice_count(const ogs2_engine *eng)
{
    return eng->waiting_choice ? ogs2_vm_choice_count(eng->vm) : 0;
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
