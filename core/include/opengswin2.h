#ifndef OPENGSWIN2_H
#define OPENGSWIN2_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OGS2_VERSION_MAJOR 0
#define OGS2_VERSION_MINOR 1
#define OGS2_VERSION_PATCH 0

/* 平台层接口：每个平台只实现这四组回调，核心不直接碰系统 API。 */
typedef struct ogs2_platform {
    void *user;
    /* 读取游戏目录下的文件，成功返回 1 并把内容写入 buf（调用方分配）。
       out_size 返回实际大小；buf 为 NULL 时只查询大小。 */
    int (*read_file)(void *user, const char *path,
                     uint8_t *buf, size_t cap, size_t *out_size);
    /* 把 RGB565 帧缓冲贴到屏幕，平台负责缩放与黑边。 */
    void (*present)(void *user, const uint16_t *fb, int width, int height);
    /* 队列一段 16 位立体声 PCM，平台负责混音输出。 */
    void (*queue_audio)(void *user, const int16_t *pcm, size_t frames,
                        int sample_rate);
    /* 单调时钟，毫秒。 */
    uint32_t (*now_ms)(void *user);
} ogs2_platform;

const char *ogs2_version(void);

#ifdef __cplusplus
}
#endif

#endif
