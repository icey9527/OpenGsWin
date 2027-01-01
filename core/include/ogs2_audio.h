#ifndef OGS2_AUDIO_H
#define OGS2_AUDIO_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 混音器：原版通道模型 BGM 2 / SE 5（+UI 独立 1）/ 语音 5，输出
   44100Hz 16-bit 立体声 PCM，平台层拉取（pull）。资源无扩展名，按 magic
   判定：OggS=Vorbis（stb_vorbis 流式解码），RIFF/WAVE=PCM/float
   （原版 ACM 压缩 WAVE 未支持）。淡变按渲染帧步进（原版墙钟，见
   docs/audio-audit.md）。增益/声像按 DirectSound 0.01dB 语义：
   音量 clamp((3*cfg-脚本vol)*10,-10000,0)，声像对侧衰减。 */
#define OGS2_AUDIO_RATE 44100
#define OGS2_AUDIO_SE_SLOTS 6 /* 0..4 脚本通道，5=UI 独立通道（绕 skip 抑制） */
#define OGS2_AUDIO_UI_SE_CHAN 5
#define OGS2_AUDIO_BGM_SLOTS 2
#define OGS2_AUDIO_VOICE_SLOTS 5

typedef enum ogs2_audio_kind {
    OGS2_AUDIO_BGM = 0,
    OGS2_AUDIO_SE,
    OGS2_AUDIO_VOICE
} ogs2_audio_kind;

typedef struct ogs2_audio ogs2_audio;

ogs2_audio *ogs2_audio_new(void);
ogs2_audio *ogs2_audio_new_with_se_slots(int slots);
void ogs2_audio_free(ogs2_audio *audio);

/* 播放一段资源（data 复制持有，调用方随后可释放）。fade_ms>0 淡入
   （移植便利入口，原版脚本无淡入）。SE 满槽时顶掉最旧一路。
   格式不对返回 OGS2_ERR_FORMAT。 */
ogs2_err ogs2_audio_play(ogs2_audio *audio, ogs2_audio_kind kind,
                         const uint8_t *data, size_t size,
                         int loop, int fade_ms);
/* 停止一路（SE 为全部 SE）；fade_ms>0 淡出后停。 */
void ogs2_audio_stop(ogs2_audio *audio, ogs2_audio_kind kind, int fade_ms);
void ogs2_audio_stop_all(ogs2_audio *audio);
/* 是否还有声音在响（SE_WAIT 用；淡出中也算）。 */
int ogs2_audio_playing(const ogs2_audio *audio, ogs2_audio_kind kind);
/* 分路音量百分比 0..100（兼容入口，内部换算 config 偏移）与主音量
   0..100（原版主音量走 Windows 混音器，此处百分比近似）。 */
void ogs2_audio_set_cfg_volume(ogs2_audio *audio, ogs2_audio_kind kind,
                               int cfg); /* 原版 config 偏移：滑杆-256 */
void ogs2_audio_set_volume(ogs2_audio *audio, ogs2_audio_kind kind, int vol);
void ogs2_audio_set_master_volume(ogs2_audio *audio, int vol);
/* 通道化 API（原版 BGM2/SE5/VOICE5）：vol_atten 为脚本衰减量，
   pan -10000..10000，loop_point 为 PCM 帧（仅流通道）。 */
ogs2_err ogs2_audio_play_chan(ogs2_audio *audio, ogs2_audio_kind kind, int chan,
                              const uint8_t *data, size_t size, int loop,
                              int vol_atten, int pan, int32_t loop_point);
void ogs2_audio_stop_chan(ogs2_audio *audio, ogs2_audio_kind kind, int chan);
int ogs2_audio_playing_chan(const ogs2_audio *audio, ogs2_audio_kind kind, int chan);
void ogs2_audio_fade_chan(ogs2_audio *audio, ogs2_audio_kind kind, int chan,
                          int is_pan, int target, int dur_ms);
int ogs2_audio_chan_vol(const ogs2_audio *audio, ogs2_audio_kind kind, int chan);
/* 只登记槽 pan/vol 不改可听值（原版 skip 中淡变 FUN_0040e720/e990：
   目标入槽、另一字段清零、无 setter 调用）；下一次淡变以槽值为起点。
   pan 为混音器单位（BGM 已乘 10）。 */
void ogs2_audio_set_chan_slot(ogs2_audio *audio, ogs2_audio_kind kind,
                              int chan, int pan, int vol);
/* 滑杆预览音：占 UI 通道，但增益按 cfg_kind 的 cfg 音量（原版
   BGM SSE004 判 cfg24/语音 SYSTEM002 判 cfg26/SE SSE004 判 cfg25，
   FUN_00417c30）；启用开关由引擎按类别判。 */
ogs2_err ogs2_audio_play_preview(ogs2_audio *audio,
                                 ogs2_audio_kind cfg_kind,
                                 const uint8_t *data, size_t size);
int ogs2_audio_chan_pan(const ogs2_audio *audio, ogs2_audio_kind kind, int chan);

/* 渲染 frames 帧立体声到 out（2*frames 个 int16），无声填 0。 */
void ogs2_audio_render(ogs2_audio *audio, int16_t *out, size_t frames);

#ifdef __cplusplus
}
#endif

#endif
