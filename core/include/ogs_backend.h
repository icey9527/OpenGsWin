#ifndef OGS_BACKEND_H
#define OGS_BACKEND_H

#include "opengswin2.h"
#include "ogs2_render.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 通用后端接口：壳层只认这一层，GsWin2/GsWin5 各自实现。
   通用核心（core/common 规划）：LZSS/inflate、RGB565 渲染与贴图模式、
   音频混音、文本解码/图集、触摸原语（点按/取消/滚轮/悬停/按下）、
   存档框架（回调落盘）。版本专属：包格式、脚本格式与 VM、opcode 语义、
   系统 UI 布局、存档内部格式——分别放 core/gswin2、core/gswin5。
   现有 GsWin2 实现暂留 core/src 下，经 core/gswin2/backend.c 适配本接口；
   物理搬移分阶段做（见 docs/architecture.md），不一次大改。 */

typedef enum ogs_version {
    OGS_VERSION_UNKNOWN = 0,
    OGS_VERSION_GSWIN2 = 2,
    OGS_VERSION_GSWIN5 = 5
} ogs_version;

typedef struct ogs_backend ogs_backend;

typedef struct ogs_backend_ops {
    ogs_version version;
    const char *name; /* "GsWin2" / "GsWin5" */
    /* 按包头 magic 探测：1=本版本，0=不是。data 可为包文件头若干字节。 */
    int (*detect)(const uint8_t *data, size_t size);
    /* 创建实例；未实现的版本返回 NULL。 */
    void *(*create)(void);
    void (*destroy)(void *impl);
    void (*update)(void *impl, uint32_t dt_ms);
    void (*tap)(void *impl, int x, int y);
    void (*cancel)(void *impl, int x, int y);
    void (*wheel)(void *impl, int dir, int x, int y);
    void (*hover)(void *impl, int x, int y);
    void (*press)(void *impl, int x, int y);
    int (*command)(void *impl, int cmd);
    int (*done)(void *impl);
    const ogs2_fb *(*frame)(void *impl);
    uint32_t (*frame_gen)(void *impl);
} ogs_backend_ops;

struct ogs_backend {
    const ogs_backend_ops *ops;
    void *impl;
};

/* 已注册后端表（gswin2 在前，gswin5 骨架在后）。 */
const ogs_backend_ops *const *ogs_backends(size_t *count);
/* 按包头选后端；无匹配返回 NULL。 */
const ogs_backend_ops *ogs_backend_detect(const uint8_t *data, size_t size);
/* 用指定 ops 创建；ops 未实现（create 返回 NULL）时返回 NULL。 */
ogs_backend *ogs_backend_new(const ogs_backend_ops *ops);
void ogs_backend_free(ogs_backend *be);

extern const ogs_backend_ops ogs_gswin2_ops;
extern const ogs_backend_ops ogs_gswin5_ops;

#ifdef __cplusplus
}
#endif
#endif
