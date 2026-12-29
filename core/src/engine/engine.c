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
    ogs2_audio *audio;
    ogs2_engine_file_cb file_cb;
    void *file_user;
    char bg_name[64];
    char chara_name[64];
    uint8_t *msg_copy;      /* 读档恢复的对话框文本自有副本 */
    size_t msg_copy_len;
    int waiting_msg;
    int waiting_choice;
    int waiting_se;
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
    eng->audio = ogs2_audio_new();
    if (!eng->vm || !eng->audio) {
        ogs2_vm_free(eng->vm);
        ogs2_audio_free(eng->audio);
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
    ogs2_audio_free(eng->audio);
    free(eng->msg_copy);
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

ogs2_err ogs2_engine_start(ogs2_engine *eng)
{
    ogs2_audio_stop_all(eng->audio);
    static const char *names[] = { "TITLE", "MAINLOOP", "START", "MAIN" };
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
                      char *name_store, const uint8_t *name, size_t name_len)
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
        name_store[0] = '\0';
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
    snprintf(name_store, 64, "%s", buf);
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

static void handle_stub(ogs2_engine *eng, const ogs2_vm_event *ev)
{
    switch (ev->opcode) {
    case 118: /* BG */
    case 128: /* BG_FADE：先瞬切，淡入淡出后补 */
    case 175: /* MENU_BG */
        set_image(eng, &eng->bg, &eng->has_bg, eng->bg_name, ev->text, ev->text_len);
        break;
    case 131: /* CHARA */
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name, ev->text, ev->text_len);
        break;
    case 132: /* WIN_HIDE */
        eng->box.visible = 0;
        break;
    case 151: /* WIN_CLR */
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
    default:
        break; /* EFFECT/SPRITE/MENU/ANIM/THUMB/MOVIE 等先打桩 */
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
    if (eng->waiting_choice)
        return;
    if (eng->waiting_se) {
        if (ogs2_audio_playing(eng->audio, OGS2_AUDIO_SE))
            return;
        eng->waiting_se = 0;
    }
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
            if (eng->waiting_se)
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
            if (ev.opcode == 78 || ev.opcode == 88) { /* WAIT */
                eng->wait_ms = ev.arg > 0 ? ev.arg : 0;
                return;
            }
            if (ev.opcode == 87) { /* TITLE_RET：回标题停声 */
                ogs2_audio_stop_all(eng->audio);
                continue;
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
    eng->waiting_se = 0;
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
    if (w->buf && w->pos + len <= w->cap)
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
    if (eng->chara_name[0])
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name,
                  (const uint8_t *)eng->chara_name, strlen(eng->chara_name));
    else {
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
    return OGS2_OK;
}
