/* OpenGsWin Linux / PortMaster / PSV / PS2 壳：SDL2 软件渲染。
   PS2（__PS2__，ps2dev SDL2）：GS 640x448，pak 放
   mass:/OpenGsWin/game/（USB），存档 mass:/OpenGsWin/saves/；
   32MB 内存 pak 走文件后端按条目读；GS 纹理无 RGB565，
   贴屏前转 ABGR1555；手柄 ×确认 ○取消 □鉴赏 △回想
   Start 原版顶部菜单 Select 系统菜单 L1/R1 滚轮 L2/R2 按住快进；正文图集
   优先游戏目录 font.atlas，否则 mass:/OpenGsWin/font.atlas。
   PSV（__vita__，VitaSDK SDL2）：960x544 全屏，pak 放
   ux0:data/OpenGsWin/game/（或平铺 ux0:data/OpenGsWin/），
   也认 vpk 内 app0:game/<游戏名>/ 与 app0: 当前目录平铺 pak
   （同 PC exe 同目录，塞进 vpk 直接玩；ux0 同名游戏优先），
   存档仍 ux0:data/OpenGsWin/saves/；无 mmap，pak 走核心文件
   后端按条目读（GRP.pak 约 300MB 不整包进内存）；按键 ×确认
   ○取消 □鉴赏 △回想 Start 原版顶部菜单 Select 系统菜单 L/R 滚轮，
   触屏顶部下拉也可调出顶部菜单，同移动端映射；正文 vpk 内置
   全量思源黑体 app0:font.ttc（OFL），SDL2_ttf/FreeType 原生
   分辨率叠字，整行交 SDL_ttf 原生排版（符号/基线不手动调）；
   不生成字库图集文件，TTF 直接用。
   输入：手柄/键盘为主（A 确认、B 取消、方向键选择、Start 菜单），
   鼠标/触摸点按保留。资源根（低->高优先）：
   ~/.local/share/opengswin/game/、exe 同目录 game/、exe 同目录与
   当前目录平铺 pak、--game-dir。
   每根下子文件夹为一个游戏（game.ini 指定名/封面/引擎/入口/编码，
   见 docs/launcher.md）；旧平铺 pak 探测为一项。只有一个游戏时
   直接启动，多游戏显示启动列表。chs.pak 覆盖由核心保证。
   设置：Start/Tab 打开系统菜单（默认中文，可切日文/英文，
   编码/缩放/全屏/菜单语言存 save_dir/opengswin.cfg，兼容读
   旧 opengswin.ini）；菜单 CJK 用嵌入子集字形，英文走 ASCII。
   启动（低内存/慢磁盘）：先出窗显示加载画面并泵事件，再扫描
   启动（--list-games 不出窗）；pak 只读文件头判 magic 后 mmap
   按需分页（索引区预读、条目用到才 fault），不整包读入内存。 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1 /* madvise/MADV_*（glibc） */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#ifndef PATH_MAX
#define PATH_MAX MAX_PATH
#endif
#define ogs_mkdir(p) mkdir(p)
#elif defined(__vita__) || defined(__PS2__)
#include <fcntl.h>
#define ogs_mkdir(p) mkdir(p, 0777)
#else
#include <fcntl.h>
#include <sys/mman.h>
#define ogs_mkdir(p) mkdir(p, 0777)
#endif
#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

#include <SDL.h>

#include "ogs2_engine.h"
#include "ogs_gswin5.h"
#include "ogs_launcher.h"
#include "ogs_shell_cfg.h"
#include "font_ascii.h"
#include "font_menu_cjk.h"

#ifdef __PS2__
/* EE 无 __sync 原子内建（链接缺 __sync_lock_test_and_set_4）：
   单核 + 锁只护短临界区，用 volatile 读写顶替。SDL 音频线程
   与主线程同在 EE 上分时，抢占窗口极小；真机若音频卡死再
   换 DisableIntc 版。 */
int __sync_lock_test_and_set_4(volatile int *ptr, int value)
{
    int old = *ptr;
    *ptr = value;
    return old;
}
void __sync_lock_release_4(volatile int *ptr) { *ptr = 0; }
#endif

#define MAX_PAKS 64

typedef struct {
    uint8_t *data;
    size_t size;
    int mapped; /* 1=mmap 映射（munmap 释放），0=malloc（free） */
} blob;

/* pak 数据释放的唯一出口：映射走 munmap，堆内存走 free。 */
static void blob_release(blob *b)
{
    if (!b->data)
        return;
#if !defined(_WIN32) && !defined(__vita__) && !defined(__PS2__)
    if (b->mapped)
        munmap(b->data, b->size);
    else
#endif
        free(b->data);
    b->data = NULL;
    b->size = 0;
    b->mapped = 0;
}

/* PSV 文件后端 pak：FILE* 按条目随机读，不整包进内存。 */
typedef struct {
    FILE *fp;
    size_t size;
} pak_file;

typedef struct {
    ogs2_engine *eng; /* GsWin5 时只作壳层设置载体 */
    ogs_backend *be5; /* GsWin5 后端（NULL=GsWin2 模式） */
    int gswin5_active;
    ogs2_atlas atlas;
    blob paks[MAX_PAKS];
    pak_file pak_files[MAX_PAKS];
    int pak_count;
    int have_scr;
    int has_chs; /* 有 chs.pak 时编码默认 CP936（手动改后持久化优先） */
    char status[256];
    int menu_open;
    int menu_sel;
    Uint32 menu_gallery_down_ms; /* CG鉴赏行鼠标/触摸按下时刻 */
    int choice_sel;
    uint16_t *fb_copy; /* 叠加菜单/高亮后的帧 */
    uint16_t *fb_prev; /* 上一帧，用于只在变化时重绘 */
    uint16_t *tex_buf; /* PS2 ABGR1555 转换缓冲，其余平台不用 */
    int force_draw;
    uint32_t last_gen; /* 帧代次未变且无叠加变化时跳过复制/比较/贴屏 */
    int last_sel;
    int last_menu_open;
    char save_dir[PATH_MAX];
    char base_save_dir[PATH_MAX];
    uint8_t *load_buf;
    int started;
    SDL_AudioDeviceID audio_dev;
    /* 启动列表 */
    ogs_launcher_list *games;
    ogs_launcher_ui ui;
    ogs2_fb launcher_fb;
    ogs2_image covers[OGS_LAUNCHER_MAX_GAMES];
    int launcher_active;
    char launcher_status[256];
    /* 触摸手势（与 iOS 同映射：点按=确认、长按/双指=取消、
       上滑=滚轮上回想、下滑=滚轮下推进） */
    int finger_active;
    int finger_x, finger_y;       /* 起点逻辑坐标 */
    int finger_max;               /* 同时触点峰值 */
    Uint32 finger_start_ms;
    int fullscreen;
    int saved_fullscreen;       /* opengswin.cfg 持久化的全屏偏好 */
    int saved_fullscreen_valid;
    int encoding_manual;        /* 用户手动改过编码（持久化优先） */
    int menu_language;          /* 系统菜单语言 zh/ja/en，默认中文 */
    int long_press_cancel;      /* 触屏长按返回上级开关，默认开 */
    SDL_Window *win; /* 菜单全屏切换用 */
} shell;

static void shell_settings_save(shell *sh);
/* TTF 叠字：PSV 内置思源黑体；Linux/PortMaster 无图集时动态
   加载系统 SDL2_ttf + 系统黑体（不加链接依赖，缺库退回图集）。 */
#if defined(__vita__) || (defined(__linux__) && !defined(__PS2__))
#define OGS_TTF_OVERLAY 1
static int vita_font_open(int px); /* 定义见贴帧前 TTF 叠字段 */
#endif

/* SDL 音频回调：从引擎混音器拉 44100Hz 16-bit 立体声 PCM。 */
static void audio_cb(void *user, Uint8 *stream, int len)
{
    shell *sh = (shell *)user;
    if (sh->gswin5_active && sh->be5)
        ogs5_backend_audio_render(sh->be5->impl, (int16_t *)stream,
                                  (size_t)len / (2 * sizeof(int16_t)));
    else if (sh->eng)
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

/* pak 头 0x1C：magic + 索引压缩长 u32@0x10 + 条目数 u32@0x14
   + 数据区偏移 u32@0x18（与 core pak.c 同布局）。只读头判
   magic，非 pak 直接跳过——散文件再大也不整读。 */
#define PAK_HEADER_SIZE 0x1C
static int pak_read_at(void *user, size_t off, uint8_t *buf, size_t len)
{
    pak_file *pf = (pak_file *)user;
    if (!pf || !pf->fp || off > pf->size || len > pf->size - off)
        return 0;
    if (fseek(pf->fp, (long)off, SEEK_SET) != 0)
        return 0;
    return len == 0 || fread(buf, 1, len, pf->fp) == len;
}

static int pak_header_is_pak(const uint8_t *head)
{
    return memcmp(head, "GswSys PACK 2.0", 15) == 0 ||
           memcmp(head, "OGS2 PACK 1.0", 13) == 0;
}

#if !defined(_WIN32) && !defined(__vita__) && !defined(__PS2__)
static uint32_t pak_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 索引区末端（头+索引，pak_open 马上要顺序读并拷出）：原版
   索引压缩长非 0 用它、为 0 明文 count*0x28；重打包明文
   count*0x30。钳到数据区偏移与文件大小内，坏头不预读数据区。 */
static size_t pak_index_end(const uint8_t *head, size_t size)
{
    uint64_t end;
    uint32_t data_off = pak_rd32le(head + 0x18);
    if (memcmp(head, "OGS2 PACK 1.0", 13) == 0)
        end = PAK_HEADER_SIZE + (uint64_t)pak_rd32le(head + 0x14) * 0x30u;
    else if (pak_rd32le(head + 0x10))
        end = PAK_HEADER_SIZE + pak_rd32le(head + 0x10);
    else
        end = PAK_HEADER_SIZE + (uint64_t)pak_rd32le(head + 0x14) * 0x28u;
    if (end > size)
        end = size;
    if (data_off >= PAK_HEADER_SIZE && data_off < end)
        end = data_off;
    return (size_t)end;
}
#endif /* !_WIN32 && !__vita__ */

#if !defined(__vita__) && !defined(__PS2__) /* PSV/PS2 文件后端，不用 pak_map */
/* 打开一个 pak：先读头判 magic，是 pak 才 mmap(PROT_READ,
   MAP_PRIVATE) 按需分页——不整包读入、不占堆，条目用到哪页
   fault 哪页，内存紧时内核可直接回收干净页。mmap 失败（如
   不支持映射的文件系统）退回整读。size 为 stat 大小（>=头）。
   成功填 *out 并返回 1；非 pak/失败返回 0。Windows 无 mmap，
   同样先判头再整读。 */
static int pak_map(const char *path, size_t size, blob *out)
{
    uint8_t head[PAK_HEADER_SIZE];
    out->data = NULL;
    out->size = 0;
    out->mapped = 0;
#ifdef _WIN32
    {
        FILE *f = fopen(path, "rb");
        size_t got = 0;
        if (!f)
            return 0;
        if (fread(head, 1, sizeof(head), f) != sizeof(head) ||
            !pak_header_is_pak(head)) {
            fclose(f);
            return 0;
        }
        fclose(f);
        out->data = read_file(path, &got);
        if (!out->data || got != size) {
            free(out->data);
            out->data = NULL;
            return 0;
        }
        out->size = size;
        return 1;
    }
#else
    {
        int fd = open(path, O_RDONLY);
        size_t got = 0;
        void *map;
        if (fd < 0)
            return 0;
        while (got < sizeof(head)) {
            ssize_t n = read(fd, head + got, sizeof(head) - got);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        if (got != sizeof(head) || !pak_header_is_pak(head)) {
            close(fd);
            return 0;
        }
        map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd); /* 映射独立持有文件，fd 可立即关 */
        if (map == MAP_FAILED) {
            size_t read_size = 0;
            out->data = read_file(path, &read_size);
            if (!out->data || read_size != size) {
                free(out->data);
                out->data = NULL;
                return 0;
            }
            out->size = size;
            return 1;
        }
        /* 按序流式：整包 SEQUENTIAL（条目顺序读时内核预读、
           读过即弃，低内存）；WILLNEED 只给马上要拷出的索引
           区按序预读，数据区不预读，条目用到才分页。 */
#ifdef MADV_SEQUENTIAL
        madvise(map, size, MADV_SEQUENTIAL);
#endif
#ifdef MADV_WILLNEED
        madvise(map, pak_index_end(head, size), MADV_WILLNEED);
#endif
        out->data = (uint8_t *)map;
        out->size = size;
        out->mapped = 1;
        return 1;
    }
#endif
}

/* 存档槽文件：原版名 save_dir/data%02d.sav（槽 0..199，快存 103）；
   旧自定名 slotN.sav（N=槽+1）迁移读取：info/load 先找 data%02d
   再找旧名，写入一律原版名。章节/日期读存档结构体（不用 mtime）。 */
#endif /* !__vita__ && !__PS2__ */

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

static void load_dir(shell *sh, const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        blob pak;
        size_t size;
        ogs2_pak_kind kind;
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (strcmp(e->d_name, "font.atlas") == 0) {
            uint8_t *data;
            size_t atlas_size = 0;
            if (sh->atlas.data)
                continue; /* 已有图集，后到根的不再读 */
            data = read_file(path, &atlas_size);
            if (data &&
                ogs2_atlas_load(data, atlas_size, &sh->atlas) != OGS2_OK)
                free(data);
            continue; /* atlas 持有 data，退出时释放 */
        }
        /* 只认 PAK：先 stat 挡小文件/超大文件（32 位 size_t
           装不下的不截断），再由 pak_map 读头判 magic 后 mmap，
           散文件/存档只读 0x1C 字节头即跳过。 */
        if (sh->pak_count >= MAX_PAKS || st.st_size < PAK_HEADER_SIZE)
            continue;
        size = (size_t)st.st_size;
        if ((off_t)size != st.st_size)
            continue;
        kind = kind_for_name(e->d_name);
#if defined(__vita__) || defined(__PS2__)
        /* PSV/PS2 无 mmap：只读头验 magic，条目按需从文件读 */
        {
            FILE *fp = fopen(path, "rb");
            uint8_t head[PAK_HEADER_SIZE];
            if (!fp)
                continue;
            if (fread(head, 1, sizeof(head), fp) != sizeof(head) ||
                !pak_header_is_pak(head)) {
                fclose(fp);
                continue;
            }
            sh->pak_files[sh->pak_count].fp = fp;
            sh->pak_files[sh->pak_count].size = size;
            if (ogs2_engine_add_pak_file(
                    sh->eng, kind, pak_read_at,
                    &sh->pak_files[sh->pak_count], size) != OGS2_OK) {
                fclose(fp);
                sh->pak_files[sh->pak_count].fp = NULL;
                continue;
            }
            sh->pak_count++;
        }
#else
        if (!pak_map(path, size, &pak))
            continue;
        if (ogs2_engine_add_pak(sh->eng, kind, pak.data, size) != OGS2_OK) {
            blob_release(&pak);
            continue;
        }
        sh->paks[sh->pak_count] = pak;
        sh->pak_count++;
#endif
        if (kind == OGS2_PAK_SCR || kind == OGS2_PAK_CHS)
            sh->have_scr = 1;
        if (kind == OGS2_PAK_CHS)
            sh->has_chs = 1;
        fprintf(stderr, "pak %s kind=%d size=%lu\n", path, (int)kind,
                (unsigned long)size);
    }
    closedir(d);
}

static void exe_dir(char *out, size_t cap)
{
#ifdef __vita__
    snprintf(out, cap, "ux0:data/OpenGsWin");
    return;
#elif defined(__PS2__)
    snprintf(out, cap, "mass:/OpenGsWin");
    return;
#else
    char *slash;
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)cap);
    size_t i;
    if (n == 0 || n >= cap) {
        snprintf(out, cap, ".");
        return;
    }
    for (i = 0; out[i]; i++)
        if (out[i] == '\\')
            out[i] = '/';
#else
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n < 0) {
        snprintf(out, cap, ".");
        return;
    }
    out[n] = '\0';
#endif
    slash = strrchr(out, '/');
    if (slash && slash != out)
        *slash = '\0';
    else if (slash)
        slash[1] = '\0';
#endif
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

/* 系统推断编码：locale 环境 zh->CP936/ja->CP932（PSV/PS2 无
   locale 时 -1 走原默认） */
static int system_encoding(void)
{
    int v = ogs_encoding_from_locale(getenv("LC_ALL"));
    if (v < 0) v = ogs_encoding_from_locale(getenv("LANG"));
    if (v < 0) v = ogs_encoding_from_locale(getenv("LANGUAGE"));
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

/* 全屏切换：无 WM 的 X11（Xvfb/kiosk）下 FULLSCREEN_DESKTOP
   只设 _NET_WM_STATE，窗口实际仍是建窗 800x600，但 SDL 报告
   桌面尺寸，贴屏按大尺寸算被裁、鼠标映射全错（真机复现：
   标题背景上移裁切、菜单点不动）。显式把窗口尺寸/位置设到
   显示器 bounds 兜底；有 WM 时与全屏结果一致。退出全屏恢复
   800x600 居中。PSV/PS2 固定分辨率不走此路。 */
static void set_fullscreen(shell *sh, int on)
{
    sh->fullscreen = on;
    if (!sh->win)
        return;
    SDL_SetWindowFullscreen(sh->win,
                            on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
#if !defined(__vita__) && !defined(__PS2__) && !defined(_WIN32)
    if (on) {
        SDL_Rect bounds;
        int disp = SDL_GetWindowDisplayIndex(sh->win);
        if (disp >= 0 && SDL_GetDisplayBounds(disp, &bounds) == 0) {
            SDL_SetWindowPosition(sh->win, bounds.x, bounds.y);
            SDL_SetWindowSize(sh->win, bounds.w, bounds.h);
        }
    } else {
        SDL_SetWindowSize(sh->win, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
        SDL_SetWindowPosition(sh->win, SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED);
    }
#endif
    sh->force_draw = 1;
}

/* 已保存全屏偏好落到窗口（自动启动在建窗前，建窗后补调）。 */
static void apply_saved_fullscreen(shell *sh)
{
    if (!sh->win || !sh->saved_fullscreen_valid)
        return;
    if (sh->fullscreen != sh->saved_fullscreen)
        set_fullscreen(sh, sh->saved_fullscreen);
}


/* ---- GsWin5 壳层接线（后端见 core/gswin5，API 见 ogs_gswin5.h） ---- */
static void teardown_be5(shell *sh)
{
    if (sh->be5) {
        ogs_backend_free(sh->be5);
        sh->be5 = NULL;
    }
    sh->gswin5_active = 0;
}

static int shell_command(shell *sh, int cmd)
{
    if (sh->gswin5_active && sh->be5)
        return sh->be5->ops->command(sh->be5->impl, cmd);
    return ogs2_engine_command(sh->eng, cmd);
}
static void shell_tap(shell *sh, int x, int y)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->tap(sh->be5->impl, x, y);
    else
        ogs2_engine_tap(sh->eng, x, y);
}
static void shell_cancel(shell *sh, int x, int y)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->cancel(sh->be5->impl, x, y);
    else
        ogs2_engine_cancel(sh->eng, x, y);
}
static void shell_wheel(shell *sh, int dir, int x, int y)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->wheel(sh->be5->impl, dir, x, y);
    else
        ogs2_engine_wheel(sh->eng, dir, x, y);
}
static void shell_hover(shell *sh, int x, int y)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->hover(sh->be5->impl, x, y);
    else
        ogs2_engine_hover(sh->eng, x, y);
}
static void shell_press(shell *sh, int x, int y)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->press(sh->be5->impl, x, y);
    else
        ogs2_engine_press(sh->eng, x, y);
}
static void shell_release(shell *sh)
{
    if (sh->gswin5_active && sh->be5)
        sh->be5->ops->press(sh->be5->impl, -1, -1);
    else
        ogs2_engine_release(sh->eng);
}
static void shell_ctrl_skip(shell *sh, int on)
{
    if (sh->gswin5_active && sh->be5)
        ogs5_backend_set_ctrl_skip(sh->be5->impl, on);
    else
        ogs2_engine_set_ctrl_skip(sh->eng, on);
}
static int shell_backlog_active(shell *sh)
{
    if (sh->gswin5_active && sh->be5) {
        ogs5_backend_state st;
        ogs5_backend_get_state(sh->be5->impl, &st);
        return st.backlog_active;
    }
    return ogs2_engine_backlog_active(sh->eng);
}

static void gswin5_write_sys_files(shell *sh)
{
    static const char *const names[3] = {
        "SysFlag.dat", "SysEnv.dat", "SysMsgFlag.dat"
    };
    int i;
    if (!sh->gswin5_active || !sh->be5)
        return;
    ensure_save_dir(sh);
    {
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s/SAVE", sh->save_dir);
        ogs_mkdir(dir);
    }
    for (i = 0; i < 3; i++) {
        uint8_t *buf = NULL;
        size_t len = 0;
        char path[PATH_MAX];
        FILE *f;
        ogs2_err err = i == 0
            ? ogs5_backend_sysflag_bytes(sh->be5->impl, &buf, &len)
            : i == 1 ? ogs5_backend_sysenv_bytes(sh->be5->impl, &buf, &len)
                     : ogs5_backend_msgflag_bytes(sh->be5->impl, &buf, &len);
        if (err != OGS2_OK || !buf)
            continue;
        snprintf(path, sizeof(path), "%s/SAVE/%s", sh->save_dir, names[i]);
        f = fopen(path, "wb");
        if (f) {
            fwrite(buf, 1, len, f);
            fclose(f);
        }
        free(buf);
    }
}

static void gswin5_load_sys_files(shell *sh)
{
    static const char *const names[3] = {
        "SysFlag.dat", "SysEnv.dat", "SysMsgFlag.dat"
    };
    int i;
    if (!sh->be5)
        return;
    for (i = 0; i < 3; i++) {
        char path[PATH_MAX];
        size_t len = 0;
        uint8_t *buf;
        snprintf(path, sizeof(path), "%s/SAVE/%s", sh->save_dir, names[i]);
        buf = read_file(path, &len);
        if (!buf)
            continue;
        if (i == 0)
            ogs5_backend_sysflag_load(sh->be5->impl, buf, len);
        else if (i == 1)
            ogs5_backend_sysenv_load(sh->be5->impl, buf, len);
        else
            ogs5_backend_msgflag_load(sh->be5->impl, buf, len);
        free(buf);
    }
}

/* GsWin5 存读回调：后端快照 <-> SAVE/data%03d.sav 落盘 */
static int gswin5_save_cb(void *user, int slot, int is_load)
{
    shell *sh = (shell *)user;
    char path[PATH_MAX];
    if (!sh->be5 || slot < 0 || slot >= 128)
        return 0;
    ensure_save_dir(sh);
    {
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s/SAVE", sh->save_dir);
        ogs_mkdir(dir);
    }
    snprintf(path, sizeof(path), "%s/SAVE/data%03d.sav",
             sh->save_dir, slot);
    if (is_load == 2) { /* LOAD_RUN 探测槽位存在 */
        FILE *f = fopen(path, "rb");
        if (f) fclose(f);
        return f != NULL;
    }
    if (!is_load) {
        uint8_t *buf = NULL;
        size_t len = 0;
        FILE *f;
        if (ogs5_backend_save_bytes(sh->be5->impl, slot, &buf, &len) !=
            OGS2_OK)
            return 0;
        f = fopen(path, "wb");
        if (f) {
            fwrite(buf, 1, len, f);
            fclose(f);
        }
        free(buf);
        gswin5_write_sys_files(sh);
        return f != NULL;
    }
    {
        size_t len = 0;
        uint8_t *buf = read_file(path, &len);
        ogs2_err err;
        if (!buf)
            return 0;
        err = ogs5_backend_load_bytes(sh->be5->impl, slot, buf, len);
        free(buf);
        return err == OGS2_OK;
    }
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* 收集一个资源根的 DataPack5（本层、名字序）进 sh->paks；
   font.atlas 顺带加载。桌面 mmap 按需分页，PSV/PS2 整读
   （文件后端未接 GsWin5，大包内存占用见 docs/gswin5.md）。 */
static void load_dir5(shell *sh, const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char *names[256];
    int n = 0, i;
    if (!d)
        return;
    while ((e = readdir(d)) != NULL && n < 256) {
        if (e->d_name[0] == '.')
            continue;
        names[n] = strdup(e->d_name);
        if (names[n])
            n++;
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof(char *), cmp_str);
    for (i = 0; i < n; i++) {
        char path[PATH_MAX];
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            if (strcmp(names[i], "font.atlas") == 0) {
                if (!sh->atlas.data) {
                    size_t asize = 0;
                    uint8_t *adata = read_file(path, &asize);
                    if (adata && ogs2_atlas_load(adata, asize,
                                                 &sh->atlas) != OGS2_OK)
                        free(adata);
                }
            } else if (sh->pak_count < MAX_PAKS &&
                       st.st_size >= 0x48) {
                FILE *f = fopen(path, "rb");
                uint8_t head[9];
                int is5 = 0;
                if (f) {
                    is5 = fread(head, 1, 9, f) == 9 &&
                          memcmp(head, "DataPack5", 9) == 0;
                    fclose(f);
                }
                if (is5) {
                    blob pak;
                    pak.data = NULL; pak.size = 0; pak.mapped = 0;
#if !defined(_WIN32) && !defined(__vita__) && !defined(__PS2__)
                    {
                        int fd = open(path, O_RDONLY);
                        if (fd >= 0) {
                            void *map = mmap(NULL, (size_t)st.st_size,
                                             PROT_READ, MAP_PRIVATE,
                                             fd, 0);
                            close(fd);
                            if (map != MAP_FAILED) {
                                pak.data = (uint8_t *)map;
                                pak.size = (size_t)st.st_size;
                                pak.mapped = 1;
#ifdef MADV_SEQUENTIAL
                                madvise(map, pak.size, MADV_SEQUENTIAL);
#endif
                            }
                        }
                    }
#endif
                    if (!pak.data)
                        pak.data = read_file(path, &pak.size);
                    if (pak.data &&
                        pak.size == (size_t)st.st_size &&
                        memcmp(pak.data, "DataPack5", 9) == 0) {
                        sh->paks[sh->pak_count++] = pak;
                        fprintf(stderr, "DataPack5 %s size=%lu\n", path,
                                (unsigned long)pak.size);
                    } else
                        blob_release(&pak);
                }
            }
        }
        free(names[i]);
    }
}

/* 重建引擎并加载选中游戏的全部资源根（低->高优先，旧合并顺序）。 */
static int launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    int i;
    if (sh->audio_dev > 0)
        SDL_PauseAudioDevice(sh->audio_dev, 1);
    if (sh->gswin5_active)
        gswin5_write_sys_files(sh);
    teardown_be5(sh);
    for (i = 0; i < sh->pak_count; i++) {
        blob_release(&sh->paks[i]); /* mmap 的 munmap，勿 free */
        if (sh->pak_files[i].fp)
            fclose(sh->pak_files[i].fp);
        sh->pak_files[i].fp = NULL;
    }
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    ogs2_engine_free(sh->eng);
    sh->eng = ogs2_engine_new();
    if (!sh->eng)
        return 0;
#ifdef __vita__
    ogs2_engine_set_touch_mode(sh->eng, 1); /* 顶部下拉/点条外隐藏 */
#endif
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
#ifdef __PS2__
    if (!sh->atlas.data) { /* 内置/同目录 CP936 子集图集兜底 */
        size_t asize = 0;
        uint8_t *adata = read_file("mass:/OpenGsWin/font.atlas", &asize);
        if (adata && ogs2_atlas_load(adata, asize, &sh->atlas) != OGS2_OK)
            free(adata);
    }
#endif
#ifdef __vita__
    /* PSV 正文直接用 TTF（整行原生排版），不设字形图集防双写 */
    (void)vita_font_open(22);
#else
    if (sh->atlas.data)
        ogs2_engine_set_atlas(sh->eng, &sh->atlas);
#ifdef OGS_TTF_OVERLAY
    else
        (void)vita_font_open(22); /* 无图集：系统 TTF 叠字 */
#endif
#endif
    system_load(sh);
    if (entry->has_encoding) /* ini 编码优先于 System.sav 旧设置 */
        ogs2_engine_settings(sh->eng)->encoding = entry->encoding;
    /* 编码优先级：用户手动改过（opengswin.cfg）> 有 chs.pak
       自动 CP936（汉化包字节是 GBK，CP932 解会乱码）> ini 编码
       > 默认 CP932，与 Win/Mac 壳一致。 */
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
    if (sh->audio_dev > 0) {
        ogs2_engine_apply_volume(sh->eng);
        SDL_PauseAudioDevice(sh->audio_dev, 0);
    }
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
    apply_saved_fullscreen(sh);
    fprintf(stderr, "launched %s (%s)\n", entry->name, entry->id);
    return 1;
}

static int launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    shell *sh = (shell *)user;
    int i, n, script_idx = -1;
    const uint8_t **datas;
    size_t *sizes;
    ogs2_err err;
    const char *entry_script = entry->entry_script[0]
                                   ? entry->entry_script : "SysEntry";
    if (sh->audio_dev > 0)
        SDL_PauseAudioDevice(sh->audio_dev, 1);
    if (sh->gswin5_active)
        gswin5_write_sys_files(sh);
    teardown_be5(sh);
    for (i = 0; i < sh->pak_count; i++) {
        blob_release(&sh->paks[i]);
        if (sh->pak_files[i].fp)
            fclose(sh->pak_files[i].fp);
        sh->pak_files[i].fp = NULL;
    }
    sh->pak_count = 0;
    sh->have_scr = 0;
    sh->has_chs = 0;
    sh->encoding_manual = 0;
    ogs2_atlas_free(&sh->atlas);
    memset(&sh->atlas, 0, sizeof(sh->atlas));
    ogs2_engine_free(sh->eng);
    sh->eng = ogs2_engine_new(); /* 只作壳层设置载体 */
    if (!sh->eng)
        return 0;
    ogs2_engine_settings(sh->eng)->scale = OGS2_SCALE_FIT;
    if (entry->save_dir[0])
        snprintf(sh->save_dir, sizeof(sh->save_dir), "%s/%s",
                 sh->base_save_dir, entry->save_dir);
    else
        snprintf(sh->save_dir, sizeof(sh->save_dir), "%s",
                 sh->base_save_dir);
    for (i = 0; i < entry->root_count; i++)
        load_dir5(sh, entry->roots[i]);
#ifdef __PS2__
    if (!sh->atlas.data) {
        size_t asize = 0;
        uint8_t *adata = read_file("mass:/OpenGsWin/font.atlas", &asize);
        if (adata && ogs2_atlas_load(adata, asize, &sh->atlas) != OGS2_OK)
            free(adata);
    }
#endif
    sh->be5 = ogs_backend_new(&ogs_gswin5_ops);
    if (!sh->be5) {
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: GsWin5 backend create failed", entry->name);
        return 0;
    }
    n = sh->pak_count;
    datas = (const uint8_t **)malloc(sizeof(*datas) * (size_t)(n ? n : 1));
    sizes = (size_t *)malloc(sizeof(*sizes) * (size_t)(n ? n : 1));
    if (!datas || !sizes) {
        free(datas); free(sizes);
        teardown_be5(sh);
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
        snprintf(sh->launcher_status, sizeof(sh->launcher_status),
                 "%s: no DataPack5 with entry script %s (%d packs)",
                 entry->name, entry_script, n);
        fprintf(stderr, "launch5 %s failed err=%d packs=%d\n",
                entry->id, (int)err, n);
        teardown_be5(sh);
        sh->started = 0;
        return 0;
    }
    sh->gswin5_active = 1;
    sh->started = 1;
#ifdef __vita__
    (void)vita_font_open(22); /* 正文 TTF 叠字，不设图集防双写 */
#else
    if (sh->atlas.data)
        ogs5_backend_set_atlas(sh->be5->impl, &sh->atlas);
#ifdef OGS_TTF_OVERLAY
    else
        (void)vita_font_open(22); /* GsWin5 无图集正文靠系统 TTF */
#endif
#endif
    ogs2_engine_settings(sh->eng)->encoding = entry->has_encoding
        ? entry->encoding : OGS2_ENCODING_CP936;
    if (!shell_settings_load(sh)) {
        /* 无手动编码：保留 ini/默认 CP936 */
    }
    ogs5_backend_set_encoding(sh->be5->impl,
        (int)ogs2_engine_settings(sh->eng)->encoding);
    ogs5_backend_set_volume(sh->be5->impl,
                            ogs2_engine_settings(sh->eng)->volume);
    ogs5_backend_set_save_cb(sh->be5->impl, gswin5_save_cb, sh);
    gswin5_load_sys_files(sh);
    if (sh->audio_dev > 0)
        SDL_PauseAudioDevice(sh->audio_dev, 0);
    sh->launcher_active = 0;
    sh->menu_open = 0;
    sh->choice_sel = 0;
    sh->force_draw = 1;
    sh->last_gen = 0;
    apply_saved_fullscreen(sh);
    fprintf(stderr, "launched5 %s (%s) script_pack=%d packs=%d\n",
            entry->name, entry->id, script_idx, n);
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

static const char *enc_name(ogs2_text_encoding enc)
{
    return enc == OGS2_ENCODING_CP936 ? "CP936"
           : enc == OGS2_ENCODING_UTF8 ? "UTF-8" : "CP932";
}

/* 菜单 UTF-8 混排：ASCII 走原 7x12 字形（scale 倍），非 ASCII
   走嵌入子集字形 20x20（font_menu_cjk.h，缺字画 ?）。
   ascii_scale=2 时 ASCII 高 24、CJK 20 居中对齐；页脚用 1。 */
static int menu_utf8_decode(const char *s, uint32_t *cp)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((c & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80) {
        *cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *cp = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) |
              ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    *cp = '?';
    return 1;
}

static int menu_text_width(const char *s, int ascii_scale)
{
    int w = 0;
    while (*s) {
        uint32_t cp;
        int n = menu_utf8_decode(s, &cp);
        w += cp < 128 ? (OGS_FONT_W + 1) * ascii_scale
                      : OGS_MENU_GLYPH_W + 1;
        s += n;
    }
    return w;
}

static void draw_menu_text(uint16_t *fb, int x, int y, const char *s,
                           uint16_t color, int ascii_scale)
{
    int cx = x;
    int ascii_h = OGS_FONT_H * ascii_scale;
    while (*s) {
        uint32_t cp;
        int n = menu_utf8_decode(s, &cp);
        s += n;
        if (cp < 128) {
            char buf[2] = { (char)cp, '\0' };
            int dy = ascii_h > OGS_MENU_GLYPH_H
                         ? 0 : (OGS_MENU_GLYPH_H - ascii_h) / 2;
            draw_text(fb, cx, y + dy, buf, color, ascii_scale);
            cx += (OGS_FONT_W + 1) * ascii_scale;
        } else {
            const uint8_t (*bits)[3] = ogs_menu_glyph(cp);
            int dy = ascii_h > OGS_MENU_GLYPH_H
                         ? (ascii_h - OGS_MENU_GLYPH_H) / 2 : 0;
            int gx, gy;
            if (!bits) {
                draw_text(fb, cx, y + dy, "?", color, ascii_scale);
            } else {
                for (gy = 0; gy < OGS_MENU_GLYPH_H; gy++)
                    for (gx = 0; gx < OGS_MENU_GLYPH_W; gx++) {
                        int px = cx + gx, py = y + dy + gy;
                        if (!(bits[gy][gx / 8] & (0x80 >> (gx % 8))))
                            continue;
                        if (px >= 0 && px < OGS2_LOGICAL_W && py >= 0 &&
                            py < OGS2_LOGICAL_H)
                            fb[py * OGS2_LOGICAL_W + px] = color;
                    }
            }
            cx += OGS_MENU_GLYPH_W + 1;
        }
    }
}

#define MENU_ITEMS 17
/* 壳系统菜单（与 Win/Mac Tab 同项同序同配色：深色底 #12121C、
   细金边、奶油字、选中暖高亮；游戏内原版菜单不动。语言默认
   中文，14=菜单语言左右切换即时生效，15=退出。面板宽 440
   容英文长标签+值，行高 30 使 16 项不溢出 600 高。） */
static void draw_menu(shell *sh, uint16_t *fb)
{
    ogs2_settings *st = ogs2_engine_settings(sh->eng);
    int lang = ogs_menu_lang_clamp(sh->menu_language);
    /* 本地值字符串，须与 tools/make_menu_font.py EXTRA 同步 */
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
    char val[64];
    int i, x = 180, y = 20, w = 440, h = 46 + MENU_ITEMS * 30 + 34;
    uint16_t gold = ogs2_rgb565(150, 128, 84);
    fill_rect(fb, x, y, w, h, ogs2_rgb565(18, 18, 28));
    fill_rect(fb, x, y, w, 1, gold);
    fill_rect(fb, x, y + h - 1, w, 1, gold);
    fill_rect(fb, x, y, 1, h, gold);
    fill_rect(fb, x + w - 1, y, 1, h, gold);
    draw_menu_text(fb, x + 22, y + 12, ogs_menu_title[lang],
                   ogs2_rgb565(232, 220, 190), 2);
    for (i = 0; i < MENU_ITEMS; i++) {
        int ly = y + 46 + i * 30;
        uint16_t col = i == sh->menu_sel ? ogs2_rgb565(250, 244, 224)
                                         : ogs2_rgb565(216, 212, 202);
        uint16_t vcol = i == sh->menu_sel ? ogs2_rgb565(240, 222, 170)
                                          : ogs2_rgb565(190, 186, 174);
        switch (i) {
        case 0: {
            const char *suffix = st->encoding == OGS2_ENCODING_CP936
                                     ? enc_suffix[lang][0]
                                 : st->encoding == OGS2_ENCODING_UTF8
                                     ? ""
                                     : enc_suffix[lang][1];
            snprintf(val, sizeof(val), "< %s%s >",
                     enc_name(st->encoding), suffix);
            break;
        }
        case 1: snprintf(val, sizeof(val), "< %d >",
                         st->text_speed_level); break;
        case 2: snprintf(val, sizeof(val), "< %s >",
                         st->scale == OGS2_SCALE_FIT
                             ? ogs_menu_fit[lang]
                             : ogs_menu_integer[lang]); break;
        case 3: snprintf(val, sizeof(val), "< %s >",
                         sh->fullscreen ? ogs_menu_on[lang]
                                        : ogs_menu_off[lang]); break;
        case 4: snprintf(val, sizeof(val), "< %d >", st->volume); break;
        case 5: case 6: {
            int on;
            if (sh->gswin5_active && sh->be5) {
                ogs5_backend_state bst;
                ogs5_backend_get_state(sh->be5->impl, &bst);
                on = i == 5 ? bst.auto_mode : bst.skip_mode;
            } else
                on = i == 5 ? ogs2_engine_auto_mode(sh->eng)
                            : ogs2_engine_skip_mode(sh->eng);
            snprintf(val, sizeof(val), "< %s >",
                     on ? ogs_menu_on[lang] : ogs_menu_off[lang]);
            break;
        }
        case 7: snprintf(val, sizeof(val), "F1"); break;
        case 8: snprintf(val, sizeof(val), "F2"); break;
        case 9: snprintf(val, sizeof(val), "%s", wheel_val[lang]); break;
        case 10: snprintf(val, sizeof(val), "%s", rclick_val[lang]); break;
        case 11: snprintf(val, sizeof(val), "T"); break;
        case 12: snprintf(val, sizeof(val), "F7/长按"); break;
        case 13: snprintf(val, sizeof(val), "F3"); break;
        case 14: snprintf(val, sizeof(val), "< %s >",
                          ogs_menu_lang_name[lang]); break;
        case 15: snprintf(val, sizeof(val), "< %s >",
                          sh->long_press_cancel ? ogs_menu_on[lang]
                                                : ogs_menu_off[lang]);
                 break;
        default: val[0] = '\0'; break;
        }
        if (i == sh->menu_sel) {
            fill_rect(fb, x + 10, ly + 2, w - 20, 26,
                      ogs2_rgb565(52, 48, 40));
            fill_rect(fb, x + 10, ly + 2, w - 20, 1,
                      ogs2_rgb565(120, 104, 70));
            fill_rect(fb, x + 10, ly + 27, w - 20, 1,
                      ogs2_rgb565(120, 104, 70));
        }
        draw_menu_text(fb, x + 24, ly + 3,
                       ogs_menu_str(lang, i == 15
                           ? OGS_MI_LONG_PRESS_CANCEL
                           : i == 16 ? OGS_MI_QUIT : i),
                       col, 2);
        if (val[0])
            draw_menu_text(fb, x + w - 24 - menu_text_width(val, 2),
                           ly + 3, val, vcol, 2);
    }
    draw_menu_text(fb, x + 22, y + h - 27, ogs_menu_footer[lang],
                   ogs2_rgb565(150, 148, 140), 1);
}

/* 菜单调整：dir=-1/+1；返回 1 表示退出游戏。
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
    case 1:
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
        set_fullscreen(sh, !sh->fullscreen);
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
        if (sh->gswin5_active) shell_command(sh, 8);
        else ogs2_engine_toggle_auto(sh->eng);
        break;
    case 6:
        if (sh->gswin5_active) shell_command(sh, 9);
        else ogs2_engine_toggle_skip(sh->eng);
        break;
    case 7: case 8: case 9: case 10: case 11: case 12: case 13: {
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
    case 15: /* 长按返回上级开关 */
        sh->long_press_cancel = !sh->long_press_cancel;
        break;
    default: /* 16=退出 */
        if (dir != 0)
            return 1;
        break;
    }
    sh->force_draw = 1;
    shell_settings_save(sh);
    if (sh->started && sh->gswin5_active)
        gswin5_write_sys_files(sh);
    else if (sh->started)
        system_save(sh);
    return 0;
}

/* 壳菜单面板行命中（与 draw_menu 几何同源：x180 y20 w440，
   首行 y+46、行高30）。Linux 此前菜单只认键盘，鼠标/触摸
   点 CG鉴赏行被 !menu_open 门控整段吞掉（真机复现）。 */
static int menu_row_at(int lx, int ly)
{
    if (lx < 180 || lx >= 620 || ly < 66 || ly >= 66 + MENU_ITEMS * 30)
        return -1;
    return (ly - 66) / 30;
}
static int menu_click(shell *sh, int lx, int ly, int down, Uint32 now)
{
    int row = menu_row_at(lx, ly);
    if (down) {
        if (row < 0) { sh->menu_open = 0; sh->force_draw = 1; return 0; }
        sh->menu_sel = row;
        sh->force_draw = 1;
        if (row == 12) { sh->menu_gallery_down_ms = now; return 0; }
        return menu_adjust(sh, lx < 400 ? -1 : 1);
    }
    if (sh->menu_gallery_down_ms) {
        Uint32 dur = now - sh->menu_gallery_down_ms;
        sh->menu_gallery_down_ms = 0;
        if (row == 12)
            return menu_adjust(sh, dur >= 600 ? 2 : 1);
    }
    return 0;
}

/* 确认键：折叠菜单开则调整/退出；光标态只确认 hover（原版
   confirm 只选 hover，无 hover 不误选）；backlog 确认悬停条目/
   箭头；否则点按推进。 */
static int action_confirm(shell *sh)
{
    if (sh->menu_open)
        return menu_adjust(sh, 1);
    if (sh->gswin5_active) {
        shell_tap(sh, -1, -1); /* 确认 hover 菜单/选择肢，正文推进 */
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
    shell_cancel(sh, 400, 300);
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
    } else if (sh->gswin5_active) {
        /* GsWin5：上下=滚轮（上进回想/翻页，下推进/翻页），
           左右在菜单/选择肢里移 hover（hover 负坐标步进） */
        if (vertical)
            shell_wheel(sh, dir, 400, 300);
        else
            shell_hover(sh, dir < 0 ? -2 : -3, 0);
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

#ifdef __PS2__
/* PS2 原始 joystick 按钮位（pad btns 位序，SDL 直通） */
enum {
    PS2_BTN_SELECT = 0, PS2_BTN_L3, PS2_BTN_R3, PS2_BTN_START,
    PS2_BTN_UP, PS2_BTN_RIGHT, PS2_BTN_DOWN, PS2_BTN_LEFT,
    PS2_BTN_L2, PS2_BTN_R2, PS2_BTN_L1, PS2_BTN_R1,
    PS2_BTN_TRIANGLE, PS2_BTN_CIRCLE, PS2_BTN_CROSS, PS2_BTN_SQUARE
};
/* 游戏内手柄：×确认 ○取消 □鉴赏 △回想 Start/Select 菜单
   L1/R1 滚轮，方向同 action_move，菜单开时左右调整。
   返回 1 表示退出。 */
static int ps2_joy_button(shell *sh, int btn)
{
    switch (btn) {
    case PS2_BTN_CROSS: return action_confirm(sh);
    case PS2_BTN_CIRCLE: return action_cancel(sh);
    case PS2_BTN_SQUARE:
        if (!sh->menu_open) shell_command(sh, 10);
        break;
    case PS2_BTN_TRIANGLE:
        if (!sh->menu_open) shell_command(sh, 5);
        break;
    case PS2_BTN_START: /* 原版顶部菜单，方向选/×执行/○隐藏；
                           GsWin5 无顶部菜单，开壳系统菜单 */
        if (!sh->menu_open) {
            if (sh->gswin5_active) sh->menu_open = 1;
            else ogs2_engine_top_menu_toggle(sh->eng);
        }
        break;
    case PS2_BTN_SELECT: /* 壳系统菜单 */
        sh->menu_open = !sh->menu_open;
        break;
    case PS2_BTN_UP: action_move(sh, -1, 1); break;
    case PS2_BTN_DOWN: action_move(sh, 1, 1); break;
    case PS2_BTN_LEFT:
        if (sh->menu_open) { if (menu_adjust(sh, -1)) return 1; }
        else action_move(sh, -1, 0);
        break;
    case PS2_BTN_RIGHT:
        if (sh->menu_open) { if (menu_adjust(sh, 1)) return 1; }
        else action_move(sh, 1, 0);
        break;
    case PS2_BTN_L1:
        if (!sh->menu_open) shell_wheel(sh, -1, 400, 300);
        break;
    case PS2_BTN_R1:
        if (!sh->menu_open) shell_wheel(sh, 1, 400, 300);
        break;
    default: break;
    }
    sh->force_draw = 1;
    return 0;
}
#endif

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
                  "Arrows/tap: select   A/Enter: start   B/Esc: quit",
                  ogs2_rgb565(150, 150, 170), 1);
}

#ifdef OGS_TTF_OVERLAY
/* PSV 正文直接用 TTF：vpk 内置全量思源黑体（Noto Sans CJK SC，
   OFL，随包附 OFL.txt），不生成字库图集文件。整行交给
   SDL2_ttf/FreeType 原生排版渲染（TTF_RenderUTF8_Blended）：
   【】（）等符号的轴承、字宽、基线全用字体原生度量，不逐字
   手动偏移（旧逐字 minx/miny 叠加会裁符号、错基线）。
   壳只决定行首坐标与换行（游戏逻辑几何），行内排版归字体。 */
#include "../psv/codepage_map.h"
#ifdef __vita__
#include <SDL_ttf.h>
#else
/* Linux/PortMaster：dlopen 系统 SDL2_ttf，函数签名自声明，
   不加链接/头文件依赖（交叉编译与掌机系统库差异都兜得住）。 */
#include <dlfcn.h>
typedef struct TTF_Font TTF_Font;
static int (*pTTF_Init)(void);
static TTF_Font *(*pTTF_OpenFontIndex)(const char *, int, long);
static void (*pTTF_CloseFont)(TTF_Font *);
static SDL_Surface *(*pTTF_RenderUTF8_Blended)(TTF_Font *, const char *,
                                               SDL_Color);
static int (*pTTF_SizeUTF8)(TTF_Font *, const char *, int *, int *);
static void (*pTTF_SetFontHinting)(TTF_Font *, int);
#define TTF_Init pTTF_Init
#define TTF_OpenFontIndex pTTF_OpenFontIndex
#define TTF_CloseFont pTTF_CloseFont
#define TTF_RenderUTF8_Blended pTTF_RenderUTF8_Blended
#define TTF_SizeUTF8 pTTF_SizeUTF8
#define TTF_SetFontHinting pTTF_SetFontHinting
static int ttf_load(void)
{
    void *h;
    if (pTTF_Init)
        return 1;
    h = dlopen("libSDL2_ttf-2.0.so.0", RTLD_NOW);
    if (!h)
        h = dlopen("libSDL2_ttf.so", RTLD_NOW);
    if (!h)
        return 0;
    pTTF_Init = (int (*)(void))dlsym(h, "TTF_Init");
    pTTF_OpenFontIndex = (TTF_Font * (*)(const char *, int, long))
        dlsym(h, "TTF_OpenFontIndex");
    pTTF_CloseFont = (void (*)(TTF_Font *))dlsym(h, "TTF_CloseFont");
    pTTF_RenderUTF8_Blended =
        (SDL_Surface * (*)(TTF_Font *, const char *, SDL_Color))
        dlsym(h, "TTF_RenderUTF8_Blended");
    pTTF_SizeUTF8 = (int (*)(TTF_Font *, const char *, int *, int *))
        dlsym(h, "TTF_SizeUTF8");
    pTTF_SetFontHinting = (void (*)(TTF_Font *, int))
        dlsym(h, "TTF_SetFontHinting"); /* 可选，缺失不挡叠字 */
    return pTTF_Init && pTTF_OpenFontIndex && pTTF_CloseFont &&
           pTTF_RenderUTF8_Blended && pTTF_SizeUTF8;
}
#endif

static TTF_Font *vita_font;
static int vita_font_tried;
static int vita_font_px;

static int vita_font_open(int px)
{
    if (vita_font && vita_font_px == px)
        return 1;
    if (!vita_font_tried) {
        vita_font_tried = 1;
#ifndef __vita__
        if (!ttf_load()) {
            /* 缺 SDL2_ttf 时正文无字，日志说清依赖（此前静默） */
            fprintf(stderr, "TTF overlay: libSDL2_ttf not found, "
                            "install libsdl2-ttf or provide "
                            "font.atlas (text will be missing)\n");
            return 0;
        }
#endif
        if (TTF_Init() != 0) {
            fprintf(stderr, "TTF overlay: TTF_Init failed\n");
            return 0;
        }
    }
    if (!TTF_Init)
        return 0;
    if (vita_font) {
        TTF_CloseFont(vita_font);
        vita_font = NULL;
    }
#ifdef __vita__
    /* app0:font.ttc 为 NotoSansCJK-Regular.ttc，索引 2 = SC */
    vita_font = TTF_OpenFontIndex("app0:font.ttc", px, 2);
    if (!vita_font)
        vita_font = TTF_OpenFontIndex("app0:font.ttf", px, 0);
#else
    {
        static const struct { const char *path; long idx; } fonts[] = {
            { "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2 },
            { "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc", 2 },
            { "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", 2 },
            { "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", 2 },
            { "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", 0 },
            { "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc", 0 },
            { "/usr/share/fonts/wqy-microhei/wqy-microhei.ttc", 0 },
            { "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 0 },
            { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0 },
        };
        const char *env = getenv("OGS_FONT");
        size_t i;
        if (env && env[0])
            vita_font = TTF_OpenFontIndex(env, px, 0);
        for (i = 0; !vita_font && i < sizeof(fonts) / sizeof(fonts[0]); i++)
            vita_font = TTF_OpenFontIndex(fonts[i].path, px, fonts[i].idx);
        if (vita_font)
            fprintf(stderr, "TTF overlay font px=%d\n", px);
        else
            fprintf(stderr, "TTF overlay: no system font/SDL2_ttf, "
                            "text needs font.atlas\n");
    }
#endif
    if (vita_font && TTF_SetFontHinting)
        TTF_SetFontHinting(vita_font, 1); /* LIGHT：小字号保形不糊 */
    vita_font_px = px;
    return vita_font != NULL;
}

static uint32_t vita_key_to_uni(ogs2_text_encoding enc, uint32_t key)
{
    const uint32_t *map;
    size_t n, lo = 0, hi;
    if (enc == OGS2_ENCODING_UTF8)
        return key;
    if (key < 0x80)
        return key;
    if (key < 0x100) { /* CP932 半角片假名 / CP936 0x80 欧元 */
        if (enc == OGS2_ENCODING_CP932 && key >= 0xA1 && key <= 0xDF)
            return 0xFF61 + (key - 0xA1);
        if (enc == OGS2_ENCODING_CP936 && key == 0x80)
            return 0x20AC;
        return 0xFFFD;
    }
    if (key == 0xA1D3 && enc == OGS2_ENCODING_CP936)
        return 0x266A; /* ∮ 占位还原 ♪，与 Win/iOS 壳一致 */
    map = enc == OGS2_ENCODING_CP936 ? ogs_psv_cp936_map
                                      : ogs_psv_cp932_map;
    n = enc == OGS2_ENCODING_CP936 ? OGS_PSV_CP936_MAP_COUNT
                                    : OGS_PSV_CP932_MAP_COUNT;
    hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        uint32_t k = map[mid] >> 16;
        if (k < key)
            lo = mid + 1;
        else if (k > key)
            hi = mid;
        else
            return map[mid] & 0xFFFF;
    }
    return 0xFFFD;
}

/* Unicode 码点追加为 UTF-8（整行交 SDL_ttf 原生排版） */
static size_t vita_utf8_append(char *buf, size_t cap, size_t n,
                               uint32_t uni)
{
    if (uni < 0x80) {
        if (n + 1 < cap) buf[n++] = (char)uni;
    } else if (uni < 0x800) {
        if (n + 2 < cap) {
            buf[n++] = (char)(0xC0 | (uni >> 6));
            buf[n++] = (char)(0x80 | (uni & 0x3F));
        }
    } else if (uni < 0x10000) {
        if (n + 3 < cap) {
            buf[n++] = (char)(0xE0 | (uni >> 12));
            buf[n++] = (char)(0x80 | ((uni >> 6) & 0x3F));
            buf[n++] = (char)(0x80 | (uni & 0x3F));
        }
    } else if (n + 4 < cap) {
        buf[n++] = (char)(0xF0 | (uni >> 18));
        buf[n++] = (char)(0x80 | ((uni >> 12) & 0x3F));
        buf[n++] = (char)(0x80 | ((uni >> 6) & 0x3F));
        buf[n++] = (char)(0x80 | (uni & 0x3F));
    }
    buf[n] = 0;
    return n;
}

/* 整行原生渲染：符号轴承/字宽/基线全归字体，不手动调。
   (x,y) 为贴屏像素行首左上角，alpha<255 时整行淡入。 */
static void vita_draw_utf8(SDL_Renderer *ren, const char *utf8,
                           int x, int y, SDL_Color color, int alpha,
                           int shadow, double scale)
{
    SDL_Surface *surf;
    SDL_Texture *tex;
    SDL_Rect dst;
    if (!utf8[0])
        return;
    if (shadow && alpha >= 255) {
        /* 阴影偏移 1px+半透明：旧 2px 实心灰在 PSV 22px 字号
           下糊成一团（截图文字发糊主因之一） */
        SDL_Color sh = {0, 0, 0, 255};
        int off = scale >= 1.5 ? 2 : 1;
        vita_draw_utf8(ren, utf8, x + off, y + off, sh, 170, 0, scale);
    }
    surf = TTF_RenderUTF8_Blended(vita_font, utf8, color);
    if (!surf)
        return;
    tex = SDL_CreateTextureFromSurface(ren, surf);
    dst.x = x;
    dst.y = y;
    dst.w = surf->w;
    dst.h = surf->h;
    SDL_FreeSurface(surf);
    if (!tex)
        return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(tex, (Uint8)(alpha < 0 ? 0 :
                                        alpha > 255 ? 255 : alpha));
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* 画一段文本：壳只管换行/行首（逻辑几何同核心：单位换行
   41/43 禁则、行高26、每页4行可选截断、逐字显示计数），
   每行拼 UTF-8 整行原生渲染，行内不逐字定位。 */
static void vita_draw_run(SDL_Renderer *ren, const SDL_Rect *dst,
                          double scale, ogs2_text_encoding enc,
                          const uint8_t *text, size_t len, size_t start,
                          size_t shown, int x0, int y0, SDL_Color color,
                          int alpha, int shadow, int no_line_cap,
                          int single_line)
{
    size_t pos = 0, count = 0, n = 0;
    int cy = 0, units = 0;
    char line[512];
    line[0] = 0;
    if (!text)
        return;
    while (pos < len && count < shown) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(enc, text + pos,
                                             len - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < len && ogs2_text_is_control(key, text[pos])) {
            pos++;
            continue;
        }
        count++;
        if (count <= start)
            continue;
        if (key == '\n') {
            if (single_line)
                break;
            vita_draw_utf8(ren, line,
                           dst->x + (int)(x0 * scale),
                           dst->y + (int)((y0 + cy * OGS2_MSG_LINE_H)
                                          * scale),
                           color, alpha, shadow, scale);
            n = 0; line[0] = 0; units = 0; cy++;
            continue;
        }
        if (key == '\r')
            continue;
        {
            int half = key < 0x80;
            if (units >= 41 &&
                !(units < 43 &&
                  (half || ogs2_text_is_kinsoku(enc, key)))) {
                if (single_line)
                    break;
                vita_draw_utf8(ren, line,
                               dst->x + (int)(x0 * scale),
                               dst->y + (int)((y0 + cy * OGS2_MSG_LINE_H)
                                              * scale),
                               color, alpha, shadow, scale);
                n = 0; line[0] = 0; units = 0; cy++;
            }
            if (cy >= 4 && !no_line_cap)
                break;
            n = vita_utf8_append(line, sizeof(line), n,
                                 vita_key_to_uni(enc, key));
            units += half ? 1 : 2;
        }
    }
    if (cy < 4 || no_line_cap)
        vita_draw_utf8(ren, line, dst->x + (int)(x0 * scale),
                       dst->y + (int)((y0 + cy * OGS2_MSG_LINE_H) * scale),
                       color, alpha, shadow, scale);
}

static SDL_Color vita_argb_dim(uint32_t argb, int keep)
{
    SDL_Color c;
    c.r = (Uint8)(((argb >> 16) & 255) * keep / 256);
    c.g = (Uint8)(((argb >> 8) & 255) * keep / 256);
    c.b = (Uint8)((argb & 255) * keep / 256);
    c.a = 255;
    return c;
}

static int vita_overlay_active(shell *sh)
{
    /* 有图集时核心已画字，叠字只在无图集时启用防双写（PSV 无图集） */
    return vita_font != NULL && !sh->atlas.data && sh->started &&
           !sh->menu_open && !sh->launcher_active;
}

static void vita_draw_game_text(shell *sh, SDL_Renderer *ren,
                                const SDL_Rect *dst)
{
    ogs2_engine *eng = sh->eng;
    ogs2_text_encoding enc = ogs2_engine_settings(eng)->encoding;
    int shadow = ogs2_engine_settings(eng)->text_shadow;
    double scale = (double)dst->h / OGS2_LOGICAL_H;
    int px = (int)(OGS2_MSG_FONT_PX * scale + 0.5);
    if (px < 8)
        px = 8;
    if (!vita_font_open(px))
        return;
    if (sh->gswin5_active && sh->be5) {
        /* GsWin5 无图集：后端帧只有底图/面板，文字全靠 TTF 叠。
           几何与后端 render 一致（正文 52,448 行高 26；回想
           每页 5 条 y=56+k*102；选择肢 200..600 bh36 间隔 8）。 */
        ogs5_backend_state bst;
        SDL_Color white = {250, 250, 250, 255};
        int i;
        ogs5_backend_get_state(sh->be5->impl, &bst);
        if (bst.backlog_active) {
            for (i = 0; i < 5; i++) {
                char text[512];
                if (!ogs5_backend_backlog_entry(sh->be5->impl, i,
                                                text, sizeof(text),
                                                NULL, 0))
                    continue;
                vita_draw_run(ren, dst, scale, enc,
                              (const uint8_t *)text, strlen(text), 0,
                              (size_t)-1, 52, 56 + i * 102, white,
                              255, shadow, 0, 0);
            }
            return;
        }
        if (bst.wait_kind == OGS5_WAIT_SEL) {
            int count = 0, bh = 36, total, y0;
            char text[512];
            while (ogs5_backend_sel_text(sh->be5->impl, count,
                                         text, sizeof(text)))
                count++;
            total = count * (bh + 8);
            y0 = (600 - total) / 2;
            for (i = 0; i < count; i++) {
                int tw = 0, th = 0;
                char utf8[512];
                size_t pos = 0, n = 0, len;
                if (!ogs5_backend_sel_text(sh->be5->impl, i,
                                           text, sizeof(text)))
                    continue;
                len = strlen(text);
                utf8[0] = 0;
                while (pos < len) {
                    size_t adv = 1;
                    uint32_t key = ogs2_text_decode_next(
                        enc, (const uint8_t *)text + pos, len - pos, &adv);
                    pos += adv ? adv : 1;
                    if (key == '\n' || key == '\r')
                        continue;
                    n = vita_utf8_append(utf8, sizeof(utf8), n,
                                         vita_key_to_uni(enc, key));
                }
                TTF_SizeUTF8(vita_font, utf8, &tw, &th);
                /* 悬停底板 SYSSELWND2 为白板，文字须深色 */
                { SDL_Color col = i == bst.sel_hover
                      ? (SDL_Color){32, 32, 64, 255} : white;
                  vita_draw_utf8(ren, utf8,
                               dst->x + (int)(400 * scale) - tw / 2,
                               dst->y + (int)((y0 + i * (bh + 8) + bh / 2)
                                              * scale) - th / 2,
                               col, 255,
                               shadow && i != bst.sel_hover, scale); }
            }
        }
        if (bst.msg_text[0] && bst.wait_kind == OGS5_WAIT_MSG)
            vita_draw_run(ren, dst, scale, enc,
                          (const uint8_t *)bst.msg_text,
                          strlen(bst.msg_text), 0, (size_t)-1,
                          52, 448, white, 255, shadow, 0, 0);
        return;
    }
    if (ogs2_engine_msg_visible(eng)) {
        size_t len, len2, name_len;
        const uint8_t *text = ogs2_engine_msg_text(eng, &len);
        const uint8_t *text2 = ogs2_engine_msg_text2(eng, &len2);
        const uint8_t *name = ogs2_engine_msg_name(eng, &name_len);
        int x0 = ogs2_engine_msg_text_x(eng);
        int keep = ogs2_engine_confirm_active(eng) ? 96
                   : ogs2_engine_backlog_active(eng) ? 128 : 256;
        SDL_Color color = vita_argb_dim(ogs2_engine_msg_color(eng), keep);
        int body_y = OGS2_MSG_TEXT_Y;
        if (name) {
            uint8_t buf[160];
            size_t n = 0;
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
                vita_draw_run(ren, dst, scale, enc, buf, n, 0,
                              (size_t)-1, x0, OGS2_MSG_TEXT_Y, color,
                              255, shadow, 0, 0);
            }
            body_y += OGS2_MSG_LINE_H;
        }
        vita_draw_run(ren, dst, scale, enc, text, len,
                      ogs2_engine_msg_page_start(eng),
                      ogs2_engine_msg_shown1(eng), x0, body_y, color,
                      255, shadow, 0, 0);
        if (text2)
            vita_draw_run(ren, dst, scale, enc, text2, len2, 0,
                          ogs2_engine_msg_shown2(eng), x0, 508,
                          vita_argb_dim(ogs2_engine_msg_color2(eng),
                                        keep),
                          255, shadow, 0, 0);
    }
    {
        size_t desc_len = 0;
        const uint8_t *desc = ogs2_engine_menu_desc(eng, &desc_len);
        if (desc) {
            int dx = 235, dy = 500;
            SDL_Color white = {250, 250, 250, 255};
            ogs2_engine_menu_desc_pos(eng, &dx, &dy);
            vita_draw_run(ren, dst, scale, enc, desc, desc_len, 0,
                          (size_t)-1, dx, dy, white, 255, shadow, 1, 1);
        }
    }
    if (ogs2_engine_title_active(eng) == 0 &&
        !ogs2_engine_book_active(eng)) {
        uint32_t i, count = ogs2_engine_choice_count(eng);
        for (i = 0; i < count; i++) {
            int rx, ry, rw, rh, factor, alpha, tw = 0, th = 0;
            const uint8_t *text;
            size_t len, pos = 0, n = 0;
            char utf8[512];
            SDL_Color color;
            if (ogs2_engine_choice_text(eng, i, &text, &len) != OGS2_OK)
                continue;
            ogs2_engine_choice_rect(eng, i, &rx, &ry, &rw, &rh);
            factor = ogs2_engine_choice_factor(eng, i);
            if (factor <= 0)
                continue;
            alpha = factor > 255 ? 255 : factor;
            if (ogs2_engine_backlog_active(eng))
                alpha /= 2;
            utf8[0] = 0;
            while (pos < len) {
                size_t adv = 1;
                uint32_t key = ogs2_text_decode_next(enc, text + pos,
                                                     len - pos, &adv);
                pos += adv ? adv : 1;
                if (pos < len && ogs2_text_is_control(key, text[pos])) {
                    pos++;
                    continue;
                }
                if (key == '\n' || key == '\r')
                    continue;
                n = vita_utf8_append(utf8, sizeof(utf8), n,
                                     vita_key_to_uni(enc, key));
            }
            /* 居中用字体原生量宽，不按字数估 */
            TTF_SizeUTF8(vita_font, utf8, &tw, &th);
            { uint32_t col = ogs2_engine_choice_color(eng, i);
              color.r = (col >> 16) & 255;
              color.g = (col >> 8) & 255;
              color.b = col & 255; }
            color.a = 255;
            vita_draw_utf8(ren, utf8,
                           dst->x + (int)((rx + rw / 2) * scale) - tw / 2,
                           dst->y + (int)((ry + rh / 2) * scale) - th / 2,
                           color, alpha, shadow && alpha >= 255, scale);
        }
    }
    if (ogs2_engine_backlog_active(eng)) {
        int i;
        for (i = 0; i < 3; i++) {
            const uint8_t *text;
            size_t len;
            int bx, by, bw, bh;
            SDL_Color color;
            if (!ogs2_engine_backlog_entry(eng, i, &text, &len))
                continue;
            ogs2_engine_backlog_rect(eng, i, &bx, &by, &bw, &bh);
            if (i == ogs2_engine_backlog_hover(eng)) {
                color.r = 255; color.g = 98; color.b = 98;
            } else {
                color.r = color.g = color.b = 255;
            }
            color.a = 255;
            vita_draw_run(ren, dst, scale, enc, text, len, 0,
                          (size_t)-1, bx, by, color, 255, 0, 1, 0);
        }
    }
}
#endif /* OGS_TTF_OVERLAY */

/* 贴一帧：PS2 GS 纹理只认 ABGR1555/8888，RGB565 先逐像素
   转 1555（R5G5B5+A1，绿丢 1 位）；其余平台直贴。 */
static void present_frame(shell *sh, SDL_Renderer *ren, SDL_Texture *tex,
                          const SDL_Rect *dst)
{
    const uint16_t *src = sh->fb_copy;
#ifdef __PS2__
    int i, n = OGS2_LOGICAL_W * OGS2_LOGICAL_H;
    if (!sh->tex_buf)
        sh->tex_buf = (uint16_t *)malloc((size_t)n * 2);
    if (sh->tex_buf) {
        for (i = 0; i < n; i++) {
            uint16_t c = sh->fb_copy[i];
            sh->tex_buf[i] = (uint16_t)(0x8000u | ((c >> 11) & 0x1Fu) |
                                        (((c >> 6) & 0x1Fu) << 5) |
                                        ((c & 0x1Fu) << 10));
        }
        src = sh->tex_buf;
    }
#endif
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    SDL_UpdateTexture(tex, NULL, src, OGS2_LOGICAL_W * 2);
    SDL_RenderCopy(ren, tex, NULL, dst);
#ifdef OGS_TTF_OVERLAY
    if (vita_overlay_active(sh))
        vita_draw_game_text(sh, ren, dst);
#endif
    SDL_RenderPresent(ren);
}

/* 加载画面：扫描/启动前先出窗贴一帧（与无游戏画面同配色），
   慢磁盘上也不黑屏无响应。fb_copy 须已分配。 */
static void present_loading(shell *sh, SDL_Renderer *ren,
                            SDL_Texture *tex, SDL_Window *win)
{
    int win_w, win_h;
    double scale;
    SDL_Rect dst;
    fill_rect(sh->fb_copy, 0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
              ogs2_rgb565(24, 24, 64));
    draw_text(sh->fb_copy, 60, 60, "OpenGsWin",
              ogs2_rgb565(255, 255, 0), 3);
    draw_text(sh->fb_copy, 60, 130, "Loading...",
              ogs2_rgb565(255, 255, 255), 2);
    /* dst 用 renderer 输出尺寸（HiDPI 下与窗口尺寸不同） */
    if (SDL_GetRendererOutputSize(ren, &win_w, &win_h) != 0)
        SDL_GetWindowSize(win, &win_w, &win_h);
    scale = win_w * OGS2_LOGICAL_H < win_h * OGS2_LOGICAL_W
                ? (double)win_w / OGS2_LOGICAL_W
                : (double)win_h / OGS2_LOGICAL_H;
    dst.w = (int)(OGS2_LOGICAL_W * scale);
    dst.h = (int)(OGS2_LOGICAL_H * scale);
    dst.x = (win_w - dst.w) / 2;
    dst.y = (win_h - dst.h) / 2;
    present_frame(sh, ren, tex, &dst);
    memcpy(sh->fb_prev, sh->fb_copy, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
}

/* 加载期泵事件：让窗口完成映射/重绘、不被系统判无响应；
   期间的按键/点按丢弃（免得进游戏后重放），只记住关窗请求，
   加载完走正常清理退出。无窗（--list-games）直接返回 0。 */
static int pump_loading_events(SDL_Window *win)
{
    SDL_Event ev;
    int quit = 0;
    if (!win)
        return 0;
    while (SDL_PollEvent(&ev))
        if (ev.type == SDL_QUIT)
            quit = 1;
    return quit;
}

#ifdef __vita__
/* PSV 堆：图集+条目缓存+音频副本，160MB 足够（pak 不整包进内存） */
unsigned int _newlib_heap_size_user = 160 * 1024 * 1024;
#endif

int main(int argc, char **argv)
{
    shell sh;
    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture *tex = NULL;
    SDL_GameController *pad = NULL;
    int pad_skip_btn = 0;      /* R 肩键按住快进 */
    Uint32 pad_x_down_ms = 0; /* 鉴赏键按下时刻（长按判定） */
    int pad_skip_trig[2] = {0, 0}; /* LT/RT 扳机按住快进 */
    char dir[PATH_MAX - 64];
    char roots_buf[4][PATH_MAX];
    const char *roots[4];
    int nroots = 0;
    const char *game_dir_arg = NULL;
    const char *game_id_arg = NULL;
    int list_games = 0;
    long max_frames = -1;
    int i, running = 1;
    int loading_quit = 0; /* 加载期关窗：加载完走正常清理退出 */
    Uint32 last;

    memset(&sh, 0, sizeof(sh));
    sh.long_press_cancel = 1; /* 默认开，cfg 可关 */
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

    sh.eng = ogs2_engine_new();
    if (!sh.eng)
        return 1;
#ifdef __vita__
    ogs2_engine_set_touch_mode(sh.eng, 1);
#endif
    /* 默认等比例铺满屏幕（保持宽高比、黑边最小），整数倍在菜单里选 */
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;
    exe_dir(dir, sizeof(dir));
#ifdef __vita__
    ogs_mkdir("ux0:data/OpenGsWin");
    ogs_mkdir("ux0:data/OpenGsWin/game");
    ogs_mkdir("ux0:data/OpenGsWin/saves");
#elif defined(__PS2__)
    ogs_mkdir("mass:/OpenGsWin");
    ogs_mkdir("mass:/OpenGsWin/game");
    ogs_mkdir("mass:/OpenGsWin/saves");
#endif
    snprintf(sh.base_save_dir, sizeof(sh.base_save_dir), "%s/saves", dir);
    snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", sh.base_save_dir);

    /* 资源根低->高优先：XDG/home、exe 同目录 game/、exe 同目录与
       当前目录平铺 pak、--game-dir。game/ 扫描子文件夹 ini +
       平铺探测；同目录只探平铺（docs/launcher.md）。 */
#if !defined(__vita__) && !defined(__PS2__)
    {
        const char *home = getenv("HOME");
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && xdg[0]) {
            snprintf(roots_buf[nroots], PATH_MAX, "%s/opengswin/game", xdg);
            roots[nroots] = roots_buf[nroots];
            nroots++;
        } else if (home) {
            snprintf(roots_buf[nroots], PATH_MAX,
                     "%s/.local/share/opengswin/game", home);
            roots[nroots] = roots_buf[nroots];
            nroots++;
        }
    }
#endif
#ifdef __vita__
    /* vpk 内置游戏（低优先）：app0:game/<游戏名>/，平铺 app0:
       在扫描时紧随其后探（同 PC exe 同目录）；ux0 同名优先，
       存档始终写 ux0:data/OpenGsWin/saves/（app0 只读）。 */
    snprintf(roots_buf[nroots], PATH_MAX, "app0:game");
    roots[nroots] = roots_buf[nroots];
    nroots++;
#endif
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

    /* 先出窗再扫描/启动：慢磁盘扫 game.ini、mmap pak、解封面
       期间窗口已显示加载画面并泵事件，不黑屏无响应。只初始化
       VIDEO，音频/手柄子系统等加载完再开（探测慢、不挡出窗）。
       --list-games 是命令行模式，不出窗、不碰 SDL。 */
    if (!list_games) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
            return 1;
        }
#ifndef _WIN32
        SDL_ShowCursor(SDL_DISABLE);
#endif
        win = SDL_CreateWindow("OpenGsWin", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED,
#ifdef __vita__
                               960, 544,
#elif defined(__PS2__)
                               640, 448,
#else
                               OGS2_LOGICAL_W, OGS2_LOGICAL_H,
#endif
#ifdef _WIN32
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN);
#else
                               SDL_WINDOW_FULLSCREEN_DESKTOP |
                                   SDL_WINDOW_SHOWN);
#endif
        if (!win) {
            fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
            SDL_Quit();
            return 1;
        }
        sh.win = win;
#ifndef _WIN32
        sh.fullscreen = 1; /* 桌面/掌机默认全屏桌面，与建窗标志一致 */
        set_fullscreen(&sh, 1); /* 无 WM 时窗口尺寸兜底到显示器 */
#endif
        /* 全端硬件渲染优先（PSV=SceGxm、PS2=GS、掌机/桌面=GPU），
           失败逐级回退软件。核心 800x600 软件合成压力不大，
           但贴屏缩放不该再吃 CPU：强制 SOFTWARE 时非整数倍
           缩放走 CPU 最近邻丢行丢列，就是糊+小锯齿。
           缩小（PSV 725x544、掌机 640x480 等）双线性防丢行，
           放大最近邻保像素锐度，同 Windows/Mac/iOS 口径；
           hint 须在建纹理前设，按建窗时尺寸定。 */
        {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(win, &ww, &wh);
#ifdef __vita__
            /* PSV 800x600->725x544 只缩 0.907：双线性整帧发糊
               （用户真机/Vita3K 反馈「还是糊」），改最近邻保
               像素锐度；正文是原生分辨率 TTF 叠字不受影响。 */
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
            (void)ww; (void)wh;
#else
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,
                        (ww < OGS2_LOGICAL_W || wh < OGS2_LOGICAL_H)
                            ? "1" : "0");
#endif
        }
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED |
                                              SDL_RENDERER_PRESENTVSYNC);
        if (!ren)
            ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
        if (!ren)
            ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!ren)
            ren = SDL_CreateRenderer(win, -1, 0);
        if (!ren) {
            fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
            SDL_DestroyWindow(win);
            SDL_Quit();
            return 1;
        }
        {
            SDL_RendererInfo info;
            if (SDL_GetRendererInfo(ren, &info) == 0)
                fprintf(stderr, "renderer: %s flags=0x%x\n",
                        info.name, (unsigned)info.flags);
        }
        tex = SDL_CreateTexture(ren,
#ifdef __PS2__
                                SDL_PIXELFORMAT_ABGR1555,
#else
                                SDL_PIXELFORMAT_RGB565,
#endif
                                SDL_TEXTUREACCESS_STREAMING,
                                OGS2_LOGICAL_W, OGS2_LOGICAL_H);
        sh.fb_copy = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        sh.fb_prev = (uint16_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        if (!tex || !sh.fb_copy || !sh.fb_prev) {
            if (!tex)
                fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
            SDL_DestroyTexture(tex);
            SDL_DestroyRenderer(ren);
            SDL_DestroyWindow(win);
            SDL_Quit();
            return 1;
        }
        memset(sh.fb_prev, 0xA5, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
        sh.force_draw = 1;
        SDL_ShowWindow(win);
        present_loading(&sh, ren, tex, win);
        loading_quit = pump_loading_events(win);
    }

    for (i = 0; i < nroots - (game_dir_arg ? 1 : 0); i++) {
        scan_root(&sh, roots[i]);
#ifdef __vita__
        if (i == 0) /* app0:game 之后探 vpk 当前目录平铺 pak */
            scan_flat(&sh, "app0:");
#endif
        loading_quit |= pump_loading_events(win);
    }
    /* exe 同目录平铺 pak（原版游戏文件夹形态），game/ 兼容保留；
       优先级高于 game/，低于显式 --game-dir */
    scan_flat(&sh, dir);
#if !defined(__vita__) && !defined(__PS2__)
    {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) && strcmp(cwd, dir) != 0)
            scan_flat(&sh, cwd);
    }
#endif
    if (game_dir_arg)
        scan_root(&sh, roots[nroots - 1]);
    loading_quit |= pump_loading_events(win);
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
        return 0;
    }

    load_covers(&sh);
    loading_quit |= pump_loading_events(win);
    load_launcher_atlas(&sh, roots, nroots);
    ogs_launcher_ui_init(&sh.ui, sh.games, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    if (game_id_arg) {
        const ogs_launcher_entry *e = ogs_launcher_find(sh.games,
                                                        game_id_arg);
        if (!e) {
            fprintf(stderr, "no such game id: %s (see --list-games)\n",
                    game_id_arg);
            SDL_DestroyTexture(tex);
            SDL_DestroyRenderer(ren);
            SDL_DestroyWindow(win);
            SDL_Quit();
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
#ifdef __PS2__
        snprintf(sh.status, sizeof(sh.status),
                 "No game data found.\n\n"
                 "Copy pak files to USB:\n\n"
                 "  mass:/OpenGsWin/game/<game>/\n"
                 "    game.ini + pak files\n\n"
                 "or flat into mass:/OpenGsWin/game/\n\n"
                 "then restart.\n\n"
                 "Start: menu    Circle: quit");
#elif defined(__vita__)
        snprintf(sh.status, sizeof(sh.status),
                 "No game data found.\n\n"
                 "Copy pak files to:\n\n"
                 "  ux0:data/OpenGsWin/game/<game>/\n"
                 "    game.ini + pak files\n\n"
                 "or flat into ux0:data/OpenGsWin/game/\n"
                 "or bundled in the vpk: app0:game/<game>/\n"
                 "or pak files flat in app0:\n\n"
                 "then restart.\n\n"
                 "Start: menu    Circle: quit");
#else
        snprintf(sh.status, sizeof(sh.status),
                 "No game data found.\n\n"
                 "Copy each game into its own folder:\n\n"
                 "  OpenGsWin/game/<game-name>/\n"
                 "    game.ini + pak files\n\n"
                 "or copy pak files directly next to\n"
                 "the executable, or into OpenGsWin/game/\n\n"
                 "then restart.\n\n"
                 "Start: menu    B: quit");
#endif
        if (sh.launcher_status[0])
            snprintf(sh.status, sizeof(sh.status), "%s",
                     sh.launcher_status);
        fprintf(stderr, "no game started: %s\n",
                ogs2_engine_status(sh.eng));
    }

    /* 窗口/渲染器/纹理/帧缓冲已在扫描前建好（先出窗）；这里
       补开音频/手柄子系统。加载期关了窗则跳过主循环，走下方
       正常清理（已启动的游戏照常 system_save）。 */
    loading_quit |= pump_loading_events(win);
    if (loading_quit)
        running = 0;
    if (running) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO |
                              SDL_INIT_GAMECONTROLLER) != 0)
            fprintf(stderr, "SDL_InitSubSystem: %s (no sound/pad)\n",
                    SDL_GetError());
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
            sh.audio_dev = dev;
            if (dev > 0) {
                ogs2_engine_apply_volume(sh.eng);
                SDL_PauseAudioDevice(dev, 0);
            } else {
                fprintf(stderr, "SDL_OpenAudioDevice: %s (no sound)\n",
                        SDL_GetError());
            }
        }
        for (i = 0; i < SDL_NumJoysticks(); i++) {
            if (SDL_IsGameController(i)) {
                pad = SDL_GameControllerOpen(i);
                if (pad)
                    break;
            }
        }
#ifdef __PS2__
        /* PS2 SDL 无 GameController 映射，走原始 joystick 按钮 */
        if (!pad && SDL_NumJoysticks() > 0)
            SDL_JoystickOpen(0);
#endif
        if (sh.started)
            apply_saved_fullscreen(&sh);
    }
    last = SDL_GetTicks();

    while (running) {
        SDL_Event ev;
        Uint32 now = SDL_GetTicks();
        Uint32 dt = now - last;
        int win_w, win_h, dst_w, dst_h, dst_x, dst_y;
        double scale, coord_sx, coord_sy;
        SDL_Rect dst;

        last = now;
        if (dt > 100)
            dt = 100;

        /* dst 按 renderer 输出尺寸算（HiDPI 输出>窗口）；
           事件坐标是窗口坐标，换算逻辑坐标前先乘输出/窗口比，
           与 dst 同坐标系，否则高分屏点选错位。 */
        SDL_GetWindowSize(win, &win_w, &win_h);
        coord_sx = coord_sy = 1.0;
        {
            int out_w = 0, out_h = 0;
            if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) == 0 &&
                out_w > 0 && out_h > 0) {
                if (win_w > 0)
                    coord_sx = (double)out_w / win_w;
                if (win_h > 0)
                    coord_sy = (double)out_h / win_h;
                win_w = out_w;
                win_h = out_h;
            }
        }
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
            if (sh.launcher_active) {
                const ogs_launcher_entry *sel;
                switch (ev.type) {
                case SDL_QUIT:
                    running = 0;
                    break;
                case SDL_KEYDOWN:
                    if (ev.key.repeat)
                        break;
                    switch (ev.key.keysym.sym) {
                    case SDLK_UP: ogs_launcher_ui_move(&sh.ui, 0, -1); break;
                    case SDLK_DOWN: ogs_launcher_ui_move(&sh.ui, 0, 1); break;
                    case SDLK_LEFT: ogs_launcher_ui_move(&sh.ui, -1, 0); break;
                    case SDLK_RIGHT: ogs_launcher_ui_move(&sh.ui, 1, 0); break;
                    case SDLK_RETURN: case SDLK_SPACE: case SDLK_z:
                        sel = ogs_launcher_ui_selected(&sh.ui);
                        if (sel)
                            launch_entry(&sh, sel);
                        break;
                    case SDLK_ESCAPE: case SDLK_x: case SDLK_q:
                        running = 0;
                        break;
                    default: break;
                    }
                    sh.force_draw = 1;
                    break;
                case SDL_MOUSEWHEEL:
                    if (ev.wheel.y != 0) {
                        ogs_launcher_ui_wheel(&sh.ui,
                                              ev.wheel.y < 0 ? 1 : -1);
                        sh.force_draw = 1;
                    }
                    break;
                case SDL_CONTROLLERBUTTONDOWN:
                    switch (ev.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_A:
                        sel = ogs_launcher_ui_selected(&sh.ui);
                        if (sel)
                            launch_entry(&sh, sel);
                        break;
                    case SDL_CONTROLLER_BUTTON_B:
                        running = 0;
                        break;
                    case SDL_CONTROLLER_BUTTON_DPAD_UP:
                        ogs_launcher_ui_move(&sh.ui, 0, -1); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                        ogs_launcher_ui_move(&sh.ui, 0, 1); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                        ogs_launcher_ui_move(&sh.ui, -1, 0); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                        ogs_launcher_ui_move(&sh.ui, 1, 0); break;
                    default: break;
                    }
                    sh.force_draw = 1;
                    break;
#ifdef __PS2__
                case SDL_JOYBUTTONDOWN:
                    switch (ev.jbutton.button) {
                    case PS2_BTN_CROSS:
                        sel = ogs_launcher_ui_selected(&sh.ui);
                        if (sel)
                            launch_entry(&sh, sel);
                        break;
                    case PS2_BTN_CIRCLE: running = 0; break;
                    case PS2_BTN_UP: ogs_launcher_ui_move(&sh.ui, 0, -1); break;
                    case PS2_BTN_DOWN: ogs_launcher_ui_move(&sh.ui, 0, 1); break;
                    case PS2_BTN_LEFT: ogs_launcher_ui_move(&sh.ui, -1, 0); break;
                    case PS2_BTN_RIGHT: ogs_launcher_ui_move(&sh.ui, 1, 0); break;
                    default: break;
                    }
                    sh.force_draw = 1;
                    break;
#endif
                case SDL_MOUSEBUTTONDOWN:
                case SDL_FINGERDOWN: {
                    int mx, my, lx, ly, idx;
                    if (ev.type == SDL_MOUSEBUTTONDOWN) {
                        mx = (int)(ev.button.x * coord_sx);
                        my = (int)(ev.button.y * coord_sy);
                    } else {
                        mx = (int)(ev.tfinger.x * win_w);
                        my = (int)(ev.tfinger.y * win_h);
                    }
                    if (dst_w > 0 && dst_h > 0) {
                        lx = (mx - dst_x) * OGS2_LOGICAL_W / dst_w;
                        ly = (my - dst_y) * OGS2_LOGICAL_H / dst_h;
                        idx = ogs_launcher_ui_tap(&sh.ui, lx, ly);
                        if (idx >= 0)
                            launch_entry(&sh, &sh.games->entries[idx]);
                        sh.force_draw = 1;
                    }
                    break;
                }
                default: break;
                }
                continue;
            }
            switch (ev.type) {
            case SDL_QUIT:
                /* 原版 WM_CLOSE 先开退出确认框，已在框内再关才直退 */
                if (sh.gswin5_active) {
                    if (!shell_command(&sh, 11))
                        running = 0;
                } else if (ogs2_engine_confirm_active(sh.eng) == 2 ||
                           !ogs2_engine_command(sh.eng, 11))
                    running = 0;
                sh.force_draw = 1;
                break;
            case SDL_KEYDOWN:
                /* 按住重复：原版方向边沿只触发一次，仅 backlog
                   持 Up/Down 加速滚动；其余忽略 repeat。 */
                if (ev.key.repeat &&
                    !(shell_backlog_active(&sh) &&
                      (ev.key.keysym.sym == SDLK_UP ||
                       ev.key.keysym.sym == SDLK_DOWN)))
                    break;
                switch (ev.key.keysym.sym) {
                case SDLK_RETURN:
                    if (ev.key.keysym.mod & KMOD_ALT) {
                        sh.fullscreen = !sh.fullscreen;
                        SDL_SetWindowFullscreen(win, sh.fullscreen
                            ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                        sh.force_draw = 1;
                        shell_settings_save(&sh); /* 快捷键全屏也落 cfg */
                        break;
                    }
                    if (sh.menu_open && (ev.key.keysym.mod & KMOD_SHIFT)) {
                        if (menu_adjust(&sh, 2)) running = 0;
                    } else if (action_confirm(&sh)) running = 0;
                    break;
                case SDLK_SPACE: case SDLK_z:
                    if (action_confirm(&sh)) running = 0;
                    break;
                case SDLK_ESCAPE: case SDLK_x:
                    if (action_cancel(&sh)) running = 0;
                    break;
                case SDLK_UP: action_move(&sh, -1, 1); break;
                case SDLK_DOWN: action_move(&sh, 1, 1); break;
                case SDLK_LEFT:
                    if (sh.menu_open) {
                        if (menu_adjust(&sh, -1)) running = 0;
                    } else action_move(&sh, -1, 0);
                    break;
                case SDLK_RIGHT:
                    if (sh.menu_open) {
                        if (menu_adjust(&sh, 1)) running = 0;
                    } else action_move(&sh, 1, 0);
                    break;
                case SDLK_LCTRL: case SDLK_RCTRL:
                    shell_ctrl_skip(&sh, 1); break;
                case SDLK_F1: shell_command(&sh, 1); break;
                case SDLK_F2: shell_command(&sh, 2); break;
                case SDLK_F3: shell_command(&sh, 3); break;
                case SDLK_F5:
                    sh.fullscreen = !sh.fullscreen;
                    SDL_SetWindowFullscreen(win, sh.fullscreen
                        ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    sh.force_draw = 1;
                    shell_settings_save(&sh); /* 快捷键全屏也落 cfg */
                    break;
                case SDLK_KP_0:
                    if (!sh.gswin5_active)
                        ogs2_engine_toggle_force_unread(sh.eng);
                    break;
                case SDLK_a:
                    if (sh.gswin5_active) shell_command(&sh, 8);
                    else ogs2_engine_toggle_auto(sh.eng);
                    break;
                case SDLK_k:
                    if (sh.gswin5_active) shell_command(&sh, 9);
                    else ogs2_engine_toggle_skip(sh.eng);
                    break;
                case SDLK_s:
                    if (!(ev.key.keysym.mod & KMOD_CTRL))
                        shell_command(&sh, 13); /* S 快存 */
                    break;
                case SDLK_l: shell_command(&sh, 14); break;
                case SDLK_r:
                    if (ev.key.keysym.mod & KMOD_CTRL)
                        shell_command(&sh, 12); /* Ctrl+R */
                    break;
                case SDLK_t: shell_command(&sh, 4); break;
                case SDLK_F7: shell_command(&sh, (ev.key.keysym.mod & KMOD_SHIFT) ? 16 : 10); break;
                case SDLK_m: /* 原版顶部菜单（鼠标顶边悬停也可） */
                    if (!sh.menu_open) {
                        if (sh.gswin5_active) sh.menu_open = 1;
                        else ogs2_engine_top_menu_toggle(sh.eng);
                    }
                    sh.force_draw = 1;
                    break;
                case SDLK_TAB: /* 壳系统菜单 */
                    sh.menu_open = !sh.menu_open; sh.force_draw = 1;
                    break;
                case SDLK_q:
                    running = 0;
                    break;
                default: break;
                }
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    pad_skip_btn = 0;
                    pad_skip_trig[0] = pad_skip_trig[1] = 0;
                    shell_ctrl_skip(&sh, 0);
                } else if (ev.window.event ==
                               SDL_WINDOWEVENT_RESIZED ||
                           ev.window.event ==
                               SDL_WINDOWEVENT_SIZE_CHANGED ||
                           ev.window.event ==
                               SDL_WINDOWEVENT_EXPOSED) {
                    /* 脏帧优化下静止画面不重贴：窗口尺寸/曝光
                       变化必须强制重绘，否则裁切残留 */
                    sh.force_draw = 1;
                }
                break;
            case SDL_KEYUP:
                if (ev.key.keysym.sym == SDLK_LCTRL ||
                    ev.key.keysym.sym == SDLK_RCTRL)
                    shell_ctrl_skip(&sh, 0);
                break;
            case SDL_MOUSEWHEEL:
                if (!sh.menu_open && ev.wheel.y != 0) {
                    int mx, my;
                    SDL_GetMouseState(&mx, &my);
                    mx = (int)(mx * coord_sx);
                    my = (int)(my * coord_sy);
                    shell_wheel(&sh, ev.wheel.y < 0 ? 1 : -1,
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
                case SDL_CONTROLLER_BUTTON_DPAD_UP:
                    action_move(&sh, -1, 1); break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                    action_move(&sh, 1, 1); break;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                    if (sh.menu_open) {
                        if (menu_adjust(&sh, -1)) running = 0;
                    } else action_move(&sh, -1, 0);
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                    if (sh.menu_open) {
                        if (menu_adjust(&sh, 1)) running = 0;
                    } else action_move(&sh, 1, 0);
                    break;
                case SDL_CONTROLLER_BUTTON_START: /* 原版顶部菜单 */
                    if (!sh.menu_open) {
                        if (sh.gswin5_active) sh.menu_open = 1;
                        else ogs2_engine_top_menu_toggle(sh.eng);
                    }
                    sh.force_draw = 1;
                    break;
                case SDL_CONTROLLER_BUTTON_BACK: /* Select 壳系统菜单 */
                    sh.menu_open = !sh.menu_open; sh.force_draw = 1;
                    break;
                case SDL_CONTROLLER_BUTTON_X: /* 鉴赏：短按进，长按强制全解锁 */
                    pad_x_down_ms = SDL_GetTicks();
                    break;
                case SDL_CONTROLLER_BUTTON_Y: /* 回想 backlog */
                    if (!sh.menu_open) shell_command(&sh, 5);
                    sh.force_draw = 1;
                    break;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: /* 滚轮上 */
                    if (!sh.menu_open)
                        shell_wheel(&sh, -1, 400, 300);
                    sh.force_draw = 1;
                    break;
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                    /* R 按住快进（同 PC Ctrl/PS2 R2）：PSV 无 L2/R2，
                       此前只绑滚轮下，快进键无从触发。滚轮下=推进
                       由 ×/方向下代替，L 滚轮上（回想）保留。
                       GsWin5 经 shell_ctrl_skip 同样生效。 */
                    if (!sh.menu_open) {
                        pad_skip_btn = 1;
                        shell_ctrl_skip(&sh, 1);
                    }
                    sh.force_draw = 1;
                    break;
                default: break;
                }
                break;
            case SDL_CONTROLLERBUTTONUP:
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_X &&
                    pad_x_down_ms) {
                    if (!sh.menu_open)
                        shell_command(&sh, SDL_GetTicks() -
                                      pad_x_down_ms >= 600 ? 16 : 10);
                    pad_x_down_ms = 0;
                    sh.force_draw = 1;
                }
                if (ev.cbutton.button ==
                    SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
                    pad_skip_btn = 0;
                    if (!pad_skip_trig[0] && !pad_skip_trig[1])
                        shell_ctrl_skip(&sh, 0);
                }
                break;
            case SDL_CONTROLLERAXISMOTION:
                /* 有 LT/RT 的手柄（PortMaster/桌面）扳机按住快进 */
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ||
                    ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
                    int idx = ev.caxis.axis ==
                              SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
                    pad_skip_trig[idx] = ev.caxis.value > 16000;
                    shell_ctrl_skip(&sh,
                        !sh.menu_open && (pad_skip_btn ||
                        pad_skip_trig[0] || pad_skip_trig[1]));
                }
                break;
#ifdef __PS2__
            case SDL_JOYBUTTONDOWN:
                if (ev.jbutton.button == PS2_BTN_L2 ||
                    ev.jbutton.button == PS2_BTN_R2)
                    shell_ctrl_skip(&sh, 1); /* 按住快进 */
                else if (ps2_joy_button(&sh, ev.jbutton.button))
                    running = 0;
                break;
            case SDL_JOYBUTTONUP:
                if (ev.jbutton.button == PS2_BTN_L2 ||
                    ev.jbutton.button == PS2_BTN_R2)
                    shell_ctrl_skip(&sh, 0);
                break;
#endif
            case SDL_CONTROLLERDEVICEADDED:
                if (!pad)
                    pad = SDL_GameControllerOpen(ev.cdevice.which);
                break;
            case SDL_MOUSEMOTION:
                if (dst_w > 0 && dst_h > 0 && sh.menu_open) {
                    int row = menu_row_at(
                        ((int)(ev.motion.x * coord_sx) - dst_x) * OGS2_LOGICAL_W / dst_w,
                        ((int)(ev.motion.y * coord_sy) - dst_y) * OGS2_LOGICAL_H / dst_h);
                    if (row >= 0 && row != sh.menu_sel) {
                        sh.menu_sel = row; sh.force_draw = 1;
                    }
                } else if (dst_w > 0 && dst_h > 0 && !sh.menu_open) {
                    int lx = ((int)(ev.motion.x * coord_sx) - dst_x) * OGS2_LOGICAL_W / dst_w;
                    int ly = ((int)(ev.motion.y * coord_sy) - dst_y) * OGS2_LOGICAL_H / dst_h;
                    shell_hover(&sh, lx, ly); /* 菜单悬停态/说明文 */
                }
                break;
            case SDL_MOUSEBUTTONDOWN: {
                int lx, ly;
                if (dst_w > 0 && dst_h > 0 && sh.menu_open &&
                    !sh.launcher_active) {
                    lx = ((int)(ev.button.x * coord_sx) - dst_x) * OGS2_LOGICAL_W / dst_w;
                    ly = ((int)(ev.button.y * coord_sy) - dst_y) * OGS2_LOGICAL_H / dst_h;
                    if (ev.button.button == SDL_BUTTON_RIGHT) {
                        sh.menu_open = 0; sh.force_draw = 1;
                    } else if (menu_click(&sh, lx, ly, 1, SDL_GetTicks()))
                        running = 0;
                } else if (dst_w > 0 && dst_h > 0 && !sh.menu_open) {
                    lx = ((int)(ev.button.x * coord_sx) - dst_x) * OGS2_LOGICAL_W / dst_w;
                    ly = ((int)(ev.button.y * coord_sy) - dst_y) * OGS2_LOGICAL_H / dst_h;
                    if (lx >= 0 && lx < OGS2_LOGICAL_W && ly >= 0 &&
                        ly < OGS2_LOGICAL_H) {
                        if (ev.button.button == SDL_BUTTON_RIGHT)
                            shell_cancel(&sh, lx, ly);
                        else if (ev.button.button == SDL_BUTTON_LEFT ||
                                 ev.button.button == SDL_BUTTON_MIDDLE) {
                            shell_press(&sh, lx, ly);
                            shell_tap(&sh, lx, ly);
                        }
                        sh.force_draw = 1;
                    }
                }
                break;
            }
            case SDL_MOUSEBUTTONUP:
                if (sh.menu_open && sh.menu_gallery_down_ms &&
                    dst_w > 0 && dst_h > 0) {
                    int lx = ((int)(ev.button.x * coord_sx) - dst_x) * OGS2_LOGICAL_W / dst_w;
                    int ly = ((int)(ev.button.y * coord_sy) - dst_y) * OGS2_LOGICAL_H / dst_h;
                    if (menu_click(&sh, lx, ly, 0, SDL_GetTicks()))
                        running = 0;
                } else
                    shell_release(&sh);
                break;
            case SDL_FINGERDOWN: {
                int mx = (int)(ev.tfinger.x * win_w);
                int my = (int)(ev.tfinger.y * win_h);
                if (dst_w > 0 && dst_h > 0 && !sh.menu_open) {
                    int lx = (mx - dst_x) * OGS2_LOGICAL_W / dst_w;
                    int ly = (my - dst_y) * OGS2_LOGICAL_H / dst_h;
                    if (!sh.finger_active) {
                        sh.finger_active = 1;
                        sh.finger_x = lx; sh.finger_y = ly;
                        sh.finger_max = 1;
                        sh.finger_start_ms = SDL_GetTicks();
                        shell_hover(&sh, lx, ly);
                        shell_press(&sh, lx, ly);
                    } else {
                        sh.finger_max++;
                    }
                }
                break;
            }
            case SDL_FINGERMOTION:
                if (sh.finger_active && dst_w > 0 && dst_h > 0 &&
                    !sh.menu_open) {
                    int mx = (int)(ev.tfinger.x * win_w);
                    int my = (int)(ev.tfinger.y * win_h);
                    shell_hover(&sh,
                        (mx - dst_x) * OGS2_LOGICAL_W / dst_w,
                        (my - dst_y) * OGS2_LOGICAL_H / dst_h);
                    sh.force_draw = 1;
                }
                break;
            case SDL_FINGERUP: {
                int mx = (int)(ev.tfinger.x * win_w);
                int my = (int)(ev.tfinger.y * win_h);
                if (sh.finger_active && dst_w > 0 && dst_h > 0) {
                    int lx = (mx - dst_x) * OGS2_LOGICAL_W / dst_w;
                    int ly = (my - dst_y) * OGS2_LOGICAL_H / dst_h;
                    int dx = lx - sh.finger_x, dy = ly - sh.finger_y;
                    Uint32 dur = SDL_GetTicks() - sh.finger_start_ms;
                    shell_release(&sh);
                    if (!sh.menu_open &&
                        lx >= 0 && lx < OGS2_LOGICAL_W &&
                        ly >= 0 && ly < OGS2_LOGICAL_H) {
                        if (sh.finger_max >= 2)
                            shell_cancel(&sh, lx, ly);
                        else if (dur >= 450 && dx > -40 && dx < 40 &&
                                 dy > -40 && dy < 40) {
                            /* 长按取消开关；backlog 长按回跳保留 */
                            if (sh.long_press_cancel ||
                                (sh.eng &&
                                 ogs2_engine_backlog_active(sh.eng)))
                                shell_cancel(&sh, lx, ly);
                        }
                        else if (dy > 40 && sh.finger_y <= 48 &&
                                 sh.gswin5_active) {
                            sh.menu_open = 1; /* GsWin5 顶部下拉=壳菜单 */
                        } else if (dy > 40 && sh.finger_y <= 48 &&
                                 ogs2_engine_top_menu_show(sh.eng, 1))
                            ; /* 顶部下拉调出原版顶部菜单，不推进 */
                        else if (dy < -40 && !sh.gswin5_active &&
                                 ogs2_engine_top_menu_active(sh.eng))
                            ogs2_engine_top_menu_show(sh.eng, 0);
                        else if (dy < -40)
                            shell_wheel(&sh, -1, lx, ly);
                        else if (dy > 40)
                            shell_wheel(&sh, 1, lx, ly);
                        else if (dx > -40 && dx < 40 && dur < 450)
                            shell_tap(&sh, lx, ly);
                    }
                    sh.force_draw = 1;
                }
                sh.finger_active = 0;
                sh.finger_max = 0;
                break;
            }
            default: break;
            }
        }

        if (sh.launcher_active) {
            draw_launcher(&sh);
            if (sh.force_draw ||
                memcmp(sh.fb_copy, sh.fb_prev,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                present_frame(&sh, ren, tex, &dst);
                memcpy(sh.fb_prev, sh.fb_copy,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
                sh.force_draw = 0;
            }
            if (max_frames > 0 && --max_frames == 0)
                running = 0;
            SDL_Delay(16);
            continue;
        }

        if (sh.started && !sh.menu_open) {
            if (sh.gswin5_active && sh.be5)
                sh.be5->ops->update(sh.be5->impl, dt);
            else
                ogs2_engine_update(sh.eng, dt);
        }
        if (sh.gswin5_active && sh.be5 && sh.be5->ops->done(sh.be5->impl))
            running = 0; /* GsWin5 退出确认选是/脚本结束 */
        else if (!sh.gswin5_active && ogs2_engine_exit_requested(sh.eng))
            running = 0; /* 退出确认选是 */

        {
            const ogs2_fb *fb = sh.gswin5_active && sh.be5
                ? sh.be5->ops->frame(sh.be5->impl)
                : ogs2_engine_frame(sh.eng);
            uint32_t gen = sh.gswin5_active && sh.be5
                ? sh.be5->ops->frame_gen(sh.be5->impl)
                : ogs2_engine_frame_gen(sh.eng);
            if (sh.started && !sh.force_draw && gen == sh.last_gen &&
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
            uint32_t nchoices = sh.gswin5_active
                ? 0 : ogs2_engine_choice_count(sh.eng);
            memcpy(sh.fb_copy, fb->px, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            if (!sh.started) {
                fill_rect(sh.fb_copy, 0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
                          ogs2_rgb565(24, 24, 64));
                draw_text(sh.fb_copy, 60, 60, "OpenGsWin",
                          ogs2_rgb565(255, 255, 0), 3);
                draw_text(sh.fb_copy, 60, 130, sh.status,
                          ogs2_rgb565(255, 255, 255), 2);
            }
            /* 选择肢高亮由核心 SYSG003 光晕绘制，壳层不叠自创框 */
            (void)nchoices;
            if (sh.menu_open)
                draw_menu(&sh, sh.fb_copy);

            /* 只在画面变化时重绘贴屏。GsWin5 无图集正文/选择肢/
               回想文字是 TTF 叠字、不在后端 fb 内：auto 推进到
               下一句时 BG/对话框 fb 可完全相同，只比 fb 会不
               present，画面停在旧句（A 键 auto 看似不推进，
               trace 实际 msg 已前进）。叠字激活且后端 gen 已
               变化（走到此处即 gen/force/menu 有变化）必须贴。 */
            if (sh.force_draw ||
#ifdef OGS_TTF_OVERLAY
                vita_overlay_active(&sh) ||
#endif
                memcmp(sh.fb_copy, sh.fb_prev,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2) != 0) {
                present_frame(&sh, ren, tex, &dst);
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
            if (sh.started &&
                (frame_count == 120 || frame_count % 600 == 0)) {
                if (sh.gswin5_active)
                    gswin5_write_sys_files(&sh);
                else
                    system_save(&sh); /* G[100] 等尽早落盘防重走首运行；logo 本就每冷启动重播 */
            }
        }
        SDL_Delay(16); /* 约 60fps 上限，变化才重绘 */
    }

    if (pad)
        SDL_GameControllerClose(pad);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    if (sh.started && sh.gswin5_active)
        gswin5_write_sys_files(&sh);
    else if (sh.started)
        system_save(&sh);
    teardown_be5(&sh);
    free(sh.fb_copy);
    free(sh.tex_buf);
    free(sh.fb_prev);
    free(sh.load_buf);
    ogs2_engine_free(sh.eng);
    for (i = 0; i < sh.pak_count; i++)
        blob_release(&sh.paks[i]); /* mmap 的 munmap，勿 free */
        if (sh.pak_files[i].fp)
            fclose(sh.pak_files[i].fp);
    ogs2_atlas_free(&sh.atlas);
    for (i = 0; i < OGS_LAUNCHER_MAX_GAMES; i++)
        ogs2_image_free(&sh.covers[i]);
    ogs2_fb_free(&sh.launcher_fb);
    free(sh.games);
    return 0;
}
