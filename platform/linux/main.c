/* OpenGsWin Linux / PortMaster 壳：SDL2 软件渲染。
   输入：手柄/键盘为主（A 确认、B 取消、方向键选择、Start 菜单），
   鼠标/触摸点按保留。资源：exe 同目录 game/ 优先，
   ~/.local/share/opengswin/game/ 其次；chs.pak 覆盖由核心保证。 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <SDL.h>

#include "ogs2_engine.h"
#include "font_ascii.h"

#define MAX_PAKS 64

typedef struct {
    uint8_t *data;
    size_t size;
} blob;

typedef struct {
    ogs2_engine *eng;
    ogs2_atlas atlas;
    blob paks[MAX_PAKS];
    int pak_count;
    int have_scr;
    char status[256];
    int menu_open;
    int menu_sel;
    int choice_sel;
    uint16_t *fb_copy; /* 叠加菜单/高亮后的帧 */
    uint16_t *fb_prev; /* 上一帧，用于只在变化时重绘 */
    int force_draw;
    uint32_t last_gen; /* 帧代次未变且无叠加变化时跳过复制/比较/贴屏 */
    int last_sel;
    int last_menu_open;
    char save_dir[PATH_MAX];
    uint8_t *load_buf;
} shell;

/* SDL 音频回调：从引擎混音器拉 44100Hz 16-bit 立体声 PCM。 */
static void audio_cb(void *user, Uint8 *stream, int len)
{
    shell *sh = (shell *)user;
    if (sh->eng)
        ogs2_audio_render(ogs2_engine_audio(sh->eng), (int16_t *)stream,
                          (size_t)len / (2 * sizeof(int16_t)));
    else
        memset(stream, 0, (size_t)len);
}

static ogs2_pak_kind kind_for_name(const char *name)
{
    char base[64];
    size_t i, n = strlen(name);
    if (n >= sizeof(base))
        n = sizeof(base) - 1;
    for (i = 0; i < n; i++)
        base[i] = (char)toupper((unsigned char)name[i]);
    base[n] = '\0';
    if (n > 4 && strcmp(base + n - 4, ".PAK") == 0)
        base[n - 4] = '\0';
    if (strcmp(base, "SCR") == 0) return OGS2_PAK_SCR;
    if (strcmp(base, "GRP") == 0) return OGS2_PAK_GRP;
    if (strcmp(base, "BGM") == 0) return OGS2_PAK_BGM;
    if (strcmp(base, "SE") == 0) return OGS2_PAK_SE;
    if (strcmp(base, "VOICE") == 0) return OGS2_PAK_VOICE;
    if (strcmp(base, "CHS") == 0) return OGS2_PAK_CHS;
    return OGS2_PAK_OTHER;
}

static uint8_t *read_file(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    long sz;
    uint8_t *buf;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (uint8_t *)malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

/* 存档槽文件：原版名 save_dir/data%02d.sav（槽 0..199，快存 102）；
   旧自定名 slotN.sav（N=槽+1）迁移读取：info/load 先找 data%02d
   再找旧名，写入一律原版名。章节/日期读存档结构体（不用 mtime）。 */
static void save_path(shell *sh, int slot, char *path, size_t cap)
{
    snprintf(path, cap, "%s/data%02d.sav", sh->save_dir, slot);
}
static void save_path_legacy(shell *sh, int slot, char *path, size_t cap)
{
    snprintf(path, cap, "%s/slot%d.sav", sh->save_dir, slot + 1);
}

static int save_info_cb(void *user, int slot, ogs2_save_info *info)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    struct stat st;
    size_t size = 0;
    uint8_t *buf;
    if (!info || slot < 0 || slot >= 200)
        return 0;
    memset(info, 0, sizeof(*info));
    info->chapter = -1;
    save_path(sh, slot, path, sizeof(path));
    if (stat(path, &st) != 0) {
        save_path_legacy(sh, slot, path, sizeof(path));
        if (stat(path, &st) != 0)
            return 1;
    }
    info->exists = 1;
    buf = read_file(path, &size);
    if (buf) {
        ogs2_engine_save_info_parse(buf, size, info);
        free(buf);
    }
    return 1;
}

static int save_load_cb(void *user, int slot,
                        const uint8_t **data, size_t *size)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    if (slot < 0 || slot >= 200 || !data || !size)
        return 0;
    free(sh->load_buf);
    save_path(sh, slot, path, sizeof(path));
    sh->load_buf = read_file(path, size);
    if (!sh->load_buf) {
        save_path_legacy(sh, slot, path, sizeof(path));
        sh->load_buf = read_file(path, size);
    }
    if (!sh->load_buf || *size == 0)
        return 0;
    *data = sh->load_buf;
    return 1;
}

static void system_load(shell *sh)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *data;
    snprintf(path, sizeof(path), "%s/System.sav", sh->save_dir);
    data = read_file(path, &size);
    if (data) {
        ogs2_engine_system_load(sh->eng, data, size);
        free(data);
    }
}

static void system_save(shell *sh)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *buf;
    FILE *f;
    ogs2_engine_msrf_flush(sh->eng);
    if (ogs2_engine_system_save(sh->eng, NULL, 0, &size) != OGS2_OK)
        return;
    buf = (uint8_t *)malloc(size);
    if (!buf)
        return;
    if (ogs2_engine_system_save(sh->eng, buf, size, &size) == OGS2_OK) {
        mkdir(sh->save_dir, 0777);
        snprintf(path, sizeof(path), "%s/System.sav", sh->save_dir);
        f = fopen(path, "wb");
        if (f) {
            fwrite(buf, 1, size, f);
            fclose(f);
        }
    }
    free(buf);
}

static int save_write_cb(void *user, int slot,
                         const uint8_t *data, size_t size)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    FILE *f;
    if (slot < 0 || slot >= 200)
        return 0;
    mkdir(sh->save_dir, 0777);
    save_path(sh, slot, path, sizeof(path));
    f = fopen(path, "wb");
    if (!f)
        return 0;
    if (fwrite(data, 1, size, f) != size) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static int system_write_cb(void *user, const uint8_t *data, size_t size)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    FILE *f;
    mkdir(sh->save_dir, 0777);
    snprintf(path, sizeof(path), "%s/System.sav", sh->save_dir);
    f = fopen(path, "wb");
    if (!f)
        return 0;
    if (fwrite(data, 1, size, f) != size) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

/* 已读分表 MSRF.DAT（原版 SAVE/MSRF.DAT） */
static int msrf_load_cb(void *user, const uint8_t **data, size_t *size)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/SAVE/MSRF.DAT", sh->save_dir);
    free(sh->load_buf);
    sh->load_buf = read_file(path, size);
    if (!sh->load_buf || *size == 0)
        return 0;
    *data = sh->load_buf;
    return 1;
}

static int msrf_write_cb(void *user, const uint8_t *data, size_t size)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    FILE *f;
    mkdir(sh->save_dir, 0777);
    snprintf(path, sizeof(path), "%s/SAVE", sh->save_dir);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%s/SAVE/MSRF.DAT", sh->save_dir);
    f = fopen(path, "wb");
    if (!f)
        return 0;
    if (fwrite(data, 1, size, f) != size) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static void load_dir(shell *sh, const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        uint8_t *data;
        size_t size = 0;
        ogs2_pak_kind kind;
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        data = read_file(path, &size);
        if (!data)
            continue;
        if (strcmp(e->d_name, "font.atlas") == 0) {
            if (sh->atlas.data ||
                ogs2_atlas_load(data, size, &sh->atlas) != OGS2_OK)
                free(data);
            continue; /* atlas 持有 data，退出时释放 */
        }
        if (size < 0x1C || (memcmp(data, "GswSys PACK 2.0", 15) != 0 &&
            memcmp(data, "OGS2 PACK 1.0", 13) != 0) ||
            sh->pak_count >= MAX_PAKS) {
            free(data);
            continue; /* 只认 PAK，散文件/存档跳过 */
        }
        kind = kind_for_name(e->d_name);
        if (ogs2_engine_add_pak(sh->eng, kind, data, size) != OGS2_OK) {
            free(data);
            continue;
        }
        sh->paks[sh->pak_count].data = data;
        sh->paks[sh->pak_count].size = size;
        sh->pak_count++;
        if (kind == OGS2_PAK_SCR || kind == OGS2_PAK_CHS)
            sh->have_scr = 1;
        fprintf(stderr, "pak %s kind=%d size=%lu\n", path, (int)kind,
                (unsigned long)size);
    }
    closedir(d);
}

static void exe_dir(char *out, size_t cap)
{
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    char *slash;
    if (n < 0) {
        snprintf(out, cap, ".");
        return;
    }
    out[n] = '\0';
    slash = strrchr(out, '/');
    if (slash && slash != out)
        *slash = '\0';
    else if (slash)
        slash[1] = '\0';
}

/* ---- ASCII 文字叠加（菜单/提示） ---- */
static void draw_text(uint16_t *fb, int x, int y, const char *s,
                      uint16_t color, int scale)
{
    int cx = x;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        int gx, gy;
        if (c == '\n') {
            cx = x;
            y += (OGS_FONT_H + 2) * scale;
            continue;
        }
        if (c < 32 || c > 126)
            c = '?';
        for (gy = 0; gy < OGS_FONT_H; gy++) {
            unsigned char bits = ogs_font_ascii[c - 32][gy];
            for (gx = 0; gx < OGS_FONT_W; gx++) {
                int sx, sy;
                if (!(bits & (0x80 >> gx)))
                    continue;
                for (sy = 0; sy < scale; sy++)
                    for (sx = 0; sx < scale; sx++) {
                        int px = cx + gx * scale + sx;
                        int py = y + gy * scale + sy;
                        if (px >= 0 && px < OGS2_LOGICAL_W && py >= 0 &&
                            py < OGS2_LOGICAL_H)
                            fb[py * OGS2_LOGICAL_W + px] = color;
                    }
            }
        }
        cx += (OGS_FONT_W + 1) * scale;
    }
}

static void fill_rect(uint16_t *fb, int x, int y, int w, int h,
                      uint16_t color)
{
    int xx, yy;
    for (yy = y; yy < y + h; yy++) {
        if (yy < 0 || yy >= OGS2_LOGICAL_H)
            continue;
        for (xx = x; xx < x + w; xx++)
            if (xx >= 0 && xx < OGS2_LOGICAL_W)
                fb[yy * OGS2_LOGICAL_W + xx] = color;
    }
}

static const char *enc_name(ogs2_text_encoding enc)
{
    return enc == OGS2_ENCODING_CP936 ? "CP936"
           : enc == OGS2_ENCODING_UTF8 ? "UTF-8" : "CP932";
}

#define MENU_ITEMS 5
static void draw_menu(shell *sh, uint16_t *fb)
{
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    char line[96];
    int i, x = 240, y = 170, w = 320, h = 240;
    fill_rect(fb, x, y, w, h, ogs2_rgb565(16, 16, 48));
    fill_rect(fb, x, y, w, 2, ogs2_rgb565(255, 255, 255));
    fill_rect(fb, x, y + h - 2, w, 2, ogs2_rgb565(255, 255, 255));
    draw_text(fb, x + 16, y + 12, "OpenGsWin MENU", ogs2_rgb565(255, 255, 0), 2);
    for (i = 0; i < MENU_ITEMS; i++) {
        int ly = y + 52 + i * 34;
        uint16_t col = i == sh->menu_sel ? ogs2_rgb565(255, 255, 0)
                                         : ogs2_rgb565(255, 255, 255);
        switch (i) {
        case 0: snprintf(line, sizeof(line), "Encoding: %s", enc_name(st->encoding)); break;
        case 1: snprintf(line, sizeof(line), "Text speed: %d ms", st->text_speed_level * 20); break;
        case 2: snprintf(line, sizeof(line), "Scale: %s",
                         st->scale == OGS2_SCALE_FIT ? "Fit" : "Integer"); break;
        case 3: snprintf(line, sizeof(line), "Volume: %d", st->volume); break;
        default: snprintf(line, sizeof(line), "Quit"); break;
        }
        if (i == sh->menu_sel)
            draw_text(fb, x + 16, ly, ">", col, 2);
        draw_text(fb, x + 40, ly, line, col, 2);
    }
    draw_text(fb, x + 16, y + h - 26, "Up/Down select  Left/Right change",
              ogs2_rgb565(180, 180, 180), 1);
}

/* 菜单调整：dir=-1/+1；返回 1 表示退出游戏 */
static int menu_adjust(shell *sh, int dir)
{
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    switch (sh->menu_sel) {
    case 0:
        st->encoding = (ogs2_text_encoding)((st->encoding + dir + 3) % 3);
        break;
    case 1: /* 文字速度档位 0/20/40/60ms，与组B tick 表一致 */
        st->text_speed_level += dir;
        if (st->text_speed_level < 0) st->text_speed_level = 0;
        if (st->text_speed_level > 3) st->text_speed_level = 3;
        break;
    case 2:
        st->scale = st->scale == OGS2_SCALE_FIT ? OGS2_SCALE_INTEGER
                                                : OGS2_SCALE_FIT;
        break;
    case 3:
        st->volume += dir * 10;
        if (st->volume < 0) st->volume = 0;
        if (st->volume > 100) st->volume = 100;
        ogs2_engine_apply_volume(sh->eng);
        break;
    default:
        if (dir != 0)
            return 1;
        break;
    }
    sh->force_draw = 1;
    return 0;
}

/* 确认键：菜单开则调整/退出；有选择肢则选当前项；否则点按推进 */
static int action_confirm(shell *sh)
{
    uint32_t n = ogs2_engine_choice_count(sh->eng);
    uint32_t mn = ogs2_engine_menu_count(sh->eng);
    if (sh->menu_open)
        return menu_adjust(sh, 1);
    if (ogs2_engine_book_active(sh->eng)) {
        int x, y, w, h, sel = sh->choice_sel;
        if (sel < 0 || sel >= 6)
            sel = 0;
        ogs2_engine_book_rect(sh->eng, (uint32_t)sel, &x, &y, &w, &h);
        ogs2_engine_tap(sh->eng, x + w / 2, y + h / 2);
        sh->choice_sel = 0;
    } else if (ogs2_engine_title_active(sh->eng) == 1) {
        ogs2_engine_tap(sh->eng, 200, 165); /* 槽0/确认框由核心处理 */
    } else if (ogs2_engine_title_active(sh->eng) == 2) {
        ogs2_engine_tap(sh->eng, 682, 556); /* 返回/确认 */
    } else if (mn > 0) {
        int x, y, w, h;
        if (sh->choice_sel < 0 || sh->choice_sel >= (int)mn)
            sh->choice_sel = 0;
        ogs2_engine_menu_rect(sh->eng, (uint32_t)sh->choice_sel,
                              &x, &y, &w, &h);
        ogs2_engine_tap(sh->eng, x + w / 2, y + h / 2);
        sh->choice_sel = 0;
    } else if (n > 0) {
        ogs2_engine_choice_confirm(sh->eng); /* 确认只选 hover */
    } else {
        ogs2_engine_tap(sh->eng, OGS2_LOGICAL_W / 2, OGS2_LOGICAL_H - 40);
    }
    sh->force_draw = 1;
    return 0;
}

/* 取消键：系统画面返回，其余退出（返回 1）。 */
static int action_cancel(shell *sh)
{
    if (sh->menu_open) {
        sh->menu_open = 0;
        sh->force_draw = 1;
        return 0;
    }
    if (ogs2_engine_title_active(sh->eng) == 1) {
        ogs2_engine_tap(sh->eng, 660, 515);
        sh->force_draw = 1;
        return 0;
    }
    if (ogs2_engine_title_active(sh->eng) == 2) {
        ogs2_engine_tap(sh->eng, 682, 556);
        sh->force_draw = 1;
        return 0;
    }
    ogs2_engine_cancel(sh->eng, 400, 300); /* Esc/右键/B: 隐藏窗口/返回 */
    sh->force_draw = 1;
    return 0;
}

static void action_move(shell *sh, int dir)
{
    uint32_t n = ogs2_engine_choice_count(sh->eng);
    uint32_t mn = ogs2_engine_menu_count(sh->eng);
    if (sh->menu_open) {
        sh->menu_sel = (sh->menu_sel + dir + MENU_ITEMS) % MENU_ITEMS;
    } else if (ogs2_engine_sysg400_active(sh->eng)) {
        ogs2_engine_sysg400_move(sh->eng, dir);
    } else if (ogs2_engine_book_active(sh->eng)) {
        int x, y, w, h;
        sh->choice_sel = (sh->choice_sel + dir + 6) % 6;
        ogs2_engine_book_rect(sh->eng, (uint32_t)sh->choice_sel,
                              &x, &y, &w, &h);
        ogs2_engine_hover(sh->eng, x + w / 2, y + h / 2);
    } else if (mn > 0) {
        sh->choice_sel = (sh->choice_sel + dir + (int)mn) % (int)mn;
        {
            int x, y, w, h;
            ogs2_engine_menu_rect(sh->eng, (uint32_t)sh->choice_sel,
                                  &x, &y, &w, &h);
            ogs2_engine_hover(sh->eng, x + w / 2, y + h / 2);
        }
    } else if (n > 0) {
        ogs2_engine_choice_move(sh->eng, dir);
        sh->choice_sel = ogs2_engine_choice_hover(sh->eng);
    }
    sh->force_draw = 1;
}

int main(int argc, char **argv)
{
    shell sh;
    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture *tex = NULL;
    SDL_GameController *pad = NULL;
    char dir[PATH_MAX - 64], path[PATH_MAX];
    const char *game_dir_arg = NULL;
    long max_frames = -1;
    int i, running = 1, started;
    Uint32 last;

    memset(&sh, 0, sizeof(sh));
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc)
            game_dir_arg = argv[++i];
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atol(argv[++i]);
    }

    sh.eng = ogs2_engine_new();
    if (!sh.eng)
        return 1;
    /* 默认等比例铺满屏幕（保持宽高比、黑边最小），整数倍在菜单里选 */
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;

    /* 低优先先加：~/.local/share/opengswin/game/，exe 同目录 game/ 后加覆盖 */
    {
        const char *home = getenv("HOME");
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && xdg[0]) {
            snprintf(path, sizeof(path), "%s/opengswin/game", xdg);
            load_dir(&sh, path);
        } else if (home) {
            snprintf(path, sizeof(path), "%s/.local/share/opengswin/game",
                     home);
            load_dir(&sh, path);
        }
    }
    exe_dir(dir, sizeof(dir));
    snprintf(sh.save_dir, sizeof(sh.save_dir), "%s/saves", dir);
    ogs2_engine_set_save_cb(sh.eng, save_info_cb, save_load_cb, &sh);
    ogs2_engine_set_save_write_cb(sh.eng, save_write_cb);
    ogs2_engine_set_system_write_cb(sh.eng, system_write_cb);
    ogs2_engine_set_msrf_cb(sh.eng, msrf_load_cb, msrf_write_cb, &sh);
    snprintf(path, sizeof(path), "%s/game", dir);
    load_dir(&sh, path);
    if (game_dir_arg)
        load_dir(&sh, game_dir_arg);
    if (sh.atlas.data)
        ogs2_engine_set_atlas(sh.eng, &sh.atlas);
    system_load(&sh);

    /* 入口 TITLE（logo+主菜单），找不到再退回默认入口 */
    started = ogs2_engine_start_script(sh.eng, "TITLE") == OGS2_OK ||
              ogs2_engine_start(sh.eng) == OGS2_OK;
    if (!started) {
        snprintf(sh.status, sizeof(sh.status),
                 "No game data found.\n\n"
                 "Copy the original pak files\n"
                 "(SCR / GRP / BGM / SE / VOICE,\n"
                 "chs.pak optional) into:\n\n"
                 "  OpenGsWin/game/\n\n"
                 "then restart.\n\n"
                 "A: retry is not needed - just restart.\n"
                 "Start: menu    B: quit");
        fprintf(stderr, "engine start failed: %s\n",
                ogs2_engine_status(sh.eng));
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    {
        SDL_AudioSpec want, have;
        SDL_AudioDeviceID dev;
        memset(&want, 0, sizeof(want));
        want.freq = OGS2_AUDIO_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        want.callback = audio_cb;
        want.userdata = &sh;
        dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (dev > 0) {
            ogs2_engine_apply_volume(sh.eng);
            SDL_PauseAudioDevice(dev, 0);
        } else {
            fprintf(stderr, "SDL_OpenAudioDevice: %s (no sound)\n",
                    SDL_GetError());
        }
    }
    SDL_ShowCursor(SDL_DISABLE);
    win = SDL_CreateWindow("OpenGsWin", SDL_WINDOWPOS_CENTERED,
                           SDL_WINDOWPOS_CENTERED, OGS2_LOGICAL_W,
                           OGS2_LOGICAL_H,
                           SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_SHOWN);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren)
        ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return 1;
    }
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565,
                            SDL_TEXTUREACCESS_STREAMING,
                            OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    if (!tex) {
        fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
        return 1;
    }
    for (i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            pad = SDL_GameControllerOpen(i);
            if (pad)
                break;
        }
    }

    sh.fb_copy = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    sh.fb_prev = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    if (!sh.fb_copy || !sh.fb_prev)
        return 1;
    memset(sh.fb_prev, 0xA5, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    sh.force_draw = 1;
    last = SDL_GetTicks();

    while (running) {
        SDL_Event ev;
        Uint32 now = SDL_GetTicks();
        Uint32 dt = now - last;
        int win_w, win_h, dst_w, dst_h, dst_x, dst_y;
        double scale;
        SDL_Rect dst;

        last = now;
        if (dt > 100)
            dt = 100;

        SDL_GetWindowSize(win, &win_w, &win_h);
        if (ogs2_engine_settings(sh.eng)->scale == OGS2_SCALE_INTEGER) {
            int s = win_w / OGS2_LOGICAL_W;
            if (win_h / OGS2_LOGICAL_H < s)
                s = win_h / OGS2_LOGICAL_H;
            scale = s >= 1 ? s
                           : (win_w * OGS2_LOGICAL_H < win_h * OGS2_LOGICAL_W
                                  ? (double)win_w / OGS2_LOGICAL_W
                                  : (double)win_h / OGS2_LOGICAL_H);
        } else {
            scale = win_w * OGS2_LOGICAL_H < win_h * OGS2_LOGICAL_W
                        ? (double)win_w / OGS2_LOGICAL_W
                        : (double)win_h / OGS2_LOGICAL_H;
        }
        dst_w = (int)(OGS2_LOGICAL_W * scale);
        dst_h = (int)(OGS2_LOGICAL_H * scale);
        dst_x = (win_w - dst_w) / 2;
        dst_y = (win_h - dst_h) / 2;
        dst.x = dst_x; dst.y = dst_y; dst.w = dst_w; dst.h = dst_h;

        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                running = 0;
                break;
            case SDL_KEYDOWN:
                if (ev.key.repeat)
                    break;
                switch (ev.key.keysym.sym) {
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_z:
                    if (action_confirm(&sh)) running = 0;
                    break;
                case SDLK_ESCAPE: case SDLK_x:
                    if (action_cancel(&sh)) running = 0;
                    break;
                case SDLK_UP: action_move(&sh, -1); break;
                case SDLK_DOWN: action_move(&sh, 1); break;
                case SDLK_LEFT:
                    if (sh.menu_open && menu_adjust(&sh, -1)) running = 0;
                    break;
                case SDLK_RIGHT:
                    if (sh.menu_open && menu_adjust(&sh, 1)) running = 0;
                    break;
                case SDLK_LCTRL: case SDLK_RCTRL:
                    ogs2_engine_set_ctrl_skip(sh.eng, 1); break;
                case SDLK_F1: ogs2_engine_command(sh.eng, 1); break;
                case SDLK_F2: ogs2_engine_command(sh.eng, 2); break;
                case SDLK_F3: ogs2_engine_command(sh.eng, 3); break;
                case SDLK_a: ogs2_engine_toggle_auto(sh.eng); break;
                case SDLK_k: ogs2_engine_toggle_skip(sh.eng); break;
                case SDLK_t: ogs2_engine_command(sh.eng, 4); break;
                case SDLK_F7: ogs2_engine_command(sh.eng, 10); break;
                case SDLK_m: case SDLK_TAB:
                    sh.menu_open = !sh.menu_open; sh.force_draw = 1;
                    break;
                case SDLK_q:
                    running = 0;
                    break;
                default: break;
                }
                break;
            case SDL_KEYUP:
                if (ev.key.keysym.sym == SDLK_LCTRL ||
                    ev.key.keysym.sym == SDLK_RCTRL)
                    ogs2_engine_set_ctrl_skip(sh.eng, 0);
                break;
            case SDL_MOUSEWHEEL:
                if (!sh.menu_open && ev.wheel.y != 0) {
                    int mx, my;
                    SDL_GetMouseState(&mx, &my);
                    ogs2_engine_wheel(sh.eng, ev.wheel.y < 0 ? 1 : -1,
                        dst_w ? (mx - dst_x) * OGS2_LOGICAL_W / dst_w : 400,
                        dst_h ? (my - dst_y) * OGS2_LOGICAL_H / dst_h : 300);
                    sh.force_draw = 1;
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                switch (ev.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A:
                    if (action_confirm(&sh)) running = 0;
                    break;
                case SDL_CONTROLLER_BUTTON_B:
                    if (action_cancel(&sh)) running = 0;
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_UP: action_move(&sh, -1); break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: action_move(&sh, 1); break;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                    if (sh.menu_open && menu_adjust(&sh, -1)) running = 0;
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                    if (sh.menu_open && menu_adjust(&sh, 1)) running = 0;
                    break;
                case SDL_CONTROLLER_BUTTON_START:
                    sh.menu_open = !sh.menu_open; sh.force_draw = 1;
                    break;
                default: break;
                }
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!pad)
                    pad = SDL_GameControllerOpen(ev.cdevice.which);
                break;
            case SDL_MOUSEMOTION:
                if (dst_w > 0 && dst_h > 0 && !sh.menu_open) {
                    int lx = (ev.motion.x - dst_x) * OGS2_LOGICAL_W / dst_w;
                    int ly = (ev.motion.y - dst_y) * OGS2_LOGICAL_H / dst_h;
                    ogs2_engine_hover(sh.eng, lx, ly); /* 菜单悬停态/说明文 */
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_FINGERDOWN: {
                int mx, my, lx, ly;
                if (ev.type == SDL_MOUSEBUTTONDOWN) {
                    mx = ev.button.x; my = ev.button.y;
                } else {
                    mx = (int)(ev.tfinger.x * win_w);
                    my = (int)(ev.tfinger.y * win_h);
                }
                if (dst_w > 0 && dst_h > 0) {
                    lx = (mx - dst_x) * OGS2_LOGICAL_W / dst_w;
                    ly = (my - dst_y) * OGS2_LOGICAL_H / dst_h;
                    if (lx >= 0 && lx < OGS2_LOGICAL_W && ly >= 0 &&
                        ly < OGS2_LOGICAL_H && !sh.menu_open) {
                        if (ev.type == SDL_MOUSEBUTTONDOWN &&
                            ev.button.button == SDL_BUTTON_RIGHT)
                            ogs2_engine_cancel(sh.eng, lx, ly);
                        else {
                            ogs2_engine_press(sh.eng, lx, ly);
                            ogs2_engine_tap(sh.eng, lx, ly);
                        }
                        sh.force_draw = 1;
                    }
                }
                break;
            }
            default: break;
            }
        }

        if (started && !sh.menu_open)
            ogs2_engine_update(sh.eng, dt);

        {
            const ogs2_fb *fb = ogs2_engine_frame(sh.eng);
            uint32_t gen = ogs2_engine_frame_gen(sh.eng);
            if (started && !sh.force_draw && gen == sh.last_gen &&
                sh.choice_sel == sh.last_sel &&
                sh.menu_open == sh.last_menu_open) {
                if (max_frames > 0 && --max_frames == 0)
                    running = 0;
                SDL_Delay(16);
                continue;
            }
            sh.last_gen = gen;
            sh.last_sel = sh.choice_sel;
            sh.last_menu_open = sh.menu_open;
            uint32_t nchoices = ogs2_engine_choice_count(sh.eng);
            memcpy(sh.fb_copy, fb->px, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            if (!started) {
                fill_rect(sh.fb_copy, 0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
                          ogs2_rgb565(24, 24, 64));
                draw_text(sh.fb_copy, 60, 60, "OpenGsWin",
                          ogs2_rgb565(255, 255, 0), 3);
                draw_text(sh.fb_copy, 60, 130, sh.status,
                          ogs2_rgb565(255, 255, 255), 2);
            } else if (ogs2_engine_menu_count(sh.eng) > 0 && !sh.menu_open) {
                int x, y, w, h;
                uint32_t mn = ogs2_engine_menu_count(sh.eng);
                if (sh.choice_sel < 0 || sh.choice_sel >= (int)mn)
                    sh.choice_sel = 0;
                ogs2_engine_menu_rect(sh.eng, (uint32_t)sh.choice_sel,
                                      &x, &y, &w, &h);
                fill_rect(sh.fb_copy, x, y, w, 3, ogs2_rgb565(255, 255, 0));
                fill_rect(sh.fb_copy, x, y + h - 3, w, 3,
                          ogs2_rgb565(255, 255, 0));
                fill_rect(sh.fb_copy, x, y, 3, h, ogs2_rgb565(255, 255, 0));
                fill_rect(sh.fb_copy, x + w - 3, y, 3, h,
                          ogs2_rgb565(255, 255, 0));
            }
            /* 选择肢高亮由核心 SYSG003 光晕绘制，壳层不叠自创框 */
            (void)nchoices;
            if (sh.menu_open)
                draw_menu(&sh, sh.fb_copy);

            /* 只在画面变化时重绘贴屏 */
            if (sh.force_draw ||
                memcmp(sh.fb_copy, sh.fb_prev,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                SDL_RenderClear(ren);
                SDL_UpdateTexture(tex, NULL, sh.fb_copy,
                                  OGS2_LOGICAL_W * 2);
                SDL_RenderCopy(ren, tex, NULL, &dst);
                SDL_RenderPresent(ren);
                memcpy(sh.fb_prev, sh.fb_copy,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                sh.force_draw = 0;
            }
        }

        if (max_frames > 0 && --max_frames == 0)
            running = 0;
        {
            static unsigned frame_count;
            frame_count++;
            if (frame_count == 120 || frame_count % 600 == 0)
                system_save(&sh); /* G[70]/G[100] 尽早落盘，防杀进程重演 logo */
        }
        SDL_Delay(16); /* 约 60fps 上限，变化才重绘 */
    }

    if (pad)
        SDL_GameControllerClose(pad);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    system_save(&sh);
    free(sh.fb_copy);
    free(sh.fb_prev);
    free(sh.load_buf);
    ogs2_engine_free(sh.eng);
    for (i = 0; i < sh.pak_count; i++)
        free(sh.paks[i].data);
    ogs2_atlas_free(&sh.atlas);
    return 0;
}
