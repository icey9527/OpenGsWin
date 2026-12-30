#ifndef OGS_LAUNCHER_H
#define OGS_LAUNCHER_H

#include "ogs_backend.h"
#include "ogs2_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 启动界面（launcher）：game/ 下每个子文件夹是一个游戏，文件夹内
   game.ini 指定游戏名/封面/引擎/入口脚本/编码等，代码不硬编码
   具体游戏名与资源名。格式见 docs/launcher.md。

   纯 C99、无平台 API：目录枚举/读文件由壳层回调提供（Linux dirent、
   iOS NSFileManager、测试用内存文件系统），核心只做扫描、解析、
   列表 UI 逻辑与 RGB565 帧缓冲绘制，低配触屏设备可直接用。

   兼容旧平铺：game/ 根目录直接放 pak（无 game.ini）时按包头探测
   生成一项 legacy 条目；子文件夹无 ini 但含 pak 时同样探测生成。
   只有一个游戏时壳层应直接启动、不显示列表（旧行为零变化）。 */

#define OGS_LAUNCHER_MAX_GAMES 64
#define OGS_LAUNCHER_MAX_ROOTS 4

typedef struct ogs_launcher_entry {
    char id[96];           /* 子文件夹名；legacy 平铺为 "" */
    char name[160];        /* 显示名（UTF-8）；缺省为文件夹名 */
    char description[256]; /* 可选副标题（UTF-8） */
    char cover[160];       /* 封面相对路径（游戏文件夹内），可空 */
    char entry_script[64]; /* 入口脚本名；空=引擎默认入口 */
    char save_dir[96];     /* 存档子目录名；空=旧平铺存档位置 */
    int save_dir_explicit; /* ini 显式指定 save_dir */
    ogs_version engine;    /* GSWIN2 / GSWIN5 / UNKNOWN(探测失败) */
    int engine_auto;       /* ini 未指定或 engine=auto，由包头探测 */
    int has_encoding;
    ogs2_text_encoding encoding;
    int order;             /* 排序权重，小者靠前，缺省 0 */
    int hidden;            /* hidden=1 不进列表 UI */
    int legacy;            /* 旧平铺探测生成（无 ini） */
    int auto_detected;     /* 子文件夹无 ini、按包头探测生成 */
    int mixed_engine;      /* 同文件夹探到两种引擎包头（取首个） */
    /* 资源目录（壳层路径）：按加入顺序低优先->高优先，壳层依次
       加载 pak，后加入覆盖先加入（与旧 bundle->Documents 一致）。
       ini 游戏同 id 被更高优先根目录的同名文件夹整体替换；
       legacy 平铺多根目录累积（旧合并行为）。 */
    char roots[OGS_LAUNCHER_MAX_ROOTS][512];
    int root_count;
} ogs_launcher_entry;

/* 条目约 3KB，list 请堆分配（calloc），勿放栈上。 */
typedef struct ogs_launcher_list {
    ogs_launcher_entry entries[OGS_LAUNCHER_MAX_GAMES];
    int count;
    int error_count;       /* 解析失败被跳过的 ini 数 */
    char last_error[256];
} ogs_launcher_list;

/* 壳层文件系统回调。rel 为相对扫描根的路径（""=根，
   "子文件夹"、"子文件夹/game.ini"），分隔符 '/'。 */
typedef int (*ogs_launcher_list_cb)(void *user, const char *name, int is_dir);
typedef struct ogs_launcher_fs {
    void *user;
    /* 枚举 rel 目录；对每项调 cb（返回非 0 停止）。目录不存在返回 0。 */
    int (*list_dir)(void *user, const char *rel,
                    ogs_launcher_list_cb cb, void *cb_user);
    /* 读整文件：成功返回 1，*out 为 malloc 字节（调用方 free）。 */
    int (*read_file)(void *user, const char *rel,
                     uint8_t **out, size_t *out_size);
    /* 读文件头至多 cap 字节（包头探测用，避免整包读入）。 */
    int (*read_head)(void *user, const char *rel,
                     uint8_t *buf, size_t cap, size_t *out_size);
} ogs_launcher_fs;

void ogs_launcher_list_init(ogs_launcher_list *list);

/* 解析一份 game.ini 字节到 entry（调用方先填 id/roots 等缺省值，
   本函数只覆盖 ini 里出现的键）。成功 1；失败 0 并填 err。
   未知键忽略（向前兼容）；engine/encoding 取值非法、cover/save_dir
   路径穿越（.. / 绝对路径）视为失败。 */
int ogs_launcher_parse_ini(const uint8_t *data, size_t size,
                           ogs_launcher_entry *entry,
                           char *err, size_t err_cap);

/* 探测 rel_dir 内文件的包头判定引擎（GswSys PACK 2.0 /
   OGS2 PACK 1.0 -> GsWin2，DataPack5 -> GsWin5）。
   无匹配返回 OGS_VERSION_UNKNOWN；探到两种时 *mixed 置 1。 */
ogs_version ogs_launcher_probe_engine(const ogs_launcher_fs *fs,
                                      const char *rel_dir, int *mixed);

/* 扫描一个 game 根目录并合并进 list（可多次调用，顺序低->高优先）：
   - 根有 game.ini：根即一个游戏（单游戏 bundle 形态），不再扫子目录；
   - 子文件夹有 game.ini：一个游戏；
   - 子文件夹无 ini 但含可探测 pak：自动生成一项；
   - 根平铺 pak：legacy 一项，多根累积 roots。
   root_path 为壳层真实路径前缀（存入 entry.roots），fs 的 rel
   相对此根。legacy_name 为平铺项显示名（NULL 用根目录名）。
   返回本次新增/替换条目数，参数错误返回 -1。 */
int ogs_launcher_scan(ogs_launcher_list *list, const ogs_launcher_fs *fs,
                      const char *root_path, const char *legacy_name);

/* 手工加一项 legacy 平铺（壳层特殊根目录用，如 iOS Documents 根
   直接放 pak）。同 legacy 已存在时累积 root。返回条目下标或 -1。 */
int ogs_launcher_add_legacy(ogs_launcher_list *list, const char *root_path,
                            ogs_version engine, const char *name);

/* 扫描全部根后调用一次：排序（order -> name -> id）；若恰有一个
   非 legacy 游戏且另有 legacy 项，把 legacy 的 roots 并入该游戏
   （单游戏 bundle + 数据目录平铺覆盖的旧合并行为）；若总共只有
   一个游戏且 save_dir 非显式指定，清 save_dir 用旧存档位置。 */
void ogs_launcher_finalize(ogs_launcher_list *list);

const ogs_launcher_entry *ogs_launcher_find(const ogs_launcher_list *list,
                                            const char *id);
/* 可见（非 hidden）条目数。 */
int ogs_launcher_visible_count(const ogs_launcher_list *list);

/* 选中后按引擎启动：核心只分发，壳层实现各引擎的资源加载与启动
   （GsWin2 走现有 ogs2_engine 全功能路径；GsWin5 未实现时壳层
   返回 0 并提示、留在列表）。返回回调结果；引擎未知/无回调 -1。 */
typedef struct ogs_launcher_launch_cb {
    void *user;
    int (*start_gswin2)(void *user, const ogs_launcher_entry *entry);
    int (*start_gswin5)(void *user, const ogs_launcher_entry *entry);
} ogs_launcher_launch_cb;
int ogs_launcher_launch(const ogs_launcher_entry *entry,
                        const ogs_launcher_launch_cb *cb);
/* 条目引擎对应的通用后端 ops（未知返回 NULL）。 */
const ogs_backend_ops *ogs_launcher_backend_ops(
    const ogs_launcher_entry *entry);

/* 封面解码：24/32bpp 未压缩 BMP，或 GsWin GRP 图。成功 1，
   img 用 ogs2_image_free 释放。尺寸上限 1024x1024 防坏文件。 */
int ogs_launcher_cover_decode(const uint8_t *data, size_t size,
                              ogs2_image *img);

/* ---- 列表 UI 逻辑（触屏优先：点卡片选中启动，方向键/滚轮亦可） ---- */
typedef struct ogs_launcher_ui {
    const ogs_launcher_list *list;
    int visible[OGS_LAUNCHER_MAX_GAMES]; /* 可见条目在 list 中的下标 */
    int count;
    int selected;   /* visible 下标 */
    int scroll_row; /* 首行 */
    int width, height;
    int cols, rows_visible;
    int card_w, card_h, gap, margin, header_h;
} ogs_launcher_ui;

void ogs_launcher_ui_init(ogs_launcher_ui *ui,
                          const ogs_launcher_list *list,
                          int width, int height);
void ogs_launcher_ui_move(ogs_launcher_ui *ui, int dx, int dy);
void ogs_launcher_ui_wheel(ogs_launcher_ui *ui, int dir); /* dir>0 下滚 */
/* 点按命中：返回 list 下标并选中；未命中返回 -1。 */
int ogs_launcher_ui_tap(ogs_launcher_ui *ui, int x, int y);
const ogs_launcher_entry *ogs_launcher_ui_selected(
    const ogs_launcher_ui *ui);
/* visible 下标卡片的屏幕矩形；在屏返回 1（壳层叠原生文字用）。 */
int ogs_launcher_ui_card_rect(const ogs_launcher_ui *ui, int visible_index,
                              int *x, int *y, int *w, int *h);

/* 封面提供回调：返回已解码封面或 NULL（画占位色块）。 */
typedef const ogs2_image *(*ogs_launcher_cover_cb)(
    void *user, const ogs_launcher_entry *entry, int list_index);

/* 画列表到 RGB565 帧缓冲（尺寸须与 ui_init 一致）。
   atlas 可为 NULL 或 draw_text=0：此时不画文字，壳层按
   ogs_launcher_ui_card_rect 叠原生文字（iOS UILabel / Linux ASCII）。 */
void ogs_launcher_ui_draw(const ogs_launcher_ui *ui, ogs2_fb *fb,
                          const ogs2_atlas *atlas, int draw_text,
                          ogs_launcher_cover_cb cover_cb, void *cover_user);

#ifdef __cplusplus
}
#endif
#endif
