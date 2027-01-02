/* OpenGsWin Windows 壳：原生 Win32 + GDI StretchDIBits + waveOut，
   无 SDL（去 SDL 瘦身，单 exe 几百 K）。逻辑与 Linux 壳一致：
   pak 加载/存档回调/launcher 扫描/菜单/动作映射照搬，平台层替换。
   输入：鼠标（左/右/中键+滚轮+hover）/键盘；手柄不支持。
   资源根（低->高优先）：exe 同目录 game/、exe 同目录与当前目录
   平铺 pak、--game-dir。每根下子文件夹为一个游戏（game.ini 指定
   名/封面/引擎/入口/编码，见 docs/launcher.md）；旧平铺 pak 探测
   为一项。只有一个游戏时直接启动，多游戏显示启动列表。
   chs.pak 覆盖由核心保证。路径用 ANSI 版 API 与核心 char 路径
   一致（中文路径在系统 ANSI 代码页下可用）。
   文字：无 font.atlas 时核心不画字形（缺字不画），壳层在 GDI
   贴屏后用系统黑体（SimHei 优先）逐字叠加，与 iOS UILabel
   叠加同几何；有图集时核心已画，不双写。
   设置：Tab 打开移植设置面板（默认中文，可切日文/英文；编码/速度/缩放/全屏/音量/自动/跳过/存读/回想/隐藏/回标题/菜单语言，
   鼠标键盘可操作，打开时暂停推进）；原版游戏设置走主菜单
   “设置”或 F3（TITLE_B），两者互不替代。
   GsWin5：真接 core/gswin5 后端（DataPack5 多包、99 opcode、
   backlog/auto/skip、系统画面脚本压栈）；ogs2_engine 只作壳层
   设置载体（scale/encoding/volume/cfg 六项），不推进。存档落
   save_dir/SAVE/data%03d.sav + SysFlag/SysEnv/SysMsgFlag.dat。
   原生黑体叠字只用于 GsWin2；GsWin5 文字在后端帧内（图集），
   无图集时后端占位，不叠 GsWin2 的 MSG/选择肢几何。 */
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
#include "ogs_gswin5.h"
#include "ogs_launcher.h"
#include "ogs_shell_cfg.h"
#include "../linux/font_ascii.h"

#define MAX_PAKS 64

/* Tab 设置面板几何（逻辑坐标，绘制与鼠标命中共用） */
#define PANEL_X 210
#define PANEL_Y 20
#define PANEL_W 380
#define PANEL_TITLE_H 46
#define PANEL_ROW_H 30 /* 16 项不溢出 600 高 */
#define PANEL_FOOT_H 34
#define MENU_ITEMS 16 /* 14=菜单语言 15=退出 */
#define PANEL_H (PANEL_TITLE_H + MENU_ITEMS * PANEL_ROW_H + PANEL_FOOT_H)

typedef struct {
    uint8_t *data;
    size_t size;
    HANDLE file; /* mmap 时持有，NULL=堆内存 */
    HANDLE map;
} blob;

typedef struct {
    ogs2_engine *eng; /* GsWin5 时只作壳层设置载体 */
    ogs_backend *be5; /* GsWin5 后端（NULL=GsWin2 模式） */
    int gswin5_active;
    ogs2_atlas atlas;
    blob paks[MAX_PAKS];
    int pak_count;
    int have_scr;
    int has_chs; /* 有 chs.pak 时编码默认 CP936（手动改后持久化优先） */
    char status[256];
    int menu_open;
    int menu_sel;
    DWORD menu_gallery_down_ms; /* 鉴赏行按下时刻，长按判定 */
    float menu_plate_from; /* 选中板滑动起始行（浮点行号） */
    int menu_plate_ms;     /* 选中板过渡已用 ms，>=140 完成 */
    int menu_plate_fade;   /* 1=跳行淡入，0=相邻滑动不淡 */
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
    int saved_fullscreen;       /* opengswin.cfg 持久化的全屏偏好 */
    int saved_fullscreen_valid;
    int encoding_manual;        /* 用户手动改过编码（持久化优先） */
    int loading; /* 先出窗后加载期间挡输入 */
    char flash[160]; /* 命令失败等短提示（ASCII，帧内底部叠加） */
    DWORD flash_until;
    int flash_drawn;
    int menu_language;
    int long_press_cancel; /* cfg 保键，桌面右键不受影响 */          /* 系统菜单语言 zh/ja/en，默认中文 */
} shell;

/* waveOut 双缓冲（见文件后部）：launch 换引擎时暂停并持锁，
   防音频回调读到已释放的引擎/pak。 */
/* 系统菜单选中板过渡：相邻行 140ms ease-out 滑动，跳行
   （环绕/鼠标跳选）原地淡入，避免瞬移直愣。 */
#define MENU_PLATE_MS 140
static float menu_plate_pos(shell *sh)
{
    float t, e;
    if (sh->menu_plate_ms >= MENU_PLATE_MS)
        return (float)sh->menu_sel;
    t = (float)sh->menu_plate_ms / (float)MENU_PLATE_MS;
    e = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    return sh->menu_plate_from +
           ((float)sh->menu_sel - sh->menu_plate_from) * e;
}
static void menu_set_sel(shell *sh, int row)
{
    float cur;
    if (row == sh->menu_sel)
        return;
    cur = menu_plate_pos(sh);
    sh->menu_sel = row;
    /* 距离过大不长距离滑过整表，落点淡入 */
    sh->menu_plate_fade =
        (cur - (float)row > 2.0f || (float)row - cur > 2.0f);
    sh->menu_plate_from = sh->menu_plate_fade ? (float)row : cur;
    sh->menu_plate_ms = 0;
    sh->force_draw = 1;
}
static void shell_flash(shell *sh, const char *msg)
{
    snprintf(sh->flash, sizeof(sh->flash), "%s", msg);
    sh->flash_until = GetTickCount() + 2500;
    sh->force_draw = 1;
}
static void audio_pause(shell *sh);
static void audio_resume(shell *sh);
static void shell_toggle_fullscreen(shell *sh);
static void apply_saved_fullscreen(shell *sh);
static void shell_settings_save(shell *sh);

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

/* pak 内存映射（千禧年老游戏思路：低内存/慢磁盘/单核）：
   不再把几百 MB 整包读进 RAM，先读头判 magic，命中才映射，
   条目用到哪页系统才读哪页；映射失败回退整读。 */
static void blob_free(blob *b)
{
    if (b->map) {
        UnmapViewOfFile(b->data);
        CloseHandle(b->map);
        CloseHandle(b->file);
    } else
        free(b->data);
    b->data = NULL; b->size = 0; b->file = NULL; b->map = NULL;
}
static int blob_map_open(const char *path, blob *b)
{
    LARGE_INTEGER sz;
    b->file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL); /* 按序流式读，慢磁盘少寻道 */
    if (b->file != INVALID_HANDLE_VALUE &&
        GetFileSizeEx(b->file, &sz) && sz.QuadPart > 0) {
        b->map = CreateFileMappingA(b->file, NULL, PAGE_READONLY, 0, 0, NULL);
        if (b->map) {
            b->data = (uint8_t *)MapViewOfFile(b->map, FILE_MAP_READ, 0, 0, 0);
            if (b->data) { b->size = (size_t)sz.QuadPart; return 1; }
            CloseHandle(b->map); b->map = NULL;
        }
        CloseHandle(b->file); b->file = NULL;
    } else if (b->file == INVALID_HANDLE_VALUE)
        b->file = NULL;
    b->data = read_file(path, &b->size); /* 老系统/特殊文件系统回退 */
    return b->data != NULL;
}
static int blob_map_pak(const char *path, blob *b)
{
    uint8_t head[0x1C];
    FILE *f;
    memset(b, 0, sizeof(*b));
    f = fopen(path, "rb");
    if (!f) return 0;
    if (fread(head, 1, sizeof(head), f) != sizeof(head) ||
        (memcmp(head, "GswSys PACK 2.0", 15) != 0 &&
         memcmp(head, "OGS2 PACK 1.0", 13) != 0)) {
        fclose(f);
        return 0; /* 非 pak：只读了 28 字节就跳过 */
    }
    fclose(f);
    return blob_map_open(path, b);
}
/* DataPack5：只读头判 magic，命中才映射（同 GsWin2 pak 机制）。 */
static int blob_map_pak5(const char *path, blob *b)
{
    uint8_t head[0x48];
    FILE *f;
    memset(b, 0, sizeof(*b));
    f = fopen(path, "rb");
    if (!f) return 0;
    if (fread(head, 1, sizeof(head), f) != sizeof(head) ||
        memcmp(head, "DataPack5", 9) != 0) {
        fclose(f);
        return 0;
    }
    fclose(f);
    if (!blob_map_open(path, b))
        return 0;
    if (b->size < 0x48 ||
        memcmp(b->data, "DataPack5", 9) != 0) { /* 读头-映射竞态复核 */
        blob_free(b);
        return 0;
    }
    return 1;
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
    /* 原版设置画面改速度/音量走此回调落 System.sav，同步刷新
       cfg 六项，防 cfg 旧值重启时盖掉原版设置的新值 */
    shell_settings_save(sh);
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

/* ---- GsWin5 存档落盘：save_dir/SAVE/data%03d.sav（槽 0..127，
   127=快存）+ SysFlag.dat/SysEnv.dat/SysMsgFlag.dat。
   save_dir 语义与 GsWin2 一致（entry->save_dir 子目录）。 ---- */
static int write_file_bytes(const char *path, const uint8_t *data,
                            size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    if (size && fwrite(data, 1, size, f) != size) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static void gswin5_ensure_save_subdir(shell *sh)
{
    char path[PATH_MAX];
    ensure_save_dir(sh);
    snprintf(path, sizeof(path), "%s/SAVE", sh->save_dir);
    ogs_mkdir(path);
}

static void gswin5_write_system_files(shell *sh)
{
    static const char *const names[3] = {
        "SysFlag.dat", "SysEnv.dat", "SysMsgFlag.dat"
    };
    int i;
    if (!sh->gswin5_active || !sh->be5)
        return;
    gswin5_ensure_save_subdir(sh);
    for (i = 0; i < 3; i++) {
        uint8_t *buf = NULL;
        size_t size = 0;
        ogs2_err err = i == 0
            ? ogs5_backend_sysflag_bytes(sh->be5->impl, &buf, &size)
            : i == 1
            ? ogs5_backend_sysenv_bytes(sh->be5->impl, &buf, &size)
            : ogs5_backend_msgflag_bytes(sh->be5->impl, &buf, &size);
        if (err == OGS2_OK && buf) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/SAVE/%s",
                     sh->save_dir, names[i]);
            if (!write_file_bytes(path, buf, size))
                fprintf(stderr, "gswin5: write %s failed\n", path);
        }
        free(buf);
    }
}

static void gswin5_load_system_files(shell *sh)
{
    static const char *const names[3] = {
        "SysFlag.dat", "SysEnv.dat", "SysMsgFlag.dat"
    };
    int i;
    if (!sh->be5)
        return;
    for (i = 0; i < 3; i++) {
        char path[PATH_MAX];
        size_t size = 0;
        uint8_t *data;
        ogs2_err err;
        snprintf(path, sizeof(path), "%s/SAVE/%s",
                 sh->save_dir, names[i]);
        data = read_file(path, &size);
        if (!data || size == 0) {
            free(data);
            continue; /* 无系统文件：后端默认状态 */
        }
        err = i == 0
            ? ogs5_backend_sysflag_load(sh->be5->impl, data, size)
            : i == 1
            ? ogs5_backend_sysenv_load(sh->be5->impl, data, size)
            : ogs5_backend_msgflag_load(sh->be5->impl, data, size);
        if (err != OGS2_OK)
            fprintf(stderr, "gswin5: load %s failed (%d), ignored\n",
                    path, (int)err);
        free(data);
    }
}

/* 后端 save_cb：SAVE_SLOT 时进程内快照已完成，这里取容器字节
   落盘并同步系统文件；LOAD_SLOT 时先读文件填回快照槽，后端
   随后恢复（文件缺失返回 0，后端退回进程内快照）。 */
static int gswin5_save_cb(void *user, int slot, int is_load)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    if (!sh->be5 || slot < 0 || slot >= 128)
        return 0;
    snprintf(path, sizeof(path), "%s/SAVE/data%03d.sav",
             sh->save_dir, slot);
    if (is_load == 2) {
        FILE *f = fopen(path, "rb");
        if (f) fclose(f);
        return f != NULL;
    }
    if (is_load) {
        size_t size = 0;
        uint8_t *data = read_file(path, &size);
        ogs2_err err;
        if (!data || size == 0) {
            free(data);
            fprintf(stderr, "gswin5: load slot %d: no %s\n", slot, path);
            return 0;
        }
        err = ogs5_backend_load_bytes(sh->be5->impl, slot, data, size);
        free(data);
        if (err != OGS2_OK)
            fprintf(stderr, "gswin5: load slot %d failed (%d)\n",
                    slot, (int)err);
        return err == OGS2_OK;
    } else {
        uint8_t *buf = NULL;
        size_t size = 0;
        ogs2_err err = ogs5_backend_save_bytes(sh->be5->impl, slot,
                                               &buf, &size);
        int ok = 0;
        gswin5_ensure_save_subdir(sh);
        if (err == OGS2_OK && buf) {
            ok = write_file_bytes(path, buf, size);
            if (!ok)
                fprintf(stderr, "gswin5: write %s failed\n", path);
        } else
            fprintf(stderr, "gswin5: save slot %d: no snapshot (%d)\n",
                    slot, (int)err);
        free(buf);
        gswin5_write_system_files(sh);
        return ok;
    }
}

/* 拆 GsWin5 后端：write_sys 时先写一次系统文件（退出/切游戏）。
   必须在释放 pak blob 前调用（后端借 pak 指针），且 save_dir
   仍是该游戏的目录。 */
static void teardown_be5(shell *sh, int write_sys)
{
    if (write_sys)
        gswin5_write_system_files(sh);
    if (sh->be5) {
        ogs_backend_free(sh->be5);
        sh->be5 = NULL;
    }
    sh->gswin5_active = 0;
}

/* 折叠菜单/快捷键命令分发：编号与 GsWin2 同（1存2读3设置
   4回标题5回想6隐藏8自动9快进10鉴赏11退出13快存14快读）。
   返回 0 时 flash 如实提示、不推进。 */
static int shell_command(shell *sh, int cmd)
{
    int ok = (sh->gswin5_active && sh->be5)
        ? sh->be5->ops->command(sh->be5->impl, cmd)
        : ogs2_engine_command(sh->eng, cmd);
    if (!ok) {
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "Command %d not available now", cmd);
        shell_flash(sh, msg);
        fprintf(stderr, "command %d rejected (%s)\n", cmd,
                sh->gswin5_active ? "gswin5" : "gswin2");
    }
    sh->force_draw = 1;
    return ok;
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
        blob b;
        ogs2_pak_kind kind;
        if (fd.cFileName[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, fd.cFileName);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (strcmp(fd.cFileName, "font.atlas") == 0) {
            size_t size = 0;
            uint8_t *data = sh->atlas.data ? NULL : read_file(path, &size);
            if (data && ogs2_atlas_load(data, size, &sh->atlas) != OGS2_OK)
                free(data);
            continue; /* atlas 持有 data，退出时释放 */
        }
        if (sh->pak_count >= MAX_PAKS || !blob_map_pak(path, &b))
            continue; /* 只认 PAK，散文件/存档只读头就跳过 */
        kind = kind_for_name(fd.cFileName);
        if (ogs2_engine_add_pak(sh->eng, kind, b.data, b.size) != OGS2_OK) {
            blob_free(&b);
            continue;
        }
        sh->paks[sh->pak_count++] = b;
        if (kind == OGS2_PAK_SCR || kind == OGS2_PAK_CHS)
            sh->have_scr = 1;
        if (kind == OGS2_PAK_CHS)
            sh->has_chs = 1;
        fprintf(stderr, "pak %s kind=%d size=%lu\n", path, (int)kind,
                (unsigned long)b.size);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* GsWin5 资源根一层收集（depth 0，子文件夹是别的游戏不串包）：
   文件名字序收全部 DataPack5（低->高根由调用方顺序保证，
   attach_paks 按此序判优先）+ font.atlas（高优先根覆盖，
   同 iOS launchGsWin5）。GsWin2 包头在此忽略并记日志。 */
static void load_dir5(shell *sh, const char *dir)
{
    char pattern[PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char **names = NULL;
    int count = 0, cap = 0, i;
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        char path[PATH_MAX];
        struct stat st;
        if (fd.cFileName[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, fd.cFileName);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (count >= cap) {
            char **grown;
            cap = cap ? cap * 2 : 32;
            grown = (char **)realloc(names, sizeof(char *) * (size_t)cap);
            if (!grown)
                break;
            names = grown;
        }
        names[count] = (char *)malloc(strlen(fd.cFileName) + 1);
        if (!names[count])
            break;
        strcpy(names[count], fd.cFileName);
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (count > 1)
        qsort(names, (size_t)count, sizeof(char *), cmp_name);
    for (i = 0; i < count; i++) {
        char path[PATH_MAX];
        blob b;
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (_stricmp(names[i], "font.atlas") == 0) {
            size_t size = 0;
            uint8_t *data = read_file(path, &size);
            if (data) {
                ogs2_atlas tmp;
                memset(&tmp, 0, sizeof(tmp));
                if (ogs2_atlas_load(data, size, &tmp) == OGS2_OK) {
                    ogs2_atlas_free(&sh->atlas);
                    sh->atlas = tmp; /* atlas 持有 data */
                    fprintf(stderr, "font.atlas %s OK\n", path);
                } else
                    free(data);
            }
            continue;
        }
        if (sh->pak_count >= MAX_PAKS) {
            fprintf(stderr, "gswin5: too many packs, skip %s\n", path);
            continue;
        }
        if (!blob_map_pak5(path, &b)) {
            /* GsWin2 包混在 GsWin5 目录：忽略并提示（只读头） */
            uint8_t head[15];
            FILE *f = fopen(path, "rb");
            if (f) {
                if (fread(head, 1, sizeof(head), f) == sizeof(head) &&
                    (memcmp(head, "GswSys PACK 2.0", 15) == 0 ||
                     memcmp(head, "OGS2 PACK 1.0", 13) == 0))
                    fprintf(stderr,
                            "pak %s is GsWin2, ignored in GsWin5 launch\n",
                            path);
                fclose(f);
            }
            continue;
        }
        sh->paks[sh->pak_count++] = b;
        fprintf(stderr, "DataPack5 %s size=%lu\n", path,
                (unsigned long)b.size);
    }
    for (i = 0; i < count; i++)
        free(names[i]);
    free(names);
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

/* 移植壳设置持久化：六项（编码/速度/缩放/全屏/音量/菜单
   语言）放每游戏存档目录 opengswin.cfg，重启读回且优先于
   System.sav；速度/音量另镜像 System.sav config 260/268
   保 PC 互通（原版设置改动经 system_write_cb 同步 cfg）。
   兼容读旧 opengswin.ini（逐键兜底，cfg 优先），写一律 cfg。
   返回 bit0=有手动编码记录（优先于 chs 默认 CP936 与 ini 编码）。 */
static void shell_settings_apply_text(shell *sh, const char *text,
                                      int *have_encoding)
{
    ogs_shell_cfg cfg;
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    ogs_shell_cfg_init(&cfg);
    ogs_shell_cfg_parse(text, &cfg);
    if (cfg.encoding >= 0) {
        st->encoding = (ogs2_text_encoding)cfg.encoding;
        *have_encoding = 1;
        sh->encoding_manual = 1;
    }
    if (cfg.text_speed_level >= 0) {
        st->text_speed_level = cfg.text_speed_level;
        st->text_speed = cfg.text_speed_level * 20;
    }
    if (cfg.scale >= 0)
        st->scale = (ogs2_scale_mode)cfg.scale;
    if (cfg.volume >= 0)
        st->volume = cfg.volume;
    if (cfg.fullscreen >= 0) {
        sh->saved_fullscreen = cfg.fullscreen;
        sh->saved_fullscreen_valid = 1;
    }
    if (cfg.menu_language >= 0)
        sh->menu_language = cfg.menu_language;
    if (cfg.long_press_cancel >= 0)
        sh->long_press_cancel = cfg.long_press_cancel;
}

/* 系统推断编码：Windows 代码页 936/932 优先，其余看 locale 环境 */
static int system_encoding(void)
{
    UINT acp = GetACP();
    int v;
    if (acp == 936) return 1;
    if (acp == 932) return 0;
    v = ogs_encoding_from_locale(getenv("LANG"));
    if (v < 0) v = ogs_encoding_from_locale(getenv("LC_ALL"));
    return v;
}
static int shell_settings_load(shell *sh)
{
    /* base cfg 先读（平铺/game 布局切换不丢手动编码），
       每游戏 save_dir 的 ini/cfg 后读覆盖 */
    const char *dirs[3];
    static const char *const names[3] = { "opengswin.cfg",
                                          "opengswin.ini",
                                          "opengswin.cfg" };
    int have_encoding = 0;
    int i;
    dirs[0] = sh->base_save_dir;
    dirs[1] = sh->save_dir;
    dirs[2] = sh->save_dir;
    sh->saved_fullscreen_valid = 0;
    for (i = 0; i < 3; i++) {
        char path[PATH_MAX];
        size_t size = 0;
        uint8_t *data;
        if (i == 0 && strcmp(dirs[0], dirs[2]) == 0)
            continue;
        snprintf(path, sizeof(path), "%s/%s", dirs[i], names[i]);
        data = read_file(path, &size);
        if (data) {
            char *text = (char *)malloc(size + 1);
            if (text) {
                memcpy(text, data, size);
                text[size] = '\0';
                shell_settings_apply_text(sh, text, &have_encoding);
                free(text);
            }
            free(data);
        }
    }
    return have_encoding;
}

static void shell_settings_save(shell *sh)
{
    char path[PATH_MAX];
    FILE *f;
    ogs2_settings *st;
    if (!sh->started)
        return; /* 未启动时编码还是默认值，写盘会污染手动记录 */
    ensure_save_dir(sh);
    st = ogs2_engine_settings(sh->eng);
    {
        ogs_shell_cfg cfg;
        char text[512];
        int n, d;
        ogs_shell_cfg_init(&cfg);
        if (sh->encoding_manual)
            cfg.encoding = (int)st->encoding;
        cfg.text_speed_level = st->text_speed_level;
        cfg.scale = (int)st->scale;
        cfg.volume = st->volume;
        cfg.fullscreen = sh->fullscreen ? 1 : 0;
        cfg.menu_language = sh->menu_language;
        cfg.long_press_cancel = sh->long_press_cancel;
        n = ogs_shell_cfg_format(&cfg, text, sizeof(text));
        /* 每游戏目录 + base 目录双写：布局切换/换包不丢设置 */
        for (d = 0; d < 2 && n > 0; d++) {
            const char *dir = d ? sh->base_save_dir : sh->save_dir;
            if (d && strcmp(dir, sh->save_dir) == 0)
                continue;
            snprintf(path, sizeof(path), "%s/opengswin.cfg", dir);
            f = fopen(path, "w");
            if (f) {
                fwrite(text, 1, (size_t)n, f);
                fclose(f);
            }
        }
    }
}

/* 重建引擎并加载选中游戏的全部资源根（低->高优先，旧合并顺序）。 */
static HWND g_hwnd;
static WCHAR g_pending_title[256];

/* 窗口标题走 ini 游戏名（原版标题是游戏名），不是 OpenGsWin；
   ini 名 UTF-8 优先、失败按 CP936 解。自动启动在建窗前先存
   pending，建窗后补设。 */
static void set_pending_title(const ogs_launcher_entry *entry)
{
    int n;
    if (!entry->name[0])
        return;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                            entry->name, -1, g_pending_title, 256);
    if (n <= 0)
        n = MultiByteToWideChar(936, 0, entry->name, -1,
                                g_pending_title, 256);
    if (n > 0 && g_hwnd)
        SetWindowTextW(g_hwnd, g_pending_title);
}

static int launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    int i;
    audio_pause(sh);
    teardown_be5(sh, 1); /* 切回 GsWin2：先写 GsWin5 系统文件再拆 */
    for (i = 0; i < sh->pak_count; i++)
        blob_free(&sh->paks[i]);
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    ogs2_engine_free(sh->eng);
    sh->eng = ogs2_engine_new();
    if (!sh->eng) {
        sh->started = 0;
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
    /* 编码优先级：用户手动改过（opengswin.cfg）> 有 chs.pak
       自动 CP936（汉化包字节是 GBK，CP932 解会乱码）> ini 编码
       > 默认 CP932。截图真机即 chs 在场却 CP932 的情况。 */
    if (!shell_settings_load(sh)) {
        if (sh->has_chs)
            ogs2_engine_settings(sh->eng)->encoding =
                OGS2_ENCODING_CP936;
        else if (!entry->has_encoding && system_encoding() >= 0)
            ogs2_engine_settings(sh->eng)->encoding =
                (ogs2_text_encoding)system_encoding();
    }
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
    set_pending_title(entry);
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->force_draw = 1;
    apply_saved_fullscreen(sh);
    fprintf(stderr, "launched %s (%s)\n", entry->name, entry->id);
    return 1;
}

/* GsWin5 启动：资源根低->高、本层文件名字序收 DataPack5 +
   font.atlas，核心 attach_paks 选含入口脚本的最高优先包作
   脚本包。ogs2_engine 只作设置载体。失败回列表并说明原因。 */
static int launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    const char *entry_script = entry->entry_script[0]
        ? entry->entry_script : "SysEntry";
    int i, n, script_idx = -1;
    const uint8_t **datas;
    size_t *sizes;
    ogs2_err err;
    ogs2_settings *st;
    audio_pause(sh);
    teardown_be5(sh, 1); /* 切游戏：上一 GsWin5 先写系统文件 */
    for (i = 0; i < sh->pak_count; i++)
        blob_free(&sh->paks[i]);
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    ogs2_engine_free(sh->eng);
    sh->eng = ogs2_engine_new(); /* 只作壳层设置载体 */
    sh->started = 0;
    if (!sh->eng) {
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: out of memory", entry->name);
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
    fprintf(stderr,
            "launch %s (%s) engine=gswin5 entry=%s save_dir=%s\n",
            entry->name, entry->id, entry_script, sh->save_dir);
    for (i = 0; i < entry->root_count; i++)
        load_dir5(sh, entry->roots[i]);
    sh->be5 = ogs_backend_new(&ogs_gswin5_ops);
    if (!sh->be5) {
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: GsWin5 backend creation failed", entry->name);
        audio_resume(sh);
        return 0;
    }
    n = sh->pak_count;
    datas = (const uint8_t **)malloc(sizeof(*datas) *
                                     (size_t)(n > 0 ? n : 1));
    sizes = (size_t *)malloc(sizeof(*sizes) * (size_t)(n > 0 ? n : 1));
    if (!datas || !sizes) {
        free(datas);
        free(sizes);
        teardown_be5(sh, 0);
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: out of memory", entry->name);
        audio_resume(sh);
        return 0;
    }
    for (i = 0; i < n; i++) {
        datas[i] = sh->paks[i].data;
        sizes[i] = sh->paks[i].size;
    }
    err = ogs5_backend_attach_paks(sh->be5->impl, datas, sizes, n,
                                   entry_script, &script_idx);
    free(datas);
    free(sizes);
    if (err != OGS2_OK) {
        teardown_be5(sh, 0);
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: no DataPack5 pack contains entry script %s "
                 "(%d DataPack5 found)", entry->name, entry_script, n);
        fprintf(stderr, "launch %s failed: attach_paks err=%d "
                "entry=%s packs=%d\n", entry->id, (int)err,
                entry_script, n);
        audio_resume(sh);
        return 0;
    }
    fprintf(stderr, "gswin5 script pack index=%d entry=%s packs=%d\n",
            script_idx, entry_script, n);
    sh->gswin5_active = 1;
    sh->started = 1;
    /* 编码：手动 cfg > ini > 默认 CP936（外传中文版字节为 GBK）。
       cfg 六项（编码/速度/缩放/全屏/音量/菜单语言）照旧读回；
       GsWin5 无 System.sav，cfg 是壳设置唯一持久层。 */
    st = ogs2_engine_settings(sh->eng);
    st->encoding = entry->has_encoding ? entry->encoding
                                       : OGS2_ENCODING_CP936;
    shell_settings_load(sh);
    ogs5_backend_set_atlas(sh->be5->impl,
                           sh->atlas.data ? &sh->atlas : NULL);
    ogs5_backend_set_encoding(sh->be5->impl, (int)st->encoding);
    ogs5_backend_set_volume(sh->be5->impl, st->volume);
    ogs5_backend_set_save_cb(sh->be5->impl, gswin5_save_cb, sh);
    gswin5_load_system_files(sh); /* SAVE/ 系统文件读回，失败忽略 */
    sh->launcher_active = 0;
    set_pending_title(entry);
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->last_gen = 0;
    sh->force_draw = 1;
    apply_saved_fullscreen(sh);
    audio_resume(sh);
    fprintf(stderr, "launched %s (%s) gswin5\n", entry->name, entry->id);
    return 1;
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

/* Tab 面板调整：dir=-1/+1；返回 1 表示退出游戏。
   六项（编码/速度/缩放/全屏/音量/菜单语言）持久化
   opengswin.cfg，速度/音量另镜像 System.sav 原版字段，
   改完即时生效并落盘。 */
static int menu_adjust(shell *sh, int dir)
{
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    switch (sh->menu_sel) {
    case 0:
        st->encoding = (ogs2_text_encoding)((st->encoding + dir + 3) % 3);
        sh->encoding_manual = 1;
        if (sh->gswin5_active && sh->be5)
            ogs5_backend_set_encoding(sh->be5->impl, (int)st->encoding);
        break;
    case 1: /* 文字速度档位 0..3，与原版 tick 表一致 */
        st->text_speed_level += dir;
        if (st->text_speed_level < 0) st->text_speed_level = 0;
        if (st->text_speed_level > 3) st->text_speed_level = 3;
        st->text_speed = st->text_speed_level * 20;
        break;
    case 2:
        st->scale = st->scale == OGS2_SCALE_FIT ? OGS2_SCALE_INTEGER
                                                : OGS2_SCALE_FIT;
        break;
    case 3:
        shell_toggle_fullscreen(sh);
        break;
    case 4:
        st->volume += dir * 10;
        if (st->volume < 0) st->volume = 0;
        if (st->volume > 100) st->volume = 100;
        if (sh->gswin5_active && sh->be5)
            ogs5_backend_set_volume(sh->be5->impl, st->volume);
        else
            ogs2_engine_apply_volume(sh->eng);
        break;
    case 5:
        if (sh->gswin5_active) shell_command(sh, 8);
        else ogs2_engine_toggle_auto(sh->eng);
        break;
    case 6:
        if (sh->gswin5_active) shell_command(sh, 9);
        else ogs2_engine_toggle_skip(sh->eng);
        break;
    case 7: case 8: case 9: case 10: case 11: case 12: case 13: {
        /* 存档/读档/回想/隐藏窗口/回标题/原版设置：成功才关面板，
           被原版谓词挡下（转场/选择中等）保持面板不误关 */
        static const int cmds[7] = {1, 2, 5, 6, 4, 10, 3};
        /* dir=2 鉴赏长按/Shift 后门：强制进+全解锁（不写存档） */
        if (shell_command(sh, sh->menu_sel == 12 && dir == 2
                              ? 16 : cmds[sh->menu_sel - 7]))
            sh->menu_open = 0;
        break;
    }
    case 14: /* 菜单语言左右切换，即时生效 */
        sh->menu_language =
            (ogs_menu_lang_clamp(sh->menu_language) + dir + 3) % 3;
        break;
    default: /* 15=退出 */
        if (dir != 0)
            return 1;
        break;
    }
    sh->force_draw = 1;
    shell_settings_save(sh);
    if (sh->started && !sh->gswin5_active)
        system_save(sh); /* GsWin5 系统文件在存档/退出/切游戏时写 */
    return 0;
}

/* 确认键：折叠菜单开则调整/退出；光标态只确认 hover（原版
   confirm 只选 hover，无 hover 不误选）；backlog 确认悬停条目/
   箭头；否则点按推进。 */
static int action_confirm(shell *sh)
{
    if (sh->menu_open)
        return menu_adjust(sh, 1);
    if (sh->gswin5_active && sh->be5) {
        sh->be5->ops->tap(sh->be5->impl,
                          OGS2_LOGICAL_W / 2, OGS2_LOGICAL_H / 2);
        sh->force_draw = 1;
        return 0;
    }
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
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->cancel(sh->be5->impl, 400, 300);
    else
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
            menu_set_sel(sh, (sh->menu_sel + dir + MENU_ITEMS) % MENU_ITEMS);
    } else if (sh->gswin5_active && sh->be5) {
        /* GsWin5 上下=wheel（菜单/backlog 光标由后端 wheel 处理） */
        if (vertical)
            sh->be5->ops->wheel(sh->be5->impl, dir, 400, 300);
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
    /* 标题/游戏名无图集时 paint 里 GDI 黑体叠加（中文名不乱码），
       帧缓冲只留底部英文状态行 */
    (void)i;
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
static int g_running = 1;

static void audio_fill(shell *sh, int16_t *out, size_t frames)
{
    if (sh && sh->gswin5_active && sh->be5)
        ogs5_backend_audio_render(sh->be5->impl, out, frames);
    else if (sh && sh->eng)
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
    if (sh->gswin5_active && sh->be5)
        ogs5_backend_set_volume(sh->be5->impl,
                                ogs2_engine_settings(sh->eng)->volume);
    else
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

/* ---- 系统黑体文字叠加（无 font.atlas 时） ----
   根因：核心 draw_text_run 靠字形图集画字，缺图集时
   ogs2_text_draw_glyph 直接不画（防占位框双写）；iOS 壳有
   UILabel 原生叠加，Windows 壳此前没有，于是正文/名字/选择肢/
   backlog/菜单说明全无字。现按 iOS 同几何用 GDI 系统字体逐字
   叠加：SimHei（黑体）优先，缺失回退微软雅黑/MS Gothic/宋体。
   逐字固定步进（全角24/半角12、行高26、21全角/行、禁则挂行末）
   与核心 draw_text_run_alpha 一致，不靠比例字体自然换行。 */
static WCHAR g_face[64];
static int g_face_ready;
static HFONT g_fonts[6];
static int g_font_px[6];

static int CALLBACK face_enum_cb(const LOGFONTW *lf,
                                 const TEXTMETRICW *tm, DWORD type,
                                 LPARAM lp)
{
    (void)lf; (void)tm; (void)type;
    *(int *)lp = 1;
    return 0;
}

static const WCHAR *pick_face(void)
{
    static const WCHAR *names[] = {
        L"SimHei", L"Microsoft YaHei", L"MS Gothic", L"SimSun", NULL
    };
    int i;
    if (g_face_ready)
        return g_face;
    g_face_ready = 1;
    wcscpy(g_face, L"SimHei");
    for (i = 0; names[i]; i++) {
        LOGFONTW lf;
        HDC dc = GetDC(NULL);
        int found = 0;
        memset(&lf, 0, sizeof(lf));
        lf.lfCharSet = DEFAULT_CHARSET;
        wcsncpy(lf.lfFaceName, names[i], 31);
        if (dc) {
            EnumFontFamiliesExW(dc, &lf, face_enum_cb,
                                (LPARAM)&found, 0);
            ReleaseDC(NULL, dc);
        }
        if (found) {
            wcsncpy(g_face, names[i], 63);
            break;
        }
    }
    fprintf(stderr, "text font: %ls\n", g_face);
    return g_face;
}

static HFONT get_font(HDC hdc, int px)
{
    int i, slot = 0;
    if (px < 8)
        px = 8;
    for (i = 0; i < 6; i++) {
        if (g_fonts[i] && g_font_px[i] == px)
            return g_fonts[i];
        if (!g_fonts[i]) {
            slot = i;
            break;
        }
        slot = i;
    }
    if (g_fonts[slot]) {
        /* 淘汰前先解除选择：删仍选中的 GDI 对象是未定义行为
           （GPT GDI 检查高优先级项） */
        SelectObject(hdc, GetStockObject(SYSTEM_FONT));
        DeleteObject(g_fonts[slot]);
    }
    g_fonts[slot] = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                CLIP_DEFAULT_PRECIS,
                                ANTIALIASED_QUALITY,
                                DEFAULT_PITCH | FF_DONTCARE,
                                pick_face());
    g_font_px[slot] = px;
    return g_fonts[slot];
}

/* 原始字节 -> Unicode 并剥控制码（与 iOS decodeText+cleanText
   一致）：CP932=932/CP936=936/UTF-8；CP936 时 ∮(U+222E) 还原
   ♪(U+266A)（yami 封包占位符，原版靠 TextOutW hook 还原）。
   返回宽字符数，out 由调用方 free。 */
static WCHAR *decode_wide(ogs2_text_encoding enc, const uint8_t *bytes,
                          size_t len, int *out_len)
{
    UINT cp = enc == OGS2_ENCODING_CP936 ? 936
              : enc == OGS2_ENCODING_UTF8 ? CP_UTF8 : 932;
    int n, i, m;
    WCHAR *buf;
    *out_len = 0;
    if (!bytes || len == 0)
        return NULL;
    n = MultiByteToWideChar(cp, 0, (LPCSTR)bytes, (int)len, NULL, 0);
    if (n <= 0)
        return NULL;
    buf = (WCHAR *)malloc((size_t)(n + 1) * sizeof(WCHAR));
    if (!buf)
        return NULL;
    n = MultiByteToWideChar(cp, 0, (LPCSTR)bytes, (int)len, buf, n);
    if (n <= 0) {
        free(buf);
        return NULL;
    }
    m = 0;
    for (i = 0; i < n; i++) {
        if (buf[i] == L'#' && i + 1 < n &&
            wcschr(L"FBN DSMW", buf[i + 1]) && buf[i + 1] != L' ') {
            i++; /* #F/#B/#N/#D/#S/#M/#W 零宽，不占逐字进度 */
            continue;
        }
        if (enc == OGS2_ENCODING_CP936 && buf[i] == 0x222E)
            buf[i] = 0x266A; /* ∮ -> ♪ */
        buf[m++] = buf[i];
    }
    buf[m] = 0;
    *out_len = m;
    return buf;
}

static int wide_step(WCHAR c)
{
    if (c < 0x80 || (c >= 0xFF61 && c <= 0xFF9F))
        return 12; /* ASCII/半角片假名 */
    return 24;
}

static int wide_kinsoku(WCHAR c)
{
    return wcschr(L"、。・！？」』】）］｝，．：；…‥ー"
                  L"ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮ",
                  c) != NULL;
}

/* 画一段文本，几何镜像核心 draw_text_run_alpha：start/shown 只计
   显示字符（控制码已剥），每页 4 行截断。dst 为贴屏矩形，
   scale=dst宽/800。 */
static void draw_run_gdi(HDC hdc, const RECT *dst, double scale,
                         const uint8_t *text, size_t len,
                         size_t start, size_t shown,
                         int x0, int y0, COLORREF color, int shadow)
{
    int n = 0, i, cx = 0, cy = 0;
    size_t count = 0;
    WCHAR *s = decode_wide(ogs2_engine_settings(g_sh->eng)->encoding,
                           text, len, &n);
    HFONT font;
    if (!s)
        return;
    font = get_font(hdc, (int)(OGS2_MSG_FONT_PX * scale + 0.5));
    SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    for (i = 0; i < n && count < shown; i++) {
        WCHAR c = s[i];
        int units = 1, step;
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n)
            units = 2; /* 代理对算一个显示字符 */
        count++;
        if (count <= start) {
            i += units - 1;
            continue;
        }
        if (c == L'\n') {
            cx = 0;
            cy++;
            continue;
        }
        if (c == L'\r')
            continue;
        step = wide_step(c);
        if (cx + step > OGS2_MSG_COLS * OGS2_MSG_STEP_FULL &&
            !wide_kinsoku(c)) {
            cx = 0;
            cy++;
        }
        if (cy >= 4)
            break;
        {
            int px = dst->left + (int)((x0 + cx) * scale);
            int py = dst->top + (int)((y0 + cy * OGS2_MSG_LINE_H) * scale);
            if (shadow) {
                int off = (int)(2 * scale + 0.5);
                if (off < 1)
                    off = 1;
                SetTextColor(hdc, RGB(32, 32, 32));
                TextOutW(hdc, px + off, py + off, s + i, units);
            }
            SetTextColor(hdc, color);
            TextOutW(hdc, px, py, s + i, units);
        }
        cx += step;
        i += units - 1;
    }
    free(s);
}

/* 确认框打开时核心已把帧以黑 alpha160 压暗（保留 96/256），壳层叠加正文同步
   灰显（原版正文保留灰显，2026-12-31 对比图）。 */
/* keep: 保留亮度分子/256（确认框 96、backlog 128、常态 256） */
static COLORREF argb_color_dim(uint32_t argb, int keep)
{
    int r = (argb >> 16) & 255, g = (argb >> 8) & 255, b = argb & 255;
    r = r * keep / 256; g = g * keep / 256; b = b * keep / 256;
    return RGB(r, g, b);
}

/* 游戏文字叠加：MSG 名字/正文/#B 第二流、菜单说明、选择肢、
   backlog，与 iOS presentFrame/refreshChoices 同门控同几何。
   有 font.atlas 时核心已画字，调用方不进这里防双写。 */
static void draw_game_text_gdi(HDC hdc, const RECT *dst, double scale)
{
    shell *sh = g_sh;
    ogs2_engine *eng = sh->eng;
    int shadow = ogs2_engine_settings(eng)->text_shadow;
    if (ogs2_engine_msg_visible(eng)) {
        size_t len, len2, name_len;
        const uint8_t *text = ogs2_engine_msg_text(eng, &len);
        const uint8_t *text2 = ogs2_engine_msg_text2(eng, &len2);
        const uint8_t *name = ogs2_engine_msg_name(eng, &name_len);
        int x0 = ogs2_engine_msg_text_x(eng);
        COLORREF color = argb_color_dim(ogs2_engine_msg_color(eng),
            ogs2_engine_confirm_active(eng) ? 96
            : ogs2_engine_backlog_active(eng) ? 128 : 256);
        int body_y = OGS2_MSG_TEXT_Y;
        if (name) {
            /* 【名字】瞬显，名字行 y=456，正文下移一行 */
            uint8_t buf[160];
            size_t n = 0;
            ogs2_text_encoding enc =
                ogs2_engine_settings(eng)->encoding;
            if (name_len + 8 < sizeof(buf)) {
                if (enc == OGS2_ENCODING_UTF8) {
                    memcpy(buf, "\xE3\x80\x90", 3); n = 3;
                    memcpy(buf + n, name, name_len); n += name_len;
                    memcpy(buf + n, "\xE3\x80\x91", 3); n += 3;
                } else if (enc == OGS2_ENCODING_CP936) {
                    buf[n++] = 0xA1; buf[n++] = 0xBE;
                    memcpy(buf + n, name, name_len); n += name_len;
                    buf[n++] = 0xA1; buf[n++] = 0xBF;
                } else {
                    buf[n++] = 0x81; buf[n++] = 0x79;
                    memcpy(buf + n, name, name_len); n += name_len;
                    buf[n++] = 0x81; buf[n++] = 0x7A;
                }
                draw_run_gdi(hdc, dst, scale, buf, n, 0, (size_t)-1,
                             x0, OGS2_MSG_TEXT_Y, color, shadow);
            }
            body_y += OGS2_MSG_LINE_H;
        }
        draw_run_gdi(hdc, dst, scale, text, len,
                     ogs2_engine_msg_page_start(eng),
                     ogs2_engine_msg_shown1(eng),
                     x0, body_y, color, shadow);
        if (text2)
            draw_run_gdi(hdc, dst, scale, text2, len2, 0,
                         ogs2_engine_msg_shown2(eng),
                         x0, 508, argb_color_dim(ogs2_engine_msg_color2(eng),
                                                ogs2_engine_confirm_active(eng)),
                         shadow);
    }
    {
        size_t desc_len = 0;
        const uint8_t *desc = ogs2_engine_menu_desc(eng, &desc_len);
        if (desc) {
            int dx = 235, dy = 500;
            ogs2_engine_menu_desc_pos(eng, &dx, &dy);
            draw_run_gdi(hdc, dst, scale, desc, desc_len, 0, (size_t)-1,
                         dx, dy, RGB(250, 250, 250), shadow);
        }
    }
    if (ogs2_engine_title_active(eng) == 0 &&
        !ogs2_engine_book_active(eng)) {
        uint32_t i, count = ogs2_engine_choice_count(eng);
        for (i = 0; i < count; i++) {
            int rx, ry, rw, rh, factor, alpha;
            const uint8_t *text;
            size_t len;
            int n = 0, j, cx;
            WCHAR *s;
            int dw, dh, tx, ty, cell_px;
            COLORREF color;
            if (ogs2_engine_choice_text(eng, i, &text, &len) != OGS2_OK)
                continue;
            ogs2_engine_choice_rect(eng, i, &rx, &ry, &rw, &rh);
            factor = ogs2_engine_choice_factor(eng, i);
            if (factor <= 0)
                continue;
            alpha = factor > 255 ? 255 : factor;
            if (ogs2_engine_backlog_active(eng))
                alpha /= 2; /* backlog 快照压暗一半 */
            /* 居中公式与核心 draw_choice_text 一致（字节长）；
               文字随底图同 factor 缩放，alpha 以压暗近似 */
            dw = rw * factor / 256; if (dw < 1) dw = 1;
            dh = rh * factor / 256; if (dh < 1) dh = 1;
            tx = (rw - 24 * (int)len / 2) / 2;
            ty = (rh - 24) / 2;
            cx = rx + (rw - dw) / 2 + tx * factor / 256;
            cell_px = (int)(24 * factor / 256 * scale + 0.5);
            SelectObject(hdc, get_font(hdc, cell_px));
            SetBkMode(hdc, TRANSPARENT);
            { uint32_t col = ogs2_engine_choice_color(eng, i);
              color = RGB((int)((col >> 16) & 255) * alpha / 255,
                          (int)((col >> 8) & 255) * alpha / 255,
                          (int)(col & 255) * alpha / 255); }
            s = decode_wide(ogs2_engine_settings(eng)->encoding,
                            text, len, &n);
            if (!s)
                continue;
            for (j = 0; j < n; j++) {
                int step = wide_step(s[j]) * factor / 256;
                int px = dst->left + (int)(cx * scale);
                int py = dst->top +
                    (int)((ry + (rh - dh) / 2 + ty * factor / 256) * scale);
                if (step < 1)
                    step = 1;
                if (shadow && alpha >= 200) {
                    int off = (int)(2 * scale + 0.5);
                    if (off < 1) off = 1;
                    SetTextColor(hdc, RGB(32, 32, 32));
                    TextOutW(hdc, px + off, py + off, s + j, 1);
                }
                SetTextColor(hdc, color);
                TextOutW(hdc, px, py, s + j, 1);
                cx += step;
            }
            free(s);
        }
    }
    if (ogs2_engine_backlog_active(eng)) {
        int i;
        for (i = 0; i < 3; i++) {
            const uint8_t *text;
            size_t len;
            int bx, by, bw, bh;
            if (!ogs2_engine_backlog_entry(eng, i, &text, &len))
                continue;
            ogs2_engine_backlog_rect(eng, i, &bx, &by, &bw, &bh);
            draw_run_gdi(hdc, dst, scale, text, len, 0, (size_t)-1,
                         bx, by,
                         i == ogs2_engine_backlog_hover(eng)
                             ? RGB(255, 98, 98) : RGB(255, 255, 255),
                         0); /* 原版条目无阴影 */
        }
    }
}


/* GsWin5 无 font.atlas 时 GDI 叠字（此前被排除，正文全无字）：
   几何与后端/PSV 一致，正文 52,448、选择肢 220、回想 64,56+k*102。 */
static void draw_gs5_text_gdi(HDC hdc, const RECT *dst, double scale)
{
    shell *sh = g_sh;
    ogs5_backend_state bst;
    int shadow = ogs2_engine_settings(sh->eng)->text_shadow;
    int i;
    if (!sh->be5) return;
    ogs5_backend_get_state(sh->be5->impl, &bst);
    if (bst.backlog_active) {
        for (i = 0; i < 5; i++) {
            char text[512];
            if (ogs5_backend_backlog_entry(sh->be5->impl, i, text,
                                          sizeof(text), NULL, 0))
                draw_run_gdi(hdc, dst, scale, (const uint8_t *)text,
                             strlen(text), 0, (size_t)-1, 64,
                             56 + i * 102, RGB(250,250,250), shadow);
        }
        return;
    }
    if (bst.wait_kind == OGS5_WAIT_SEL) {
        int count = 0, bh = 36, y0;
        char text[512];
        while (ogs5_backend_sel_text(sh->be5->impl, count, text,
                                     sizeof(text))) count++;
        y0 = (600 - count * (bh + 8)) / 2;
        for (i = 0; i < count; i++)
            if (ogs5_backend_sel_text(sh->be5->impl, i, text, sizeof(text)))
                /* 悬停底板 SYSSELWND2 为白板，文字须深色 */
                draw_run_gdi(hdc, dst, scale, (const uint8_t *)text,
                             strlen(text), 0, (size_t)-1, 220,
                             y0 + i * (bh + 8) + 6,
                             i == bst.sel_hover ? RGB(32,32,64)
                                                : RGB(250,250,250),
                             shadow && i != bst.sel_hover);
    }
    if (bst.msg_text[0] && bst.wait_kind == OGS5_WAIT_MSG)
        draw_run_gdi(hdc, dst, scale, (const uint8_t *)bst.msg_text,
                     strlen(bst.msg_text), 0, (size_t)-1, 52, 448,
                     RGB(250,250,250), shadow);
}

/* 启动列表游戏名（ini 名字多为 UTF-8，失败回退 CP936） */
static void draw_launcher_text_gdi(HDC hdc, const RECT *dst, double scale)
{
    shell *sh = g_sh;
    int i;
    SelectObject(hdc, get_font(hdc, (int)(22 * scale + 0.5)));
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(232, 220, 190));
    TextOutW(hdc, dst->left + (int)(24 * scale),
             dst->top + (int)(14 * scale), L"OpenGsWin", 9);
    for (i = 0; i < sh->ui.count; i++) {
        int x, y, w, h, n;
        const ogs_launcher_entry *e;
        WCHAR buf[128];
        if (!ogs_launcher_ui_card_rect(&sh->ui, i, &x, &y, &w, &h))
            continue;
        e = &sh->games->entries[sh->ui.visible[i]];
        n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e->name,
                                -1, buf, 127);
        if (n <= 0)
            n = MultiByteToWideChar(936, 0, e->name, -1, buf, 127);
        if (n <= 0)
            continue;
        SelectObject(hdc, get_font(hdc, (int)(17 * scale + 0.5)));
        SetTextColor(hdc, RGB(245, 242, 235));
        TextOutW(hdc, dst->left + (int)((x + 8) * scale),
                 dst->top + (int)((y + h - 50) * scale), buf, n - 1);
        SelectObject(hdc, get_font(hdc, (int)(13 * scale + 0.5)));
        SetTextColor(hdc, RGB(170, 170, 190));
        {
            const WCHAR *eng_name =
                e->engine == OGS_VERSION_GSWIN5 ? L"GsWin5" :
                e->engine == OGS_VERSION_GSWIN2 ? L"GsWin2" : L"?";
            TextOutW(hdc, dst->left + (int)((x + 8) * scale),
                     dst->top + (int)((y + h - 28) * scale), eng_name,
                     (int)wcslen(eng_name));
        }
    }
}

/* ---- Tab 移植设置面板（保留原菜单功能，视觉重做） ----
   深色半透明圆角面板、细金边、选中行柔和高亮、标签左值右、
   底部小字提示；系统黑体中文标签。逻辑坐标几何与鼠标命中共用。 */

static int panel_row_at(int lx, int ly)
{
    int row;
    if (lx < PANEL_X || lx >= PANEL_X + PANEL_W ||
        ly < PANEL_Y + PANEL_TITLE_H ||
        ly >= PANEL_Y + PANEL_TITLE_H + MENU_ITEMS * PANEL_ROW_H)
        return -1;
    row = (ly - PANEL_Y - PANEL_TITLE_H) / PANEL_ROW_H;
    return row < MENU_ITEMS ? row : -1;
}

/* UTF-8 菜单字符串转宽字符（语言表在 ogs_shell_cfg.h） */
static void menu_utf8_to_wide(const char *utf8, WCHAR *out, int cap)
{
    if (cap <= 0)
        return;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap) <= 0)
        out[0] = L'\0';
}

static void draw_panel_gdi(HDC hdc, const RECT *dst, double scale)
{
    shell *sh = g_sh;
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    int lang = ogs_menu_lang_clamp(sh->menu_language);
    /* 本地值字符串（UTF-8），与 Linux 壳同文案 */
    static const char *const enc_suffix[3][2] = {
        { "（中文）", "（日文）" },
        { "（中国語）", "（日本語）" },
        { "", "" }
    };
    static const char *const wheel_val[3] = {
        "滚轮上", "ホイール上", "Wheel up"
    };
    static const char *const rclick_val[3] = {
        "右键", "右クリック", "R-click"
    };
    static const char *const foot_val[3] = {
        "↑↓ 选择 · ←→ 调整 · 鼠标点击 · Esc/Tab 关闭",
        "↑↓ 選択 · ←→ 調整 · クリック · Esc/Tab 閉じる",
        "Up/Down select · Left/Right change · Click · Esc/Tab close"
    };
    char values[MENU_ITEMS][64];
    WCHAR wide[64];
    RECT pr;
    HBRUSH brush;
    HPEN pen;
    SIZE sz;
    int i;
    pr.left = dst->left + (int)(PANEL_X * scale);
    pr.top = dst->top + (int)(PANEL_Y * scale);
    pr.right = dst->left + (int)((PANEL_X + PANEL_W) * scale);
    pr.bottom = dst->top + (int)((PANEL_Y + PANEL_H) * scale);
    /* 半透明深色底：AlphaBlend 需 msimg32，改用深色实底+细边
       保持零额外依赖；圆角小半径不做胶囊 */
    brush = CreateSolidBrush(RGB(18, 18, 28));
    pen = CreatePen(PS_SOLID, 1, RGB(150, 128, 84));
    SelectObject(hdc, brush);
    SelectObject(hdc, pen);
    RoundRect(hdc, pr.left, pr.top, pr.right, pr.bottom,
              (int)(10 * scale) + 2, (int)(10 * scale) + 2);
    SelectObject(hdc, GetStockObject(BLACK_BRUSH));
    SelectObject(hdc, GetStockObject(BLACK_PEN));
    DeleteObject(brush);
    DeleteObject(pen);
    SetBkMode(hdc, TRANSPARENT);
    SelectObject(hdc, get_font(hdc, (int)(20 * scale + 0.5)));
    SetTextColor(hdc, RGB(232, 220, 190));
    menu_utf8_to_wide(ogs_menu_title[lang], wide, 64);
    TextOutW(hdc, pr.left + (int)(22 * scale),
             pr.top + (int)(12 * scale), wide, (int)wcslen(wide));
    GetTextExtentPoint32W(hdc, wide, (int)wcslen(wide), &sz);
    SelectObject(hdc, get_font(hdc, (int)(13 * scale + 0.5)));
    SetTextColor(hdc, RGB(150, 148, 140));
    menu_utf8_to_wide(ogs_menu_footer[lang], wide, 64);
    TextOutW(hdc, pr.left + (int)(22 * scale) + sz.cx +
                      (int)(14 * scale),
             pr.top + (int)(18 * scale), wide, (int)wcslen(wide));
    snprintf(values[0], 64, "%s%s",
             st->encoding == OGS2_ENCODING_CP936 ? "CP936" :
             st->encoding == OGS2_ENCODING_UTF8 ? "UTF-8" : "CP932",
             st->encoding == OGS2_ENCODING_CP936
                 ? enc_suffix[lang][0]
             : st->encoding == OGS2_ENCODING_UTF8
                 ? "" : enc_suffix[lang][1]);
    snprintf(values[1], 64, "%d", st->text_speed_level);
    snprintf(values[2], 64, "%s",
             st->scale == OGS2_SCALE_FIT ? ogs_menu_fit[lang]
                                         : ogs_menu_integer[lang]);
    snprintf(values[3], 64, "%s",
             sh->fullscreen ? ogs_menu_on[lang] : ogs_menu_off[lang]);
    snprintf(values[4], 64, "%d", st->volume);
    {
        int auto_on, skip_on;
        if (sh->gswin5_active && sh->be5) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh->be5->impl, &bst);
            auto_on = bst.auto_mode;
            skip_on = bst.skip_mode;
        } else {
            auto_on = ogs2_engine_auto_mode(sh->eng);
            skip_on = ogs2_engine_skip_mode(sh->eng);
        }
        snprintf(values[5], 64, "%s",
                 auto_on ? ogs_menu_on[lang] : ogs_menu_off[lang]);
        snprintf(values[6], 64, "%s",
                 skip_on ? ogs_menu_on[lang] : ogs_menu_off[lang]);
    }
    snprintf(values[7], 64, "F1");
    snprintf(values[8], 64, "F2");
    snprintf(values[9], 64, "%s", wheel_val[lang]);
    snprintf(values[10], 64, "%s", rclick_val[lang]);
    snprintf(values[11], 64, "T");
    snprintf(values[12], 64, "F7/长按");
    snprintf(values[13], 64, "F3");
    snprintf(values[14], 64, "%s", ogs_menu_lang_name[lang]);
    snprintf(values[15], 64, "");
    {
        /* 只画一块选中板（暖底+细金边），未选行露面板深色底：
           16 行各画带边框的板太花。板在行间 140ms ease-out
           滑动、跳行淡入（颜色从面板底渐到暖底），不瞬移。 */
        float pos = menu_plate_pos(sh);
        float t = sh->menu_plate_ms >= MENU_PLATE_MS ? 1.0f
                  : (float)sh->menu_plate_ms / (float)MENU_PLATE_MS;
        float e = sh->menu_plate_fade
                  ? 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t)
                  : 1.0f;
        int py = PANEL_Y + PANEL_TITLE_H +
                 (int)(pos * (float)PANEL_ROW_H + 0.5f);
        RECT rr;
        HBRUSH hb;
        HPEN hp;
        rr.left = dst->left + (int)((PANEL_X + 10) * scale);
        rr.right = dst->left + (int)((PANEL_X + PANEL_W - 10) * scale);
        rr.top = dst->top + (int)(py * scale);
        rr.bottom = dst->top + (int)((py + PANEL_ROW_H) * scale);
        hb = CreateSolidBrush(RGB(18 + (int)(34 * e),
                                  18 + (int)(30 * e),
                                  28 + (int)(12 * e)));
        hp = CreatePen(PS_SOLID, 1, RGB(18 + (int)(132 * e),
                                        18 + (int)(110 * e),
                                        28 + (int)(56 * e)));
        SelectObject(hdc, hb);
        SelectObject(hdc, hp);
        RoundRect(hdc, rr.left, rr.top + 2, rr.right, rr.bottom - 2,
                  (int)(6 * scale) + 2, (int)(6 * scale) + 2);
        SelectObject(hdc, GetStockObject(BLACK_BRUSH));
        SelectObject(hdc, GetStockObject(BLACK_PEN));
        DeleteObject(hb);
        DeleteObject(hp);
    }
    for (i = 0; i < MENU_ITEMS; i++) {
        int ry = PANEL_Y + PANEL_TITLE_H + i * PANEL_ROW_H;
        RECT rr;
        rr.left = dst->left + (int)((PANEL_X + 10) * scale);
        rr.right = dst->left + (int)((PANEL_X + PANEL_W - 10) * scale);
        rr.top = dst->top + (int)(ry * scale);
        rr.bottom = dst->top + (int)((ry + PANEL_ROW_H) * scale);
        SelectObject(hdc, get_font(hdc, (int)(18 * scale + 0.5)));
        SetTextColor(hdc, i == sh->menu_sel ? RGB(250, 244, 224)
                                            : RGB(216, 212, 202));
        menu_utf8_to_wide(ogs_menu_str(lang, i), wide, 64);
        TextOutW(hdc, dst->left + (int)((PANEL_X + 24) * scale),
                 dst->top + (int)((ry + 6) * scale), wide,
                 (int)wcslen(wide));
        if (values[i][0]) {
            /* 值右对齐，可调项左右各留 ◀ ▶ 提示 */
            WCHAR vbuf[80];
            menu_utf8_to_wide(values[i], wide, 64);
            if (i < 7 || i == 14)
                swprintf(vbuf, 80, L"◀ %ls ▶", wide);
            else
                swprintf(vbuf, 80, L"%ls", wide);
            GetTextExtentPoint32W(hdc, vbuf, (int)wcslen(vbuf), &sz);
            SetTextColor(hdc, i == sh->menu_sel ? RGB(240, 222, 170)
                                                : RGB(190, 186, 174));
            TextOutW(hdc, rr.right - (int)(14 * scale) - sz.cx,
                     dst->top + (int)((ry + 6) * scale), vbuf,
                     (int)wcslen(vbuf));
        }
    }
    SelectObject(hdc, get_font(hdc, (int)(13 * scale + 0.5)));
    SetTextColor(hdc, RGB(150, 148, 140));
    menu_utf8_to_wide(foot_val[lang], wide, 64);
    TextOutW(hdc, pr.left + (int)(22 * scale),
             pr.bottom - (int)(26 * scale), wide, (int)wcslen(wide));
}

/* 双缓冲贴屏（治闪屏）：整帧先在内存 DC 合成（黑边+帧缓冲
   StretchDIBits+黑体文字+Tab 面板），再一次 BitBlt 上屏；
   WM_ERASEBKGND 已拦截不擦背景，InvalidateRect 只在脏帧发。
   旧版直接往屏幕 DC 先 FillRect 全黑再贴图再叠字，每步都
   可见，逐字/光标动画高频重绘即闪。 */
static HDC g_mem_dc;
static HBITMAP g_mem_bmp;
static HBITMAP g_mem_old_bmp;
static int g_mem_w, g_mem_h;

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc, dst;
    int cw, ch;
    HDC mem;
    GetClientRect(hwnd, &rc);
    cw = rc.right - rc.left;
    ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }
    if (!g_mem_dc)
        g_mem_dc = CreateCompatibleDC(hdc);
    mem = g_mem_dc;
    if (!g_mem_bmp || g_mem_w != cw || g_mem_h != ch) {
        if (g_mem_bmp) {
            SelectObject(mem, g_mem_old_bmp); /* 选中时删不掉 */
            DeleteObject(g_mem_bmp);
        }
        g_mem_bmp = CreateCompatibleBitmap(hdc, cw, ch);
        g_mem_w = cw;
        g_mem_h = ch;
        g_mem_old_bmp = (HBITMAP)SelectObject(mem, g_mem_bmp);
    }
    FillRect(mem, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
    if (g_sh && g_sh->fb_copy) {
        struct {
            BITMAPINFOHEADER hdr;
            DWORD masks[3];
        } bmi;
        int dw, dh;
        double scale;
        compute_dst(hwnd, &dst, &cw, &ch);
        dw = dst.right - dst.left;
        dh = dst.bottom - dst.top;
        scale = dw > 0 ? (double)dw / OGS2_LOGICAL_W : 1.0;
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
        /* 放大用最近邻保像素锐度，缩小用 HALFTONE 防丢行 */
        if (dw < OGS2_LOGICAL_W || dh < OGS2_LOGICAL_H) {
            SetStretchBltMode(mem, HALFTONE);
            SetBrushOrgEx(mem, 0, 0, NULL);
        } else {
            SetStretchBltMode(mem, COLORONCOLOR);
        }
        StretchDIBits(mem, dst.left, dst.top, dw, dh,
                      0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
                      g_sh->fb_copy, (BITMAPINFO *)&bmi, DIB_RGB_COLORS,
                      SRCCOPY);
        /* 文字/面板叠加裁剪到画面矩形，不溢进黑边 */
        IntersectClipRect(mem, dst.left, dst.top, dst.right, dst.bottom);
        if (g_sh->launcher_active) {
            if (!g_sh->atlas.data)
                draw_launcher_text_gdi(mem, &dst, scale);
        } else if (g_sh->started && !g_sh->atlas.data) {
            if (g_sh->gswin5_active)
                draw_gs5_text_gdi(mem, &dst, scale);
            else
                draw_game_text_gdi(mem, &dst, scale);
        }
        if (g_sh->menu_open && g_sh->started)
            draw_panel_gdi(mem, &dst, scale);
        if (g_sh->flash[0] &&
            (long)(GetTickCount() - g_sh->flash_until) < 0) {
            /* 命令失败提示盖过 Tab 面板，确保看得见（帧内 flash
               在面板下会被遮） */
            RECT fr;
            HBRUSH hb = CreateSolidBrush(RGB(18, 18, 28));
            fr.left = dst.left + (int)(24 * scale);
            fr.top = dst.top + (int)((OGS2_LOGICAL_H - 40) * scale);
            fr.right = dst.left +
                (int)((40 + (int)strlen(g_sh->flash) * 8) * scale);
            fr.bottom = dst.top + (int)((OGS2_LOGICAL_H - 16) * scale);
            FillRect(mem, &fr, hb);
            DeleteObject(hb);
            SelectObject(mem, get_font(mem, (int)(15 * scale + 0.5)));
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, RGB(255, 200, 120));
            TextOutA(mem, dst.left + (int)(32 * scale),
                     dst.top + (int)((OGS2_LOGICAL_H - 36) * scale),
                     g_sh->flash, (int)strlen(g_sh->flash));
        }
        SelectClipRgn(mem, NULL);
        /* 还原 stock 对象，字体缓存淘汰时不删选中字体 */
        SelectObject(mem, GetStockObject(DEFAULT_GUI_FONT));
        SelectObject(mem, GetStockObject(BLACK_BRUSH));
        SelectObject(mem, GetStockObject(BLACK_PEN));
    }
    BitBlt(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
           mem, 0, 0, SRCCOPY);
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

static void shell_toggle_fullscreen(shell *sh)
{
    if (!g_hwnd)
        return;
    toggle_fullscreen(g_hwnd);
    shell_settings_save(sh);
}

static void apply_saved_fullscreen(shell *sh)
{
    if (g_hwnd && sh->saved_fullscreen_valid &&
        sh->fullscreen != sh->saved_fullscreen)
        toggle_fullscreen(g_hwnd);
}

/* 返回 1 表示退出 */
static int handle_key(shell *sh, HWND hwnd, WPARAM vk, int repeat,
                      int alt, int ctrl)
{
    (void)hwnd;
    if (vk == VK_F5 || (vk == VK_RETURN && alt)) {
        if (!repeat)
            shell_toggle_fullscreen(sh);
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
    if (sh->menu_open) {
        /* Tab 面板打开时暂停推进（主循环不 update），按键只进面板 */
        if (repeat && vk != VK_UP && vk != VK_DOWN &&
            vk != VK_LEFT && vk != VK_RIGHT)
            return 0;
        switch (vk) {
        case VK_TAB: case VK_ESCAPE: case 'M':
            sh->menu_open = 0;
            sh->force_draw = 1;
            break;
        case VK_UP:
            menu_set_sel(sh, (sh->menu_sel + MENU_ITEMS - 1) % MENU_ITEMS);
            sh->force_draw = 1;
            break;
        case VK_DOWN:
            menu_set_sel(sh, (sh->menu_sel + 1) % MENU_ITEMS);
            sh->force_draw = 1;
            break;
        case VK_LEFT: return menu_adjust(sh, -1);
        case VK_RIGHT: return menu_adjust(sh, 1);
        case VK_RETURN: case VK_SPACE:
            return menu_adjust(sh, (GetKeyState(VK_SHIFT) & 0x8000)
                               ? 2 : 1);
        default: break;
        }
        return 0;
    }
    /* 按住重复：原版方向边沿只触发一次，仅 backlog 持 Up/Down
       加速滚动；其余忽略 repeat。 */
    if (repeat) {
        int backlog = 0;
        if (sh->gswin5_active && sh->be5) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh->be5->impl, &bst);
            backlog = bst.backlog_active;
        } else
            backlog = ogs2_engine_backlog_active(sh->eng);
        if (!(backlog && (vk == VK_UP || vk == VK_DOWN)))
            return 0;
    }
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
        if (sh->gswin5_active && sh->be5)
            ogs5_backend_set_ctrl_skip(sh->be5->impl, 1);
        else
            ogs2_engine_set_ctrl_skip(sh->eng, 1);
        break;
    case VK_F1: shell_command(sh, 1); break;
    case VK_F2: shell_command(sh, 2); break;
    case VK_F3: shell_command(sh, 3); break;
    case VK_NUMPAD0:
        if (sh->gswin5_active)
            shell_flash(sh, "Force unread: not available in GsWin5");
        else
            ogs2_engine_toggle_force_unread(sh->eng);
        break;
    case 'A':
        if (sh->gswin5_active) shell_command(sh, 8);
        else ogs2_engine_toggle_auto(sh->eng);
        break;
    case 'K':
        if (sh->gswin5_active) shell_command(sh, 9);
        else ogs2_engine_toggle_skip(sh->eng);
        break;
    case 'S':
        if (!ctrl)
            shell_command(sh, 13); /* S 快存（GsWin2 槽103/GsWin5 槽127） */
        break;
    case 'L': shell_command(sh, 14); break;
    case 'R':
        if (ctrl)
            shell_command(sh, 12); /* Ctrl+R（GsWin5 后端返回 0 提示） */
        break;
    case 'T': shell_command(sh, 4); break;
    case VK_F7: shell_command(sh, (GetKeyState(VK_SHIFT) & 0x8000) ? 16 : 10); break;
    case 'M': case VK_TAB:
        sh->menu_open = !sh->menu_open;
        sh->force_draw = 1;
        break;
    case 'Q':
        /* 与关窗口/Alt+F4 统一：先弹原版退出确认框，已在框内
           再按才直退（原版无 Q 键，移植键不绕确认）。GsWin5
           command 11 压栈 SysQueryExit，确认后后端 done 退出；
           脚本缺失返回 0 时同 GsWin2 兜底直退，不困死窗口。 */
        if (!sh->started)
            return 1;
        if (sh->gswin5_active && sh->be5) {
            if (!sh->be5->ops->command(sh->be5->impl, 11))
                return 1;
        } else if (ogs2_engine_confirm_active(sh->eng) == 2 ||
                   !ogs2_engine_command(sh->eng, 11))
            return 1;
        sh->force_draw = 1;
        break;
    default: break;
    }
    return 0;
}


/* 自绘图标（深色底+金边+金菱形，与系统菜单同风格；不分发
   原版图标资源，也不用系统默认 IDI_APPLICATION） */
static HICON make_app_icon(void)
{
    enum { S = 32 };
    static uint32_t px[S * S];
    static uint8_t mask[S * S / 8];
    ICONINFO ii;
    HBITMAP color, mono;
    int x, y;
    for (y = 0; y < S; y++)
        for (x = 0; x < S; x++) {
            int edge = x < 2 || y < 2 || x >= S - 2 || y >= S - 2;
            int d = abs(x - 15) + abs(y - 15);
            px[y * S + x] = edge ? 0xFF968054u
                          : d < 7 ? 0xFFD8B878u
                          : d < 9 ? 0xFF968054u : 0xFF12121Cu;
        }
    memset(mask, 0, sizeof(mask));
    color = CreateBitmap(S, S, 1, 32, px);
    mono = CreateBitmap(S, S, 1, 1, mask);
    if (!color || !mono)
        return NULL;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mono;
    {
        HICON h = CreateIconIndirect(&ii);
        DeleteObject(color);
        DeleteObject(mono);
        return h;
    }
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    shell *sh = g_sh;
    int lx, ly;
    if (sh && sh->loading && msg != WM_PAINT && msg != WM_ERASEBKGND &&
        msg != WM_SIZE && msg != WM_CLOSE && msg != WM_DESTROY)
        return 0; /* 加载中只画黑窗/可关窗，输入不进空引擎 */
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
           启动列表/无游戏时直接退。GsWin5 同 Q：command 11
           压栈 SysQueryExit，返回 0 兜底直退。 */
        if (!sh || sh->launcher_active || !sh->started)
            DestroyWindow(hwnd);
        else if (sh->gswin5_active && sh->be5) {
            if (!sh->be5->ops->command(sh->be5->impl, 11))
                DestroyWindow(hwnd);
            else
                sh->force_draw = 1;
        } else if (ogs2_engine_confirm_active(sh->eng) == 2 ||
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
    case WM_KILLFOCUS:
        if (sh) {
            ogs2_engine_set_ctrl_skip(sh->eng, 0);
            if (sh->be5)
                ogs5_backend_set_ctrl_skip(sh->be5->impl, 0);
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (sh && (wp == VK_CONTROL || wp == VK_LCONTROL ||
                   wp == VK_RCONTROL)) {
            ogs2_engine_set_ctrl_skip(sh->eng, 0);
            if (sh->be5)
                ogs5_backend_set_ctrl_skip(sh->be5->impl, 0);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (sh && sh->menu_open) {
            int row;
            to_logical(hwnd, (short)LOWORD(lp), (short)HIWORD(lp),
                       &lx, &ly);
            row = panel_row_at(lx, ly);
            if (row >= 0 && row != sh->menu_sel) {
                menu_set_sel(sh, row);
                sh->force_draw = 1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        } else if (sh && !sh->launcher_active && !sh->menu_open) {
            to_logical(hwnd, (short)LOWORD(lp), (short)HIWORD(lp),
                       &lx, &ly);
            if (sh->gswin5_active && sh->be5)
                sh->be5->ops->hover(sh->be5->impl, lx, ly);
            else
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
        } else if (sh->menu_open) {
            int row = panel_row_at(lx, ly);
            if (msg == WM_RBUTTONDOWN || row < 0) {
                sh->menu_open = 0; /* 右键/点面板外关闭，不进引擎 */
                sh->force_draw = 1;
            } else if (row == 12 && msg == WM_LBUTTONDOWN) {
                /* 鉴赏行延迟结算：短按进，长按强制全解锁 */
                menu_set_sel(sh, row);
                sh->menu_gallery_down_ms = GetTickCount();
                sh->force_draw = 1;
            } else if (row != sh->menu_sel) {
                menu_set_sel(sh, row);
                sh->force_draw = 1;
            } else if (menu_adjust(sh,
                                   lx < PANEL_X + PANEL_W / 2 ? -1 : 1)) {
                DestroyWindow(hwnd);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (!sh->menu_open && lx >= 0 && lx < OGS2_LOGICAL_W &&
                   ly >= 0 && ly < OGS2_LOGICAL_H) {
            if (sh->gswin5_active && sh->be5) {
                if (msg == WM_RBUTTONDOWN)
                    sh->be5->ops->cancel(sh->be5->impl, lx, ly);
                else {
                    sh->be5->ops->press(sh->be5->impl, lx, ly);
                    sh->be5->ops->tap(sh->be5->impl, lx, ly);
                }
            } else if (msg == WM_RBUTTONDOWN)
                ogs2_engine_cancel(sh->eng, lx, ly);
            else {
                ogs2_engine_press(sh->eng, lx, ly);
                ogs2_engine_tap(sh->eng, lx, ly);
            }
            sh->force_draw = 1;
        }
        return 0;
    case WM_LBUTTONUP:
        if (sh && sh->menu_open && sh->menu_gallery_down_ms) {
            DWORD dur = GetTickCount() - sh->menu_gallery_down_ms;
            sh->menu_gallery_down_ms = 0;
            menu_adjust(sh, dur >= 600 ? 2 : 1);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* fallthrough */
    case WM_MBUTTONUP:
    case WM_RBUTTONUP:
        if (sh && !sh->launcher_active && !sh->gswin5_active)
            ogs2_engine_release(sh->eng); /* GsWin5 无 release 原语 */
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
            if (sh->gswin5_active && sh->be5)
                sh->be5->ops->wheel(sh->be5->impl,
                                    delta < 0 ? 1 : -1, lx, ly);
            else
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
    /* DPI 感知：不声明时高 DPI 下系统拉伸窗口位图，画面糊且
       缩放重绘更易闪。动态取 Per-Monitor V2（Win10 1703+），
       老系统回退 SetProcessDPIAware，均失败也不影响运行。 */
    {
        HMODULE user32 = GetModuleHandleA("user32.dll");
        typedef BOOL (WINAPI *set_ctx_fn)(HANDLE);
        set_ctx_fn set_ctx = user32 ? (set_ctx_fn)(void *)
            GetProcAddress(user32, "SetProcessDpiAwarenessContext")
            : NULL;
        if (!set_ctx || !set_ctx((HANDLE)-4)) /* PER_MONITOR_AWARE_V2 */
            SetProcessDPIAware();
    }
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
    /* 先出窗（千禧年老游戏思路）：双击立刻有窗口，黑窗+泵消息，
       再慢慢扫目录/映射 pak；--list-games 是命令行模式不出窗。 */
    sh.fb_copy = (uint16_t *)calloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H, 2);
    sh.fb_prev = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    if (!sh.fb_copy || !sh.fb_prev)
        return 1;
    memset(sh.fb_prev, 0xA5, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    sh.force_draw = 1;
    if (!list_games) {
        MSG msg;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hIcon = make_app_icon();
        if (!wc.hIcon)
            wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = "OpenGsWin";
        if (!RegisterClassA(&wc)) {
            fprintf(stderr, "RegisterClass failed\n");
            return 1;
        }
        /* 顶部只有系统标准标题栏，无菜单栏（Tab 覆盖层替代；原版
           有菜单栏资源 102/103 + 固定边框 0xCA0000，咱们保留可拖拽
           缩放的 WS_THICKFRAME）。客户区精确 800x600：DPI 感知后用
           AdjustWindowRectExForDpi 按当前 DPI 算边框/标题栏高，
           不被系统虚拟化放大。窗口居中同原版。 */
        wr.left = wr.top = 0;
        wr.right = OGS2_LOGICAL_W;
        wr.bottom = OGS2_LOGICAL_H;
        {
            HMODULE user32 = GetModuleHandleA("user32.dll");
            typedef BOOL (WINAPI *adj_dpi_fn)(LPRECT, DWORD, BOOL, DWORD, UINT);
            typedef UINT (WINAPI *get_dpi_fn)(void);
            adj_dpi_fn adj_dpi = user32 ? (adj_dpi_fn)(void *)
                GetProcAddress(user32, "AdjustWindowRectExForDpi") : NULL;
            get_dpi_fn get_dpi = user32 ? (get_dpi_fn)(void *)
                GetProcAddress(user32, "GetDpiForSystem") : NULL;
            if (!adj_dpi || !adj_dpi(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0,
                                     get_dpi ? get_dpi() : 96))
                AdjustWindowRectEx(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0);
        }
        g_hwnd = CreateWindowExA(0, "OpenGsWin", "OpenGsWin",
                                 WS_OVERLAPPEDWINDOW,
                                 (GetSystemMetrics(SM_CXSCREEN) -
                                  (wr.right - wr.left)) / 2,
                                 (GetSystemMetrics(SM_CYSCREEN) -
                                  (wr.bottom - wr.top)) / 2,
                                 wr.right - wr.left,
                                 wr.bottom - wr.top, NULL, NULL,
                                 wc.hInstance, NULL);
        if (!g_hwnd) {
            fprintf(stderr, "CreateWindow failed\n");
            return 1;
        }
        sh.loading = 1;
        ShowWindow(g_hwnd, SW_SHOW);
        UpdateWindow(g_hwnd);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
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
        /* 无游戏提示随菜单语言（默认中文，与系统菜单一致） */
        {
            static const char *const nogame[3] = {
                "\xE6\x9C\xAA\xE6\x89\xBE\xE5\x88\xB0\xE6\xB8\xB8\xE6\x88\x8F\xE6\x95\xB0\xE6\x8D\xAE\xE3\x80\x82\n\n"
                "OpenGsWin/game/<\xE6\xB8\xB8\xE6\x88\x8F\xE5\x90\x8D>/\n"
                "  game.ini + pak \xE6\x96\x87\xE4\xBB\xB6\n\n"
                "\xE6\x88\x96\xE6\x8A\x8A pak \xE6\x94\xBE\xE5\x9C\xA8 exe \xE5\x90\x8C\xE7\x9B\xAE\xE5\xBD\x95\xE3\x80\x81\xE6\x88\x96 OpenGsWin/game/\xEF\xBC\x8C\n"
                "\xE7\x84\xB6\xE5\x90\x8E\xE9\x87\x8D\xE5\x90\xAF\xE3\x80\x82\n\n"
                "Tab: \xE8\xAE\xBE\xE7\xBD\xAE    Q: \xE9\x80\x80\xE5\x87\xBA",
                "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0\xE3\x83\x87\xE3\x83\xBC\xE3\x82\xBF\xE3\x81\x8C\xE8\xA6\x8B\xE3\x81\xA4\xE3\x81\x8B\xE3\x82\x8A\xE3\x81\xBE\xE3\x81\x9B\xE3\x82\x93\xE3\x80\x82\n\n"
                "OpenGsWin/game/<\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0\xE5\x90\x8D>/\n"
                "  game.ini + pak\n\n"
                "Tab: \xE8\xA8\xAD\xE5\xAE\x9A    Q: \xE7\xB5\x82\xE4\xBA\x86",
                "No game data found.\n\n"
                "Copy each game into OpenGsWin/game/<game-name>/\n"
                "  game.ini + pak files\n\n"
                "or pak files next to the executable,\n"
                "or into OpenGsWin/game/, then restart.\n\n"
                "Tab: settings    Q: quit"
            };
            snprintf(sh.status, sizeof(sh.status), "%s",
                     nogame[ogs_menu_lang_clamp(sh.menu_language)]);
        }
        if (sh.launcher_status[0])
            snprintf(sh.status, sizeof(sh.status), "%s",
                     sh.launcher_status);
        fprintf(stderr, "no game started: %s\n",
                ogs2_engine_status(sh.eng));
    }

    if (g_pending_title[0])
        SetWindowTextW(g_hwnd, g_pending_title);
    /* 首帧先备好再显示，避免首显黑底/先叠字（GPT 检查） */
    if (sh.launcher_active)
        draw_launcher(&sh);
    else if (sh.started) {
        const ogs2_fb *fb0 = (sh.gswin5_active && sh.be5)
            ? sh.be5->ops->frame(sh.be5->impl)
            : ogs2_engine_frame(sh.eng);
        memcpy(sh.fb_copy, fb0->px,
               OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    }
    sh.loading = 0;
    if (!g_running) { /* 加载中关了窗 */
        teardown_be5(&sh, 1);
        ogs2_engine_free(sh.eng);
        for (i = 0; i < sh.pak_count; i++)
            blob_free(&sh.paks[i]);
        return 0;
    }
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
        if (sh.menu_open && sh.menu_plate_ms < MENU_PLATE_MS) {
            sh.menu_plate_ms += (int)dt;
            InvalidateRect(g_hwnd, NULL, FALSE);
        }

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
            if (sh.flash[0] && (long)(now - sh.flash_until) >= 0) {
                sh.flash[0] = '\0';
                if (sh.flash_drawn) {
                    sh.flash_drawn = 0;
                    sh.force_draw = 1; /* 过期重绘擦提示 */
                }
            }
            if (sh.started && !sh.menu_open) {
                if (sh.gswin5_active && sh.be5)
                    sh.be5->ops->update(sh.be5->impl, dt);
                else
                    ogs2_engine_update(sh.eng, dt);
            }
            if (sh.gswin5_active && sh.be5) {
                if (sh.be5->ops->done(sh.be5->impl))
                    break; /* SysQueryExit 确认/TITLE_EXIT */
            } else if (ogs2_engine_exit_requested(sh.eng))
                break; /* 退出确认选是 */
            fb = (sh.gswin5_active && sh.be5)
                ? sh.be5->ops->frame(sh.be5->impl)
                : ogs2_engine_frame(sh.eng);
            gen = (sh.gswin5_active && sh.be5)
                ? sh.be5->ops->frame_gen(sh.be5->impl)
                : ogs2_engine_frame_gen(sh.eng);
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
                }
                if (sh.flash[0]) {
                    int tw = (int)strlen(sh.flash) * 8 + 16;
                    fill_rect(sh.fb_copy, 24, OGS2_LOGICAL_H - 40,
                              tw, 24, ogs2_rgb565(18, 18, 28));
                    draw_text(sh.fb_copy, 32, OGS2_LOGICAL_H - 34,
                              sh.flash, ogs2_rgb565(255, 200, 120), 1);
                    sh.flash_drawn = 1;
                }
                /* 选择肢高亮由核心 SYSG003 光晕绘制，壳层不叠自创框；
                   Tab 面板在 paint 里 GDI 叠加，不进帧缓冲 */
                /* 只在画面变化时重绘贴屏 */
                /* 无字形图集时正文在 paint 里 GDI 叠加、不进帧
                   缓冲，纯文字变化（逐字显示）底图不变，memcmp
                   会误滤漏刷（GPT 检查高优先级）；此时 gen 变
                   化即重绘。有图集时文字在帧内，memcmp 有效。 */
                if (sh.force_draw || !sh.atlas.data ||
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
        if (sh.started && !sh.gswin5_active &&
            (frame_count == 120 || frame_count % 600 == 0))
            system_save(&sh); /* G[100] 等尽早落盘防重走首运行；logo 本就每冷启动重播。
                                 GsWin5 系统文件在存档回调/退出/切游戏写，
                                 不周期重压 SysFlag 免低配机卡顿 */
        Sleep(8); /* 约 60fps 上限，变化才重绘 */
    }

    audio_shutdown();
    if (sh.gswin5_active)
        teardown_be5(&sh, 1); /* 退出写一次系统文件，再拆后端 */
    else if (sh.started)
        system_save(&sh);
    free(sh.fb_copy);
    free(sh.fb_prev);
    free(sh.load_buf);
    ogs2_engine_free(sh.eng);
    for (i = 0; i < sh.pak_count; i++)
        blob_free(&sh.paks[i]);
    ogs2_atlas_free(&sh.atlas);
    for (i = 0; i < OGS_LAUNCHER_MAX_GAMES; i++)
        ogs2_image_free(&sh.covers[i]);
    ogs2_fb_free(&sh.launcher_fb);
    free(sh.games);
    DeleteCriticalSection(&g_audio_cs);
    return 0;
}
