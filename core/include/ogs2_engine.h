#ifndef OGS2_ENGINE_H
#define OGS2_ENGINE_H

#include "ogs2_audio.h"
#include "ogs2_pak.h"
#include "ogs2_text.h"
#include "ogs2_vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OGS2_LOGICAL_W 800
#define OGS2_LOGICAL_H 600

/* 资源包类别：资源无扩展名，按所属 PAK 类别判定类型。 */
typedef enum ogs2_pak_kind {
    OGS2_PAK_SCR = 0,
    OGS2_PAK_GRP,
    OGS2_PAK_BGM,
    OGS2_PAK_SE,
    OGS2_PAK_VOICE,
    OGS2_PAK_CHS,   /* 覆盖包，查找优先于一切 */
    OGS2_PAK_OTHER
} ogs2_pak_kind;

typedef struct ogs2_engine ogs2_engine;

/* 散文件回调：包里找不到时按类别+名字（无扩展名）向壳层要散文件
   （如 Documents/game/BGM/<name>、VOICE/<name>、<name>.OGG）。
   成功返回 1 并给出字节（引擎复制，回调返回后可释放）。可为 NULL。 */
typedef int (*ogs2_engine_file_cb)(void *user, ogs2_pak_kind kind,
                                   const char *name,
                                   const uint8_t **data, size_t *size);

ogs2_engine *ogs2_engine_new(void);
void ogs2_engine_free(ogs2_engine *eng);
/* 加入一个资源包（data 由调用方持有，引擎存活期间保持有效）。
   同名条目查找顺序：CHS 包 > 后加入的同类包 > 先加入的同类包；
   壳层按 bundle 先、Documents 后加入即可实现数据目录优先。 */
ogs2_err ogs2_engine_add_pak(ogs2_engine *eng, ogs2_pak_kind kind,
                             const uint8_t *data, size_t size);
/* 文件后端加入资源包（低内存平台按条目读文件，不整包进内存）。 */
ogs2_err ogs2_engine_add_pak_file(ogs2_engine *eng, ogs2_pak_kind kind,
                                  ogs2_pak_read_at read_at, void *user,
                                  size_t size);
void ogs2_engine_set_file_cb(ogs2_engine *eng, ogs2_engine_file_cb cb,
                             void *user);
/* 混音器归引擎所有，平台层拉 PCM 输出；音量菜单改 settings.volume 后
   调 ogs2_engine_apply_volume 同步主音量。 */
ogs2_audio *ogs2_engine_audio(ogs2_engine *eng);
void ogs2_engine_apply_volume(ogs2_engine *eng);
/* 存读档（原版 data%02d.sav 格式；旧自定格式 OGS2ENG1/2/3 只读迁移）。
   buf 为 NULL 时只算大小。设置不在 data 档内（原版在 System.sav）。 */
ogs2_err ogs2_engine_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                          size_t *out_size);
ogs2_err ogs2_engine_load(ogs2_engine *eng, const uint8_t *buf, size_t size);
/* System.sav 原版格式：900B 头（config 800B）+ extra + G 段；
   旧 OGS2SYS1 只读迁移。读入的 config 未知字节/头尾/extra 保留回写。 */
ogs2_err ogs2_engine_system_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                                 size_t *out_size);
ogs2_err ogs2_engine_system_load(ogs2_engine *eng, const uint8_t *buf,
                                 size_t size);
/* TITLE_A 读档画面存档槽回调：slot 0..99（原版 5 页×20）。
   info 填存在/章节/日期（chapter<0 表示未知，不画章节条）；
   load 给出存档字节（回调返回后引擎不再引用，可释放）。 */
typedef struct ogs2_save_info {
    int exists;
    int chapter;
    int year, month, day, hour, minute;
} ogs2_save_info;
typedef int (*ogs2_engine_save_info_cb)(void *user, int slot,
                                        ogs2_save_info *info);
typedef int (*ogs2_engine_save_load_cb)(void *user, int slot,
                                        const uint8_t **data, size_t *size);
typedef int (*ogs2_engine_save_write_cb)(void *user, int slot,
                                         const uint8_t *data, size_t size);
void ogs2_engine_set_save_write_cb(ogs2_engine *eng,
                                   ogs2_engine_save_write_cb write_cb);
/* System.sav 即时写回调（窗口快存 btn6 成功后调用）；返回 1=写盘成功。 */
typedef int (*ogs2_engine_system_write_cb)(void *user, const uint8_t *data,
                                           size_t size);
void ogs2_engine_set_system_write_cb(ogs2_engine *eng,
                                     ogs2_engine_system_write_cb write_cb);
void ogs2_engine_set_save_cb(ogs2_engine *eng,
                             ogs2_engine_save_info_cb info_cb,
                             ogs2_engine_save_load_cb load_cb, void *user);
void ogs2_engine_set_atlas(ogs2_engine *eng, const ogs2_atlas *atlas);
ogs2_settings *ogs2_engine_settings(ogs2_engine *eng);
/* 启动脚本（原版入口 TITLE 优先，其后 MAINLOOP/START/首个 SCR 条目）。 */
ogs2_err ogs2_engine_start(ogs2_engine *eng);
/* 按名启动指定脚本（测试/调试用）。 */
ogs2_err ogs2_engine_start_script(ogs2_engine *eng, const char *name);
const char *ogs2_engine_script_name(const ogs2_engine *eng);
/* 主菜单（MENU_INIT/BTN/RUN）：RUN 时暂停等待选择，方向键+A 或点按按钮。
   选择后继续执行脚本（START 分支进 MAINLOOP）。 */
uint32_t ogs2_engine_menu_count(const ogs2_engine *eng);
void ogs2_engine_menu_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h);
/* 每帧调用：推进 VM 到等待点（MSG/选择肢/WAIT/结束），更新文字与淡入淡出。 */
void ogs2_engine_update(ogs2_engine *eng, uint32_t dt_ms);
/* 点按（逻辑坐标）：推进文字/剧情，或点选选择肢。 */
void ogs2_engine_tap(ogs2_engine *eng, int x, int y);
/* 右键/Esc 取消、滚轮（dir>0 下推进 dir<0 上回想）、折叠菜单命令。
   触屏映射：长按/双指点按=取消，上下滑=滚轮，折叠菜单按钮=command。 */
void ogs2_engine_cancel(ogs2_engine *eng, int x, int y);
void ogs2_engine_wheel(ogs2_engine *eng, int dir, int x, int y);
/* 返回 1=已执行，0=被原版谓词挡下（壳层此时不要关面板）。
   cmd 1存档 2读档 3设置 4回标题确认 5回想 6隐藏 7重播logo
   8自动 9快进 10CG鉴赏(主菜单通关后/游戏中道具ITEM) 11退出确认 12上一选择肢(Ctrl+R)
   13快存(S，槽103) 14快读(L，槽103)
   15首运行重置（壳层诊断：清 G70+G100 回 TITLE，logo+OP 重演，
   壳层随后须落盘 System.sav）16强制CG鉴赏全解锁（壳菜单长按后门：
   不受谓词挡、鉴赏内全解锁作弊，不改变量不写存档）。存/读/设置/确认可在系统
   画面间直接切换（原版顶部菜单），存档需 BTN_EN 允许。 */
int ogs2_engine_command(ogs2_engine *eng, int cmd);
int ogs2_engine_backlog_active(const ogs2_engine *eng);
/* 原版顶部菜单 SYSG006（FUN_0040d9d0/dc10）：800x28 五项
   SAVE/LOAD/CONFIG/QUIT/EXIT，TITLE 脚本不开。桌面鼠标移到
   逻辑 y<28 自动弹出、y>=28 隐藏（hover 内建）；触屏端由壳层
   顶部下拉调 top_menu_show(1)，点条外/上滑/取消隐藏；掌机/
   PS2 按键 top_menu_toggle + 方向键选、确认执行、取消隐藏。
   top_menu_show/toggle 返回 1=已显示/已切换，0=被挡（TITLE/
   转场/选择/书本/鉴赏/backlog 等）。点击后按下态 8 帧
   （160ms）再播 SSE003 执行，与原版一致。 */
int ogs2_engine_top_menu_show(ogs2_engine *eng, int show);
int ogs2_engine_top_menu_toggle(ogs2_engine *eng);
int ogs2_engine_top_menu_active(const ogs2_engine *eng);
int ogs2_engine_top_menu_hover(const ogs2_engine *eng);
/* 触屏模式（iOS/安卓壳开启，桌面鼠标保持原版语义）：backlog
   单指下滑到最新即退出、点空白退出、箭头/滚动条命中扩张、
   长按取消落在 chip/选择肢/窗口按钮上不误触发。呈现不变。 */
void ogs2_engine_set_touch_mode(ogs2_engine *eng, int on);
int ogs2_engine_touch_mode(const ogs2_engine *eng);
/* backlog 页偏移（0=最新）；拖动中（backlog 滚动条/TITLE_B
   滑杆）供壳层抬手时抑制下滑/点按结算。 */
int ogs2_engine_backlog_page(const ogs2_engine *eng);
int ogs2_engine_dragging(const ogs2_engine *eng);
/* backlog 当前页 3 条（index 0 上=最旧，2 下=最新；原版
   FUN_0040d1d0 条目数组 [prevprev,prev,current]）。文本已预处理
   展开 #B/#N/#D/#S/#M 并截断 384B。无条目返回 0。 */
int ogs2_engine_backlog_entry(const ogs2_engine *eng, int index,
                              const uint8_t **ptr, size_t *len);
int ogs2_engine_backlog_count(const ogs2_engine *eng);
/* 条目矩形（逻辑坐标，原版 FUN_0040d500/0d7d0：x=150/210 EV 分流、
   y=64+104i、w=528、h=104）；悬停条目 -1 无（仅有语音条目可悬停）。 */
void ogs2_engine_backlog_rect(const ogs2_engine *eng, int index,
                              int *x, int *y, int *w, int *h);
int ogs2_engine_backlog_hover(const ogs2_engine *eng);
/* 已读分表 MSRF.DAT（原版 FUN_00426f80/427180）：每脚本独立 bitset，
   脚本名大写截断 16B + 字符串总数切换，尺寸不符整表丢弃。
   文件：头 {u32 条目数, u32 8} + 条目 24B {char name[16], u32 长,
   u32 偏移} + bitset 拼接（偏移相对 bitset 区首）。
   壳层回调 load 给出已有文件字节（无文件返回 0），write 落盘；
   引擎在脚本切换时自动 write（原版切换先存旧表），壳层存 System
   时另调 flush。旧 System 尾部全局已读表不迁移。 */
typedef int (*ogs2_engine_msrf_load_cb)(void *user, const uint8_t **data,
                                        size_t *size);
typedef int (*ogs2_engine_msrf_write_cb)(void *user, const uint8_t *data,
                                         size_t size);
void ogs2_engine_set_msrf_cb(ogs2_engine *eng,
                             ogs2_engine_msrf_load_cb load_cb,
                             ogs2_engine_msrf_write_cb write_cb, void *user);
ogs2_err ogs2_engine_msrf_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                               size_t *out_size);
ogs2_err ogs2_engine_msrf_load(ogs2_engine *eng, const uint8_t *buf,
                               size_t size);
int ogs2_engine_msrf_flush(ogs2_engine *eng);
/* #N/#M 展开的名字（原版名字输入对话框 this+0x6a0/0x6b0，截断 16B）；
   未设置时展开为空。 */
void ogs2_engine_set_player_names(ogs2_engine *eng, const char *name_n,
                                  const char *name_m);
int ogs2_engine_window_hidden(const ogs2_engine *eng);
int ogs2_engine_msg_visible(const ogs2_engine *eng);
int ogs2_engine_auto_mode(const ogs2_engine *eng);
int ogs2_engine_skip_mode(const ogs2_engine *eng);
/* S 字符串变量只读访问（槽名镜像 S0..S5 等，脚本同源）。 */
ogs2_err ogs2_engine_get_str_var(const ogs2_engine *eng, int32_t index,
                                 const uint8_t **ptr, size_t *len);
/* 返回 1=已切换，0=被门控挡下。auto/skip 互斥。 */
int ogs2_engine_toggle_auto(ogs2_engine *eng);
int ogs2_engine_toggle_skip(ogs2_engine *eng);
void ogs2_engine_set_ctrl_skip(ogs2_engine *eng, int on);
/* 小键盘0锁存强制越过未读（原版 flags bit12）：再按或确认解除 */
void ogs2_engine_toggle_force_unread(ogs2_engine *eng);
int ogs2_engine_force_unread(const ogs2_engine *eng);
/* 合成当前帧到内部帧缓冲并返回（800x600 RGB565）。
   画面无变化时直接返回上一帧（零合成成本）。 */
const ogs2_fb *ogs2_engine_frame(ogs2_engine *eng);
/* 帧代次：每次真正合成 +1。壳层与上次相同则跳过复制与贴屏。 */
uint32_t ogs2_engine_frame_gen(const ogs2_engine *eng);
/* 状态供壳层叠加原生文字：当前 MSG 原始字节与已显示字符数、选择肢。 */
int ogs2_engine_msg_active(const ogs2_engine *eng);
const uint8_t *ogs2_engine_msg_text(const ogs2_engine *eng, size_t *len);
/* 说话人名（已剥 #F【】#F 头），无名字返回 NULL。 */
const uint8_t *ogs2_engine_msg_name(const ogs2_engine *eng, size_t *len);
size_t ogs2_engine_msg_shown(const ogs2_engine *eng);
/* #B 第二文本流（y=508）：无 #B 时 text2 为 NULL。shown1/shown2 为
   两流各自已显示字符数（控制码不计）。 */
const uint8_t *ogs2_engine_msg_text2(const ogs2_engine *eng, size_t *len);
size_t ogs2_engine_msg_shown1(const ogs2_engine *eng);
size_t ogs2_engine_msg_page_start(const ogs2_engine *eng); /* 分页起始显示字符 */
/* 解析存档信息（原版结构体章节/日期；旧格式读 OGS2META 尾）；失败返回 0 */
int ogs2_engine_save_info_parse(const uint8_t *buf, size_t size,
                                ogs2_save_info *info);
size_t ogs2_engine_msg_shown2(const ogs2_engine *eng);
uint32_t ogs2_engine_msg_color2(const ogs2_engine *eng);
uint32_t ogs2_engine_choice_count(const ogs2_engine *eng);
ogs2_err ogs2_engine_choice_text(const ogs2_engine *eng, uint32_t index,
                                 const uint8_t **ptr, size_t *len);
/* 选择肢文字颜色 RGB（SEL_ITEM 第三参/type 默认），壳层叠字用。 */
uint32_t ogs2_engine_choice_color(const ogs2_engine *eng, uint32_t index);
/* 选择肢矩形（逻辑坐标），壳层画按钮/判定点选用同一布局。 */
int ogs2_engine_choice_hover(const ogs2_engine *eng);
void ogs2_engine_choice_move(ogs2_engine *eng, int dir);
/* 键盘确认：只选当前 hover，无 hover 不选。返回 1=已进入退出动画。 */
int ogs2_engine_choice_confirm(ogs2_engine *eng);
/* 该肢当前缩放/alpha 因子 0..256（入场/退出动画，壳层标签同步用）。
   入场原版 FUN_00414c90/4120f0 case2：初值 8、50fps 步长 8、32 tick
   到 256，底图与文字同 factor 缩放。 */
int ogs2_engine_choice_factor(const ogs2_engine *eng, uint32_t index);
/* 该肢 glow alpha（原版 FUN_00414de0：峰谷 80<->180 不钳制，首悬停
   步长 +4、衰减到 0 后 +2、非悬停 -4 衰减）。 */
int ogs2_engine_choice_glow(const ogs2_engine *eng, uint32_t index);
void ogs2_engine_choice_rect(const ogs2_engine *eng, uint32_t index,
                             int *x, int *y, int *w, int *h);
/* 菜单/书本选择状态（壳层画按钮、测试验证用）。 */
int ogs2_engine_menu_active(const ogs2_engine *eng);
int ogs2_engine_menu_visible(const ogs2_engine *eng);
uint32_t ogs2_engine_msg_color(const ogs2_engine *eng); /* 原版 MSG 颜色 ARGB */
/* 原版文字几何（逻辑坐标）：文本 x（EV 背景 150/普通 210）、名字行 y、
   正文字号/行高/每行全角数。壳层原生文字必须按此缩放，不得自定。 */
int ogs2_engine_msg_text_x(const ogs2_engine *eng);
#define OGS2_MSG_TEXT_Y 456
#define OGS2_MSG_FONT_PX 24 /* 18pt @96dpi = 24px em（exe sub_42c310） */
#define OGS2_MSG_LINE_H 26
#define OGS2_MSG_COLS 21
#define OGS2_MSG_STEP_FULL 24
#define OGS2_MSG_STEP_HALF 12
/* 菜单悬停（鼠标/方向键）：更新悬停 chip 并置脏；说明文为当前悬停
   chip 的 MENU_BTN 说明（flags 0x1000 时原版显示），无则 NULL。 */
void ogs2_engine_hover(ogs2_engine *eng, int x, int y);
/* 按下（触摸/鼠标左键按下）：TITLE_B 滑杆拖动起点，hover 拖动改值，
   tap 或 hover(-1,-1) 结束。原版滑杆按住拖动/加速步进。 */
void ogs2_engine_press(ogs2_engine *eng, int x, int y);
/* 抬起：只结束滑杆/backlog 拇指拖动，不清悬停（原版鼠标悬停在
   抬起后保留；触屏抬起若清 hover 会误触发 BOOK 移出淡出）。 */
void ogs2_engine_release(ogs2_engine *eng);
/* 方向光标（原版 prev=Up/Left/滚轮上、next=Down/Right/滚轮下，
   FUN_004163c0/16400 环绕 warp）：按当前状态分发到选择肢/chip
   菜单/BOOK/SYSG400/确认框/系统画面控件。返回 1=已处理（光标
   态），0=非光标态（壳层再按 backlog/MSG 语义处理方向键）。
   cursor_confirm 只确认当前 hover，无 hover 返回 0 不误选。 */
int ogs2_engine_cursor_move(ogs2_engine *eng, int dir);
int ogs2_engine_cursor_confirm(ogs2_engine *eng);
int ogs2_engine_menu_hover(const ogs2_engine *eng);
const uint8_t *ogs2_engine_menu_desc(const ogs2_engine *eng, size_t *len);
void ogs2_engine_menu_desc_pos(const ogs2_engine *eng, int *x, int *y);
uint32_t ogs2_engine_menu_chip_count(const ogs2_engine *eng);
void ogs2_engine_menu_chip_rect(const ogs2_engine *eng, uint32_t index,
                                int *x, int *y, int *w, int *h);
int ogs2_engine_book_active(const ogs2_engine *eng);
int ogs2_engine_book_hover(const ogs2_engine *eng);
/* SYSG400 鉴赏：active/悬停图块 id（-1 无）；上下 warp 在退出
   chip 与已解锁图块间循环。进入走 command 10（F7/窗口按钮4）。 */
int ogs2_engine_sysg400_active(const ogs2_engine *eng);
int ogs2_engine_sysg400_hover(const ogs2_engine *eng);
void ogs2_engine_sysg400_move(ogs2_engine *eng, int dir);
void ogs2_engine_book_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h);
/* TITLE_A=1 / TITLE_B=2 系统画面等待中，0 无。 */
int ogs2_engine_title_active(const ogs2_engine *eng);
/* SYSG500 确认框：1 回标题 2 退出，0 无（command 4/11 打开，
   是/否按钮 (316,290,60x27)/(418,290,70x27)，右键=否）。 */
int ogs2_engine_confirm_active(const ogs2_engine *eng);
/* 退出确认选是后置位，壳层据此结束进程（同时 done=1）。 */
int ogs2_engine_exit_requested(const ogs2_engine *eng);
int ogs2_engine_done(const ogs2_engine *eng);
/* 图片加载失败计数与最近失败图名（失败不再静默，壳层可显示/记录）。 */
uint32_t ogs2_engine_image_fail_count(const ogs2_engine *eng);
const char *ogs2_engine_image_fail_name(const ogs2_engine *eng);
const char *ogs2_engine_status(const ogs2_engine *eng);
void ogs2_engine_debug_state(const ogs2_engine *eng, char *buf, size_t cap);

/* SAVE/MSRF.DAT 已读 bitset 格式层（与引擎版同布局，真实档确证）：
   头 u32 条目数+u32 8，条目 24B char16 名+u32 bitset 长+u32 偏移
   （相对 bitset 区首），其后 bitset 拼接。decode 时 entries.bits
   指向输入缓冲。 */
typedef struct ogs2_msrf_entry {
    char name[17];
    const uint8_t *bits;
    uint32_t bits_len;
} ogs2_msrf_entry;
ogs2_err ogs2_msrf_encode(const ogs2_msrf_entry *entries, uint32_t count,
                          uint8_t *buf, size_t cap, size_t *out_size);
ogs2_err ogs2_msrf_decode(const uint8_t *buf, size_t size,
                          ogs2_msrf_entry *entries, uint32_t cap,
                          uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif
