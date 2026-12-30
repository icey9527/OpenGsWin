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

typedef enum ogs2_err {
    OGS2_OK = 0,
    OGS2_ERR_INVAL,     /* 参数无效 */
    OGS2_ERR_NOMEM,     /* 分配失败 */
    OGS2_ERR_FORMAT,    /* 格式不对（magic、字段取值等） */
    OGS2_ERR_TRUNCATED, /* 数据被截断 */
    OGS2_ERR_RANGE      /* 偏移/长度越界或溢出 */
} ogs2_err;

/* 输入以触摸点按为主，不做物理按键映射。
   坐标为游戏逻辑像素（平台负责从屏幕坐标换算）。 */
typedef enum ogs2_touch_type {
    OGS2_TOUCH_DOWN = 0,
    OGS2_TOUCH_UP,
    OGS2_TOUCH_MOVE
} ogs2_touch_type;

typedef struct ogs2_touch_event {
    ogs2_touch_type type;
    int x;
    int y;
    int id;            /* 多点触摸编号，单点为 0 */
    uint32_t time_ms;
} ogs2_touch_event;

/* 平台层接口：每个平台只实现这几组回调，核心不直接碰系统 API。 */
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
    /* 取一个触摸事件，有事件返回 1，无事件返回 0。 */
    int (*poll_touch)(void *user, ogs2_touch_event *ev);
    /* 单调时钟，毫秒。 */
    uint32_t (*now_ms)(void *user);
} ogs2_platform;

/* 小菜单设置（触屏操作）：编码、文字速度、缩放、音量；存读档入口在壳层。 */
/* 菜单三档：CP932 / CP936 / UTF-8，默认 CP932。
   字符串按字节保存，解码层按此设置走，不假设定长编码。 */
typedef enum ogs2_text_encoding {
    OGS2_ENCODING_CP932 = 0,
    OGS2_ENCODING_CP936,
    OGS2_ENCODING_UTF8
} ogs2_text_encoding;

typedef enum ogs2_scale_mode {
    OGS2_SCALE_INTEGER = 0, /* 整数倍 */
    OGS2_SCALE_FIT          /* 等比铺满 */
} ogs2_scale_mode;

typedef struct ogs2_settings {
    ogs2_text_encoding encoding;
    int text_speed;       /* 0=瞬间显示，越大越慢（毫秒/字） */
    ogs2_scale_mode scale;
    int volume;           /* 主音量 0..100（TITLE_B 滑杆0映射） */
    /* TITLE_B 原版设置（exe 0x41a810）：分路滑杆 0..256、音频开关、
       单选组 A/B、全屏与五字节开关。语义未确证的只保存/回显。 */
    int bgm_volume;       /* 0..256，默认 216（config -40） */
    int se_volume;        /* 0..256，默认 236（config -20） */
    int voice_volume;     /* 0..256，默认 256（config 0） */
    int bgm_enabled;
    int se_enabled;
    int voice_enabled;
    int auto_speed_level; /* 单选组A 1..3，默认2；自动等待（Ghidra确证） */
    int text_speed_level; /* 单选组B 0..3，默认2；文字速度 tick表0,0,1,2,3 */
    int fullscreen;
    int switches[5];      /* config 字节16/12/5/6/11，默认 switches[0]=0 其余1 */
    int text_shadow;      /* config 字节9 文字阴影，默认1（不在五开关内） */
} ogs2_settings;

void ogs2_settings_default(ogs2_settings *settings);

const char *ogs2_version(void);
const char *ogs2_err_str(ogs2_err err);

#ifdef __cplusplus
}
#endif

#endif
