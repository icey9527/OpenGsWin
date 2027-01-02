/* OpenGsWin macOS 壳：原生 Cocoa（NSWindow/NSView + NSString 文字
   叠加）+ AudioQueue 拉 PCM，无 SDL。逻辑与 Windows/Linux 壳一致：
   pak 加载/存档回调/launcher 扫描/Tab 面板/动作映射照搬，平台层
   替换。手动内存管理（无 ARC），与 iOS 壳同风格。
   输入：鼠标（左/右/中键+滚轮+hover）/键盘；手柄不支持。
   资源根（低->高优先）：.app 内 Contents/Resources/game/、
   ~/Library/Application Support/OpenGsWin/game/、.app 同目录 game/、
   .app 同目录与当前目录平铺 pak、--game-dir。每根下子文件夹为
   一个游戏（game.ini 指定名/封面/引擎/入口/编码，见
   docs/launcher.md）；旧平铺 pak 探测为一项。只有一个游戏时
   直接启动，多游戏显示启动列表。chs.pak 覆盖由核心保证。
   启动优化：先出窗（Loading 帧）再扫描/启动，--list-games 不出窗；
   pak 先读头判 magic、mmap 按需分页（索引预取、数据不预读），
   font.atlas 保持 read_file。
   存档在 .app 同目录 saves/（原版格式，与 PC 原版互通）；
   同目录不可写（如装在 /Applications）时退到
   ~/Library/Application Support/OpenGsWin/saves/。
   文字：无 font.atlas 时核心不画字形，壳层在贴屏后用系统黑体
   （PingFang SC 优先，回退 Heiti SC）逐字叠加，与 Windows GDI /
   iOS UILabel 叠加同几何；有图集时核心已画，不双写。编码走
   CoreFoundation DOS 代码页（CP932/CP936 与 Windows 同义，
   非 NSString 的 ShiftJIS/GB2312 近似）。
   设置：Tab 打开移植设置面板（默认中文，可切日文/英文；编码/速度/缩放/全屏/音量/自动/跳过/存读/回想/隐藏/回标题/菜单语言，
   鼠标键盘可操作，打开时暂停推进）；原版游戏设置走主菜单
   “设置”或 F3（TITLE_B），两者互不替代。
   GsWin5：DataPack5 游戏走 core/gswin5 后端（ogs_backend），
   ogs2_engine 只作壳层设置载体（缩放/编码/音量/cfg 六项），
   不推进；输入/帧/音频/折叠命令按 gswin5_active 分发后端，
   原生文字叠加跳过（后端帧内已有图集文字）。存档落
   save_dir/SAVE/data%03d.sav（快存槽 127）+ SysFlag.dat/
   SysEnv.dat/SysMsgFlag.dat，原版格式；入口脚本 ini 指定，
   缺省 SysEntry，编码缺省 CP936（手动 cfg 编码优先）。 */
#import <Cocoa/Cocoa.h>
#import <AudioToolbox/AudioToolbox.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ogs2_engine.h"
#include "ogs_backend.h"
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

/* pak 数据：mapped=1 为 mmap 只读映射（按需分页，不整包进内存），
   mapped=0 为 mmap 失败时 read_file 的堆缓冲。释放一律 blob_release。 */
typedef struct {
    uint8_t *data;
    size_t size;
    int mapped;
} blob;

typedef struct {
    ogs2_engine *eng; /* GsWin5 时只作设置载体，不推进 */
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
    double menu_gallery_down_s; /* 鉴赏行按下时刻，长按判定 */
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
    int menu_language;
    int long_press_cancel; /* cfg 保键，桌面右键不受影响 */          /* 系统菜单语言 zh/ja/en，默认中文 */
    double scroll_acc;          /* 触控板精确滚动累计，攒够一步才发滚轮 */
    char flash[128];            /* 命令被挡下等瞬时提示（帧内 ASCII） */
    uint64_t flash_until_ms;
} shell;

/* AudioQueue 拉 PCM（见文件后部）：launch 换引擎时暂停并持锁，
   防音频回调读到已释放的引擎/pak。 */
static void audio_pause(shell *sh);
static void audio_resume(shell *sh);
static void shell_toggle_fullscreen(shell *sh);
static void apply_saved_fullscreen(shell *sh);
static void shell_settings_save(shell *sh);
static uint64_t now_ms(void);

static shell *g_sh;
static NSWindow *g_window;
static NSView *g_view;
static NSString *g_pending_title;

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

static int write_file(const char *path, const uint8_t *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    if (size > 0 && fwrite(data, 1, size, f) != size) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static void blob_release(blob *b)
{
    if (!b || !b->data)
        return;
    if (b->mapped)
        munmap(b->data, b->size);
    else
        free(b->data);
    b->data = NULL;
    b->size = 0;
    b->mapped = 0;
}

static uint32_t pak_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* pak 加载（慢磁盘/低内存）：只读头判 magic，非 pak 直接跳过、
   不读数据区；是 pak 则 mmap 只读映射，条目用到哪页才分页进来，
   不整包预读。MADV_SEQUENTIAL 提示按序流式访问（脚本/资源多按序
   推进），索引区（GsWin2 头后紧跟、DataPack5 在数据区末尾，
   打开包立即要读）单独 WILLNEED 预取，数据区不 WILLNEED。
   mmap 失败（特殊文件系统等）回退 read_file，mapped=0，释放走
   free。want_gswin5=1 只认 DataPack5，=0 只认 GsWin2 两种包头
   （混合引擎目录互不串包）。返回 1 表示 out 已持有数据。 */
static int load_pak(const char *path, blob *out, int want_gswin5)
{
    uint8_t head[0x48]; /* DataPack5 头长；GsWin2 只用前 0x1C */
    struct stat st;
    size_t size, got = 0, want_head;
    int fd, repacked = 0, flags = MAP_PRIVATE;
    void *map;
    out->data = NULL;
    out->size = 0;
    out->mapped = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < (want_gswin5 ? 0x48 : 0x1C)) {
        close(fd);
        return 0;
    }
    want_head = (size_t)st.st_size < sizeof(head)
                    ? (size_t)st.st_size
                    : sizeof(head);
    while (got < want_head) {
        ssize_t n = read(fd, head + got, want_head - got);
        if (n <= 0) {
            close(fd);
            return 0;
        }
        got += (size_t)n;
    }
    if (want_gswin5) {
        if (memcmp(head, "DataPack5", 9) != 0) {
            close(fd);
            return 0;
        }
    } else if (memcmp(head, "GswSys PACK 2.0", 15) == 0)
        repacked = 0;
    else if (memcmp(head, "OGS2 PACK 1.0", 13) == 0)
        repacked = 1;
    else {
        close(fd);
        return 0; /* 只认 PAK，散文件/存档跳过 */
    }
    size = (size_t)st.st_size;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    map = mmap(NULL, size, PROT_READ, flags, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        out->data = read_file(path, &out->size);
        return out->data != NULL;
    }
    out->data = (uint8_t *)map;
    out->size = size;
    out->mapped = 1;
#ifdef MADV_SEQUENTIAL
    madvise(map, size, MADV_SEQUENTIAL);
#endif
#ifdef MADV_WILLNEED
    if (want_gswin5) {
        /* DataPack5 索引在数据区末尾：索引压缩长@0x34（0=明文
           条目数@0x3C * 0x68），索引偏移@0x44。预取头页+索引区，
           全部钳到文件大小内，坏头不越界预取。 */
        unsigned long long index_len = pak_rd32(head + 0x34);
        size_t index_off = pak_rd32(head + 0x44), page;
        long ps = sysconf(_SC_PAGESIZE);
        if (!index_len)
            index_len = (unsigned long long)pak_rd32(head + 0x3C) *
                        0x68u;
        page = ps > 0 ? (size_t)ps : 4096;
        madvise(map, size < page ? size : page, MADV_WILLNEED);
        if (index_off < size) {
            size_t len = index_len > (unsigned long long)(size -
                                                          index_off)
                             ? size - index_off
                             : (size_t)index_len;
            /* madvise 地址须页对齐，向下取整 */
            size_t aligned = index_off / page * page;
            madvise((uint8_t *)map + aligned,
                    len + (index_off - aligned), MADV_WILLNEED);
        }
    } else {
        /* 索引长：原版压缩索引长在头 0x10（0=明文 count*0x28），
           重打包明文 count*0x30；条目数在 0x14，数据区偏移在 0x18。
           全部钳到文件大小内，坏头不越界预取。 */
        unsigned long long index_len;
        size_t index_end = 0x1C, page;
        uint32_t data_off = pak_rd32(head + 0x18);
        long ps = sysconf(_SC_PAGESIZE);
        if (repacked)
            index_len = (unsigned long long)pak_rd32(head + 0x14) * 0x30u;
        else if (pak_rd32(head + 0x10))
            index_len = pak_rd32(head + 0x10);
        else
            index_len = (unsigned long long)pak_rd32(head + 0x14) * 0x28u;
        if (index_len > (unsigned long long)(size - index_end))
            index_end = size;
        else
            index_end += (size_t)index_len;
        if (data_off >= 0x1C && (size_t)data_off < index_end)
            index_end = (size_t)data_off;
        page = ps > 0 ? (size_t)ps : 4096;
        index_end = (index_end + page - 1) / page * page;
        if (index_end > size)
            index_end = size;
        if (index_end > 0)
            madvise(map, index_end, MADV_WILLNEED);
    }
#endif
    (void)repacked;
    return 1;
}

/* 存档槽文件：原版名 save_dir/data%02d.sav（槽 0..199，快存 103）；
   旧自定名 slotN.sav（N=槽+1）迁移读取：info/load 先找 data%02d
   再找旧名，写入一律原版名。章节/日期读存档结构体（不用 mtime）。 */
static void ensure_save_dir(shell *sh)
{
    if (sh->base_save_dir[0])
        mkdir(sh->base_save_dir, 0777);
    mkdir(sh->save_dir, 0777);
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
        blob pak;
        ogs2_pak_kind kind;
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (strcmp(e->d_name, "font.atlas") == 0) {
            /* 图集保持 read_file；已有图集先到先用，后面的不读。
               atlas_load 内部拷贝一份，原缓冲读完即释放不双份占内存。 */
            struct stat st;
            uint8_t *data;
            size_t size = 0;
            if (sh->atlas.data)
                continue;
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
                continue;
            data = read_file(path, &size);
            if (data) {
                ogs2_atlas_load(data, size, &sh->atlas);
                free(data);
            }
            continue;
        }
        if (sh->pak_count >= MAX_PAKS)
            continue;
        /* 先读头判 magic，非 pak 跳过；pak mmap 按需分页 */
        if (!load_pak(path, &pak, 0))
            continue;
        kind = kind_for_name(e->d_name);
        if (ogs2_engine_add_pak(sh->eng, kind, pak.data, pak.size) !=
            OGS2_OK) {
            blob_release(&pak);
            continue;
        }
        sh->paks[sh->pak_count++] = pak;
        if (kind == OGS2_PAK_SCR || kind == OGS2_PAK_CHS)
            sh->have_scr = 1;
        if (kind == OGS2_PAK_CHS)
            sh->has_chs = 1;
        fprintf(stderr, "pak %s kind=%d size=%lu%s\n", path, (int)kind,
                (unsigned long)pak.size, pak.mapped ? " mmap" : "");
    }
    closedir(d);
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
    char path[PATH_MAX];
    DIR *d;
    struct dirent *e;
    fs_join((fs_root *)user, rel, path, sizeof(path));
    d = opendir(path);
    if (!d)
        return 0;
    while ((e = readdir(d)) != NULL) {
        char child[PATH_MAX];
        struct stat st;
        int is_dir = 0;
        if (e->d_name[0] == '.')
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (stat(child, &st) == 0)
            is_dir = S_ISDIR(st.st_mode);
        if (cb(cb_user, e->d_name, is_dir))
            break;
    }
    closedir(d);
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

/* .app 同目录 / 当前目录平铺 pak：只探本层不扫子目录，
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

/* 原始字节 -> NSString（autorelease）。CP932/CP936 走 CoreFoundation
   DOS 代码页与 Windows MultiByteToWideChar(932/936) 同义；坏字节
   整串解码失败时逐级回退近似编码，最后 Latin1 兜底不空白。 */
static NSString *decode_raw(ogs2_text_encoding enc, const uint8_t *bytes,
                            size_t len)
{
    CFStringEncoding tries[3];
    int i;
    if (!bytes || len == 0)
        return nil;
    if (enc == OGS2_ENCODING_CP936) {
        tries[0] = kCFStringEncodingDOSChineseSimplif;
        tries[1] = kCFStringEncodingGB_18030_2000;
    } else if (enc == OGS2_ENCODING_UTF8) {
        tries[0] = kCFStringEncodingUTF8;
        tries[1] = kCFStringEncodingUTF8;
    } else {
        tries[0] = kCFStringEncodingDOSJapanese;
        tries[1] = kCFStringEncodingShiftJIS;
    }
    tries[2] = kCFStringEncodingISOLatin1;
    for (i = 0; i < 3; i++) {
        CFStringRef s = CFStringCreateWithBytes(NULL, bytes,
                                                (CFIndex)len, tries[i],
                                                false);
        if (s)
            return (NSString *)CFBridgingRelease(s);
    }
    return nil;
}

/* 解码并剥控制码（与 Windows decode_wide 一致）：#F/#B/#N/#D/#S/
   #M/#W 零宽不占逐字进度；CP936 时 ∮(U+222E) 还原 ♪(U+266A)
   （yami 封包占位符，原版靠 TextOutW hook 还原）。 */
static NSString *decode_text(ogs2_text_encoding enc, const uint8_t *bytes,
                             size_t len)
{
    NSString *raw = decode_raw(enc, bytes, len);
    NSString *out;
    unichar *buf;
    NSUInteger i, n, m = 0;
    if (!raw)
        return nil;
    n = [raw length];
    buf = (unichar *)malloc((n + 1) * sizeof(unichar));
    if (!buf)
        return nil;
    for (i = 0; i < n; i++) {
        unichar c = [raw characterAtIndex:i];
        if (c == '#' && i + 1 < n) {
            unichar d = [raw characterAtIndex:i + 1];
            if (d == 'F' || d == 'B' || d == 'N' || d == 'D' ||
                d == 'S' || d == 'M' || d == 'W') {
                i++;
                continue;
            }
        }
        if (enc == OGS2_ENCODING_CP936 && c == 0x222E)
            c = 0x266A; /* ∮ -> ♪ */
        buf[m++] = c;
    }
    out = [NSString stringWithCharacters:buf length:m];
    free(buf);
    return out;
}

/* ini 游戏名：UTF-8 优先、失败按 CP936 解（与 Windows 标题一致） */
static NSString *decode_ini_name(const char *name)
{
    NSString *s = [NSString stringWithUTF8String:name];
    if (!s)
        s = decode_raw(OGS2_ENCODING_CP936, (const uint8_t *)name,
                       strlen(name));
    return s;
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

/* 系统推断编码：首选语言 zh->CP936/ja->CP932 */
static int system_encoding(void)
{
    NSString *lang = [[NSLocale preferredLanguages] firstObject];
    return ogs_encoding_from_locale(lang ? [lang UTF8String] : NULL);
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

/* ---- GsWin5 存档落盘（save_dir/SAVE/，原版文件名/格式） ---- */
static void gswin5_ensure_save_dir(shell *sh)
{
    char path[PATH_MAX];
    ensure_save_dir(sh);
    snprintf(path, sizeof(path), "%s/SAVE", sh->save_dir);
    mkdir(path, 0777);
}

/* 系统文件写盘：SysFlag.dat/SysEnv.dat/SysMsgFlag.dat。
   存档回调、周期落盘、退出/切游戏前各写一次；失败只记日志
   不挡游戏（下次再写）。 */
static void gswin5_write_sys_files(shell *sh)
{
    static const char *const names[3] = { "SysFlag.dat", "SysEnv.dat",
                                          "SysMsgFlag.dat" };
    int i;
    if (!sh->gswin5_active || !sh->be5)
        return;
    gswin5_ensure_save_dir(sh);
    for (i = 0; i < 3; i++) {
        char path[PATH_MAX];
        uint8_t *data = NULL;
        size_t size = 0;
        ogs2_err err = i == 0
            ? ogs5_backend_sysflag_bytes(sh->be5->impl, &data, &size)
            : i == 1
            ? ogs5_backend_sysenv_bytes(sh->be5->impl, &data, &size)
            : ogs5_backend_msgflag_bytes(sh->be5->impl, &data, &size);
        if (err != OGS2_OK || !data) {
            fprintf(stderr, "gswin5 %s bytes failed err=%d\n",
                    names[i], (int)err);
            free(data);
            continue;
        }
        snprintf(path, sizeof(path), "%s/SAVE/%s", sh->save_dir,
                 names[i]);
        if (!write_file(path, data, size))
            fprintf(stderr, "gswin5 write %s failed\n", path);
        free(data);
    }
}

/* 启动成功后读回已有系统文件；缺失/损坏忽略（后端 load 失败
   不改当前状态），新游戏从默认状态开始。 */
static void gswin5_read_sys_files(shell *sh)
{
    static const char *const names[3] = { "SysFlag.dat", "SysEnv.dat",
                                          "SysMsgFlag.dat" };
    int i;
    if (!sh->be5)
        return;
    for (i = 0; i < 3; i++) {
        char path[PATH_MAX];
        size_t size = 0;
        uint8_t *data;
        snprintf(path, sizeof(path), "%s/SAVE/%s", sh->save_dir,
                 names[i]);
        data = read_file(path, &size);
        if (!data)
            continue;
        if (i == 0)
            ogs5_backend_sysflag_load(sh->be5->impl, data, size);
        else if (i == 1)
            ogs5_backend_sysenv_load(sh->be5->impl, data, size);
        else
            ogs5_backend_msgflag_load(sh->be5->impl, data, size);
        free(data);
    }
}

/* 后端存读回调：SAVE_SLOT 时快照已完成，取容器字节写
   SAVE/data%03d.sav（快存槽 127=data127.sav）并顺带写系统
   文件；LOAD_SLOT 时先读文件填回快照槽，后端随后恢复。
   槽号越界/文件缺失返回 0，后端快照为空则不恢复不推进。 */
static int gswin5_save_cb(void *user, int slot, int is_load)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    if (!sh->be5 || slot < 0 || slot > 127)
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
        if (!data)
            return 0;
        err = ogs5_backend_load_bytes(sh->be5->impl, slot, data, size);
        free(data);
        if (err != OGS2_OK)
            fprintf(stderr, "gswin5 load %s failed err=%d\n", path,
                    (int)err);
        return err == OGS2_OK;
    }
    {
        uint8_t *data = NULL;
        size_t size = 0;
        ogs2_err err =
            ogs5_backend_save_bytes(sh->be5->impl, slot, &data, &size);
        int ok = 0;
        if (err == OGS2_OK && data) {
            gswin5_ensure_save_dir(sh);
            ok = write_file(path, data, size);
            if (!ok)
                fprintf(stderr, "gswin5 write %s failed\n", path);
        } else
            fprintf(stderr, "gswin5 save slot %d bytes failed err=%d\n",
                    slot, (int)err);
        free(data);
        gswin5_write_sys_files(sh);
        return ok;
    }
}

/* 拆 GsWin5 后端（切回 GsWin2/重启 GsWin5/退出）。
   调用方须先在 gswin5_active 时写系统文件、并持音频锁或已停
   音频（后端借 pak 映射，拆后端在释放 pak 之前）。 */
static void teardown_be5(shell *sh)
{
    if (sh->be5) {
        ogs_backend_free(sh->be5);
        sh->be5 = NULL;
    }
    sh->gswin5_active = 0;
}

/* 瞬时提示（命令被原版谓词挡下等）：帧内底部 ASCII，2.5 秒。
   不冒充成功、不推进游戏。 */
static void shell_flash(shell *sh, const char *msg)
{
    snprintf(sh->flash, sizeof(sh->flash), "%s", msg);
    sh->flash_until_ms = now_ms() + 2500;
    sh->force_draw = 1;
    fprintf(stderr, "flash: %s\n", msg);
}

/* 折叠/系统菜单命令分发（编号 GsWin2/GsWin5 同：1存 2读 3设置
   4回标题 5回想 6隐藏 8自动 9快进 10鉴赏 11退出 13快存
   14快读）。返回 0=被挡下（时机不对/脚本缺失），如实提示。 */
static int shell_command(shell *sh, int cmd)
{
    int ok;
    if (sh->gswin5_active && sh->be5)
        ok = sh->be5->ops->command(sh->be5->impl, cmd);
    else
        ok = ogs2_engine_command(sh->eng, cmd);
    if (!ok)
        shell_flash(sh, sh->gswin5_active
                            ? "GsWin5: not available now"
                            : "Not available now");
    sh->force_draw = 1;
    return ok;
}

/* 重建引擎并加载选中游戏的全部资源根（低->高优先，旧合并顺序）。 */
static int launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    int i;
    audio_pause(sh);
    if (sh->gswin5_active)
        gswin5_write_sys_files(sh); /* 切游戏前落盘（旧 save_dir） */
    teardown_be5(sh);
    /* 先释放引擎（其 pak 视图指向映射区），再 munmap/free 各 pak */
    ogs2_engine_free(sh->eng);
    sh->eng = NULL;
    for (i = 0; i < sh->pak_count; i++)
        blob_release(&sh->paks[i]);
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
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
    /* 编码优先级：用户手动改过（opengswin.cfg）> 有 chs.pak
       自动 CP936（汉化包字节是 GBK，CP932 解会乱码）> ini 编码
       > 默认 CP932。 */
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
    /* 窗口标题走 ini 游戏名（原版标题是游戏名），不是 OpenGsWin。
       窗口已先出：存 pending 并直接改标题。 */
    if (entry->name[0]) {
        NSString *title = decode_ini_name(entry->name);
        if (title) {
            [g_pending_title release];
            g_pending_title = [title retain];
            if (g_window)
                [g_window setTitle:g_pending_title];
        }
    }
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->force_draw = 1;
    apply_saved_fullscreen(sh);
    fprintf(stderr, "launched %s (%s)\n", entry->name, entry->id);
    return 1;
}

/* GsWin5 启动：资源根低->高、本层文件名序收全部 DataPack5
   （只读头判 magic、mmap 按需分页，与 GsWin2 pak 同 blob 机制）
   + font.atlas（先到先用，照旧），核心 attach_paks 选含入口
   脚本的最高优先包作脚本包、其余作资源包。ogs2_engine 重建
   为设置载体（缩放/编码/音量/cfg 六项照旧）。失败回列表并
   在 launcher_status 说明原因，不冒充可玩。 */
static int launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    const char *entry_script = entry->entry_script[0]
                                   ? entry->entry_script
                                   : "SysEntry";
    char *pak_paths[MAX_PAKS];
    int i;
    audio_pause(sh);
    if (sh->gswin5_active)
        gswin5_write_sys_files(sh); /* 切游戏前落盘（旧 save_dir） */
    teardown_be5(sh);
    sh->started = 0;
    /* 先释放引擎（其 pak 视图指向映射区），再 munmap/free 各 pak */
    ogs2_engine_free(sh->eng);
    sh->eng = NULL;
    for (i = 0; i < sh->pak_count; i++)
        blob_release(&sh->paks[i]);
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    memset(pak_paths, 0, sizeof(pak_paths));
    sh->eng = ogs2_engine_new(); /* 只作壳层设置载体，不推进 */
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
    for (i = 0; i < entry->root_count; i++) {
        struct dirent **names = NULL;
        int n = scandir(entry->roots[i], &names, NULL, alphasort);
        int j;
        if (n < 0)
            continue;
        for (j = 0; j < n; j++) {
            char path[PATH_MAX];
            struct stat st;
            if (names[j]->d_name[0] != '.') {
                snprintf(path, sizeof(path), "%s/%s",
                         entry->roots[i], names[j]->d_name);
                if (strcmp(names[j]->d_name, "font.atlas") == 0) {
                    /* 图集保持 read_file，先到先用（照旧）；
                       atlas_load 内部拷贝，原缓冲即释放。 */
                    if (!sh->atlas.data &&
                        stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                        size_t size = 0;
                        uint8_t *data = read_file(path, &size);
                        if (data) {
                            ogs2_atlas_load(data, size, &sh->atlas);
                            free(data);
                        }
                    }
                } else if (sh->pak_count < MAX_PAKS) {
                    blob pak;
                    /* 只读头判 DataPack5 magic，非包跳过（本层
                       文件，子文件夹是别的游戏不串包）；mmap
                       按需分页，后端借指针，blob 持有到拆后端。 */
                    if (load_pak(path, &pak, 1)) {
                        pak_paths[sh->pak_count] = strdup(path);
                        sh->paks[sh->pak_count++] = pak;
                        fprintf(stderr,
                                "DataPack5 %s size=%lu%s\n", path,
                                (unsigned long)pak.size,
                                pak.mapped ? " mmap" : "");
                    }
                }
            }
            free(names[j]);
        }
        free(names);
    }
    sh->be5 = ogs_backend_new(&ogs_gswin5_ops);
    if (!sh->be5) {
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: GsWin5 backend creation failed", entry->name);
        goto fail;
    }
    {
        const uint8_t *datas[MAX_PAKS];
        size_t sizes[MAX_PAKS];
        int script_idx = -1;
        ogs2_err err;
        for (i = 0; i < sh->pak_count; i++) {
            datas[i] = sh->paks[i].data;
            sizes[i] = sh->paks[i].size;
        }
        err = ogs5_backend_attach_paks(sh->be5->impl, datas, sizes,
                                       sh->pak_count, entry_script,
                                       &script_idx);
        if (err != OGS2_OK) {
            snprintf(sh->launcher_status,
                     sizeof(sh->launcher_status),
                     "%s: no DataPack5 pack contains entry script "
                     "%s (%d packs)",
                     entry->name, entry_script, sh->pak_count);
            fprintf(stderr, "launch %s gswin5 failed err=%d\n",
                    entry->id, (int)err);
            goto fail;
        }
        fprintf(stderr,
                "GsWin5 script pack=%s entry=%s resource packs=%d\n",
                script_idx >= 0 && pak_paths[script_idx]
                    ? pak_paths[script_idx]
                    : "?",
                entry_script, sh->pak_count - 1);
    }
    for (i = 0; i < MAX_PAKS; i++)
        free(pak_paths[i]);
    sh->gswin5_active = 1;
    sh->started = 1;
    if (sh->atlas.data)
        ogs5_backend_set_atlas(sh->be5->impl, &sh->atlas);
    /* 编码优先级：手动 cfg > ini 编码 > 默认 CP936（外传中文版
       字节是 GBK）。先放 ini/默认，再读 cfg 六项覆盖（缩放/
       速度/音量/全屏/菜单语言同 GsWin2 持久层）。 */
    ogs2_engine_settings(sh->eng)->encoding =
        entry->has_encoding ? entry->encoding : OGS2_ENCODING_CP936;
    shell_settings_load(sh);
    ogs5_backend_set_encoding(
        sh->be5->impl, (int)ogs2_engine_settings(sh->eng)->encoding);
    ogs5_backend_set_volume(sh->be5->impl,
                            ogs2_engine_settings(sh->eng)->volume);
    ogs5_backend_set_save_cb(sh->be5->impl, gswin5_save_cb, sh);
    gswin5_read_sys_files(sh); /* 已有系统文件读回，失败忽略 */
    sh->launcher_active = 0;
    if (entry->name[0]) {
        NSString *title = decode_ini_name(entry->name);
        if (title) {
            [g_pending_title release];
            g_pending_title = [title retain];
            if (g_window)
                [g_window setTitle:g_pending_title];
        }
    }
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->force_draw = 1;
    apply_saved_fullscreen(sh);
    audio_resume(sh);
    fprintf(stderr, "launched %s (%s) GsWin5\n", entry->name,
            entry->id);
    return 1;
fail:
    teardown_be5(sh);
    for (i = 0; i < sh->pak_count; i++)
        blob_release(&sh->paks[i]);
    sh->pak_count = 0;
    for (i = 0; i < MAX_PAKS; i++)
        free(pak_paths[i]);
    sh->started = 0;
    sh->force_draw = 1;
    audio_resume(sh);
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
   选中游戏后 launch 会按该游戏资源重新加载。 */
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
            ogs2_atlas_load(data, size, &sh->atlas); /* 内部拷贝 */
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
            if (data) {
                ogs2_atlas_load(data, size, &sh->atlas); /* 内部拷贝 */
                free(data);
            }
            if (sh->atlas.data)
                break;
        }
}

/* ---- ASCII 文字叠加（菜单/提示，进帧缓冲） ---- */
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
            ogs5_backend_set_encoding(sh->be5->impl,
                                      (int)st->encoding);
        break;
    case 1: /* 文字速度档位 0..3，与原版 tick 表一致 */
        if (sh->gswin5_active) {
            /* GsWin5 文字速度在原版设置画面（F3），壳层无此项 */
            shell_flash(sh, "GsWin5: text speed in F3");
            break;
        }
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
        ogs2_engine_apply_volume(sh->eng);
        if (sh->gswin5_active && sh->be5)
            ogs5_backend_set_volume(sh->be5->impl, st->volume);
        break;
    case 5:
        if (sh->gswin5_active)
            shell_command(sh, 8); /* 自动 */
        else
            ogs2_engine_toggle_auto(sh->eng);
        break;
    case 6:
        if (sh->gswin5_active)
            shell_command(sh, 9); /* 快进 */
        else
            ogs2_engine_toggle_skip(sh->eng);
        break;
    case 7: case 8: case 9: case 10: case 11: case 12: case 13: {
        /* 存档/读档/回想/隐藏窗口/回标题/鉴赏/原版设置：成功才
           关面板，被挡下（转场/选择中等）保持面板不误关并提示 */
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
    if (sh->started && sh->gswin5_active)
        gswin5_write_sys_files(sh); /* 无 System.sav，写系统文件 */
    else if (sh->started)
        system_save(sh);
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
        sh->be5->ops->tap(sh->be5->impl, OGS2_LOGICAL_W / 2,
                          OGS2_LOGICAL_H / 2); /* 确认=tap 中心 */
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
            sh->menu_sel = (sh->menu_sel + dir + MENU_ITEMS) % MENU_ITEMS;
    } else if (sh->gswin5_active && sh->be5) {
        /* GsWin5 方向键=滚轮（上回想/下推进，SEL/MENU 移光标；
           左右同 GsWin2 prev/next 别名） */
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

/* 启动列表绘制：核心画卡片/封面；无字形图集时壳层叠原生名。 */
static void draw_launcher(shell *sh)
{
    if (!sh->launcher_fb.px)
        ogs2_fb_init(&sh->launcher_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    ogs_launcher_ui_draw(&sh->ui, &sh->launcher_fb, &sh->atlas,
                         sh->atlas.data != NULL, cover_for, sh);
    memcpy(sh->fb_copy, sh->launcher_fb.px,
           OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    /* 标题/游戏名无图集时 drawRect 里黑体叠加（中文名不乱码），
       帧缓冲只留底部英文状态行 */
    if (sh->launcher_status[0])
        draw_text(sh->fb_copy, 24, OGS2_LOGICAL_H - 24,
                  sh->launcher_status, ogs2_rgb565(255, 160, 80), 1);
    else
        draw_text(sh->fb_copy, 24, OGS2_LOGICAL_H - 24,
                  "Arrows/click: select   Enter: start   Esc: quit",
                  ogs2_rgb565(150, 150, 170), 1);
}

/* ---- AudioQueue 拉 PCM：44100Hz 16-bit 立体声，回调拉混音 ---- */
#define AUDIO_BUFS 4
#define AUDIO_FRAMES 1024
static AudioQueueRef g_queue;
static pthread_mutex_t g_audio_mutex = PTHREAD_MUTEX_INITIALIZER;
static int g_audio_stop;

static void audio_fill(shell *sh, int16_t *out, size_t frames)
{
    if (sh && sh->gswin5_active && sh->be5)
        ogs5_backend_audio_render(sh->be5->impl, out, frames);
    else if (sh && sh->eng)
        ogs2_audio_render(ogs2_engine_audio(sh->eng), out, frames);
    else
        memset(out, 0, frames * 2 * sizeof(int16_t));
}

static void audio_cb(void *user, AudioQueueRef queue,
                     AudioQueueBufferRef buffer)
{
    size_t frames = buffer->mAudioDataBytesCapacity / (2 * sizeof(int16_t));
    (void)user;
    pthread_mutex_lock(&g_audio_mutex);
    if (g_audio_stop) {
        pthread_mutex_unlock(&g_audio_mutex);
        return;
    }
    audio_fill(g_sh, (int16_t *)buffer->mAudioData, frames);
    buffer->mAudioDataByteSize = buffer->mAudioDataBytesCapacity;
    AudioQueueEnqueueBuffer(queue, buffer, 0, NULL);
    pthread_mutex_unlock(&g_audio_mutex);
}

/* launch 换引擎：暂停队列并持锁到 audio_resume，期间回调阻塞，
   不会读到已释放的引擎/pak。音频未开时同样持锁配对。 */
static void audio_pause(shell *sh)
{
    (void)sh;
    if (g_queue)
        AudioQueuePause(g_queue);
    pthread_mutex_lock(&g_audio_mutex);
}

static void audio_resume(shell *sh)
{
    (void)sh;
    pthread_mutex_unlock(&g_audio_mutex);
    if (g_queue)
        AudioQueueStart(g_queue, NULL);
}

static void audio_init(shell *sh)
{
    AudioStreamBasicDescription fmt;
    int i;
    memset(&fmt, 0, sizeof(fmt));
    fmt.mSampleRate = OGS2_AUDIO_RATE;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger |
                       kLinearPCMFormatFlagIsPacked;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 16;
    fmt.mBytesPerFrame = 4;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerPacket = 4;
    if (AudioQueueNewOutput(&fmt, audio_cb, NULL, NULL, NULL, 0,
                            &g_queue) != noErr) {
        fprintf(stderr, "AudioQueueNewOutput failed (no sound)\n");
        g_queue = NULL;
        return;
    }
    ogs2_engine_apply_volume(sh->eng);
    for (i = 0; i < AUDIO_BUFS; i++) {
        AudioQueueBufferRef buffer;
        if (AudioQueueAllocateBuffer(g_queue, AUDIO_FRAMES * 4,
                                     &buffer) != noErr)
            break;
        audio_fill(sh, (int16_t *)buffer->mAudioData, AUDIO_FRAMES);
        buffer->mAudioDataByteSize = AUDIO_FRAMES * 4;
        AudioQueueEnqueueBuffer(g_queue, buffer, 0, NULL);
    }
    AudioQueueStart(g_queue, NULL);
}

static void audio_shutdown(void)
{
    if (!g_queue)
        return;
    pthread_mutex_lock(&g_audio_mutex);
    g_audio_stop = 1;
    pthread_mutex_unlock(&g_audio_mutex);
    AudioQueueStop(g_queue, true);
    AudioQueueDispose(g_queue, true);
    g_queue = NULL;
}

/* ---- 贴屏几何：800x600 等比例 letterbox（整数倍菜单可选） ---- */
static NSRect compute_dst(NSSize bounds)
{
    double scale;
    double dw, dh;
    if (bounds.width <= 0 || bounds.height <= 0)
        return NSZeroRect;
    if (g_sh && ogs2_engine_settings(g_sh->eng)->scale ==
                    OGS2_SCALE_INTEGER) {
        int s = (int)(bounds.width / OGS2_LOGICAL_W);
        if ((int)(bounds.height / OGS2_LOGICAL_H) < s)
            s = (int)(bounds.height / OGS2_LOGICAL_H);
        scale = s >= 1 ? s
                       : (bounds.width * OGS2_LOGICAL_H <
                                  bounds.height * OGS2_LOGICAL_W
                              ? bounds.width / OGS2_LOGICAL_W
                              : bounds.height / OGS2_LOGICAL_H);
    } else {
        scale = bounds.width * OGS2_LOGICAL_H <
                        bounds.height * OGS2_LOGICAL_W
                    ? bounds.width / OGS2_LOGICAL_W
                    : bounds.height / OGS2_LOGICAL_H;
    }
    dw = OGS2_LOGICAL_W * scale;
    dh = OGS2_LOGICAL_H * scale;
    return NSMakeRect((bounds.width - dw) / 2, (bounds.height - dh) / 2,
                      dw, dh);
}

/* 窗口坐标（flipped view，y 向下）-> 逻辑坐标，黑边外也照算 */
static void to_logical(NSPoint p, int *lx, int *ly)
{
    NSRect dst = compute_dst([g_view bounds].size);
    *lx = dst.size.width > 0
              ? (int)((p.x - dst.origin.x) * OGS2_LOGICAL_W /
                      dst.size.width)
              : 400;
    *ly = dst.size.height > 0
              ? (int)((p.y - dst.origin.y) * OGS2_LOGICAL_H /
                      dst.size.height)
              : 300;
}

/* ---- 系统黑体文字叠加（无 font.atlas 时） ----
   与 Windows GDI 叠加同几何：逐字固定步进（全角24/半角12、
   行高26、21全角/行、禁则挂行末），不靠比例字体自然换行。
   字体 PingFang SC 优先，回退 Heiti SC / STHeiti / 系统字体。 */
static NSString *g_face;
static NSFont *g_fonts[16];
static int g_font_px[16];
static int g_font_next;

static NSFont *get_font(int px)
{
    int i, slot;
    NSFont *font;
    if (px < 8)
        px = 8;
    for (i = 0; i < 16; i++)
        if (g_fonts[i] && g_font_px[i] == px)
            return g_fonts[i];
    if (!g_face) {
        static NSString *names[] = {
            @"PingFangSC-Regular", @"PingFang SC", @"STHeitiSC-Medium",
            @"Heiti SC", @"HiraginoSans-W3", nil
        };
        for (i = 0; names[i]; i++) {
            if ([NSFont fontWithName:names[i] size:12]) {
                g_face = [names[i] retain];
                break;
            }
        }
        fprintf(stderr, "text font: %s\n",
                g_face ? [g_face UTF8String] : "(system)");
    }
    slot = g_font_next;
    g_font_next = (g_font_next + 1) % 16;
    [g_fonts[slot] release];
    font = g_face ? [NSFont fontWithName:g_face size:px] : nil;
    if (!font)
        font = [NSFont systemFontOfSize:px];
    g_fonts[slot] = [font retain];
    g_font_px[slot] = px;
    return g_fonts[slot];
}

static NSDictionary *text_attrs(int px, NSColor *color)
{
    return [NSDictionary dictionaryWithObjectsAndKeys:
                get_font(px), NSFontAttributeName,
                color, NSForegroundColorAttributeName, nil];
}

static int wide_step(unichar c)
{
    if (c < 0x80 || (c >= 0xFF61 && c <= 0xFF9F))
        return 12; /* ASCII/半角片假名 */
    return 24;
}

static int wide_kinsoku(unichar c)
{
    static NSString *set;
    if (!set)
        set = [@"、。・！？」』】）］｝，．：；…‥ー"
               @"ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮ" retain];
    return [set rangeOfString:
                [NSString stringWithCharacters:&c length:1]].location !=
           NSNotFound;
}

/* 在 flipped view 里按左上角画一个字形（drawInRect 顶对齐） */
static void draw_glyph(NSString *s, double x, double y, int px,
                       NSDictionary *attrs)
{
    [s drawInRect:NSMakeRect(x, y, px * 3, px * 2) withAttributes:attrs];
}

/* 画一段文本，几何镜像核心 draw_text_run_alpha：start/shown 只计
   显示字符（控制码已剥），每页 4 行截断。dst 为贴屏矩形，
   scale=dst宽/800。 */
static void draw_run(NSRect dst, double scale,
                     const uint8_t *text, size_t len,
                     size_t start, size_t shown,
                     int x0, int y0, NSColor *color, int shadow)
{
    NSString *s = decode_text(ogs2_engine_settings(g_sh->eng)->encoding,
                              text, len);
    NSUInteger i, n;
    size_t count = 0;
    int cx = 0, cy = 0, px;
    NSDictionary *attrs, *shadow_attrs = nil;
    if (!s)
        return;
    px = (int)(OGS2_MSG_FONT_PX * scale + 0.5);
    attrs = text_attrs(px, color);
    if (shadow)
        shadow_attrs = text_attrs(px, [NSColor colorWithCalibratedRed:32 / 255.0
                                                                green:32 / 255.0
                                                                 blue:32 / 255.0
                                                                alpha:1]);
    n = [s length];
    for (i = 0; i < n && count < shown; i++) {
        unichar c = [s characterAtIndex:i];
        NSUInteger units = 1;
        int step;
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n)
            units = 2; /* 代理对算一个显示字符 */
        count++;
        if (count <= start) {
            i += units - 1;
            continue;
        }
        if (c == '\n') {
            cx = 0;
            cy++;
            continue;
        }
        if (c == '\r')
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
            double gx = dst.origin.x + (x0 + cx) * scale;
            double gy = dst.origin.y + (y0 + cy * OGS2_MSG_LINE_H) * scale;
            NSString *g = [s substringWithRange:NSMakeRange(i, units)];
            if (shadow_attrs) {
                double off = 2 * scale;
                if (off < 1)
                    off = 1;
                draw_glyph(g, gx + off, gy + off, px, shadow_attrs);
            }
            draw_glyph(g, gx, gy, px, attrs);
        }
        cx += step;
        i += units - 1;
    }
}

/* keep: 保留亮度分子/256（确认框 96、backlog 128、常态 256；
   核心已把帧压暗，壳层叠加正文同步灰显） */
static NSColor *argb_color_dim(uint32_t argb, int keep)
{
    int r = (argb >> 16) & 255, g = (argb >> 8) & 255, b = argb & 255;
    r = r * keep / 256; g = g * keep / 256; b = b * keep / 256;
    return [NSColor colorWithCalibratedRed:r / 255.0 green:g / 255.0
                                      blue:b / 255.0 alpha:1];
}

static NSColor *rgb_color(int r, int g, int b)
{
    return [NSColor colorWithCalibratedRed:r / 255.0 green:g / 255.0
                                      blue:b / 255.0 alpha:1];
}

/* 游戏文字叠加：MSG 名字/正文/#B 第二流、菜单说明、选择肢、
   backlog，与 Windows draw_game_text_gdi 同门控同几何。
   有 font.atlas 时核心已画字，调用方不进这里防双写。 */
static void draw_game_text(NSRect dst, double scale)
{
    shell *sh = g_sh;
    ogs2_engine *eng = sh->eng;
    int shadow = ogs2_engine_settings(eng)->text_shadow;
    int keep = ogs2_engine_confirm_active(eng) ? 96
               : ogs2_engine_backlog_active(eng) ? 128 : 256;
    if (ogs2_engine_msg_visible(eng)) {
        size_t len, len2, name_len;
        const uint8_t *text = ogs2_engine_msg_text(eng, &len);
        const uint8_t *text2 = ogs2_engine_msg_text2(eng, &len2);
        const uint8_t *name = ogs2_engine_msg_name(eng, &name_len);
        int x0 = ogs2_engine_msg_text_x(eng);
        NSColor *color = argb_color_dim(ogs2_engine_msg_color(eng), keep);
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
                draw_run(dst, scale, buf, n, 0, (size_t)-1,
                         x0, OGS2_MSG_TEXT_Y, color, shadow);
            }
            body_y += OGS2_MSG_LINE_H;
        }
        draw_run(dst, scale, text, len,
                 ogs2_engine_msg_page_start(eng),
                 ogs2_engine_msg_shown1(eng),
                 x0, body_y, color, shadow);
        if (text2)
            draw_run(dst, scale, text2, len2, 0,
                     ogs2_engine_msg_shown2(eng),
                     x0, 508,
                     argb_color_dim(ogs2_engine_msg_color2(eng), keep),
                     shadow);
    }
    {
        size_t desc_len = 0;
        const uint8_t *desc = ogs2_engine_menu_desc(eng, &desc_len);
        if (desc) {
            int dx = 235, dy = 500;
            ogs2_engine_menu_desc_pos(eng, &dx, &dy);
            draw_run(dst, scale, desc, desc_len, 0, (size_t)-1,
                     dx, dy, rgb_color(250, 250, 250), shadow);
        }
    }
    if (ogs2_engine_title_active(eng) == 0 &&
        !ogs2_engine_book_active(eng)) {
        uint32_t i, count = ogs2_engine_choice_count(eng);
        for (i = 0; i < count; i++) {
            int rx, ry, rw, rh, factor, alpha;
            const uint8_t *text;
            size_t len;
            NSUInteger j, n;
            int cx, dw, dh, tx, ty, cell_px;
            NSString *s;
            NSDictionary *attrs, *shadow_attrs = nil;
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
            { uint32_t col = ogs2_engine_choice_color(eng, i);
              attrs = text_attrs(cell_px,
                                 rgb_color((int)((col >> 16) & 255) * alpha / 255,
                                           (int)((col >> 8) & 255) * alpha / 255,
                                           (int)(col & 255) * alpha / 255)); }
            if (shadow && alpha >= 200)
                shadow_attrs = text_attrs(cell_px, rgb_color(32, 32, 32));
            s = decode_text(ogs2_engine_settings(eng)->encoding,
                            text, len);
            if (!s)
                continue;
            n = [s length];
            for (j = 0; j < n; j++) {
                int step = wide_step([s characterAtIndex:j]) * factor / 256;
                double gx = dst.origin.x + cx * scale;
                double gy = dst.origin.y +
                    (ry + (rh - dh) / 2 + ty * factor / 256) * scale;
                NSString *g = [s substringWithRange:NSMakeRange(j, 1)];
                if (step < 1)
                    step = 1;
                if (shadow_attrs) {
                    double off = 2 * scale;
                    if (off < 1) off = 1;
                    draw_glyph(g, gx + off, gy + off, cell_px,
                               shadow_attrs);
                }
                draw_glyph(g, gx, gy, cell_px, attrs);
                cx += step;
            }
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
            draw_run(dst, scale, text, len, 0, (size_t)-1,
                     bx, by,
                     i == ogs2_engine_backlog_hover(eng)
                         ? rgb_color(255, 98, 98)
                         : rgb_color(255, 255, 255),
                     0); /* 原版条目无阴影 */
        }
    }
}


/* GsWin5 无 font.atlas 时原生叠字（此前被排除，正文全无字）。 */
static void draw_gs5_text(NSRect dst, double scale)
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
                draw_run(dst, scale, (const uint8_t *)text, strlen(text),
                         0, (size_t)-1, 64, 56 + i * 102,
                         rgb_color(250,250,250), shadow);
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
                draw_run(dst, scale, (const uint8_t *)text, strlen(text),
                         0, (size_t)-1, 220, y0 + i * (bh + 8) + 6,
                         i == bst.sel_hover ? rgb_color(32,32,64)
                                            : rgb_color(250,250,250),
                         shadow && i != bst.sel_hover);
    }
    if (bst.msg_text[0] && bst.wait_kind == OGS5_WAIT_MSG)
        draw_run(dst, scale, (const uint8_t *)bst.msg_text,
                 strlen(bst.msg_text), 0, (size_t)-1, 52, 448,
                 rgb_color(250,250,250), shadow);
}

/* 启动列表游戏名（ini 名字多为 UTF-8，失败回退 CP936） */
static void draw_launcher_text(NSRect dst, double scale)
{
    shell *sh = g_sh;
    int i;
    NSDictionary *title_attrs =
        text_attrs((int)(22 * scale + 0.5), rgb_color(232, 220, 190));
    [@"OpenGsWin" drawInRect:NSMakeRect(dst.origin.x + 24 * scale,
                                        dst.origin.y + 14 * scale,
                                        400 * scale, 40 * scale)
              withAttributes:title_attrs];
    for (i = 0; i < sh->ui.count; i++) {
        int x, y, w, h;
        const ogs_launcher_entry *e;
        NSString *name, *eng_name;
        if (!ogs_launcher_ui_card_rect(&sh->ui, i, &x, &y, &w, &h))
            continue;
        e = &sh->games->entries[sh->ui.visible[i]];
        name = decode_ini_name(e->name);
        if (!name)
            continue;
        [name drawInRect:NSMakeRect(dst.origin.x + (x + 8) * scale,
                                    dst.origin.y + (y + h - 50) * scale,
                                    (w - 16) * scale, 24 * scale)
          withAttributes:text_attrs((int)(17 * scale + 0.5),
                                    rgb_color(245, 242, 235))];
        eng_name = e->engine == OGS_VERSION_GSWIN5 ? @"GsWin5" :
                   e->engine == OGS_VERSION_GSWIN2 ? @"GsWin2" : @"?";
        [eng_name drawInRect:NSMakeRect(dst.origin.x + (x + 8) * scale,
                                        dst.origin.y + (y + h - 28) * scale,
                                        (w - 16) * scale, 20 * scale)
              withAttributes:text_attrs((int)(13 * scale + 0.5),
                                        rgb_color(170, 170, 190))];
    }
}

/* ---- Tab 移植设置面板（与 Windows 面板同视觉） ---- */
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

static void draw_panel(NSRect dst, double scale)
{
    shell *sh = g_sh;
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    int lang = ogs_menu_lang_clamp(sh->menu_language);
    /* 本地值字符串（UTF-8），与 Linux/Windows 壳同文案 */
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
    NSString *values[MENU_ITEMS];
    NSString *title;
    NSRect pr;
    NSBezierPath *path;
    NSDictionary *title_attrs;
    NSSize title_sz;
    int i;
    pr = NSMakeRect(dst.origin.x + PANEL_X * scale,
                    dst.origin.y + PANEL_Y * scale,
                    PANEL_W * scale, PANEL_H * scale);
    path = [NSBezierPath bezierPathWithRoundedRect:pr
                                           xRadius:10 * scale + 2
                                           yRadius:10 * scale + 2];
    [rgb_color(18, 18, 28) setFill];
    [path fill];
    [rgb_color(150, 128, 84) setStroke];
    [path setLineWidth:1];
    [path stroke];
    title = [NSString stringWithUTF8String:ogs_menu_title[lang]];
    title_attrs = text_attrs((int)(20 * scale + 0.5),
                             rgb_color(232, 220, 190));
    title_sz = [title sizeWithAttributes:title_attrs];
    [title drawInRect:NSMakeRect(pr.origin.x + 22 * scale,
                                 pr.origin.y + 12 * scale,
                                 title_sz.width + 4, 30 * scale)
       withAttributes:title_attrs];
    [[NSString stringWithUTF8String:ogs_menu_footer[lang]]
        drawInRect:NSMakeRect(pr.origin.x + 22 * scale +
                                  title_sz.width + 14 * scale,
                              pr.origin.y + 18 * scale,
                              240 * scale, 20 * scale)
    withAttributes:text_attrs((int)(13 * scale + 0.5),
                              rgb_color(150, 148, 140))];
    values[0] = [NSString stringWithFormat:@"%s%s",
        st->encoding == OGS2_ENCODING_CP936 ? "CP936" :
        st->encoding == OGS2_ENCODING_UTF8 ? "UTF-8" : "CP932",
        st->encoding == OGS2_ENCODING_CP936 ? enc_suffix[lang][0] :
        st->encoding == OGS2_ENCODING_UTF8 ? "" : enc_suffix[lang][1]];
    values[1] = [NSString stringWithFormat:@"%d", st->text_speed_level];
    values[2] = [NSString stringWithUTF8String:
        st->scale == OGS2_SCALE_FIT ? ogs_menu_fit[lang]
                                    : ogs_menu_integer[lang]];
    values[3] = [NSString stringWithUTF8String:
        sh->fullscreen ? ogs_menu_on[lang] : ogs_menu_off[lang]];
    values[4] = [NSString stringWithFormat:@"%d", st->volume];
    {
        int auto_on, skip_on;
        if (sh->gswin5_active && sh->be5) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh->be5->impl, &bst);
            auto_on = bst.auto_mode;
            skip_on = bst.skip_mode; /* 含 Ctrl 按住 */
        } else {
            auto_on = ogs2_engine_auto_mode(sh->eng);
            skip_on = ogs2_engine_skip_mode(sh->eng);
        }
        values[5] = [NSString stringWithUTF8String:
            auto_on ? ogs_menu_on[lang] : ogs_menu_off[lang]];
        values[6] = [NSString stringWithUTF8String:
            skip_on ? ogs_menu_on[lang] : ogs_menu_off[lang]];
    }
    values[7] = @"F1"; values[8] = @"F2";
    values[9] = [NSString stringWithUTF8String:wheel_val[lang]];
    values[10] = [NSString stringWithUTF8String:rclick_val[lang]];
    values[11] = @"T"; values[12] = @"F7/长按";
    values[13] = @"F3";
    values[14] = [NSString stringWithUTF8String:
                      ogs_menu_lang_name[lang]];
    values[15] = @"";
    for (i = 0; i < MENU_ITEMS; i++) {
        int ry = PANEL_Y + PANEL_TITLE_H + i * PANEL_ROW_H;
        NSRect rr = NSMakeRect(dst.origin.x + (PANEL_X + 10) * scale,
                               dst.origin.y + ry * scale,
                               (PANEL_W - 20) * scale, PANEL_ROW_H * scale);
        NSDictionary *label_attrs, *value_attrs;
        if (i == sh->menu_sel) {
            NSBezierPath *sel = [NSBezierPath
                bezierPathWithRoundedRect:NSInsetRect(rr, 0, 2)
                                  xRadius:6 * scale + 2
                                  yRadius:6 * scale + 2];
            [rgb_color(52, 48, 40) setFill];
            [sel fill];
            [rgb_color(120, 104, 70) setStroke];
            [sel setLineWidth:1];
            [sel stroke];
        }
        label_attrs = text_attrs((int)(18 * scale + 0.5),
                                 i == sh->menu_sel
                                     ? rgb_color(250, 244, 224)
                                     : rgb_color(216, 212, 202));
        [[NSString stringWithUTF8String:ogs_menu_str(lang, i)]
            drawInRect:NSMakeRect(dst.origin.x +
                                      (PANEL_X + 24) * scale,
                                  dst.origin.y + (ry + 6) * scale,
                                  200 * scale, 26 * scale)
        withAttributes:label_attrs];
        if ([values[i] length]) {
            /* 值右对齐，可调项左右各留 ◀ ▶ 提示 */
            NSString *v = (i < 7 || i == 14)
                ? [NSString stringWithFormat:@"◀ %@ ▶", values[i]]
                : values[i];
            NSSize sz;
            value_attrs = text_attrs((int)(18 * scale + 0.5),
                                     i == sh->menu_sel
                                         ? rgb_color(240, 222, 170)
                                         : rgb_color(190, 186, 174));
            sz = [v sizeWithAttributes:value_attrs];
            [v drawInRect:NSMakeRect(NSMaxX(rr) - 14 * scale - sz.width,
                                     dst.origin.y + (ry + 6) * scale,
                                     sz.width + 4, 26 * scale)
           withAttributes:value_attrs];
        }
    }
    [[NSString stringWithUTF8String:foot_val[lang]]
        drawInRect:NSMakeRect(pr.origin.x + 22 * scale,
                              NSMaxY(pr) - 26 * scale,
                              340 * scale, 20 * scale)
    withAttributes:text_attrs((int)(13 * scale + 0.5),
                              rgb_color(150, 148, 140))];
}

/* ---- 全屏（系统原生，独立 Space） ---- */
static void shell_toggle_fullscreen(shell *sh)
{
    if (!g_window)
        return;
    sh->fullscreen = !sh->fullscreen; /* 通知到达时再校准 */
    [g_window toggleFullScreen:nil];
    sh->force_draw = 1;
    [g_view setNeedsDisplay:YES];
}

static void apply_saved_fullscreen(shell *sh)
{
    if (g_window && sh->saved_fullscreen_valid &&
        sh->fullscreen != sh->saved_fullscreen)
        shell_toggle_fullscreen(sh);
}

/* 返回 1 表示退出。keyCode 为 macOS 虚拟键码，ch 为忽略修饰键的
   小写字符（无字符时 0）。映射与 Windows 壳一致。 */
static int handle_key(shell *sh, unsigned short key, unichar ch,
                      int repeat, int alt, int ctrl, int shift)
{
    enum {
        KEY_ESC = 53, KEY_TAB = 48, KEY_RETURN = 36, KEY_KP_ENTER = 76,
        KEY_SPACE = 49, KEY_LEFT = 123, KEY_RIGHT = 124, KEY_DOWN = 125,
        KEY_UP = 126, KEY_F1 = 122, KEY_F2 = 120, KEY_F3 = 99,
        KEY_F5 = 96, KEY_F7 = 98, KEY_KP0 = 82
    };
    if (key == KEY_F5 || ((key == KEY_RETURN || key == KEY_KP_ENTER) &&
                          alt)) {
        if (!repeat)
            shell_toggle_fullscreen(sh);
        return 0;
    }
    if (sh->launcher_active) {
        const ogs_launcher_entry *sel;
        if (repeat)
            return 0;
        switch (key) {
        case KEY_UP: ogs_launcher_ui_move(&sh->ui, 0, -1); break;
        case KEY_DOWN: ogs_launcher_ui_move(&sh->ui, 0, 1); break;
        case KEY_LEFT: ogs_launcher_ui_move(&sh->ui, -1, 0); break;
        case KEY_RIGHT: ogs_launcher_ui_move(&sh->ui, 1, 0); break;
        case KEY_RETURN: case KEY_KP_ENTER: case KEY_SPACE:
            sel = ogs_launcher_ui_selected(&sh->ui);
            if (sel)
                launch_entry(sh, sel);
            break;
        case KEY_ESC:
            return 1;
        default:
            if (ch == 'z') {
                sel = ogs_launcher_ui_selected(&sh->ui);
                if (sel)
                    launch_entry(sh, sel);
            } else if (ch == 'x' || ch == 'q')
                return 1;
            break;
        }
        sh->force_draw = 1;
        return 0;
    }
    if (sh->menu_open) {
        /* Tab 面板打开时暂停推进（tick 不 update），按键只进面板 */
        if (repeat && key != KEY_UP && key != KEY_DOWN &&
            key != KEY_LEFT && key != KEY_RIGHT)
            return 0;
        switch (key) {
        case KEY_TAB: case KEY_ESC:
            sh->menu_open = 0;
            sh->force_draw = 1;
            break;
        case KEY_UP:
            sh->menu_sel = (sh->menu_sel + MENU_ITEMS - 1) % MENU_ITEMS;
            sh->force_draw = 1;
            break;
        case KEY_DOWN:
            sh->menu_sel = (sh->menu_sel + 1) % MENU_ITEMS;
            sh->force_draw = 1;
            break;
        case KEY_LEFT: return menu_adjust(sh, -1);
        case KEY_RIGHT: return menu_adjust(sh, 1);
        case KEY_RETURN: case KEY_KP_ENTER: case KEY_SPACE:
            return menu_adjust(sh, shift ? 2 : 1);
        default:
            if (ch == 'm') {
                sh->menu_open = 0;
                sh->force_draw = 1;
            }
            break;
        }
        return 0;
    }
    /* 按住重复：原版方向边沿只触发一次，仅 backlog 持 Up/Down
       加速滚动；其余忽略 repeat。 */
    if (repeat) {
        int backlog;
        if (sh->gswin5_active && sh->be5) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh->be5->impl, &bst);
            backlog = bst.backlog_active;
        } else
            backlog = ogs2_engine_backlog_active(sh->eng);
        if (!(backlog && (key == KEY_UP || key == KEY_DOWN)))
            return 0;
    }
    switch (key) {
    case KEY_RETURN: case KEY_KP_ENTER: case KEY_SPACE:
        return action_confirm(sh);
    case KEY_ESC:
        return action_cancel(sh);
    case KEY_UP: action_move(sh, -1, 1); break;
    case KEY_DOWN: action_move(sh, 1, 1); break;
    case KEY_LEFT: action_move(sh, -1, 0); break;
    case KEY_RIGHT: action_move(sh, 1, 0); break;
    case KEY_F1: shell_command(sh, 1); break;
    case KEY_F2: shell_command(sh, 2); break;
    case KEY_F3: shell_command(sh, 3); break;
    case KEY_F7: shell_command(sh, shift ? 16 : 10); break;
    case KEY_KP0:
        if (sh->gswin5_active)
            shell_flash(sh, "GsWin5: force-unread not available");
        else
            ogs2_engine_toggle_force_unread(sh->eng);
        break;
    case KEY_TAB:
        sh->menu_open = !sh->menu_open;
        sh->force_draw = 1;
        break;
    default:
        switch (ch) {
        case 'z': return action_confirm(sh);
        case 'x': return action_cancel(sh);
        case 'a':
            if (sh->gswin5_active)
                shell_command(sh, 8);
            else
                ogs2_engine_toggle_auto(sh->eng);
            break;
        case 'k':
            if (sh->gswin5_active)
                shell_command(sh, 9);
            else
                ogs2_engine_toggle_skip(sh->eng);
            break;
        case 's':
            if (!ctrl)
                shell_command(sh, 13); /* S 快存（GsWin2 103/GsWin5 127） */
            break;
        case 'l': shell_command(sh, 14); break;
        case 'r':
            if (ctrl)
                shell_command(sh, 12); /* Ctrl+R（GsWin5 无此命令） */
            break;
        case 't': shell_command(sh, 4); break;
        case 'm':
            sh->menu_open = !sh->menu_open;
            sh->force_draw = 1;
            break;
        case 'q': return 1;
        default: break;
        }
        break;
    }
    return 0;
}

/* ---- NSView：flipped（y 向下与逻辑坐标一致）贴屏+输入 ---- */
@interface OGSView : NSView
@end

@implementation OGSView

- (BOOL)isFlipped
{
    return YES;
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (BOOL)resignFirstResponder
{
    if (g_sh) {
        ogs2_engine_set_ctrl_skip(g_sh->eng, 0);
        if (g_sh->gswin5_active && g_sh->be5)
            ogs5_backend_set_ctrl_skip(g_sh->be5->impl, 0);
    }
    return [super resignFirstResponder];
}

- (void)updateTrackingAreas
{
    NSTrackingArea *area;
    [super updateTrackingAreas];
    for (area in [self trackingAreas])
        [self removeTrackingArea:area];
    area = [[NSTrackingArea alloc]
        initWithRect:[self bounds]
             options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow |
                     NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:area];
    [area release];
}

- (void)drawRect:(NSRect)dirty
{
    static uint8_t rgb[OGS2_LOGICAL_W * OGS2_LOGICAL_H * 3];
    NSRect bounds = [self bounds];
    NSRect dst;
    double scale;
    int i;
    (void)dirty;
    [[NSColor blackColor] setFill];
    NSRectFill(bounds);
    if (!g_sh || !g_sh->fb_copy)
        return;
    dst = compute_dst(bounds.size);
    if (dst.size.width <= 0 || dst.size.height <= 0)
        return;
    scale = dst.size.width / OGS2_LOGICAL_W;
    /* RGB565 -> RGB888 展开后经 NSBitmapImageRep 贴屏；
       放大最近邻保像素锐度，缩小插值防丢行（同 Windows）。 */
    for (i = 0; i < OGS2_LOGICAL_W * OGS2_LOGICAL_H; i++) {
        uint16_t v = g_sh->fb_copy[i];
        int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
        rgb[i * 3] = (uint8_t)((r << 3) | (r >> 2));
        rgb[i * 3 + 1] = (uint8_t)((g << 2) | (g >> 4));
        rgb[i * 3 + 2] = (uint8_t)((b << 3) | (b >> 2));
    }
    {
        uint8_t *planes[1] = { rgb };
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:planes
                          pixelsWide:OGS2_LOGICAL_W
                          pixelsHigh:OGS2_LOGICAL_H
                       bitsPerSample:8
                     samplesPerPixel:3
                            hasAlpha:NO
                            isPlanar:NO
                      colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:OGS2_LOGICAL_W * 3
                        bitsPerPixel:24];
        NSImage *img = [[NSImage alloc]
            initWithSize:NSMakeSize(OGS2_LOGICAL_W, OGS2_LOGICAL_H)];
        [img setCacheMode:NSImageCacheNever];
        [img addRepresentation:rep];
        [[NSGraphicsContext currentContext]
            setImageInterpolation:dst.size.width >= OGS2_LOGICAL_W
                                      ? NSImageInterpolationNone
                                      : NSImageInterpolationMedium];
        /* respectFlipped:YES：flipped view 里图像保持正向不颠倒 */
        [img drawInRect:dst
               fromRect:NSZeroRect
              operation:NSCompositingOperationCopy
               fraction:1.0
         respectFlipped:YES
                  hints:nil];
        [img release];
        [rep release];
    }
    /* 文字/面板叠加裁剪到画面矩形，不溢进黑边 */
    [NSGraphicsContext saveGraphicsState];
    NSRectClip(dst);
    if (g_sh->launcher_active) {
        if (!g_sh->atlas.data)
            draw_launcher_text(dst, scale);
    } else if (g_sh->started && !g_sh->atlas.data) {
        if (g_sh->gswin5_active)
            draw_gs5_text(dst, scale);
        else
            draw_game_text(dst, scale);
    }
    if (g_sh->menu_open && g_sh->started)
        draw_panel(dst, scale);
    [NSGraphicsContext restoreGraphicsState];
}

- (void)handleMouseDown:(NSEvent *)event button:(int)button
{
    shell *sh = g_sh;
    NSPoint p;
    int lx, ly;
    if (!sh)
        return;
    p = [self convertPoint:[event locationInWindow] fromView:nil];
    to_logical(p, &lx, &ly);
    if (sh->launcher_active) {
        if (button != 1) { /* 右键不启动（mac 习惯） */
            int idx = ogs_launcher_ui_tap(&sh->ui, lx, ly);
            if (idx >= 0)
                launch_entry(sh, &sh->games->entries[idx]);
        }
        sh->force_draw = 1;
    } else if (sh->menu_open) {
        int row = panel_row_at(lx, ly);
        if (button == 1 || row < 0) {
            sh->menu_open = 0; /* 右键/点面板外关闭，不进引擎 */
            sh->force_draw = 1;
        } else if (row == 12 && button == 0) {
            sh->menu_sel = row;
            sh->menu_gallery_down_s = [event timestamp];
            sh->force_draw = 1;
        } else if (row != sh->menu_sel) {
            sh->menu_sel = row;
            sh->force_draw = 1;
        } else if (menu_adjust(sh, lx < PANEL_X + PANEL_W / 2 ? -1 : 1)) {
            [NSApp terminate:nil];
            return;
        }
    } else if (lx >= 0 && lx < OGS2_LOGICAL_W &&
               ly >= 0 && ly < OGS2_LOGICAL_H) {
        if (sh->gswin5_active && sh->be5) {
            if (button == 1)
                sh->be5->ops->cancel(sh->be5->impl, lx, ly);
            else {
                sh->be5->ops->press(sh->be5->impl, lx, ly);
                sh->be5->ops->tap(sh->be5->impl, lx, ly);
            }
        } else if (button == 1)
            ogs2_engine_cancel(sh->eng, lx, ly);
        else {
            ogs2_engine_press(sh->eng, lx, ly);
            ogs2_engine_tap(sh->eng, lx, ly);
        }
        sh->force_draw = 1;
    }
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)event
{
    [self handleMouseDown:event button:0];
}

- (void)rightMouseDown:(NSEvent *)event
{
    [self handleMouseDown:event button:1];
}

- (void)otherMouseDown:(NSEvent *)event
{
    [self handleMouseDown:event button:2];
}

- (void)mouseUp:(NSEvent *)event
{
    if (g_sh && g_sh->menu_open && g_sh->menu_gallery_down_s > 0) {
        double dur = [event timestamp] - g_sh->menu_gallery_down_s;
        g_sh->menu_gallery_down_s = 0;
        menu_adjust(g_sh, dur >= 0.6 ? 2 : 1);
        [self setNeedsDisplay:YES];
        return;
    }
    /* GsWin5 press=hover，无 release 语义 */
    if (g_sh && !g_sh->launcher_active && !g_sh->gswin5_active)
        ogs2_engine_release(g_sh->eng);
}

- (void)rightMouseUp:(NSEvent *)event
{
    [self mouseUp:event];
}

- (void)otherMouseUp:(NSEvent *)event
{
    [self mouseUp:event];
}

- (void)handleMouseMoved:(NSEvent *)event
{
    shell *sh = g_sh;
    NSPoint p;
    int lx, ly;
    if (!sh)
        return;
    p = [self convertPoint:[event locationInWindow] fromView:nil];
    to_logical(p, &lx, &ly);
    if (sh->menu_open) {
        int row = panel_row_at(lx, ly);
        if (row >= 0 && row != sh->menu_sel) {
            sh->menu_sel = row;
            sh->force_draw = 1;
            [self setNeedsDisplay:YES];
        }
    } else if (!sh->launcher_active) {
        if (sh->gswin5_active && sh->be5)
            sh->be5->ops->hover(sh->be5->impl, lx, ly);
        else
            ogs2_engine_hover(sh->eng, lx, ly); /* 菜单悬停态/说明文 */
    }
}

- (void)mouseMoved:(NSEvent *)event
{
    [self handleMouseMoved:event];
}

- (void)mouseDragged:(NSEvent *)event
{
    [self handleMouseMoved:event]; /* 滑杆拖动靠 hover 改值 */
}

- (void)scrollWheel:(NSEvent *)event
{
    shell *sh = g_sh;
    double dy;
    int dir = 0, lx, ly;
    NSPoint p;
    if (!sh)
        return;
    /* deltaY>0 为向上滚（自然滚动下双指下滑=回看，与浏览器一致）：
       dir=-1 回想，dir=+1 推进。触控板精确增量攒够一步再发，
       免得 backlog 一滑飞几十条；鼠标滚轮一格一步。 */
    if ([event hasPreciseScrollingDeltas]) {
        sh->scroll_acc += [event scrollingDeltaY];
        if (sh->scroll_acc >= 10) {
            dir = -1;
            sh->scroll_acc = 0;
        } else if (sh->scroll_acc <= -10) {
            dir = 1;
            sh->scroll_acc = 0;
        }
    } else {
        dy = [event deltaY];
        if (dy > 0)
            dir = -1;
        else if (dy < 0)
            dir = 1;
    }
    if (!dir)
        return;
    if (sh->launcher_active) {
        ogs_launcher_ui_wheel(&sh->ui, dir);
        sh->force_draw = 1;
        [self setNeedsDisplay:YES];
    } else if (!sh->menu_open) {
        p = [self convertPoint:[event locationInWindow] fromView:nil];
        to_logical(p, &lx, &ly);
        if (sh->gswin5_active && sh->be5)
            sh->be5->ops->wheel(sh->be5->impl, dir, lx, ly);
        else
            ogs2_engine_wheel(sh->eng, dir, lx, ly);
        sh->force_draw = 1;
    }
}

- (void)keyDown:(NSEvent *)event
{
    shell *sh = g_sh;
    NSEventModifierFlags flags = [event modifierFlags];
    NSString *chars = [[event charactersIgnoringModifiers] lowercaseString];
    unichar ch = [chars length] ? [chars characterAtIndex:0] : 0;
    int quit;
    if (!sh)
        return;
    if (flags & NSEventModifierFlagCommand) {
        /* Cmd 组合不进游戏（Cmd+Q 菜单处理，Cmd+F 全屏） */
        if (ch == 'f' && ![event isARepeat])
            shell_toggle_fullscreen(sh);
        return;
    }
    quit = handle_key(sh, [event keyCode], ch, [event isARepeat],
                      (flags & NSEventModifierFlagOption) != 0,
                      (flags & NSEventModifierFlagControl) != 0,
                      (flags & NSEventModifierFlagShift) != 0);
    [self setNeedsDisplay:YES];
    if (quit)
        [NSApp terminate:nil];
}

- (void)flagsChanged:(NSEvent *)event
{
    shell *sh = g_sh;
    int on;
    if (!sh)
        return;
    /* Ctrl 按住快进（原版），松开解除；列表/面板打开时强制松开，
       防面板内松 Ctrl 后快进粘连 */
    on = !sh->launcher_active && !sh->menu_open &&
         ([event modifierFlags] & NSEventModifierFlagControl) != 0;
    ogs2_engine_set_ctrl_skip(sh->eng, on);
    if (sh->gswin5_active && sh->be5)
        ogs5_backend_set_ctrl_skip(sh->be5->impl, on);
}

@end

/* ---- App delegate：tick 推进/关窗确认/退出落盘 ---- */
@interface OGSAppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate> {
    long maxFrames;
    unsigned frameCount;
    uint64_t lastMs;
    int cleanedUp;
}
- (void)setMaxFrames:(long)n;
- (void)tick:(NSTimer *)timer;
@end

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

@implementation OGSAppDelegate

- (void)setMaxFrames:(long)n
{
    maxFrames = n;
    lastMs = now_ms();
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:
    (NSApplication *)app
{
    (void)app;
    return YES;
}

- (BOOL)windowShouldClose:(NSWindow *)window
{
    shell *sh = g_sh;
    (void)window;
    /* 原版 WM_CLOSE 先开退出确认框，已在框内再关才直退；
       启动列表/无游戏时直接退。GsWin5 走命令 11 压栈
       SysQueryExit，已在系统画面内命令被挡下则直退。 */
    if (!sh || sh->launcher_active || !sh->started)
        return YES;
    if (sh->gswin5_active && sh->be5) {
        if (sh->be5->ops->done(sh->be5->impl) ||
            !sh->be5->ops->command(sh->be5->impl, 11))
            return YES;
    } else if (ogs2_engine_confirm_active(sh->eng) == 2 ||
               !ogs2_engine_command(sh->eng, 11))
        return YES;
    sh->force_draw = 1;
    [g_view setNeedsDisplay:YES];
    return NO;
}

- (void)windowDidEnterFullScreen:(NSNotification *)note
{
    (void)note;
    if (g_sh) {
        g_sh->fullscreen = 1;
        g_sh->force_draw = 1;
        shell_settings_save(g_sh);
    }
}

- (void)windowDidExitFullScreen:(NSNotification *)note
{
    (void)note;
    if (g_sh) {
        g_sh->fullscreen = 0;
        g_sh->force_draw = 1;
        shell_settings_save(g_sh);
    }
}

- (void)windowDidResize:(NSNotification *)note
{
    (void)note;
    if (g_sh)
        g_sh->force_draw = 1;
    [g_view setNeedsDisplay:YES];
}

- (void)applicationWillTerminate:(NSNotification *)note
{
    shell *sh = g_sh;
    int i;
    (void)note;
    if (!sh || cleanedUp)
        return;
    cleanedUp = 1;
    audio_shutdown();
    if (sh->started) {
        if (sh->gswin5_active)
            gswin5_write_sys_files(sh); /* 退出前写一次系统文件 */
        else
            system_save(sh);
        shell_settings_save(sh);
    }
    free(sh->fb_copy);
    free(sh->fb_prev);
    free(sh->load_buf);
    teardown_be5(sh); /* 后端借 pak 映射，先拆后端再释放 pak */
    ogs2_engine_free(sh->eng);
    for (i = 0; i < sh->pak_count; i++)
        blob_release(&sh->paks[i]);
    sh->pak_count = 0;
    ogs2_atlas_free(&sh->atlas);
    for (i = 0; i < OGS_LAUNCHER_MAX_GAMES; i++)
        ogs2_image_free(&sh->covers[i]);
    ogs2_fb_free(&sh->launcher_fb);
    free(sh->games);
}

- (void)tick:(NSTimer *)timer
{
    shell *sh = g_sh;
    uint64_t now;
    uint32_t dt;
    (void)timer;
    if (!sh)
        return;
    now = now_ms();
    dt = (uint32_t)(now - lastMs);
    lastMs = now;
    if (dt > 100)
        dt = 100;

    if (sh->launcher_active) {
        draw_launcher(sh);
        if (sh->force_draw ||
            memcmp(sh->fb_copy, sh->fb_prev,
                   OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
            memcpy(sh->fb_prev, sh->fb_copy,
                   OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            sh->force_draw = 0;
            [g_view setNeedsDisplay:YES];
        }
    } else {
        const ogs2_fb *fb;
        uint32_t gen;
        if (sh->flash[0] && now >= sh->flash_until_ms) {
            sh->flash[0] = '\0'; /* 提示过期，强制重绘干净帧 */
            sh->force_draw = 1;
        }
        if (sh->started && !sh->menu_open) {
            if (sh->gswin5_active && sh->be5)
                sh->be5->ops->update(sh->be5->impl, dt);
            else
                ogs2_engine_update(sh->eng, dt);
        }
        if (sh->gswin5_active && sh->be5
                ? sh->be5->ops->done(sh->be5->impl)
                : ogs2_engine_exit_requested(sh->eng)) {
            [NSApp terminate:nil]; /* 退出确认选是/脚本结束 */
            return;
        }
        fb = sh->gswin5_active && sh->be5
                 ? sh->be5->ops->frame(sh->be5->impl)
                 : ogs2_engine_frame(sh->eng);
        gen = sh->gswin5_active && sh->be5
                  ? sh->be5->ops->frame_gen(sh->be5->impl)
                  : ogs2_engine_frame_gen(sh->eng);
        if (!(sh->started && !sh->force_draw && gen == sh->last_gen &&
              sh->choice_sel == sh->last_sel &&
              sh->menu_open == sh->last_menu_open)) {
            sh->last_gen = gen;
            sh->last_sel = sh->choice_sel;
            sh->last_menu_open = sh->menu_open;
            memcpy(sh->fb_copy, fb->px,
                   OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            if (!sh->started) {
                fill_rect(sh->fb_copy, 0, 0, OGS2_LOGICAL_W,
                          OGS2_LOGICAL_H, ogs2_rgb565(24, 24, 64));
                draw_text(sh->fb_copy, 60, 60, "OpenGsWin",
                          ogs2_rgb565(255, 255, 0), 3);
                draw_text(sh->fb_copy, 60, 130, sh->status,
                          ogs2_rgb565(255, 255, 255), 2);
            }
            if (sh->started && sh->flash[0])
                draw_text(sh->fb_copy, 24, OGS2_LOGICAL_H - 18,
                          sh->flash, ogs2_rgb565(255, 160, 80), 1);
            /* 选择肢高亮由核心 SYSG003 光晕绘制，壳层不叠自创框；
               Tab 面板在 drawRect 里叠加，不进帧缓冲 */
            /* 无字形图集时正文在 drawRect 里叠加、不进帧缓冲，
               纯文字变化（逐字显示）底图不变，memcmp 会误滤漏刷；
               此时 gen 变化即重绘。有图集时文字在帧内，memcmp
               有效。GsWin5 无原生叠加，文字（或占位）在帧内，
               同有图集走 memcmp。 */
            if (sh->force_draw ||
                (!sh->atlas.data && !sh->gswin5_active) ||
                memcmp(sh->fb_copy, sh->fb_prev,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                memcpy(sh->fb_prev, sh->fb_copy,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                sh->force_draw = 0;
                [g_view setNeedsDisplay:YES];
            }
        }
    }

    frameCount++;
    if (sh->started && (frameCount == 120 || frameCount % 600 == 0)) {
        if (sh->gswin5_active)
            gswin5_write_sys_files(sh);
        else
            system_save(sh); /* G[100] 等尽早落盘防重走首运行 */
    }
    if (maxFrames > 0 && --maxFrames == 0)
        [NSApp terminate:nil];
}

@end

static void copy_nsstring_path(NSString *s, char *out, size_t cap)
{
    if (!s || ![s getFileSystemRepresentation:out maxLength:cap])
        snprintf(out, cap, ".");
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    static shell sh;
    char app_dir[PATH_MAX], exe_dir[PATH_MAX], support_dir[PATH_MAX];
    char roots_buf[6][PATH_MAX];
    const char *roots[6];
    int nroots = 0;
    const char *game_dir_arg = NULL;
    const char *game_id_arg = NULL;
    int list_games = 0;
    long max_frames = -1;
    int i, in_bundle = 0;
    NSString *bundle_path, *exe_path;
    OGSAppDelegate *delegate = nil;
    NSWindow *window = nil;
    OGSView *view = nil;
    NSTimer *timer = nil;

    memset(&sh, 0, sizeof(sh));
    g_sh = &sh;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc)
            game_dir_arg = argv[++i];
        else if (strcmp(argv[i], "--game") == 0 && i + 1 < argc)
            game_id_arg = argv[++i];
        else if (strcmp(argv[i], "--list-games") == 0)
            list_games = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atol(argv[++i]);
        /* Finder 启动可能带 -psn_… 等系统参数，忽略 */
    }

    /* .app 同目录 = bundle 的父目录（pak/game/saves 放 .app 旁）；
       裸二进制运行时同目录 = 可执行文件所在目录。 */
    bundle_path = [[NSBundle mainBundle] bundlePath];
    exe_path = [[NSBundle mainBundle] executablePath];
    if (!exe_path && argc > 0)
        exe_path = [NSString stringWithUTF8String:argv[0]];
    copy_nsstring_path([exe_path stringByDeletingLastPathComponent],
                       exe_dir, sizeof(exe_dir));
    if (bundle_path && [bundle_path hasSuffix:@".app"]) {
        in_bundle = 1;
        copy_nsstring_path([bundle_path stringByDeletingLastPathComponent],
                           app_dir, sizeof(app_dir));
    } else {
        snprintf(app_dir, sizeof(app_dir), "%s", exe_dir);
    }
    snprintf(support_dir, sizeof(support_dir),
             "%s/Library/Application Support/OpenGsWin",
             [NSHomeDirectory() fileSystemRepresentation]);

    sh.eng = ogs2_engine_new();
    if (!sh.eng)
        return 1;
    /* 默认等比例铺满（保持宽高比、黑边最小），整数倍在菜单里选 */
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;
    if (access(app_dir, W_OK) == 0) {
        snprintf(sh.base_save_dir, sizeof(sh.base_save_dir), "%s/saves",
                 app_dir);
    } else {
        /* .app 装在 /Applications 等只读位置：存档退到用户目录 */
        mkdir(support_dir, 0777);
        snprintf(sh.base_save_dir, sizeof(sh.base_save_dir), "%s/saves",
                 support_dir);
        fprintf(stderr, "app dir not writable, saves in %s\n",
                sh.base_save_dir);
    }
    snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", sh.base_save_dir);

    /* 资源根低->高优先：bundle Resources/game、用户目录 game/、
       .app 同目录 game/、同目录与当前目录平铺 pak、--game-dir。
       game/ 扫描子文件夹 ini + 平铺探测；同目录只探平铺。 */
    if (in_bundle) {
        snprintf(roots_buf[nroots], PATH_MAX,
                 "%s/Contents/Resources/game",
                 [bundle_path fileSystemRepresentation]);
        roots[nroots] = roots_buf[nroots];
        nroots++;
    }
    snprintf(roots_buf[nroots], PATH_MAX, "%s/game", support_dir);
    roots[nroots] = roots_buf[nroots];
    nroots++;
    snprintf(roots_buf[nroots], PATH_MAX, "%s/game", app_dir);
    roots[nroots] = roots_buf[nroots];
    nroots++;
    if (game_dir_arg) {
        snprintf(roots_buf[nroots], PATH_MAX, "%s", game_dir_arg);
        roots[nroots] = roots_buf[nroots];
        nroots++;
    }
    /* 先出窗再 scan/launch（慢磁盘/单核不黑屏等扫描）：
       --list-games 是命令行模式，不出窗。fb 先分配并备 Loading 帧，
       drawRect 只贴 fb_copy，此时 started/launcher 均为 0 安全。 */
    if (!list_games) {
        sh.fb_copy = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        sh.fb_prev = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        if (!sh.fb_copy || !sh.fb_prev)
            return 1;
        memset(sh.fb_copy, 0, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        memset(sh.fb_prev, 0xA5, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        sh.force_draw = 1;
        snprintf(sh.status, sizeof(sh.status), "Loading...");
        fill_rect(sh.fb_copy, 0, 0, OGS2_LOGICAL_W,
                  OGS2_LOGICAL_H, ogs2_rgb565(24, 24, 64));
        draw_text(sh.fb_copy, 60, 60, "OpenGsWin",
                  ogs2_rgb565(255, 255, 0), 3);
        draw_text(sh.fb_copy, 60, 130, sh.status,
                  ogs2_rgb565(255, 255, 255), 2);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        delegate = [[OGSAppDelegate alloc] init];
        [delegate setMaxFrames:max_frames];
        [NSApp setDelegate:delegate];

        /* 菜单栏：应用菜单（关于/退出）+ 窗口菜单（最小化/全屏） */
        {
            NSMenu *main_menu = [[NSMenu alloc] init];
            NSMenuItem *app_item = [[NSMenuItem alloc] init];
            NSMenu *app_menu = [[NSMenu alloc] init];
            NSMenuItem *win_item = [[NSMenuItem alloc] init];
            NSMenu *win_menu = [[NSMenu alloc] initWithTitle:@"窗口"];
            [app_menu addItemWithTitle:@"关于 OpenGsWin"
                                action:@selector(orderFrontStandardAboutPanel:)
                         keyEquivalent:@""];
            [app_menu addItem:[NSMenuItem separatorItem]];
            [app_menu addItemWithTitle:@"退出 OpenGsWin"
                                action:@selector(terminate:)
                         keyEquivalent:@"q"];
            [app_item setSubmenu:app_menu];
            [main_menu addItem:app_item];
            [win_menu addItemWithTitle:@"最小化"
                                action:@selector(performMiniaturize:)
                         keyEquivalent:@"m"];
            [win_menu addItemWithTitle:@"全屏"
                                action:@selector(toggleFullScreen:)
                         keyEquivalent:@"f"];
            [[win_menu itemWithTitle:@"全屏"]
                setKeyEquivalentModifierMask:NSEventModifierFlagControl |
                                             NSEventModifierFlagCommand];
            [win_item setSubmenu:win_menu];
            [main_menu addItem:win_item];
            [NSApp setMainMenu:main_menu];
            [NSApp setWindowsMenu:win_menu];
        }

        window = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H)
                      styleMask:NSWindowStyleMaskTitled |
                                NSWindowStyleMaskClosable |
                                NSWindowStyleMaskMiniaturizable |
                                NSWindowStyleMaskResizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        [window setTitle:g_pending_title ? g_pending_title : @"OpenGsWin"];
        [window setMinSize:NSMakeSize(400, 300)];
        [window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenPrimary];
        [window setDelegate:delegate];
        [window center];
        view = [[OGSView alloc]
            initWithFrame:NSMakeRect(0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H)];
        [view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
        [view setWantsLayer:YES]; /* GPU 合成贴屏，drawRect 只画一帧纹理 */
        [window setContentView:view];
        g_window = window;
        g_view = view;
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:view];
        [NSApp activateIgnoringOtherApps:YES];
        /* 同步画出 Loading 帧再 scan/launch：慢磁盘扫描期间窗口已可见，
           不等 runloop 首轮。输入事件排队，run 后才处理。 */
        [view setNeedsDisplay:YES];
        [window displayIfNeeded];
    }

    sh.games = (ogs_launcher_list *)calloc(1, sizeof(*sh.games));
    if (!sh.games)
        return 1;
    ogs_launcher_list_init(sh.games);
    for (i = 0; i < nroots - (game_dir_arg ? 1 : 0); i++)
        scan_root(&sh, roots[i]);
    /* bundle 内 MacOS 目录平铺 pak（把 pak 塞进 .app 的形态） */
    if (strcmp(exe_dir, app_dir) != 0)
        scan_flat(&sh, exe_dir);
    /* .app 同目录平铺 pak（原版游戏文件夹形态），game/ 兼容保留；
       优先级高于 game/，低于显式 --game-dir */
    scan_flat(&sh, app_dir);
    {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) && strcmp(cwd, app_dir) != 0)
            scan_flat(&sh, cwd);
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
                 "  OpenGsWin.app folder/game/<game-name>/\n"
                 "    game.ini + pak files\n\n"
                 "or copy pak files directly next to\n"
                 "OpenGsWin.app, or into game/\n\n"
                 "then restart.\n\n"
                 "Tab: settings    Q: quit");
        if (sh.launcher_status[0])
            snprintf(sh.status, sizeof(sh.status), "%s",
                     sh.launcher_status);
        fprintf(stderr, "no game started: %s\n",
                ogs2_engine_status(sh.eng));
    }

    /* 首帧先备好再显示，避免首显黑底 */
    if (sh.launcher_active)
        draw_launcher(&sh);
    else if (sh.started) {
        const ogs2_fb *fb0 = sh.gswin5_active && sh.be5
                                 ? sh.be5->ops->frame(sh.be5->impl)
                                 : ogs2_engine_frame(sh.eng);
        memcpy(sh.fb_copy, fb0->px,
               OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
    }

    [g_view setNeedsDisplay:YES];
    apply_saved_fullscreen(&sh);

    audio_init(&sh);
    timer = [NSTimer timerWithTimeInterval:1.0 / 60.0
                                    target:delegate
                                  selector:@selector(tick:)
                                  userInfo:nil
                                   repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:timer
                              forMode:NSRunLoopCommonModes];

    [NSApp run];
    [pool drain];
    return 0;
}
