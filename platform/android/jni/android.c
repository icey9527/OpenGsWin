/* OpenGsWin 安卓壳 JNI 桥：核心与 iOS/Linux 共用，壳层只做
   资源根扫描、存档落盘、触摸原语转发、帧/文字叠加数据、PCM 拉取。
   触摸映射与 iOS 一致：点按=确认、长按/双指=取消、上滑=滚轮上
   回想、下滑=滚轮下推进（手势判定在 Java 层，语义在此转发）。
   GsWin5 真接 core/gswin5 后端：ogs2_engine 只作壳层设置载体
   （缩放/编码/速度/音量/cfg 六项照旧），update/触摸/帧/音频/
   命令走 be5->ops，存档 SAVE/data%03d.sav + SysFlag/SysEnv/
   SysMsgFlag.dat 落盘（原版格式）；顶部下拉菜单是 GsWin2 专属，
   GsWin5 下滑即滚轮推进。返回键=取消（backlog 中后端先退出回想）。
   启动优化：窗口由 Java 层先出，本层只做 pak 先读头判 magic、
   mmap 按需分页（索引预取、数据不预读），font.atlas 保持 read_file。 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1 /* madvise/MADV_*（bionic/glibc） */
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h> /* strcasecmp */
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ogs2_engine.h"
#include "ogs_backend.h"
#include "ogs_gswin5.h"
#include "ogs_launcher.h"
#include "ogs_shell_cfg.h"

#define MAX_PAKS 64
#define MAX_ROOTS 8

/* pak 数据：mapped=1 为 mmap 只读映射（按需分页，不整包进内存），
   mapped=0 为 mmap 失败时 read_file 的堆缓冲。释放一律 blob_release。 */
typedef struct { uint8_t *data; size_t size; int mapped; } blob;

typedef struct {
    ogs2_engine *eng; /* GsWin5 时只作壳层设置载体，不推进 */
    ogs_backend *be5; /* GsWin5 后端（NULL=GsWin2 模式） */
    int gswin5_active;
    char flash_status[256]; /* GsWin5 命令返回 0 时的如实提示叠加 */
    ogs2_atlas atlas;
    blob paks[MAX_PAKS];
    int pak_count;
    int started;
    char save_dir[PATH_MAX];
    char base_save_dir[PATH_MAX];
    uint8_t *load_buf;
    ogs_launcher_list *games;
    ogs_launcher_ui ui;
    ogs2_fb launcher_fb;
    ogs2_image covers[OGS_LAUNCHER_MAX_GAMES];
    int launcher_active;
    char launcher_status[256];
    char cfg_path[PATH_MAX]; /* extFiles/opengswin.cfg（Java 传入） */
    ogs_shell_cfg shell_cfg; /* 六项壳设置（全屏恒开不存） */
    int encoding_manual;     /* cfg 有 encoding=用户手动改过 */
    int sys_encoding;        /* 系统语言推断编码 -1/0/1 */
    int has_chs;             /* 本游戏有 chs.pak，编码自动 CP936 */
    char roots[MAX_ROOTS][PATH_MAX];
    int root_count;
    char flat_roots[MAX_ROOTS][PATH_MAX];
    int flat_count;
    pthread_mutex_t lock; /* 引擎单线程语义：UI/音频线程串行化 */
} shell;

static shell sh;
static int sh_init;

static uint8_t *read_file(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    long sz;
    uint8_t *buf;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = (uint8_t *)malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

static void blob_release(blob *b)
{
    if (!b || !b->data) return;
    if (b->mapped) munmap(b->data, b->size);
    else free(b->data);
    b->data = NULL;
    b->size = 0;
    b->mapped = 0;
}

static uint32_t pak_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* pak 加载（慢磁盘/低内存）：只读 0x1C 头判 magic，非 pak 直接跳过、
   不读数据区；是 pak 则 mmap 只读映射，条目用到哪页才分页进来，
   不整包预读。MADV_SEQUENTIAL 提示按序流式访问（脚本/资源多按序
   推进），索引区（头后紧跟，add_pak 立即要读）单独 WILLNEED 预取，
   数据区不 WILLNEED。mmap 失败（特殊文件系统等）回退 read_file，
   mapped=0，释放走 free。返回 1 表示 out 已持有数据。 */
static int load_pak(const char *path, blob *out)
{
    uint8_t head[0x1C];
    struct stat st;
    size_t size, got = 0;
    int fd, repacked, flags = MAP_PRIVATE;
    void *map;
    out->data = NULL;
    out->size = 0;
    out->mapped = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0x1C) {
        close(fd);
        return 0;
    }
    while (got < sizeof(head)) {
        ssize_t n = read(fd, head + got, sizeof(head) - got);
        if (n <= 0) { close(fd); return 0; }
        got += (size_t)n;
    }
    if (memcmp(head, "GswSys PACK 2.0", 15) == 0) repacked = 0;
    else if (memcmp(head, "OGS2 PACK 1.0", 13) == 0) repacked = 1;
    else { close(fd); return 0; } /* 只认 PAK，散文件/存档跳过 */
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
    {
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
        if (index_end > size) index_end = size;
        if (index_end > 0) madvise(map, index_end, MADV_WILLNEED);
    }
#endif
    (void)repacked;
    return 1;
}

/* DataPack5 加载：同 load_pak 的只读头判 magic + mmap 按需分页，
   头 0x48，magic "DataPack5"@0；非 DataPack5 直接跳过不读数据区。
   索引可在文件尾（原版布局），不预取索引区，只提示顺序访问。
   mmap 失败回退 read_file。返回 1 表示 out 已持有数据。 */
static int load_pak5(const char *path, blob *out)
{
    uint8_t head[9];
    struct stat st;
    size_t size, got = 0;
    int fd, flags = MAP_PRIVATE;
    void *map;
    out->data = NULL;
    out->size = 0;
    out->mapped = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0x48) {
        close(fd);
        return 0;
    }
    while (got < sizeof(head)) {
        ssize_t n = read(fd, head + got, sizeof(head) - got);
        if (n <= 0) { close(fd); return 0; }
        got += (size_t)n;
    }
    if (memcmp(head, "DataPack5", 9) != 0) { close(fd); return 0; }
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
    return 1;
}

static int write_file(const char *path, const uint8_t *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    if (size && fwrite(data, 1, size, f) != size) { fclose(f); return 0; }
    fclose(f);
    return 1;
}

static void mkdirs(const char *path)
{
    char tmp[PATH_MAX];
    size_t i, n = strlen(path);
    if (n >= sizeof(tmp)) return;
    memcpy(tmp, path, n + 1);
    for (i = 1; i < n; i++)
        if (tmp[i] == '/') { tmp[i] = '\0'; mkdir(tmp, 0777); tmp[i] = '/'; }
    mkdir(tmp, 0777);
}

static ogs2_pak_kind kind_for_name(const char *name)
{
    char base[64];
    size_t i, n = strlen(name);
    if (n >= sizeof(base)) n = sizeof(base) - 1;
    for (i = 0; i < n; i++) base[i] = (char)toupper((unsigned char)name[i]);
    base[n] = '\0';
    if (n > 4 && strcmp(base + n - 4, ".PAK") == 0) base[n - 4] = '\0';
    if (strcmp(base, "SCR") == 0) return OGS2_PAK_SCR;
    if (strcmp(base, "GRP") == 0) return OGS2_PAK_GRP;
    if (strcmp(base, "BGM") == 0) return OGS2_PAK_BGM;
    if (strcmp(base, "SE") == 0) return OGS2_PAK_SE;
    if (strcmp(base, "VOICE") == 0) return OGS2_PAK_VOICE;
    if (strcmp(base, "CHS") == 0) return OGS2_PAK_CHS;
    return OGS2_PAK_OTHER;
}

/* ---- 存档回调（原版 data%02d.sav / System.sav / SAVE/MSRF.DAT） ---- */
static void ensure_save_dir(void)
{
    if (sh.base_save_dir[0]) mkdirs(sh.base_save_dir);
    mkdirs(sh.save_dir);
}
static void save_path(int slot, char *path, size_t cap)
{ snprintf(path, cap, "%s/data%02d.sav", sh.save_dir, slot); }
static void save_path_legacy(int slot, char *path, size_t cap)
{ snprintf(path, cap, "%s/slot%d.sav", sh.save_dir, slot + 1); }

static int save_info_cb(void *user, int slot, ogs2_save_info *info)
{
    char path[PATH_MAX];
    struct stat st;
    size_t size = 0;
    uint8_t *buf;
    (void)user;
    if (!info || slot < 0 || slot >= 200) return 0;
    memset(info, 0, sizeof(*info));
    info->chapter = -1;
    save_path(slot, path, sizeof(path));
    if (stat(path, &st) != 0) {
        save_path_legacy(slot, path, sizeof(path));
        if (stat(path, &st) != 0) return 1;
    }
    info->exists = 1;
    buf = read_file(path, &size);
    if (buf) { ogs2_engine_save_info_parse(buf, size, info); free(buf); }
    return 1;
}
static int save_load_cb(void *user, int slot, const uint8_t **data, size_t *size)
{
    char path[PATH_MAX];
    (void)user;
    if (slot < 0 || slot >= 200 || !data || !size) return 0;
    free(sh.load_buf);
    save_path(slot, path, sizeof(path));
    sh.load_buf = read_file(path, size);
    if (!sh.load_buf) {
        save_path_legacy(slot, path, sizeof(path));
        sh.load_buf = read_file(path, size);
    }
    if (!sh.load_buf || *size == 0) return 0;
    *data = sh.load_buf;
    return 1;
}
static int save_write_cb(void *user, int slot, const uint8_t *data, size_t size)
{
    char path[PATH_MAX];
    (void)user;
    if (slot < 0 || slot >= 200) return 0;
    ensure_save_dir();
    save_path(slot, path, sizeof(path));
    return write_file(path, data, size);
}
static void shell_cfg_save(void);
static int system_write_cb(void *user, const uint8_t *data, size_t size)
{
    char path[PATH_MAX];
    int ok;
    (void)user;
    ensure_save_dir();
    snprintf(path, sizeof(path), "%s/System.sav", sh.save_dir);
    ok = write_file(path, data, size);
    /* 原版设置画面改速度/音量走此回调，同步刷新 cfg，
       防 cfg 旧值重启时盖掉原版设置的新值 */
    if (ok)
        shell_cfg_save();
    return ok;
}
static int msrf_load_cb(void *user, const uint8_t **data, size_t *size)
{
    char path[PATH_MAX];
    (void)user;
    snprintf(path, sizeof(path), "%s/SAVE/MSRF.DAT", sh.save_dir);
    free(sh.load_buf);
    sh.load_buf = read_file(path, size);
    if (!sh.load_buf || *size == 0) return 0;
    *data = sh.load_buf;
    return 1;
}
static int msrf_write_cb(void *user, const uint8_t *data, size_t size)
{
    char path[PATH_MAX];
    (void)user;
    ensure_save_dir();
    snprintf(path, sizeof(path), "%s/SAVE", sh.save_dir);
    mkdirs(path);
    snprintf(path, sizeof(path), "%s/SAVE/MSRF.DAT", sh.save_dir);
    return write_file(path, data, size);
}
/* ---- GsWin5 存档落盘（SAVE/data%03d.sav + 系统文件，原版格式；
   路径与 GsWin2 存档同在 save_dir 下，外部目录权限一致） ---- */
static void gswin5_save_dir(char *path, size_t cap)
{ snprintf(path, cap, "%s/SAVE", sh.save_dir); }

static void gswin5_write_sys_one(const char *name,
                                 ogs2_err (*bytes_fn)(void *, uint8_t **,
                                                      size_t *))
{
    char dir[PATH_MAX], path[PATH_MAX];
    uint8_t *buf = NULL;
    size_t size = 0;
    if (!sh.be5) return;
    if (bytes_fn(sh.be5->impl, &buf, &size) != OGS2_OK || !buf) {
        free(buf);
        return;
    }
    ensure_save_dir();
    gswin5_save_dir(dir, sizeof(dir));
    mkdirs(dir);
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    write_file(path, buf, size);
    free(buf);
}
/* 系统文件落盘：存档回调、退出/切游戏、暂停时调用 */
static void gswin5_flush_sys(void)
{
    if (!sh.gswin5_active || !sh.be5) return;
    gswin5_write_sys_one("SysFlag.dat", ogs5_backend_sysflag_bytes);
    gswin5_write_sys_one("SysEnv.dat", ogs5_backend_sysenv_bytes);
    gswin5_write_sys_one("SysMsgFlag.dat", ogs5_backend_msgflag_bytes);
}
static void gswin5_load_sys_one(const char *name,
                                ogs2_err (*load_fn)(void *, const uint8_t *,
                                                    size_t))
{
    char dir[PATH_MAX], path[PATH_MAX];
    size_t size = 0;
    uint8_t *data;
    if (!sh.be5) return;
    gswin5_save_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    data = read_file(path, &size);
    if (data) { load_fn(sh.be5->impl, data, size); free(data); }
    /* 文件缺失/损坏忽略：后端保持默认状态，不挡启动 */
}
static void gswin5_load_sys(void)
{
    gswin5_load_sys_one("SysFlag.dat", ogs5_backend_sysflag_load);
    gswin5_load_sys_one("SysEnv.dat", ogs5_backend_sysenv_load);
    gswin5_load_sys_one("SysMsgFlag.dat", ogs5_backend_msgflag_load);
}
/* 后端存读回调：SAVE_SLOT 时快照已在进程内，这里取容器字节落盘
   并同步系统文件；LOAD_SLOT 时读文件填回快照槽，后端随后恢复。
   slot 127=快存快读专用槽，同样写 data127.sav 跨进程保留。 */
static int gswin5_save_cb(void *user, int slot, int is_load)
{
    char dir[PATH_MAX], path[PATH_MAX];
    (void)user;
    if (!sh.be5 || slot < 0 || slot >= 128) return 0;
    gswin5_save_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/data%03d.sav", dir, slot);
    if (is_load == 2) {
        FILE *f = fopen(path, "rb");
        if (f) fclose(f);
        return f != NULL;
    }
    if (is_load) {
        size_t size = 0;
        uint8_t *data = read_file(path, &size);
        ogs2_err err;
        if (!data || size == 0) { free(data); return 0; }
        err = ogs5_backend_load_bytes(sh.be5->impl, slot, data, size);
        free(data);
        return err == OGS2_OK;
    }
    {
        uint8_t *buf = NULL;
        size_t size = 0;
        int ok;
        if (ogs5_backend_save_bytes(sh.be5->impl, slot, &buf, &size) !=
                OGS2_OK || !buf) {
            free(buf);
            return 0;
        }
        ensure_save_dir();
        mkdirs(dir);
        ok = write_file(path, buf, size);
        free(buf);
        if (ok) gswin5_flush_sys();
        return ok;
    }
}
static void teardown_be5(void)
{
    if (sh.be5) {
        ogs_backend_free(sh.be5);
        sh.be5 = NULL;
    }
    sh.gswin5_active = 0;
    sh.flash_status[0] = '\0';
}

static void system_load(void)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *data;
    snprintf(path, sizeof(path), "%s/System.sav", sh.save_dir);
    data = read_file(path, &size);
    if (data) { ogs2_engine_system_load(sh.eng, data, size); free(data); }
}
static void system_save(void)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *buf;
    if (sh.gswin5_active) { /* GsWin5 无 System.sav，写系统文件 */
        gswin5_flush_sys();
        return;
    }
    if (!sh.eng) return;
    ogs2_engine_msrf_flush(sh.eng);
    if (ogs2_engine_system_save(sh.eng, NULL, 0, &size) != OGS2_OK) return;
    buf = (uint8_t *)malloc(size ? size : 1);
    if (!buf) return;
    if (ogs2_engine_system_save(sh.eng, buf, size, &size) == OGS2_OK) {
        ensure_save_dir();
        snprintf(path, sizeof(path), "%s/System.sav", sh.save_dir);
        write_file(path, buf, size);
    }
    free(buf);
}

/* ---- 壳设置 opengswin.cfg（编码/速度/缩放/音量/菜单语言；
   全屏安卓恒开不存）。速度/音量另镜像 System.sav 260/268，
   读回 cfg 优先。菜单语言由 Java 层切换并写同一文件，
   native 写前重读语言键防覆盖。 ---- */
static void shell_cfg_load(void)
{
    size_t size = 0;
    uint8_t *data;
    ogs_shell_cfg_init(&sh.shell_cfg);
    sh.encoding_manual = 0;
    if (!sh.cfg_path[0])
        return;
    data = read_file(sh.cfg_path, &size);
    if (data) {
        char *text = (char *)malloc(size + 1);
        if (text) {
            memcpy(text, data, size);
            text[size] = '\0';
            ogs_shell_cfg_parse(text, &sh.shell_cfg);
            free(text);
        }
        free(data);
    }
    sh.encoding_manual = sh.shell_cfg.encoding >= 0;
}
static void shell_cfg_save(void)
{
    ogs2_settings *st;
    char text[512];
    int n;
    size_t size = 0;
    uint8_t *data;
    if (!sh.started || !sh.eng || !sh.cfg_path[0])
        return; /* 未启动时是默认值，写盘会污染手动编码记录 */
    data = read_file(sh.cfg_path, &size);
    if (data) { /* Java 可能刚切了菜单语言，只同步这一键 */
        char *old = (char *)malloc(size + 1);
        if (old) {
            ogs_shell_cfg cur;
            memcpy(old, data, size);
            old[size] = '\0';
            ogs_shell_cfg_init(&cur);
            ogs_shell_cfg_parse(old, &cur);
            if (cur.menu_language >= 0)
                sh.shell_cfg.menu_language = cur.menu_language;
            if (cur.long_press_cancel >= 0)
                sh.shell_cfg.long_press_cancel = cur.long_press_cancel;
            free(old);
        }
        free(data);
    }
    st = ogs2_engine_settings(sh.eng);
    sh.shell_cfg.encoding = sh.encoding_manual ? (int)st->encoding : -1;
    sh.shell_cfg.text_speed_level = st->text_speed_level;
    sh.shell_cfg.scale = (int)st->scale;
    sh.shell_cfg.volume = st->volume;
    sh.shell_cfg.fullscreen = -1;
    n = ogs_shell_cfg_format(&sh.shell_cfg, text, sizeof(text));
    if (n > 0)
        write_file(sh.cfg_path, (const uint8_t *)text, (size_t)n);
}

/* ---- 资源加载 ---- */
static void load_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        char path[PATH_MAX];
        blob pak;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (strcmp(e->d_name, "font.atlas") == 0) {
            /* 图集保持 read_file；已有图集先到先用，后面的不读。
               atlas_load 内部拷贝一份，原缓冲读完即释放不双份占内存。 */
            struct stat st;
            uint8_t *data;
            size_t size = 0;
            if (sh.atlas.data) continue;
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            data = read_file(path, &size);
            if (data) {
                ogs2_atlas_load(data, size, &sh.atlas);
                free(data);
            }
            continue;
        }
        if (sh.pak_count >= MAX_PAKS) continue;
        /* 先读头判 magic，非 pak 跳过；pak mmap 按需分页 */
        if (!load_pak(path, &pak)) continue;
        {
            ogs2_pak_kind kind = kind_for_name(e->d_name);
            if (ogs2_engine_add_pak(sh.eng, kind, pak.data, pak.size) !=
                OGS2_OK) { blob_release(&pak); continue; }
            if (kind == OGS2_PAK_CHS)
                sh.has_chs = 1;
        }
        sh.paks[sh.pak_count++] = pak;
    }
    closedir(d);
}

/* GsWin5 资源收集：本层（不进子目录防串包）文件名序收 DataPack5
   + font.atlas，调用方按资源根低->高逐层调用，attach_paks 再选
   脚本包。font.atlas 照旧先到先用、read_file。 */
static int name_cmp(const void *a, const void *b)
{ return strcmp((const char *)a, (const char *)b); }
static void collect_dir5(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char (*names)[256] = NULL;
    int count = 0, cap = 0, i;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (count >= cap) {
            char (*nn)[256];
            cap = cap ? cap * 2 : 64;
            nn = (char (*)[256])realloc(names, (size_t)cap * sizeof(*nn));
            if (!nn) break;
            names = nn;
        }
        snprintf(names[count], sizeof(names[count]), "%s", e->d_name);
        count++;
    }
    closedir(d);
    qsort(names, (size_t)count, sizeof(names[0]), name_cmp);
    for (i = 0; i < count; i++) {
        char path[PATH_MAX];
        struct stat st;
        blob pak;
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (strcasecmp(names[i], "font.atlas") == 0) {
            uint8_t *data;
            size_t size = 0;
            if (sh.atlas.data) continue;
            data = read_file(path, &size);
            if (data) {
                ogs2_atlas_load(data, size, &sh.atlas);
                free(data);
            }
            continue;
        }
        if (sh.pak_count >= MAX_PAKS) continue;
        if (!load_pak5(path, &pak)) continue; /* 只认 DataPack5 */
        sh.paks[sh.pak_count++] = pak;
    }
    free(names);
}

/* ---- launcher 文件系统适配 ---- */
typedef struct { char root[PATH_MAX]; } fs_root;
static void fs_join(fs_root *r, const char *rel, char *out, size_t cap)
{
    if (rel && rel[0]) snprintf(out, cap, "%s/%s", r->root, rel);
    else snprintf(out, cap, "%s", r->root);
}
static int fs_list(void *user, const char *rel, ogs_launcher_list_cb cb, void *cb_user)
{
    char path[PATH_MAX];
    DIR *d;
    struct dirent *e;
    fs_join((fs_root *)user, rel, path, sizeof(path));
    d = opendir(path);
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char child[PATH_MAX];
        struct stat st;
        int is_dir = 0;
        if (e->d_name[0] == '.') continue;
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (stat(child, &st) == 0) is_dir = S_ISDIR(st.st_mode);
        if (cb(cb_user, e->d_name, is_dir)) break;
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
static int fs_head(void *user, const char *rel, uint8_t *buf, size_t cap, size_t *out)
{
    char path[PATH_MAX];
    FILE *f;
    fs_join((fs_root *)user, rel, path, sizeof(path));
    f = fopen(path, "rb");
    if (!f) return 0;
    *out = fread(buf, 1, cap, f);
    fclose(f);
    return 1;
}
static void scan_root(const char *root)
{
    fs_root r;
    ogs_launcher_fs fs;
    snprintf(r.root, sizeof(r.root), "%s", root);
    fs.user = &r; fs.list_dir = fs_list; fs.read_file = fs_read; fs.read_head = fs_head;
    ogs_launcher_scan(sh.games, &fs, root, NULL);
}
static void scan_flat(const char *root)
{
    fs_root r;
    ogs_launcher_fs fs;
    ogs_version v;
    snprintf(r.root, sizeof(r.root), "%s", root);
    fs.user = &r; fs.list_dir = fs_list; fs.read_file = fs_read; fs.read_head = fs_head;
    v = ogs_launcher_probe_engine(&fs, "", NULL);
    if (v != OGS_VERSION_UNKNOWN)
        ogs_launcher_add_legacy(sh.games, root, v, NULL);
}

static int launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    int i;
    (void)user;
    /* 切回 GsWin2：上一 GsWin5 先写系统文件再拆后端（后端借 pak
       指针，必须在 munmap/free 各 pak 之前 teardown） */
    if (sh.gswin5_active) gswin5_flush_sys();
    teardown_be5();
    /* 先释放引擎（其 pak 视图指向映射区），再 munmap/free 各 pak */
    ogs2_engine_free(sh.eng);
    sh.eng = NULL;
    for (i = 0; i < sh.pak_count; i++) blob_release(&sh.paks[i]);
    sh.pak_count = 0;
    ogs2_atlas_free(&sh.atlas);
    memset(&sh.atlas, 0, sizeof(sh.atlas));
    sh.eng = ogs2_engine_new();
    if (!sh.eng) return 0;
    ogs2_engine_set_touch_mode(sh.eng, 1); /* backlog 单指下滑/点空白退出等 */
    sh.has_chs = 0;
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;
    if (entry->save_dir[0])
        snprintf(sh.save_dir, sizeof(sh.save_dir), "%s/%s",
                 sh.base_save_dir, entry->save_dir);
    else
        snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", sh.base_save_dir);
    ogs2_engine_set_save_cb(sh.eng, save_info_cb, save_load_cb, &sh);
    ogs2_engine_set_save_write_cb(sh.eng, save_write_cb);
    ogs2_engine_set_system_write_cb(sh.eng, system_write_cb);
    ogs2_engine_set_msrf_cb(sh.eng, msrf_load_cb, msrf_write_cb, &sh);
    for (i = 0; i < entry->root_count; i++) load_dir(entry->roots[i]);
    if (sh.atlas.data) ogs2_engine_set_atlas(sh.eng, &sh.atlas);
    system_load();
    if (sh.sys_encoding >= 0) /* 系统语言推断作默认 */
        ogs2_engine_settings(sh.eng)->encoding =
            (ogs2_text_encoding)sh.sys_encoding;
    if (entry->has_encoding)
        ogs2_engine_settings(sh.eng)->encoding = entry->encoding;
    /* 壳设置读回（cfg 优先于 System.sav）：编码手动记录 >
       chs.pak 自动 CP936 > ini > 默认 CP932，与桌面/iOS 一致；
       缩放/速度/音量取 cfg，缺键保留 System.sav/默认值 */
    if (sh.has_chs)
        ogs2_engine_settings(sh.eng)->encoding = OGS2_ENCODING_CP936;
    if (sh.encoding_manual)
        ogs2_engine_settings(sh.eng)->encoding =
            (ogs2_text_encoding)sh.shell_cfg.encoding;
    if (sh.shell_cfg.scale >= 0)
        ogs2_engine_settings(sh.eng)->scale =
            (ogs2_scale_mode)sh.shell_cfg.scale;
    if (sh.shell_cfg.text_speed_level >= 0) {
        ogs2_engine_settings(sh.eng)->text_speed_level =
            sh.shell_cfg.text_speed_level;
        ogs2_engine_settings(sh.eng)->text_speed =
            sh.shell_cfg.text_speed_level * 20;
    }
    if (sh.shell_cfg.volume >= 0)
        ogs2_engine_settings(sh.eng)->volume = sh.shell_cfg.volume;
    if (entry->entry_script[0])
        sh.started = ogs2_engine_start_script(sh.eng, entry->entry_script) == OGS2_OK;
    else
        sh.started = ogs2_engine_start_script(sh.eng, "TITLE") == OGS2_OK ||
                     ogs2_engine_start(sh.eng) == OGS2_OK;
    ogs2_engine_apply_volume(sh.eng);
    if (!sh.started) {
        snprintf(sh.launcher_status, sizeof(sh.launcher_status),
                 "Failed to start %s: %s", entry->name,
                 ogs2_engine_status(sh.eng));
        return 0;
    }
    sh.launcher_active = 0;
    sh.launcher_status[0] = '\0';
    return 1;
}
/* GsWin5 启动：资源根低->高、本层文件名序收全部 DataPack5 +
   font.atlas，核心 attach_paks 选含入口脚本的最高优先包作脚本包。
   ogs2_engine 只作壳层设置载体。失败回列表并说明，不冒充可玩。 */
static int launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    int i, n, script_idx = -1;
    const uint8_t *datas[MAX_PAKS];
    size_t sizes[MAX_PAKS];
    const char *entry_script = entry->entry_script[0]
        ? entry->entry_script : "SysEntry";
    ogs2_err err;
    (void)user;
    /* 切游戏前上一 GsWin5 写系统文件；后端借 pak 指针，先拆后端
       再释放引擎/pak 映射 */
    if (sh.gswin5_active) gswin5_flush_sys();
    teardown_be5();
    ogs2_engine_free(sh.eng);
    sh.eng = NULL;
    for (i = 0; i < sh.pak_count; i++) blob_release(&sh.paks[i]);
    sh.pak_count = 0;
    ogs2_atlas_free(&sh.atlas);
    memset(&sh.atlas, 0, sizeof(sh.atlas));
    sh.eng = ogs2_engine_new();
    if (!sh.eng) {
        sh.started = 0;
        snprintf(sh.launcher_status, sizeof(sh.launcher_status),
                 "Failed to start %s: out of memory", entry->name);
        return 0;
    }
    ogs2_engine_set_touch_mode(sh.eng, 1);
    sh.has_chs = 0;
    sh.started = 0;
    ogs2_engine_settings(sh.eng)->scale = OGS2_SCALE_FIT;
    if (entry->save_dir[0])
        snprintf(sh.save_dir, sizeof(sh.save_dir), "%s/%s",
                 sh.base_save_dir, entry->save_dir);
    else
        snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", sh.base_save_dir);
    for (i = 0; i < entry->root_count; i++) collect_dir5(entry->roots[i]);
    sh.be5 = ogs_backend_new(&ogs_gswin5_ops);
    if (!sh.be5) {
        snprintf(sh.launcher_status, sizeof(sh.launcher_status),
                 "Failed to start %s: GsWin5 backend creation failed",
                 entry->name);
        return 0;
    }
    n = sh.pak_count;
    for (i = 0; i < n; i++) {
        datas[i] = sh.paks[i].data;
        sizes[i] = sh.paks[i].size;
    }
    err = ogs5_backend_attach_paks(sh.be5->impl, datas, sizes, n,
                                   entry_script, &script_idx);
    if (err != OGS2_OK) {
        teardown_be5();
        snprintf(sh.launcher_status, sizeof(sh.launcher_status),
                 "Failed to start %s: no DataPack5 contains entry "
                 "script %s (%d DataPack5 pak(s) found)",
                 entry->name, entry_script, n);
        return 0;
    }
    sh.gswin5_active = 1;
    sh.started = 1;
    /* 壳设置读回（cfg 六项照旧）：手动编码 > ini > 默认 CP936；
       缩放/速度/音量取 cfg，缺键保留默认值（无 System.sav 层） */
    ogs2_engine_settings(sh.eng)->encoding = sh.encoding_manual
        ? (ogs2_text_encoding)sh.shell_cfg.encoding
        : entry->has_encoding ? entry->encoding : OGS2_ENCODING_CP936;
    if (sh.shell_cfg.scale >= 0)
        ogs2_engine_settings(sh.eng)->scale =
            (ogs2_scale_mode)sh.shell_cfg.scale;
    if (sh.shell_cfg.text_speed_level >= 0) {
        ogs2_engine_settings(sh.eng)->text_speed_level =
            sh.shell_cfg.text_speed_level;
        ogs2_engine_settings(sh.eng)->text_speed =
            sh.shell_cfg.text_speed_level * 20;
    }
    if (sh.shell_cfg.volume >= 0)
        ogs2_engine_settings(sh.eng)->volume = sh.shell_cfg.volume;
    if (sh.atlas.data)
        ogs5_backend_set_atlas(sh.be5->impl, &sh.atlas);
    ogs5_backend_set_encoding(sh.be5->impl,
        (int)ogs2_engine_settings(sh.eng)->encoding);
    ogs5_backend_set_volume(sh.be5->impl,
        ogs2_engine_settings(sh.eng)->volume);
    ogs5_backend_set_save_cb(sh.be5->impl, gswin5_save_cb, &sh);
    gswin5_load_sys(); /* 读回 SAVE/ 系统文件，失败忽略 */
    sh.launcher_active = 0;
    sh.launcher_status[0] = '\0';
    return 1;
}
static int launch_entry(const ogs_launcher_entry *entry)
{
    ogs_launcher_launch_cb cb;
    cb.user = &sh; cb.start_gswin2 = launch_gswin2; cb.start_gswin5 = launch_gswin5;
    if (ogs_launcher_launch(entry, &cb) == 1) return 1;
    if (entry->engine != OGS_VERSION_GSWIN2 && entry->engine != OGS_VERSION_GSWIN5)
        snprintf(sh.launcher_status, sizeof(sh.launcher_status),
                 "%s: unknown engine (no pak header detected)", entry->name);
    return 0;
}
static void load_covers(void)
{
    int i, r;
    for (i = 0; i < OGS_LAUNCHER_MAX_GAMES; i++) {
        ogs2_image_free(&sh.covers[i]);
        memset(&sh.covers[i], 0, sizeof(sh.covers[i]));
    }
    for (i = 0; i < sh.games->count; i++) {
        const ogs_launcher_entry *e = &sh.games->entries[i];
        if (!e->cover[0]) continue;
        for (r = e->root_count - 1; r >= 0; r--) {
            char path[PATH_MAX];
            uint8_t *data;
            size_t size = 0;
            snprintf(path, sizeof(path), "%s/%s", e->roots[r], e->cover);
            data = read_file(path, &size);
            if (!data) continue;
            if (ogs_launcher_cover_decode(data, size, &sh.covers[i])) {
                free(data); break;
            }
            free(data);
        }
    }
}
static const ogs2_image *cover_for(void *user, const ogs_launcher_entry *entry,
                                   int list_index)
{
    (void)user; (void)entry;
    if (list_index < 0 || list_index >= OGS_LAUNCHER_MAX_GAMES ||
        !sh.covers[list_index].px) return NULL;
    return &sh.covers[list_index];
}

static void rescan_and_maybe_launch(void)
{
    int i;
    if (!sh.games) sh.games = (ogs_launcher_list *)calloc(1, sizeof(*sh.games));
    ogs_launcher_list_init(sh.games);
    sh.launcher_status[0] = '\0';
    for (i = 0; i < sh.root_count; i++) scan_root(sh.roots[i]);
    for (i = 0; i < sh.flat_count; i++) scan_flat(sh.flat_roots[i]);
    ogs_launcher_finalize(sh.games);
    load_covers();
    ogs_launcher_ui_init(&sh.ui, sh.games, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
    sh.started = 0;
    sh.launcher_active = 0;
    if (ogs_launcher_visible_count(sh.games) == 1) {
        for (i = 0; i < sh.games->count; i++)
            if (!sh.games->entries[i].hidden)
                launch_entry(&sh.games->entries[i]);
        if (!sh.started) sh.launcher_active = 1;
    } else if (ogs_launcher_visible_count(sh.games) > 1) {
        sh.launcher_active = 1;
    }
}

/* ---- JNI ---- */
#define JNI_FN(name) Java_com_icey9527_opengswin_MainActivity_##name

JNIEXPORT void JNICALL JNI_FN(nativeInit)(JNIEnv *env, jobject thiz,
                                           jobjectArray roots,
                                           jobjectArray flats,
                                           jstring save_base,
                                           jstring cfg_path,
                                           jstring sys_lang)
{
    int i, n;
    const char *s;
    (void)thiz;
    if (!sh_init) {
        memset(&sh, 0, sizeof(sh));
        pthread_mutex_init(&sh.lock, NULL);
        sh_init = 1;
    }
    pthread_mutex_lock(&sh.lock);
    sh.root_count = 0;
    n = (*env)->GetArrayLength(env, roots);
    for (i = 0; i < n && sh.root_count < MAX_ROOTS; i++) {
        jstring js = (jstring)(*env)->GetObjectArrayElement(env, roots, i);
        s = (*env)->GetStringUTFChars(env, js, NULL);
        snprintf(sh.roots[sh.root_count], PATH_MAX, "%s", s);
        (*env)->ReleaseStringUTFChars(env, js, s);
        mkdirs(sh.roots[sh.root_count]);
        sh.root_count++;
    }
    sh.flat_count = 0;
    n = (*env)->GetArrayLength(env, flats);
    for (i = 0; i < n && sh.flat_count < MAX_ROOTS; i++) {
        jstring js = (jstring)(*env)->GetObjectArrayElement(env, flats, i);
        s = (*env)->GetStringUTFChars(env, js, NULL);
        snprintf(sh.flat_roots[sh.flat_count], PATH_MAX, "%s", s);
        (*env)->ReleaseStringUTFChars(env, js, s);
        sh.flat_count++;
    }
    s = (*env)->GetStringUTFChars(env, save_base, NULL);
    snprintf(sh.base_save_dir, sizeof(sh.base_save_dir), "%s", s);
    snprintf(sh.save_dir, sizeof(sh.save_dir), "%s", s);
    (*env)->ReleaseStringUTFChars(env, save_base, s);
    s = (*env)->GetStringUTFChars(env, cfg_path, NULL);
    snprintf(sh.cfg_path, sizeof(sh.cfg_path), "%s", s ? s : "");
    if (s) (*env)->ReleaseStringUTFChars(env, cfg_path, s);
    s = sys_lang ? (*env)->GetStringUTFChars(env, sys_lang, NULL) : NULL;
    sh.sys_encoding = ogs_encoding_from_locale(s);
    if (s) (*env)->ReleaseStringUTFChars(env, sys_lang, s);
    shell_cfg_load();
    mkdirs(sh.base_save_dir);
    if (!sh.eng) {
        sh.eng = ogs2_engine_new();
        ogs2_engine_set_touch_mode(sh.eng, 1);
    }
    rescan_and_maybe_launch();
    pthread_mutex_unlock(&sh.lock);
}

JNIEXPORT void JNICALL JNI_FN(nativeRescan)(JNIEnv *env, jobject thiz)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.started) system_save();
    rescan_and_maybe_launch();
    pthread_mutex_unlock(&sh.lock);
}

JNIEXPORT void JNICALL JNI_FN(nativeUpdate)(JNIEnv *env, jobject thiz, jint dt)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.started && !sh.launcher_active) {
        uint32_t d = dt < 0 ? 0 : dt > 100 ? 100 : (uint32_t)dt;
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->update(sh.be5->impl, d);
        else if (sh.eng)
            ogs2_engine_update(sh.eng, d);
    }
    pthread_mutex_unlock(&sh.lock);
}

/* 返回帧代次；pixels 为 800x600 short[]，launcher/游戏帧统一拷贝。 */
JNIEXPORT jint JNICALL JNI_FN(nativeFrame)(JNIEnv *env, jobject thiz,
                                           jshortArray pixels)
{
    jshort *dst;
    jint gen = 0;
    (void)thiz;
    pthread_mutex_lock(&sh.lock);
    dst = (*env)->GetShortArrayElements(env, pixels, NULL);
    if (dst) {
        if (sh.launcher_active || !sh.started) {
            if (!sh.launcher_fb.px)
                ogs2_fb_init(&sh.launcher_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H);
            if (sh.launcher_fb.px) {
                ogs_launcher_ui_draw(&sh.ui, &sh.launcher_fb, &sh.atlas,
                                     sh.atlas.data != NULL, cover_for, &sh);
                memcpy(dst, sh.launcher_fb.px,
                       OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            }
            gen = -1; /* 列表每帧重绘（选中态变化） */
        } else if (sh.gswin5_active && sh.be5) {
            const ogs2_fb *fb = sh.be5->ops->frame(sh.be5->impl);
            if (fb && fb->px)
                memcpy(dst, fb->px, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            gen = (jint)sh.be5->ops->frame_gen(sh.be5->impl);
        } else if (sh.eng) {
            const ogs2_fb *fb = ogs2_engine_frame(sh.eng);
            if (fb && fb->px)
                memcpy(dst, fb->px, OGS2_LOGICAL_W * OGS2_LOGICAL_H * 2);
            gen = (jint)ogs2_engine_frame_gen(sh.eng);
        }
        (*env)->ReleaseShortArrayElements(env, pixels, dst, 0);
    }
    pthread_mutex_unlock(&sh.lock);
    return gen;
}

JNIEXPORT void JNICALL JNI_FN(nativeTap)(JNIEnv *env, jobject thiz, jint x, jint y)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.launcher_active) {
        int idx = ogs_launcher_ui_tap(&sh.ui, x, y);
        if (idx >= 0) launch_entry(&sh.games->entries[idx]);
    } else if (sh.started) {
        sh.flash_status[0] = '\0';
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->tap(sh.be5->impl, x, y);
        else if (sh.eng)
            ogs2_engine_tap(sh.eng, x, y);
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT jint JNICALL JNI_FN(nativeTopMenu)(JNIEnv *env, jobject thiz,
                                              jint show)
{
    jint r = 0;
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    /* 顶部下拉菜单 GsWin2 专属；GsWin5 恒 0，Java 下滑落到
       wheel +1 推进、≡ 折叠按钮照常显示 */
    if (!sh.launcher_active && !sh.gswin5_active && sh.eng && sh.started)
        r = show < 0 ? ogs2_engine_top_menu_active(sh.eng)
                     : ogs2_engine_top_menu_show(sh.eng, show);
    pthread_mutex_unlock(&sh.lock);
    return r;
}
JNIEXPORT void JNICALL JNI_FN(nativeCancel)(JNIEnv *env, jobject thiz, jint x, jint y)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (!sh.launcher_active && sh.started) {
        sh.flash_status[0] = '\0';
        /* 返回键/长按/双指=取消；GsWin5 backlog 中后端先退出回想 */
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->cancel(sh.be5->impl, x, y);
        else if (sh.eng)
            ogs2_engine_cancel(sh.eng, x, y);
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT void JNICALL JNI_FN(nativeWheel)(JNIEnv *env, jobject thiz,
                                           jint dir, jint x, jint y)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.launcher_active) ogs_launcher_ui_wheel(&sh.ui, dir);
    else if (sh.started) {
        sh.flash_status[0] = '\0';
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->wheel(sh.be5->impl, dir, x, y);
        else if (sh.eng)
            ogs2_engine_wheel(sh.eng, dir, x, y);
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT void JNICALL JNI_FN(nativeHover)(JNIEnv *env, jobject thiz, jint x, jint y)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (!sh.launcher_active && sh.started) {
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->hover(sh.be5->impl, x, y);
        else if (sh.eng)
            ogs2_engine_hover(sh.eng, x, y);
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT void JNICALL JNI_FN(nativePress)(JNIEnv *env, jobject thiz, jint x, jint y)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (!sh.launcher_active && sh.started) {
        if (sh.gswin5_active && sh.be5)
            sh.be5->ops->press(sh.be5->impl, x, y);
        else if (sh.eng)
            ogs2_engine_press(sh.eng, x, y);
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT void JNICALL JNI_FN(nativeRelease)(JNIEnv *env, jobject thiz)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (!sh.gswin5_active && sh.eng) ogs2_engine_release(sh.eng);
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT jint JNICALL JNI_FN(nativeCommand)(JNIEnv *env, jobject thiz, jint cmd)
{
    jint r = 0;
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.started && !sh.launcher_active) {
        if (sh.gswin5_active && sh.be5) {
            /* 1存2读3设置4回标题5回想6隐藏8自动9快进10鉴赏
               11退出13快存14快读；返回 0 如实提示不推进 */
            r = sh.be5->ops->command(sh.be5->impl, cmd);
            if (!r)
                snprintf(sh.flash_status, sizeof(sh.flash_status),
                         "GsWin5: command %d unavailable now", cmd);
            else
                sh.flash_status[0] = '\0';
            if (cmd == 11 || cmd == 15) gswin5_flush_sys();
        } else if (sh.eng) {
            r = ogs2_engine_command(sh.eng, cmd);
            if (cmd == 15) system_save();
        }
    }
    pthread_mutex_unlock(&sh.lock);
    return r;
}
JNIEXPORT void JNICALL JNI_FN(nativePause)(JNIEnv *env, jobject thiz)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.eng && sh.started) { system_save(); shell_cfg_save(); }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT jint JNICALL JNI_FN(nativeState)(JNIEnv *env, jobject thiz)
{
    jint r;
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    /* bit0 started bit1 launcher bit2 done/exit bit3 integer-scale
       bit4 拖动中（抬手抑制下滑/点按）bit5 backlog 中 */
    if (sh.gswin5_active && sh.be5) {
        ogs5_backend_state st;
        ogs5_backend_get_state(sh.be5->impl, &st);
        r = (sh.started ? 1 : 0) | (sh.launcher_active ? 2 : 0) |
            (sh.be5->ops->done(sh.be5->impl) ? 4 : 0) |
            ((sh.eng && ogs2_engine_settings(sh.eng)->scale ==
                            OGS2_SCALE_INTEGER) ? 8 : 0) |
            (st.backlog_active ? 32 : 0);
        pthread_mutex_unlock(&sh.lock);
        return r;
    }
    r = (sh.started ? 1 : 0) | (sh.launcher_active ? 2 : 0) |
        ((sh.eng && (ogs2_engine_done(sh.eng) ||
                     ogs2_engine_exit_requested(sh.eng))) ? 4 : 0) |
        ((sh.eng && ogs2_engine_settings(sh.eng)->scale ==
                        OGS2_SCALE_INTEGER) ? 8 : 0) |
        ((sh.eng && ogs2_engine_dragging(sh.eng)) ? 16 : 0) |
        ((sh.eng && ogs2_engine_backlog_active(sh.eng)) ? 32 : 0);
    pthread_mutex_unlock(&sh.lock);
    return r;
}
JNIEXPORT void JNICALL JNI_FN(nativeAudio)(JNIEnv *env, jobject thiz,
                                           jshortArray buf)
{
    jshort *dst;
    jsize n;
    (void)thiz;
    dst = (*env)->GetShortArrayElements(env, buf, NULL);
    n = (*env)->GetArrayLength(env, buf);
    if (!dst) return;
    pthread_mutex_lock(&sh.lock);
    if (sh.gswin5_active && sh.be5 && sh.started)
        ogs5_backend_audio_render(sh.be5->impl, (int16_t *)dst,
                                  (size_t)n / 2);
    else if (sh.eng && sh.started && !sh.gswin5_active)
        ogs2_audio_render(ogs2_engine_audio(sh.eng), (int16_t *)dst,
                          (size_t)n / 2);
    else
        memset(dst, 0, (size_t)n * 2);
    pthread_mutex_unlock(&sh.lock);
    (*env)->ReleaseShortArrayElements(env, buf, dst, 0);
}

/* 折叠菜单系统命令分发：GsWin5 走 be5->ops->command，返回 0
   如实提示（flash 叠加），不冒充成功、不推进游戏 */
static void menu_command(int cmd)
{
    if (sh.gswin5_active && sh.be5) {
        if (!sh.be5->ops->command(sh.be5->impl, cmd))
            snprintf(sh.flash_status, sizeof(sh.flash_status),
                     "GsWin5: command %d unavailable now", cmd);
        else
            sh.flash_status[0] = '\0';
    } else if (sh.eng) {
        ogs2_engine_command(sh.eng, cmd);
    }
}

/* 菜单动作：0编码 1速度 2缩放 3音量+ 4自动 5跳过 6存档画面
   7读档画面 8原版设置 9回想 10隐藏窗口 11回标题 12鉴赏
   13游戏列表 15鉴赏长按强制全解锁 */
JNIEXPORT void JNICALL JNI_FN(nativeMenu)(JNIEnv *env, jobject thiz, jint act)
{
    (void)env; (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (act == 13) {
        if (sh.started) system_save();
        rescan_and_maybe_launch();
        if (ogs_launcher_visible_count(sh.games) > 0)
            sh.launcher_active = 1;
        pthread_mutex_unlock(&sh.lock);
        return;
    }
    if (!sh.eng || !sh.started) { pthread_mutex_unlock(&sh.lock); return; }
    {
        ogs2_settings *st = ogs2_engine_settings(sh.eng);
        switch (act) {
        case 0:
            st->encoding = (ogs2_text_encoding)((st->encoding + 1) % 3);
            sh.encoding_manual = 1;
            if (sh.gswin5_active && sh.be5)
                ogs5_backend_set_encoding(sh.be5->impl, (int)st->encoding);
            break;
        case 1:
            st->text_speed_level = (st->text_speed_level + 1) % 4;
            st->text_speed = st->text_speed_level * 20;
            break;
        case 2: st->scale = st->scale == OGS2_SCALE_FIT
                                 ? OGS2_SCALE_INTEGER : OGS2_SCALE_FIT; break;
        case 3:
            st->volume += 10;
            if (st->volume > 100) st->volume = 0;
            if (sh.gswin5_active && sh.be5)
                ogs5_backend_set_volume(sh.be5->impl, st->volume);
            else
                ogs2_engine_apply_volume(sh.eng);
            break;
        case 4: /* 自动：GsWin5 command 8 */
            if (sh.gswin5_active) menu_command(8);
            else ogs2_engine_toggle_auto(sh.eng);
            break;
        case 5: /* 快进：GsWin5 command 9 */
            if (sh.gswin5_active) menu_command(9);
            else ogs2_engine_toggle_skip(sh.eng);
            break;
        case 6: menu_command(1); break;  /* 存档画面 */
        case 7: menu_command(2); break;  /* 读档画面 */
        case 8: menu_command(3); break;  /* 原版设置 */
        case 9: menu_command(5); break;  /* 回想 */
        case 10: menu_command(6); break; /* 隐藏窗口 */
        case 11: menu_command(4); break; /* 回标题 */
        case 12: menu_command(10); break; /* 鉴赏 */
        case 15: menu_command(16); break; /* 长按强制全解锁 */
        default: break;
        }
        /* 六项进 opengswin.cfg，速度/音量另镜像 System.sav
           （config 260/268）：改完立即落盘，杀进程重启不丢。
           旧实现编码/缩放不存、重启回默认。 */
        if (act >= 0 && act <= 3) shell_cfg_save();
        if (act == 1 || act == 3) system_save();
    }
    pthread_mutex_unlock(&sh.lock);
}
JNIEXPORT jstring JNICALL JNI_FN(nativeMenuState)(JNIEnv *env, jobject thiz)
{
    char buf[256];
    (void)thiz;
    pthread_mutex_lock(&sh.lock);
    if (sh.eng) {
        ogs2_settings *st = ogs2_engine_settings(sh.eng);
        int auto_mode = ogs2_engine_auto_mode(sh.eng);
        int skip_mode = ogs2_engine_skip_mode(sh.eng);
        if (sh.gswin5_active && sh.be5) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh.be5->impl, &bst);
            auto_mode = bst.auto_mode;
            skip_mode = bst.skip_mode;
        }
        /* 速度显示毫秒/字同 iOS（档 0..3 = 0/20/40/60ms）；
           旧实现显示档位号，用户按 iOS 的 ms 数选会选错档。 */
        snprintf(buf, sizeof(buf), "%s|%d ms|%s|%d|%d|%d",
                 st->encoding == OGS2_ENCODING_CP936 ? "CP936" :
                 st->encoding == OGS2_ENCODING_UTF8 ? "UTF-8" : "CP932",
                 (int[]){0, 20, 40, 60}[st->text_speed_level < 0 ? 0 :
                     st->text_speed_level > 3 ? 3 : st->text_speed_level],
                 st->scale == OGS2_SCALE_FIT ? "Fit" : "Integer",
                 st->volume, auto_mode, skip_mode);
    } else snprintf(buf, sizeof(buf), "CP932|40 ms|Fit|100|0|0");
    pthread_mutex_unlock(&sh.lock);
    return (*env)->NewStringUTF(env, buf);
}

/* 文字叠加协议（每行一条，\t 分隔）：
   kind \t x \t y \t w \t align(0左1中) \t alpha0..256 \t dim千分比
   \t colorARGB十六进制 \t shown \t pageStart \t enc \t rawHex
   kind: msg/msg2/name/choice/backlog/desc/card/status
   raw 为引擎原始字节，Java 按 enc 解码（CP932/CP936/UTF-8）。 */
static void append_hex(char **p, char *end, const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < len && *p + 2 < end; i++) {
        *(*p)++ = hex[data[i] >> 4];
        *(*p)++ = hex[data[i] & 15];
    }
    **p = '\0';
}
static void append_item(char **p, char *end, const char *kind, int x, int y,
                        int w, int align, int alpha, int dim,
                        uint32_t color, size_t shown, size_t page,
                        int enc, const uint8_t *raw, size_t len)
{
    int n = snprintf(*p, (size_t)(end - *p),
                     "%s\t%d\t%d\t%d\t%d\t%d\t%d\t%08x\t%lu\t%lu\t%d\t",
                     kind, x, y, w, align, alpha, dim, color,
                     (unsigned long)shown, (unsigned long)page, enc);
    if (n < 0) return;
    *p += n;
    if (*p >= end) { *p = end - 1; **p = '\0'; return; }
    append_hex(p, end, raw, len);
    if (*p + 1 < end) { *(*p)++ = '\n'; **p = '\0'; }
}

JNIEXPORT jstring JNICALL JNI_FN(nativeOverlay)(JNIEnv *env, jobject thiz)
{
    static char buf[65536];
    char *p = buf, *end = buf + sizeof(buf) - 1;
    (void)thiz;
    buf[0] = '\0';
    pthread_mutex_lock(&sh.lock);
    if (sh.launcher_active || !sh.started) {
        int i;
        if (!sh.atlas.data) {
            for (i = 0; i < sh.ui.count; i++) {
                int x, y, w, h;
                const ogs_launcher_entry *e;
                char line[512];
                if (!ogs_launcher_ui_card_rect(&sh.ui, i, &x, &y, &w, &h))
                    continue;
                e = &sh.games->entries[sh.ui.visible[i]];
                snprintf(line, sizeof(line), "%s\n%s", e->name,
                         e->engine == OGS_VERSION_GSWIN5 ? "GsWin5" :
                         e->engine == OGS_VERSION_GSWIN2 ? "GsWin2" : "?");
                append_item(&p, end, "card", x + 8, y + h - 48, w - 16,
                            0, 256, 1000, 0xffffffffu, 0, 0,
                            OGS2_ENCODING_UTF8,
                            (const uint8_t *)line, strlen(line));
            }
        }
        if (sh.launcher_status[0])
            append_item(&p, end, "status", 24, OGS2_LOGICAL_H - 24, 752,
                        0, 256, 1000, 0xffffa050u, 0, 0,
                        OGS2_ENCODING_UTF8,
                        (const uint8_t *)sh.launcher_status,
                        strlen(sh.launcher_status));
        else if (ogs_launcher_visible_count(sh.games) == 0) {
            const char *hint =
                "No game data found.\n"
                "Copy pak files into Documents/OpenGsWin/game/\n"
                "(or Android/data/com.icey9527.opengswin/files/game/)\n"
                "then restart. chs.pak overrides originals.";
            append_item(&p, end, "status", 60, 220, 680, 0, 256, 1000,
                        0xffffffffu, 0, 0, OGS2_ENCODING_UTF8,
                        (const uint8_t *)hint, strlen(hint));
        }
        pthread_mutex_unlock(&sh.lock);
        return (*env)->NewStringUTF(env, buf);
    }
    if (sh.gswin5_active && sh.be5) {
        /* GsWin5 正文由后端帧内图集文字绘制，跳过依赖
           ogs2_engine_msg_* 的原生叠加；无图集时后端是占位方块，
           叠 MSG 原文（全文，同 iOS）；命令失败提示照常叠加 */
        if (!sh.atlas.data) {
            ogs5_backend_state bst;
            ogs5_backend_get_state(sh.be5->impl, &bst);
            {
                int enc = sh.eng
                    ? (int)ogs2_engine_settings(sh.eng)->encoding
                    : OGS2_ENCODING_CP936;
                if (bst.wait_kind == OGS5_WAIT_MSG && bst.msg_text[0]) {
                    size_t len = strlen(bst.msg_text);
                    append_item(&p, end, "msg", 52, 448, 696, 0, 256,
                                1000, 0xffffffffu, len, 0, enc,
                                (const uint8_t *)bst.msg_text, len);
                }
                /* 选择肢/回想叠字（此前安卓 GsWin5 选择肢无字）：
                   几何与后端底板一致，悬停白板文字深色。 */
                if (bst.wait_kind == OGS5_WAIT_SEL) {
                    int count = 0, bh = 36, y0, i;
                    char text[512];
                    while (ogs5_backend_sel_text(sh.be5->impl, count,
                                                 text, sizeof(text)))
                        count++;
                    y0 = (600 - count * (bh + 8)) / 2;
                    for (i = 0; i < count; i++) {
                        if (!ogs5_backend_sel_text(sh.be5->impl, i,
                                                   text, sizeof(text)))
                            continue;
                        append_item(&p, end, "choice", 128,
                                    y0 + i * (bh + 8) +
                                        (bh - OGS2_MSG_FONT_PX) / 2,
                                    543, 1, 256, 1000,
                                    i == bst.sel_hover
                                        ? 0xff202040u : 0xffffffffu,
                                    0, 0, enc,
                                    (const uint8_t *)text,
                                    strlen(text));
                    }
                }
                if (bst.backlog_active) {
                    int i;
                    char text[512];
                    for (i = 0; i < 5; i++) {
                        if (!ogs5_backend_backlog_entry(
                                sh.be5->impl, i, text, sizeof(text),
                                NULL, 0))
                            continue;
                        append_item(&p, end, "backlog", 52,
                                    56 + i * 102, 696, 0, 256, 1000,
                                    0xffffffffu, 0, 0, enc,
                                    (const uint8_t *)text,
                                    strlen(text));
                    }
                }
            }
        }
        if (sh.flash_status[0])
            append_item(&p, end, "status", 24, 24, 752, 0, 256, 1000,
                        0xffffa050u, 0, 0, OGS2_ENCODING_UTF8,
                        (const uint8_t *)sh.flash_status,
                        strlen(sh.flash_status));
        pthread_mutex_unlock(&sh.lock);
        return (*env)->NewStringUTF(env, buf);
    }
    if (sh.eng && !sh.atlas.data) {
        int enc = (int)ogs2_engine_settings(sh.eng)->encoding;
        int dim = ogs2_engine_confirm_active(sh.eng) ? 375
                  : ogs2_engine_backlog_active(sh.eng) ? 500 : 1000;
        if (ogs2_engine_msg_visible(sh.eng)) {
            size_t len, len2, name_len;
            const uint8_t *text = ogs2_engine_msg_text(sh.eng, &len);
            const uint8_t *text2 = ogs2_engine_msg_text2(sh.eng, &len2);
            const uint8_t *name = ogs2_engine_msg_name(sh.eng, &name_len);
            int tx = ogs2_engine_msg_text_x(sh.eng);
            if (name)
                append_item(&p, end, "name", tx, OGS2_MSG_TEXT_Y,
                            OGS2_MSG_COLS * OGS2_MSG_FONT_PX, 0, 256, dim,
                            ogs2_engine_msg_color(sh.eng), 0, 0, enc,
                            name, name_len);
            if (text)
                append_item(&p, end, "msg", tx,
                            name ? OGS2_MSG_TEXT_Y + OGS2_MSG_LINE_H
                                 : OGS2_MSG_TEXT_Y,
                            OGS2_MSG_COLS * OGS2_MSG_FONT_PX + 4, 0, 256,
                            dim, ogs2_engine_msg_color(sh.eng),
                            ogs2_engine_msg_shown1(sh.eng),
                            ogs2_engine_msg_page_start(sh.eng), enc,
                            text, len);
            if (text2)
                append_item(&p, end, "msg2", tx, 508,
                            OGS2_MSG_COLS * OGS2_MSG_FONT_PX + 4, 0, 256,
                            dim, ogs2_engine_msg_color2(sh.eng),
                            ogs2_engine_msg_shown2(sh.eng), 0, enc,
                            text2, len2);
        }
        {
            uint32_t i, count = ogs2_engine_choice_count(sh.eng);
            for (i = 0; i < count; i++) {
                int x, y, w, h;
                const uint8_t *text;
                size_t len;
                ogs2_engine_choice_rect(sh.eng, i, &x, &y, &w, &h);
                if (ogs2_engine_choice_text(sh.eng, i, &text, &len) != OGS2_OK)
                    continue;
                append_item(&p, end, "choice", x,
                            y + (h - OGS2_MSG_FONT_PX) / 2, w, 1,
                            ogs2_engine_choice_factor(sh.eng, i),
                            ogs2_engine_backlog_active(sh.eng) ? 500 : 1000,
                            0xff000000u | ogs2_engine_choice_color(sh.eng, i),
                            0, 0, enc, text, len);
            }
        }
        if (ogs2_engine_backlog_active(sh.eng)) {
            int i;
            for (i = 0; i < 3; i++) {
                const uint8_t *text;
                size_t len;
                int x, y, w, h;
                if (!ogs2_engine_backlog_entry(sh.eng, i, &text, &len))
                    continue;
                ogs2_engine_backlog_rect(sh.eng, i, &x, &y, &w, &h);
                append_item(&p, end, "backlog", x, y, w, 0, 256, 1000,
                            ogs2_engine_backlog_hover(sh.eng) == i
                                ? 0xffff6262u : 0xffffffffu,
                            0, 0, enc, text, len);
            }
        }
        {
            size_t desc_len = 0;
            const uint8_t *desc = ogs2_engine_menu_desc(sh.eng, &desc_len);
            if (desc) {
                int dx = 235, dy = 500;
                ogs2_engine_menu_desc_pos(sh.eng, &dx, &dy);
                append_item(&p, end, "desc", dx, dy, 410, 0, 256, 1000,
                            0xffffffffu, 0, 0, enc, desc, desc_len);
            }
        }
        if (ogs2_engine_done(sh.eng)) {
            const char *st = ogs2_engine_status(sh.eng);
            if (st && st[0])
                append_item(&p, end, "status", 60, 260, 680, 1, 256, 1000,
                            0xffffffffu, 0, 0, OGS2_ENCODING_UTF8,
                            (const uint8_t *)st, strlen(st));
        }
    }
    pthread_mutex_unlock(&sh.lock);
    return (*env)->NewStringUTF(env, buf);
}
