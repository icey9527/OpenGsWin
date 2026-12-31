/* OpenGsWin Windows 壳：原生 Win32 + GDI StretchDIBits + waveOut，
   无 SDL（去 SDL 瘦身，单 exe 几百 K）。逻辑与 Linux 壳一致：
   pak 加载/存档回调/launcher 扫描/菜单/动作映射照搬，平台层替换。
   输入：鼠标（左/右/中键+滚轮+hover）/键盘；手柄不支持。
   资源根（低->高优先）：exe 同目录 game/、exe 同目录与当前目录
   平铺 pak、--game-dir。每根下子文件夹为一个游戏（game.ini 指定
   名/封面/引擎/入口/编码，见 docs/launcher.md）；旧平铺 pak 探测
   为一项。只有一个游戏时直接启动，多游戏显示启动列表。
   chs.pak 覆盖由核心保证。路径用 ANSI 版 API 与核心 char 路径
   一致（中文路径在系统 ANSI 代码页下可用）。 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <ctype.h>
#include <direct.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef PATH_MAX
#define PATH_MAX MAX_PATH
#endif
#define ogs_mkdir(p) mkdir(p)

#include "ogs2_engine.h"
#include "ogs_launcher.h"
#include "../linux/font_ascii.h"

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
    char base_save_dir[PATH_MAX];
    uint8_t *load_buf;
    int started;
    /* 启动列表 */
    ogs_launcher_list *games;
    ogs_launcher_ui ui;
    ogs2_fb launcher_fb;
    ogs2_image covers[OGS_LAUNCHER_MAX_GAMES];
    int launcher_active;
    char launcher_status[256];
    int fullscreen;
} shell;

/* waveOut 双缓冲（见文件后部）：launch 换引擎时暂停并持锁，
   防音频回调读到已释放的引擎/pak。 */
static void audio_pause(shell *sh);
static void audio_resume(shell *sh);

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

/* 存档槽文件：原版名 save_dir/data%02d.sav（槽 0..199，快存 103）；
   旧自定名 slotN.sav（N=槽+1）迁移读取：info/load 先找 data%02d
   再找旧名，写入一律原版名。章节/日期读存档结构体（不用 mtime）。 */
static void ensure_save_dir(shell *sh)
{
    if (sh->base_save_dir[0])
        ogs_mkdir(sh->base_save_dir);
    ogs_mkdir(sh->save_dir);
}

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
        ensure_save_dir(sh);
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
    ensure_save_dir(sh);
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
    ensure_save_dir(sh);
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
    ensure_save_dir(sh);
    snprintf(path, sizeof(path), "%s/SAVE", sh->save_dir);
    ogs_mkdir(path);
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
    char pattern[PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        char path[PATH_MAX];
        struct stat st;
        uint8_t *data;
        size_t size = 0;
        ogs2_pak_kind kind;
        if (fd.cFileName[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, fd.cFileName);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        data = read_file(path, &size);
        if (!data)
            continue;
        if (strcmp(fd.cFileName, "font.atlas") == 0) {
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
        kind = kind_for_name(fd.cFileName);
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
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void exe_dir(char *out, size_t cap)
{
    char *slash;
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)cap);
    size_t i;
    if (n == 0 || n >= cap) {
        snprintf(out, cap, ".");
        return;
    }
    for (i = 0; out[i]; i++)
        if (out[i] == '\\')
            out[i] = '/';
    slash = strrchr(out, '/');
    if (slash && slash != out)
        *slash = '\0';
    else if (slash)
        slash[1] = '\0';
}


/* ---- 启动列表：文件系统适配与按引擎启动 ---- */
typedef struct { char root[PATH_MAX]; } fs_root;

static void fs_join(fs_root *r, const char *rel, char *out, size_t cap)
{
    if (rel && rel[0])
        snprintf(out, cap, "%s/%s", r->root, rel);
    else
        snprintf(out, cap, "%s", r->root);
}

static int fs_list(void *user, const char *rel,
                   ogs_launcher_list_cb cb, void *cb_user)
{
    char path[PATH_MAX], pattern[PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    fs_join((fs_root *)user, rel, path, sizeof(path));
    snprintf(pattern, sizeof(pattern), "%s/*", path);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (fd.cFileName[0] == '.')
            continue;
        if (cb(cb_user, fd.cFileName,
               (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0))
            break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 1;
}

static int fs_read(void *user, const char *rel, uint8_t **out, size_t *size)
{
    char path[PATH_MAX];
    fs_join((fs_root *)user, rel, path, sizeof(path));
    *out = read_file(path, size);
    return *out != NULL;
}

static int fs_head(void *user, const char *rel, uint8_t *buf, size_t cap,
                   size_t *out)
{
    char path[PATH_MAX];
    FILE *f;
    fs_join((fs_root *)user, rel, path, sizeof(path));
    f = fopen(path, "rb");
    if (!f)
        return 0;
    *out = fread(buf, 1, cap, f);
    fclose(f);
    return 1;
}

static void scan_root(shell *sh, const char *root)
{
    fs_root r;
    ogs_launcher_fs fs;
    snprintf(r.root, sizeof(r.root), "%s", root);
    fs.user = &r;
    fs.list_dir = fs_list;
    fs.read_file = fs_read;
    fs.read_head = fs_head;
    ogs_launcher_scan(sh->games, &fs, root, NULL);
}

/* exe 同目录 / 当前目录平铺 pak：只探本层不扫子目录，
   免得把 game/ 本身重复认成一个游戏。与 game/ 平铺同为
   legacy 项自动合并 roots（后加者优先）。 */
static void scan_flat(shell *sh, const char *root)
{
    fs_root r;
    ogs_launcher_fs fs;
    ogs_version v;
    snprintf(r.root, sizeof(r.root), "%s", root);
    fs.user = &r;
    fs.list_dir = fs_list;
    fs.read_file = fs_read;
    fs.read_head = fs_head;
    v = ogs_launcher_probe_engine(&fs, "", NULL);
    if (v != OGS_VERSION_UNKNOWN)
        ogs_launcher_add_legacy(sh->games, root, v, NULL);
}

/* 重建引擎并加载选中游戏的全部资源根（低->高优先，旧合并顺序）。 */
static int launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    int i;
    audio_pause(sh);
    for (i = 0; i < sh->pak_count; i++)
        free(sh->paks[i].data);
    sh->pak_count = 0;
    sh->have_scr = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    ogs2_engine_free(sh->eng);
    sh->eng = ogs2_engine_new();
    if (!sh->eng) {
        audio_resume(sh);
        return 0;
    }
    ogs2_engine_settings(sh->eng)->scale = OGS2_SCALE_FIT;
    if (entry->save_dir[0])
        snprintf(sh->save_dir, sizeof(sh->save_dir), "%s/%s",
                 sh->base_save_dir, entry->save_dir);
    else
        snprintf(sh->save_dir, sizeof(sh->save_dir), "%s",
                 sh->base_save_dir);
    ogs2_engine_set_save_cb(sh->eng, save_info_cb, save_load_cb, sh);
    ogs2_engine_set_save_write_cb(sh->eng, save_write_cb);
    ogs2_engine_set_system_write_cb(sh->eng, system_write_cb);
    ogs2_engine_set_msrf_cb(sh->eng, msrf_load_cb, msrf_write_cb, sh);
    for (i = 0; i < entry->root_count; i++)
        load_dir(sh, entry->roots[i]);
    if (sh->atlas.data)
        ogs2_engine_set_atlas(sh->eng, &sh->atlas);
    system_load(sh);
    if (entry->has_encoding) /* ini 编码优先于 System.sav 旧设置 */
        ogs2_engine_settings(sh->eng)->encoding = entry->encoding;
    if (entry->entry_script[0])
        sh->started =
            ogs2_engine_start_script(sh->eng, entry->entry_script) ==
            OGS2_OK;
    else /* 旧行为：入口 TITLE 优先，找不到退回默认入口 */
        sh->started = ogs2_engine_start_script(sh->eng, "TITLE") == OGS2_OK ||
                      ogs2_engine_start(sh->eng) == OGS2_OK;
    ogs2_engine_apply_volume(sh->eng);
    audio_resume(sh);
    if (!sh->started) {
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "Failed to start %s: %s", entry->name,
                 ogs2_engine_status(sh->eng));
        fprintf(stderr, "launch %s failed: %s\n", entry->id,
                ogs2_engine_status(sh->eng));
        return 0;
    }
    sh->launcher_active = 0;
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->force_draw = 1;
    fprintf(stderr, "launched %s (%s)\n", entry->name, entry->id);
    return 1;
}

static int launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    /* GsWin5 后端未实现（create 返回 NULL）：提示并留在列表，
       实现后在此按 entry->roots 加载 DataPack5 资源。 */
    snprintf(sh->launcher_status, sizeof(sh->launcher_status),
             "%s: GsWin5 engine not yet available", entry->name);
    return 0;
}

static int launch_entry(shell *sh, const ogs_launcher_entry *entry)
{
    ogs_launcher_launch_cb cb;
    cb.user = sh;
    cb.start_gswin2 = launch_gswin2;
    cb.start_gswin5 = launch_gswin5;
    if (ogs_launcher_launch(entry, &cb) == 1)
        return 1;
    if (entry->engine != OGS_VERSION_GSWIN2 &&
        entry->engine != OGS_VERSION_GSWIN5)
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: unknown engine (no pak header detected)",
                 entry->name);
    sh->force_draw = 1;
    return 0;
}

/* 封面预加载（列表绘制零 IO）：高优先根先试，BMP/GRP 解码。 */
static void load_covers(shell *sh)
{
    int i, r;
    for (i = 0; i < sh->games->count; i++) {
        const ogs_launcher_entry *e = &sh->games->entries[i];
        if (!e->cover[0])
            continue;
        for (r = e->root_count - 1; r >= 0; r--) {
            char path[PATH_MAX];
            uint8_t *data;
            size_t size = 0;
            snprintf(path, sizeof(path), "%s/%s", e->roots[r], e->cover);
            data = read_file(path, &size);
            if (!data)
                continue;
            if (ogs_launcher_cover_decode(data, size, &sh->covers[i])) {
                free(data);
                break;
            }
            free(data);
        }
    }
}

static const ogs2_image *cover_for(void *user,
                                   const ogs_launcher_entry *entry,
                                   int list_index)
{
    shell *sh = (shell *)user;
    (void)entry;
    if (list_index < 0 || list_index >= OGS_LAUNCHER_MAX_GAMES ||
        !sh->covers[list_index].px)
        return NULL;
    return &sh->covers[list_index];
}

/* 列表文字图集：任一资源根/游戏文件夹的 font.atlas 先到先用；
   选中游戏后 launch_gswin2 会按该游戏资源重新加载。 */
static void load_launcher_atlas(shell *sh, const char **roots, int nroots)
{
    int i, j;
    for (i = 0; i < nroots && !sh->atlas.data; i++) {
        char path[PATH_MAX];
        uint8_t *data;
        size_t size = 0;
        snprintf(path, sizeof(path), "%s/font.atlas", roots[i]);
        data = read_file(path, &size);
        if (data) {
            if (ogs2_atlas_load(data, size, &sh->atlas) != OGS2_OK)
                free(data);
        }
    }
    for (i = 0; i < sh->games->count && !sh->atlas.data; i++)
        for (j = 0; j < sh->games->entries[i].root_count; j++) {
            char path[PATH_MAX];
            uint8_t *data;
            size_t size = 0;
            snprintf(path, sizeof(path), "%s/font.atlas",
                     sh->games->entries[i].roots[j]);
            data = read_file(path, &size);
            if (data && ogs2_atlas_load(data, size, &sh->atlas) != OGS2_OK)
                free(data);
            if (sh->atlas.data)
                break;
        }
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

/* 确认键：折叠菜单开则调整/退出；光标态只确认 hover（原版
   confirm 只选 hover，无 hover 不误选）；backlog 确认悬停条目/
   箭头；否则点按推进。 */
static int action_confirm(shell *sh)
{
    if (sh->menu_open)
        return menu_adjust(sh, 1);
    if (ogs2_engine_cursor_confirm(sh->eng)) {
        sh->force_draw = 1;
        return 0;
    }
    if (ogs2_engine_confirm_active(sh->eng) ||
        ogs2_engine_title_active(sh->eng) ||
        ogs2_engine_book_active(sh->eng) ||
        ogs2_engine_sysg400_active(sh->eng) ||
        ogs2_engine_menu_count(sh->eng) > 0 ||
        ogs2_engine_choice_count(sh->eng) > 0 ||
        ogs2_engine_backlog_active(sh->eng)) {
        sh->force_draw = 1; /* 光标态无 hover：不推进 */
        return 0;
    }
    ogs2_engine_tap(sh->eng, OGS2_LOGICAL_W / 2, OGS2_LOGICAL_H - 40);
    sh->force_draw = 1;
    return 0;
}

/* 取消键：折叠菜单关闭；其余一律引擎 cancel（右键/Esc 原版
   bit1：系统画面返回丢暂存、backlog/SYSG400 退出、确认框=否、
   正文隐藏/恢复、菜单 flags bit0 选 chip0、选择肢无效）。 */
static int action_cancel(shell *sh)
{
    if (sh->menu_open) {
        sh->menu_open = 0;
        sh->force_draw = 1;
        return 0;
    }
    ogs2_engine_cancel(sh->eng, 400, 300);
    sh->force_draw = 1;
    return 0;
}

/* 方向键：原版 prev=Up/Left、next=Down/Right（光标态环绕）；
   backlog 内 Up/Down 逐条滚动（Left/Right 无效）；正文 Up 进
   backlog，Down 不推进（Down 位不在 MSG confirm 集内，
   滚轮下才推进）。vertical=1 为 Up/Down，0 为 Left/Right。 */
static void action_move(shell *sh, int dir, int vertical)
{
    if (sh->menu_open) {
        if (vertical)
            sh->menu_sel = (sh->menu_sel + dir + MENU_ITEMS) % MENU_ITEMS;
    } else if (ogs2_engine_cursor_move(sh->eng, dir)) {
        /* 光标态已处理 */
    } else if (ogs2_engine_backlog_active(sh->eng)) {
        if (vertical)
            ogs2_engine_wheel(sh->eng, dir, 400, 300);
    } else if (vertical && dir < 0) {
        ogs2_engine_wheel(sh->eng, -1, 400, 300); /* Up 进 backlog */
    }
    sh->force_draw = 1;
}

/* 启动列表绘制：核心画卡片/封面；无字形图集时壳层叠 ASCII 名。 */
static void draw_launcher(shell *sh)
{
    int i;
    if (!sh->launcher_fb.px)
        ogs2_fb_init(&sh->launcher_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    ogs_launcher_ui_draw(&sh->ui, &sh->launcher_fb, &sh->atlas,
                         sh->atlas.data != NULL, cover_for, sh);
    memcpy(sh->fb_copy, sh->launcher_fb.px,
           OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    if (!sh->atlas.data) {
        draw_text(sh->fb_copy, 24, 18, "OpenGsWin",
                  ogs2_rgb565(255, 220, 80), 2);
        for (i = 0; i < sh->ui.count; i++) {
            int x, y, w, h;
            const ogs_launcher_entry *e;
            if (!ogs_launcher_ui_card_rect(&sh->ui, i, &x, &y, &w, &h))
                continue;
            e = &sh->games->entries[sh->ui.visible[i]];
            draw_text(sh->fb_copy, x + 8, y + h - 48, e->name,
                      ogs2_rgb565(255, 255, 255), 1);
            draw_text(sh->fb_copy, x + 8, y + h - 28,
                      e->engine == OGS_VERSION_GSWIN5 ? "GsWin5" :
                      e->engine == OGS_VERSION_GSWIN2 ? "GsWin2" : "?",
                      ogs2_rgb565(170, 170, 190), 1);
        }
    }
    if (sh->launcher_status[0])
        draw_text(sh->fb_copy, 24, OGS2_LOGICAL_H - 24,
                  sh->launcher_status, ogs2_rgb565(255, 160, 80), 1);
    else
        draw_text(sh->fb_copy, 24, OGS2_LOGICAL_H - 24,
                  "Arrows/click: select   Enter: start   Esc: quit",
                  ogs2_rgb565(150, 150, 170), 1);
}
/* ---- waveOut 双缓冲音频：44100Hz 16-bit 立体声，回调拉混音 ---- */
#define AUDIO_BUFS 4
#define AUDIO_FRAMES 1024
static HWAVEOUT g_wave;
static WAVEHDR g_wave_hdr[AUDIO_BUFS];
static int16_t g_wave_buf[AUDIO_BUFS][AUDIO_FRAMES * 2];
static CRITICAL_SECTION g_audio_cs;
static int g_audio_stop;
static shell *g_sh;
static HWND g_hwnd;
static int g_running = 1;

static void audio_fill(shell *sh, int16_t *out, size_t frames)
{
    if (sh && sh->eng)
        ogs2_audio_render(ogs2_engine_audio(sh->eng), out, frames);
    else
        memset(out, 0, frames * 2 * sizeof(int16_t));
}

static void CALLBACK wave_cb(HWAVEOUT hwo, UINT msg, DWORD_PTR inst,
                             DWORD_PTR p1, DWORD_PTR p2)
{
    WAVEHDR *hdr;
    (void)inst; (void)p2;
    if (msg != WOM_DONE)
        return;
    hdr = (WAVEHDR *)p1;
    EnterCriticalSection(&g_audio_cs);
    if (!g_audio_stop) {
        audio_fill(g_sh, (int16_t *)hdr->lpData, AUDIO_FRAMES);
        waveOutWrite(hwo, hdr, sizeof(*hdr));
    }
    LeaveCriticalSection(&g_audio_cs);
}

/* launch 换引擎：暂停设备并持锁到 audio_resume，期间回调阻塞，
   不会读到已释放的引擎/pak。音频未开时同样持锁配对。 */
static void audio_pause(shell *sh)
{
    (void)sh;
    if (g_wave)
        waveOutPause(g_wave);
    EnterCriticalSection(&g_audio_cs);
}

static void audio_resume(shell *sh)
{
    (void)sh;
    LeaveCriticalSection(&g_audio_cs);
    if (g_wave)
        waveOutRestart(g_wave);
}

static void audio_init(shell *sh)
{
    WAVEFORMATEX fmt;
    int i;
    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = OGS2_AUDIO_RATE;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = OGS2_AUDIO_RATE * 4;
    if (waveOutOpen(&g_wave, WAVE_MAPPER, &fmt, (DWORD_PTR)wave_cb, 0,
                    CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
        fprintf(stderr, "waveOutOpen failed (no sound)\n");
        g_wave = NULL;
        return;
    }
    ogs2_engine_apply_volume(sh->eng);
    for (i = 0; i < AUDIO_BUFS; i++) {
        memset(&g_wave_hdr[i], 0, sizeof(g_wave_hdr[i]));
        g_wave_hdr[i].lpData = (LPSTR)g_wave_buf[i];
        g_wave_hdr[i].dwBufferLength = AUDIO_FRAMES * 4;
        audio_fill(sh, g_wave_buf[i], AUDIO_FRAMES);
        waveOutPrepareHeader(g_wave, &g_wave_hdr[i], sizeof(g_wave_hdr[i]));
        waveOutWrite(g_wave, &g_wave_hdr[i], sizeof(g_wave_hdr[i]));
    }
}

static void audio_shutdown(void)
{
    int i;
    if (!g_wave)
        return;
    EnterCriticalSection(&g_audio_cs);
    g_audio_stop = 1;
    LeaveCriticalSection(&g_audio_cs);
    waveOutReset(g_wave);
    for (i = 0; i < AUDIO_BUFS; i++)
        waveOutUnprepareHeader(g_wave, &g_wave_hdr[i],
                               sizeof(g_wave_hdr[i]));
    waveOutClose(g_wave);
    g_wave = NULL;
}

/* ---- GDI 贴屏：RGB565 帧缓冲等比例填充（整数倍菜单可选） ---- */
static void compute_dst(HWND hwnd, RECT *dst, int *cw, int *ch)
{
    RECT rc;
    double scale;
    int dw, dh;
    GetClientRect(hwnd, &rc);
    *cw = rc.right - rc.left;
    *ch = rc.bottom - rc.top;
    if (*cw <= 0 || *ch <= 0) {
        dst->left = dst->top = dst->right = dst->bottom = 0;
        return;
    }
    if (g_sh && ogs2_engine_settings(g_sh->eng)->scale ==
                    OGS2_SCALE_INTEGER) {
        int s = *cw / OGS2_LOGICAL_W;
        if (*ch / OGS2_LOGICAL_H < s)
            s = *ch / OGS2_LOGICAL_H;
        scale = s >= 1 ? s
                       : (*cw * OGS2_LOGICAL_H < *ch * OGS2_LOGICAL_W
                              ? (double)*cw / OGS2_LOGICAL_W
                              : (double)*ch / OGS2_LOGICAL_H);
    } else {
        scale = *cw * OGS2_LOGICAL_H < *ch * OGS2_LOGICAL_W
                    ? (double)*cw / OGS2_LOGICAL_W
                    : (double)*ch / OGS2_LOGICAL_H;
    }
    dw = (int)(OGS2_LOGICAL_W * scale);
    dh = (int)(OGS2_LOGICAL_H * scale);
    dst->left = (*cw - dw) / 2;
    dst->top = (*ch - dh) / 2;
    dst->right = dst->left + dw;
    dst->bottom = dst->top + dh;
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc, dst;
    int cw, ch;
    GetClientRect(hwnd, &rc);
    FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
    if (g_sh && g_sh->fb_copy) {
        struct {
            BITMAPINFOHEADER hdr;
            DWORD masks[3];
        } bmi;
        compute_dst(hwnd, &dst, &cw, &ch);
        memset(&bmi, 0, sizeof(bmi));
        bmi.hdr.biSize = sizeof(bmi.hdr);
        bmi.hdr.biWidth = OGS2_LOGICAL_W;
        bmi.hdr.biHeight = -OGS2_LOGICAL_H; /* top-down */
        bmi.hdr.biPlanes = 1;
        bmi.hdr.biBitCount = 16;
        bmi.hdr.biCompression = BI_BITFIELDS;
        bmi.masks[0] = 0xF800;
        bmi.masks[1] = 0x07E0;
        bmi.masks[2] = 0x001F;
        SetStretchBltMode(hdc, COLORONCOLOR);
        StretchDIBits(hdc, dst.left, dst.top,
                      dst.right - dst.left, dst.bottom - dst.top,
                      0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
                      g_sh->fb_copy, (BITMAPINFO *)&bmi, DIB_RGB_COLORS,
                      SRCCOPY);
    }
    EndPaint(hwnd, &ps);
}

/* 窗口坐标 -> 逻辑坐标（800x600），落在黑边外也照算，调用方判界 */
static void to_logical(HWND hwnd, int mx, int my, int *lx, int *ly)
{
    RECT dst;
    int cw, ch, dw, dh;
    compute_dst(hwnd, &dst, &cw, &ch);
    dw = dst.right - dst.left;
    dh = dst.bottom - dst.top;
    *lx = dw > 0 ? (mx - dst.left) * OGS2_LOGICAL_W / dw : 400;
    *ly = dh > 0 ? (my - dst.top) * OGS2_LOGICAL_H / dh : 300;
}

static WINDOWPLACEMENT g_saved_place;
static LONG g_saved_style;
static void toggle_fullscreen(HWND hwnd)
{
    shell *sh = g_sh;
    sh->fullscreen = !sh->fullscreen;
    if (sh->fullscreen) {
        MONITORINFO mi;
        g_saved_style = GetWindowLongA(hwnd, GWL_STYLE);
        g_saved_place.length = sizeof(g_saved_place);
        GetWindowPlacement(hwnd, &g_saved_place);
        mi.cbSize = sizeof(mi);
        GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY),
                        &mi);
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED);
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, g_saved_style);
        SetWindowPlacement(hwnd, &g_saved_place);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_FRAMECHANGED);
    }
    sh->force_draw = 1;
    InvalidateRect(hwnd, NULL, FALSE);
}

/* 返回 1 表示退出 */
static int handle_key(shell *sh, HWND hwnd, WPARAM vk, int repeat,
                      int alt, int ctrl)
{
    if (vk == VK_F5 || (vk == VK_RETURN && alt)) {
        if (!repeat)
            toggle_fullscreen(hwnd);
        return 0;
    }
    if (sh->launcher_active) {
        const ogs_launcher_entry *sel;
        if (repeat)
            return 0;
        switch (vk) {
        case VK_UP: ogs_launcher_ui_move(&sh->ui, 0, -1); break;
        case VK_DOWN: ogs_launcher_ui_move(&sh->ui, 0, 1); break;
        case VK_LEFT: ogs_launcher_ui_move(&sh->ui, -1, 0); break;
        case VK_RIGHT: ogs_launcher_ui_move(&sh->ui, 1, 0); break;
        case VK_RETURN: case VK_SPACE: case 'Z':
            sel = ogs_launcher_ui_selected(&sh->ui);
            if (sel)
                launch_entry(sh, sel);
            break;
        case VK_ESCAPE: case 'X': case 'Q':
            return 1;
        default: break;
        }
        sh->force_draw = 1;
        return 0;
    }
    /* 按住重复：原版方向边沿只触发一次，仅 backlog 持 Up/Down
       加速滚动；其余忽略 repeat。 */
    if (repeat && !(ogs2_engine_backlog_active(sh->eng) &&
                    (vk == VK_UP || vk == VK_DOWN)))
        return 0;
    switch (vk) {
    case VK_RETURN: case VK_SPACE: case 'Z':
        return action_confirm(sh);
    case VK_ESCAPE: case 'X':
        return action_cancel(sh);
    case VK_UP: action_move(sh, -1, 1); break;
    case VK_DOWN: action_move(sh, 1, 1); break;
    case VK_LEFT:
        if (sh->menu_open)
            return menu_adjust(sh, -1);
        action_move(sh, -1, 0);
        break;
    case VK_RIGHT:
        if (sh->menu_open)
            return menu_adjust(sh, 1);
        action_move(sh, 1, 0);
        break;
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        ogs2_engine_set_ctrl_skip(sh->eng, 1);
        break;
    case VK_F1: ogs2_engine_command(sh->eng, 1); break;
    case VK_F2: ogs2_engine_command(sh->eng, 2); break;
    case VK_F3: ogs2_engine_command(sh->eng, 3); break;
    case 'A': ogs2_engine_toggle_auto(sh->eng); break;
    case 'K': ogs2_engine_toggle_skip(sh->eng); break;
    case 'S':
        if (!ctrl)
            ogs2_engine_command(sh->eng, 13); /* S 快存103 */
        break;
    case 'L': ogs2_engine_command(sh->eng, 14); break;
    case 'R':
        if (ctrl)
            ogs2_engine_command(sh->eng, 12); /* Ctrl+R */
        break;
    case 'T': ogs2_engine_command(sh->eng, 4); break;
    case VK_F7: ogs2_engine_command(sh->eng, 10); break;
    case 'M': case VK_TAB:
        sh->menu_open = !sh->menu_open;
        sh->force_draw = 1;
        break;
    case 'Q':
        return 1;
    default: break;
    }
    return 0;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    shell *sh = g_sh;
    int lx, ly;
    switch (msg) {
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (sh)
            sh->force_draw = 1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        /* 原版 WM_CLOSE 先开退出确认框，已在框内再关才直退；
           启动列表/无游戏时直接退 */
        if (!sh || sh->launcher_active || !sh->started ||
            ogs2_engine_confirm_active(sh->eng) == 2 ||
            !ogs2_engine_command(sh->eng, 11))
            DestroyWindow(hwnd);
        else
            sh->force_draw = 1;
        return 0;
    case WM_DESTROY:
        g_running = 0;
        PostQuitMessage(0);
        return 0;
    case WM_SYSCHAR:
        return 0; /* Alt 组合不蜂鸣 */
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        int alt = (lp & (1L << 29)) != 0;
        int repeat = (lp & (1L << 30)) != 0;
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (wp == VK_F4 && alt)
            break; /* Alt+F4 走默认关闭 */
        if (sh && handle_key(sh, hwnd, wp, repeat, alt, ctrl))
            DestroyWindow(hwnd);
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (sh && (wp == VK_CONTROL || wp == VK_LCONTROL ||
                   wp == VK_RCONTROL))
            ogs2_engine_set_ctrl_skip(sh->eng, 0);
        return 0;
    case WM_MOUSEMOVE:
        if (sh && !sh->launcher_active && !sh->menu_open) {
            to_logical(hwnd, (short)LOWORD(lp), (short)HIWORD(lp),
                       &lx, &ly);
            ogs2_engine_hover(sh->eng, lx, ly); /* 菜单悬停态/说明文 */
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_RBUTTONDOWN:
        if (!sh)
            return 0;
        to_logical(hwnd, (short)LOWORD(lp), (short)HIWORD(lp), &lx, &ly);
        if (sh->launcher_active) {
            int idx = ogs_launcher_ui_tap(&sh->ui, lx, ly);
            if (idx >= 0)
                launch_entry(sh, &sh->games->entries[idx]);
            sh->force_draw = 1;
        } else if (!sh->menu_open && lx >= 0 && lx < OGS2_LOGICAL_W &&
                   ly >= 0 && ly < OGS2_LOGICAL_H) {
            if (msg == WM_RBUTTONDOWN)
                ogs2_engine_cancel(sh->eng, lx, ly);
            else {
                ogs2_engine_press(sh->eng, lx, ly);
                ogs2_engine_tap(sh->eng, lx, ly);
            }
            sh->force_draw = 1;
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_MBUTTONUP:
    case WM_RBUTTONUP:
        if (sh && !sh->launcher_active)
            ogs2_engine_release(sh->eng);
        return 0;
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        POINT pt;
        if (!sh || delta == 0)
            return 0;
        if (sh->launcher_active) {
            ogs_launcher_ui_wheel(&sh->ui, delta < 0 ? 1 : -1);
            sh->force_draw = 1;
        } else if (!sh->menu_open) {
            pt.x = (short)LOWORD(lp);
            pt.y = (short)HIWORD(lp);
            ScreenToClient(hwnd, &pt);
            to_logical(hwnd, pt.x, pt.y, &lx, &ly);
            ogs2_engine_wheel(sh->eng, delta < 0 ? 1 : -1, lx, ly);
            sh->force_draw = 1;
        }
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int main(int argc, char **argv)
{
    shell sh;
    char dir[PATH_MAX - 64];
    char roots_buf[2][PATH_MAX];
    const char *roots[2];
    int nroots = 0;
    const char *game_dir_arg = NULL;
    const char *game_id_arg = NULL;
    int list_games = 0;
    long max_frames = -1;
    int i;
    DWORD last;
    unsigned frame_count = 0;
    WNDCLASSA wc;
    RECT wr;

    memset(&sh, 0, sizeof(sh));
    g_sh = &sh;
    InitializeCriticalSection(&g_audio_cs);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc)
            game_dir_arg = argv[++i];
        else if (strcmp(argv[i], "--game") == 0 && i + 1 < argc)
            game_id_arg = argv[++i];
        else if (strcmp(argv[i], "--list-games") == 0)
            list_games = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atol(argv[++i]);
    }
    if (argc > 1) {
        /* GUI 子系统无控制台：挂到父进程控制台（或新开），
           --list-games 等输出才看得见 */
        if (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole()) {
            freopen("CONOUT$", "w", stdout);
            freopen("CONOUT$", "w", stderr);
            setvbuf(stdout, NULL, _IONBF, 0);
            setvbuf(stderr, NULL, _IONBF, 0);
        }
    }

    sh.eng = ogs2_engine_new();
    if (!sh.eng)
        return 1;
    /* 默认等比例铺满屏幕（保持宽高比、黑边最小），整数倍在菜单里选 */
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;
    exe_dir(dir, sizeof(dir));
    snprintf(sh.base_save_dir, sizeof(sh.base_save_dir), "%s/saves", dir);
    snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", sh.base_save_dir);

    /* 资源根低->高优先：exe 同目录 game/、exe 同目录与当前目录
       平铺 pak、--game-dir。game/ 扫描子文件夹 ini + 平铺探测；
       同目录只探平铺（docs/launcher.md）。 */
    snprintf(roots_buf[nroots], PATH_MAX, "%s/game", dir);
    roots[nroots] = roots_buf[nroots];
    nroots++;
    if (game_dir_arg) {
        snprintf(roots_buf[nroots], PATH_MAX, "%s", game_dir_arg);
        roots[nroots] = roots_buf[nroots];
        nroots++;
    }
    sh.games = (ogs_launcher_list *)calloc(1, sizeof(*sh.games));
    if (!sh.games)
        return 1;
    ogs_launcher_list_init(sh.games);
    scan_root(&sh, roots[0]);
    /* exe 同目录平铺 pak（原版游戏文件夹形态），game/ 兼容保留；
       优先级高于 game/，低于显式 --game-dir */
    scan_flat(&sh, dir);
    {
        char cwd[PATH_MAX];
        DWORD n = GetCurrentDirectoryA(sizeof(cwd), cwd);
        if (n > 0 && n < sizeof(cwd)) {
            size_t k;
            for (k = 0; cwd[k]; k++)
                if (cwd[k] == '\\')
                    cwd[k] = '/';
            if (strcmp(cwd, dir) != 0)
                scan_flat(&sh, cwd);
        }
    }
    if (game_dir_arg)
        scan_root(&sh, roots[nroots - 1]);
    ogs_launcher_finalize(sh.games);
    if (sh.games->error_count)
        fprintf(stderr, "launcher: %d bad game.ini skipped, last: %s\n",
                sh.games->error_count, sh.games->last_error);
    for (i = 0; i < sh.games->count; i++) {
        const ogs_launcher_entry *e = &sh.games->entries[i];
        fprintf(stderr, "game[%d] id=%s name=%s engine=%s roots=%d%s\n",
                i, e->id, e->name,
                e->engine == OGS_VERSION_GSWIN5 ? "gswin5" :
                e->engine == OGS_VERSION_GSWIN2 ? "gswin2" : "unknown",
                e->root_count, e->hidden ? " hidden" : "");
    }
    if (list_games) {
        for (i = 0; i < sh.games->count; i++) {
            const ogs_launcher_entry *e = &sh.games->entries[i];
            printf("%s\t%s\t%s\n", e->id, e->name,
                   e->engine == OGS_VERSION_GSWIN5 ? "gswin5" :
                   e->engine == OGS_VERSION_GSWIN2 ? "gswin2" : "unknown");
        }
        fflush(stdout);
        return 0;
    }

    load_covers(&sh);
    load_launcher_atlas(&sh, roots, nroots);
    ogs_launcher_ui_init(&sh.ui, sh.games, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    if (game_id_arg) {
        const ogs_launcher_entry *e = ogs_launcher_find(sh.games,
                                                        game_id_arg);
        if (!e) {
            fprintf(stderr, "no such game id: %s (see --list-games)\n",
                    game_id_arg);
            return 2;
        }
        launch_entry(&sh, e);
        if (!sh.started && ogs_launcher_visible_count(sh.games) > 1)
            sh.launcher_active = 1; /* 启动失败回列表选别的 */
    } else if (ogs_launcher_visible_count(sh.games) == 1) {
        /* 单游戏（含旧平铺）直接启动，行为与旧版一致 */
        for (i = 0; i < sh.games->count; i++)
            if (!sh.games->entries[i].hidden)
                launch_entry(&sh, &sh.games->entries[i]);
    } else if (ogs_launcher_visible_count(sh.games) > 1) {
        sh.launcher_active = 1;
    }
    if (!sh.started && !sh.launcher_active) {
        snprintf(sh.status, sizeof(sh.status),
                 "No game data found.\n\n"
                 "Copy each game into its own folder:\n\n"
                 "  OpenGsWin/game/<game-name>/\n"
                 "    game.ini + pak files\n\n"
                 "or copy pak files directly next to\n"
                 "the executable, or into OpenGsWin/game/\n\n"
                 "then restart.\n\n"
                 "M/Tab: menu    Q: quit");
        if (sh.launcher_status[0])
            snprintf(sh.status, sizeof(sh.status), "%s",
                     sh.launcher_status);
        fprintf(stderr, "no game started: %s\n",
                ogs2_engine_status(sh.eng));
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "OpenGsWin";
    if (!RegisterClassA(&wc)) {
        fprintf(stderr, "RegisterClass failed\n");
        return 1;
    }
    wr.left = wr.top = 0;
    wr.right = OGS2_LOGICAL_W;
    wr.bottom = OGS2_LOGICAL_H;
    AdjustWindowRectEx(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0);
    g_hwnd = CreateWindowExA(0, "OpenGsWin", "OpenGsWin",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, wr.right - wr.left,
                             wr.bottom - wr.top, NULL, NULL,
                             wc.hInstance, NULL);
    if (!g_hwnd) {
        fprintf(stderr, "CreateWindow failed\n");
        return 1;
    }

    sh.fb_copy = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    sh.fb_prev = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    if (!sh.fb_copy || !sh.fb_prev)
        return 1;
    memset(sh.fb_copy, 0, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    memset(sh.fb_prev, 0xA5, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    sh.force_draw = 1;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    audio_init(&sh);
    last = GetTickCount();

    while (g_running) {
        MSG msg;
        DWORD now, dt;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                g_running = 0;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!g_running)
            break;
        now = GetTickCount();
        dt = now - last;
        last = now;
        if (dt > 100)
            dt = 100;

        if (sh.launcher_active) {
            draw_launcher(&sh);
            if (sh.force_draw ||
                memcmp(sh.fb_copy, sh.fb_prev,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                memcpy(sh.fb_prev, sh.fb_copy,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                sh.force_draw = 0;
                InvalidateRect(g_hwnd, NULL, FALSE);
            }
        } else {
            const ogs2_fb *fb;
            uint32_t gen;
            if (sh.started && !sh.menu_open)
                ogs2_engine_update(sh.eng, dt);
            if (ogs2_engine_exit_requested(sh.eng))
                break; /* 退出确认选是 */
            fb = ogs2_engine_frame(sh.eng);
            gen = ogs2_engine_frame_gen(sh.eng);
            if (!(sh.started && !sh.force_draw && gen == sh.last_gen &&
                  sh.choice_sel == sh.last_sel &&
                  sh.menu_open == sh.last_menu_open)) {
                sh.last_gen = gen;
                sh.last_sel = sh.choice_sel;
                sh.last_menu_open = sh.menu_open;
                memcpy(sh.fb_copy, fb->px,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                if (!sh.started) {
                    fill_rect(sh.fb_copy, 0, 0, OGS2_LOGICAL_W,
                              OGS2_LOGICAL_H, ogs2_rgb565(24, 24, 64));
                    draw_text(sh.fb_copy, 60, 60, "OpenGsWin",
                              ogs2_rgb565(255, 255, 0), 3);
                    draw_text(sh.fb_copy, 60, 130, sh.status,
                              ogs2_rgb565(255, 255, 255), 2);
                } else if (ogs2_engine_menu_count(sh.eng) > 0 &&
                           !sh.menu_open &&
                           ogs2_engine_menu_hover(sh.eng) >= 0) {
                    int x, y, w, h;
                    ogs2_engine_menu_rect(
                        sh.eng, (uint32_t)ogs2_engine_menu_hover(sh.eng),
                        &x, &y, &w, &h);
                    fill_rect(sh.fb_copy, x, y, w, 3,
                              ogs2_rgb565(255, 255, 0));
                    fill_rect(sh.fb_copy, x, y + h - 3, w, 3,
                              ogs2_rgb565(255, 255, 0));
                    fill_rect(sh.fb_copy, x, y, 3, h,
                              ogs2_rgb565(255, 255, 0));
                    fill_rect(sh.fb_copy, x + w - 3, y, 3, h,
                              ogs2_rgb565(255, 255, 0));
                }
                /* 选择肢高亮由核心 SYSG003 光晕绘制，壳层不叠自创框 */
                if (sh.menu_open)
                    draw_menu(&sh, sh.fb_copy);
                /* 只在画面变化时重绘贴屏 */
                if (sh.force_draw ||
                    memcmp(sh.fb_copy, sh.fb_prev,
                           OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                    memcpy(sh.fb_prev, sh.fb_copy,
                           OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                    sh.force_draw = 0;
                    InvalidateRect(g_hwnd, NULL, FALSE);
                }
            }
        }

        if (max_frames > 0 && --max_frames == 0)
            break;
        frame_count++;
        if (sh.started &&
            (frame_count == 120 || frame_count % 600 == 0))
            system_save(&sh); /* G[100] 等尽早落盘防重走首运行；logo 本就每冷启动重播 */
        Sleep(8); /* 约 60fps 上限，变化才重绘 */
    }

    audio_shutdown();
    if (sh.started)
        system_save(&sh);
    free(sh.fb_copy);
    free(sh.fb_prev);
    free(sh.load_buf);
    ogs2_engine_free(sh.eng);
    for (i = 0; i < sh.pak_count; i++)
        free(sh.paks[i].data);
    ogs2_atlas_free(&sh.atlas);
    for (i = 0; i < OGS_LAUNCHER_MAX_GAMES; i++)
        ogs2_image_free(&sh.covers[i]);
    ogs2_fb_free(&sh.launcher_fb);
    free(sh.games);
    DeleteCriticalSection(&g_audio_cs);
    return 0;
}
