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
void ogs2_engine_set_file_cb(ogs2_engine *eng, ogs2_engine_file_cb cb,
                             void *user);
/* 混音器归引擎所有，平台层拉 PCM 输出；音量菜单改 settings.volume 后
   调 ogs2_engine_apply_volume 同步主音量。 */
ogs2_audio *ogs2_engine_audio(ogs2_engine *eng);
void ogs2_engine_apply_volume(ogs2_engine *eng);
/* 存读档（自定格式，见 ogs2_vm_save）：含 VM 状态、设置、等待状态、
   当前 BG/CHARA 名与对话框文本。buf 为 NULL 时只算大小。 */
ogs2_err ogs2_engine_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                          size_t *out_size);
ogs2_err ogs2_engine_load(ogs2_engine *eng, const uint8_t *buf, size_t size);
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
uint32_t ogs2_engine_choice_count(const ogs2_engine *eng);
ogs2_err ogs2_engine_choice_text(const ogs2_engine *eng, uint32_t index,
                                 const uint8_t **ptr, size_t *len);
/* 选择肢矩形（逻辑坐标），壳层画按钮/判定点选用同一布局。 */
void ogs2_engine_choice_rect(const ogs2_engine *eng, uint32_t index,
                             int *x, int *y, int *w, int *h);
/* 菜单/书本选择状态（壳层画按钮、测试验证用）。 */
int ogs2_engine_menu_active(const ogs2_engine *eng);
int ogs2_engine_menu_visible(const ogs2_engine *eng);
uint32_t ogs2_engine_msg_color(const ogs2_engine *eng); /* 原版 MSG 颜色 ARGB */
uint32_t ogs2_engine_menu_chip_count(const ogs2_engine *eng);
void ogs2_engine_menu_chip_rect(const ogs2_engine *eng, uint32_t index,
                                int *x, int *y, int *w, int *h);
int ogs2_engine_book_active(const ogs2_engine *eng);
int ogs2_engine_done(const ogs2_engine *eng);
const char *ogs2_engine_status(const ogs2_engine *eng);

#ifdef __cplusplus
}
#endif

#endif
