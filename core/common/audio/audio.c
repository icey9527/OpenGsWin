#include "ogs2_audio.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ogs2_endian.h"

/* stb_vorbis 公有领域单文件解码器（许可证见文件尾），只用内存 API。 */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"

#define VORBIS_BUF_FRAMES 8192

typedef struct voice {
    int active;
    int kind;
    int loop;
    uint32_t seq;          /* SE 顶槽判最旧 */
    uint8_t *data;         /* 资源副本，持有 */
    size_t size;
    int channels;
    int rate;
    double pos;            /* 源采样帧位置（重采样用） */
    double step;           /* rate / OGS2_AUDIO_RATE */
    float gain;
    float fade_target;
    float fade_step;
    int stop_after_fade;
    float vol_atten;       /* 脚本衰减量可听当前值（淡变插值） */
    float vol_target;
    float vol_step;
    float slot_vol;        /* 原版槽字段：淡变启动即写目标，存档/再淡变起点 */
    float pan;             /* -10000..10000 可听当前值 */
    float pan_target;
    float pan_step;
    float slot_pan;        /* 原版槽字段，同 slot_vol */
    int32_t loop_point;    /* PCM 帧 */
    /* WAVE */
    int is_wav;
    const uint8_t *pcm;
    size_t pcm_bytes;
    int bits;
    int is_float;
    uint32_t total_frames;
    /* Vorbis */
    stb_vorbis *vorbis;
    int16_t *vbuf;         /* 立体声交织 */
    uint32_t vbuf_start;   /* vbuf 首帧的绝对帧号 */
    uint32_t vbuf_frames;
    int v_eof;
} voice;

#define MIX_CHUNK 1024 /* 固定混音缓冲，渲染零分配（旧版每回调 calloc） */
struct ogs2_audio {
    float mix[MIX_CHUNK * 2];
    voice bgm[OGS2_AUDIO_BGM_SLOTS];
    voice voice_ch[OGS2_AUDIO_VOICE_SLOTS];
    int cfg_volume[3]; /* 原版 config 偏移（滑杆-256，默认 BGM-40/SE-20/语音0） */
    int master;
    uint32_t seq_counter;
    volatile int lock;
    int se_slots;
    voice se[];
};

/* 渲染在平台音频线程、play/stop 在主线程，简单自旋锁护住状态。 */
static void audio_lock(ogs2_audio *a)
{
    while (__sync_lock_test_and_set(&a->lock, 1)) {
    }
}
static void audio_unlock(ogs2_audio *a)
{
    __sync_lock_release(&a->lock);
}

static void voice_clear(voice *v)
{
    if (v->vorbis)
        stb_vorbis_close(v->vorbis);
    free(v->vbuf);
    free(v->data);
    memset(v, 0, sizeof(*v));
}

ogs2_audio *ogs2_audio_new(void)
{
    return ogs2_audio_new_with_se_slots(OGS2_AUDIO_SE_SLOTS);
}

ogs2_audio *ogs2_audio_new_with_se_slots(int slots)
{
    ogs2_audio *audio;
    if (slots < OGS2_AUDIO_SE_SLOTS ||
        (size_t)slots > (SIZE_MAX - sizeof(*audio)) / sizeof(voice))
        return NULL;
    audio = (ogs2_audio *)calloc(1, sizeof(*audio) + (size_t)slots * sizeof(voice));
    if (!audio)
        return NULL;
    audio->se_slots = slots;
    audio->master = 100;
    return audio;
}

void ogs2_audio_free(ogs2_audio *a)
{
    int i;
    if (!a)
        return;
    for (i = 0; i < OGS2_AUDIO_BGM_SLOTS; i++) voice_clear(&a->bgm[i]);
    for (i = 0; i < OGS2_AUDIO_VOICE_SLOTS; i++) voice_clear(&a->voice_ch[i]);
    for (i = 0; i < a->se_slots; i++)
        voice_clear(&a->se[i]);
    free(a);
}

/* ---------- WAVE 解析 ---------- */

static ogs2_err parse_wav(voice *v)
{
    const uint8_t *d = v->data;
    size_t size = v->size, off = 12;
    int fmt_found = 0;
    if (size < 44 || memcmp(d, "RIFF", 4) != 0 ||
        memcmp(d + 8, "WAVE", 4) != 0)
        return OGS2_ERR_FORMAT;
    while (off + 8 <= size) {
        uint32_t chunk = ogs2_rd32(d + off + 4);
        const uint8_t *body = d + off + 8;
        size_t avail = size - (off + 8);
        if ((size_t)chunk > avail)
            chunk = (uint32_t)avail;
        if (memcmp(d + off, "fmt ", 4) == 0 && chunk >= 16) {
            uint16_t format = ogs2_rd16(body);
            v->channels = ogs2_rd16(body + 2);
            v->rate = (int)ogs2_rd32(body + 4);
            v->bits = ogs2_rd16(body + 14);
            v->is_float = (format == 3);
            if ((format != 1 && format != 3) || v->channels < 1 ||
                v->channels > 8 || v->rate < 1000 || v->rate > 192000 ||
                (v->bits != 8 && v->bits != 16 && v->bits != 24 &&
                 v->bits != 32))
                return OGS2_ERR_FORMAT;
            fmt_found = 1;
        } else if (memcmp(d + off, "data", 4) == 0) {
            v->pcm = body;
            v->pcm_bytes = chunk;
        }
        off += 8 + chunk + (chunk & 1);
    }
    if (!fmt_found || !v->pcm)
        return OGS2_ERR_FORMAT;
    v->total_frames = (uint32_t)(v->pcm_bytes /
                                 ((size_t)v->channels * (v->bits / 8)));
    if (v->total_frames == 0)
        return OGS2_ERR_FORMAT;
    v->is_wav = 1;
    return OGS2_OK;
}

static float wav_sample(const voice *v, uint32_t frame, int ch)
{
    size_t bytes = (size_t)v->bits / 8;
    const uint8_t *p;
    if (frame >= v->total_frames)
        return 0.0f;
    if (ch >= v->channels)
        ch = v->channels - 1;
    p = v->pcm + ((size_t)frame * v->channels + ch) * bytes;
    switch (v->bits) {
    case 8:
        return ((int)p[0] - 128) / 128.0f;
    case 16:
        return (int16_t)ogs2_rd16(p) / 32768.0f;
    case 24: {
        int32_t s = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
        if (s & 0x800000)
            s -= 0x1000000;
        return s / 8388608.0f;
    }
    default:
        if (v->is_float) {
            uint32_t u = ogs2_rd32(p);
            float f;
            memcpy(&f, &u, 4);
            return f;
        }
        return (int32_t)ogs2_rd32(p) / 2147483648.0f;
    }
}

/* ---------- Vorbis 流式 ---------- */

/* 保证绝对帧 frame 在 vbuf 里；到尾返回 0。 */
static int vorbis_ensure(voice *v, uint32_t frame)
{
    while (frame >= v->vbuf_start + v->vbuf_frames) {
        int got;
        if (v->v_eof)
            return 0;
        v->vbuf_start += v->vbuf_frames;
        got = stb_vorbis_get_samples_short_interleaved(
            v->vorbis, 2, v->vbuf, VORBIS_BUF_FRAMES * 2);
        v->vbuf_frames = (uint32_t)got;
        if (got <= 0) {
            v->v_eof = 1;
            return 0;
        }
    }
    return frame >= v->vbuf_start;
}

static float vorbis_sample(voice *v, uint32_t frame, int ch)
{
    if (!vorbis_ensure(v, frame))
        return 0.0f;
    return v->vbuf[(frame - v->vbuf_start) * 2 + ch] / 32768.0f;
}

/* ---------- 播放控制 ---------- */

static ogs2_err voice_start(voice *v, int kind, const uint8_t *data,
                            size_t size, int loop, int fade_ms,
                            uint32_t seq, int vol_atten, int pan,
                            int32_t loop_point)
{
    ogs2_err err;
    voice_clear(v);
    v->data = (uint8_t *)malloc(size ? size : 1);
    if (!v->data)
        return OGS2_ERR_NOMEM;
    memcpy(v->data, data, size);
    v->size = size;
    v->kind = kind;
    v->loop = loop;
    v->seq = seq;
    if (size >= 4 && memcmp(data, "OggS", 4) == 0) {
        int error = 0;
        stb_vorbis_info info;
        v->vorbis = stb_vorbis_open_memory(v->data, (int)size, &error, NULL);
        if (!v->vorbis) {
            voice_clear(v);
            return OGS2_ERR_FORMAT;
        }
        info = stb_vorbis_get_info(v->vorbis);
        v->channels = info.channels;
        v->rate = (int)info.sample_rate;
        v->vbuf = (int16_t *)malloc(VORBIS_BUF_FRAMES * 2 * sizeof(int16_t));
        if (!v->vbuf || v->rate < 1000) {
            voice_clear(v);
            return v->vbuf ? OGS2_ERR_FORMAT : OGS2_ERR_NOMEM;
        }
    } else {
        err = parse_wav(v);
        if (err != OGS2_OK) {
            voice_clear(v);
            return err;
        }
    }
    v->vol_atten = v->vol_target = v->slot_vol = (float)vol_atten;
    v->pan = v->pan_target = v->slot_pan = (float)(pan < -10000 ? -10000 : pan > 10000 ? 10000 : pan);
    v->loop_point = loop_point < 0 ? 0 : loop_point;
    v->step = (double)v->rate / OGS2_AUDIO_RATE;
    v->pos = 0;
    v->active = 1;
    if (fade_ms > 0) {
        v->gain = 0;
        v->fade_target = 1;
        v->fade_step = 1.0f / (fade_ms * (OGS2_AUDIO_RATE / 1000));
    } else {
        v->gain = 1;
        v->fade_target = 1;
        v->fade_step = 0;
    }
    return OGS2_OK;
}

static void voice_stop(voice *v, int fade_ms)
{
    if (!v->active)
        return;
    if (fade_ms > 0) {
        v->fade_target = 0;
        v->fade_step = 1.0f / (fade_ms * (OGS2_AUDIO_RATE / 1000));
        v->stop_after_fade = 1;
    } else {
        voice_clear(v);
    }
}

static voice *chan_voice(ogs2_audio *a, ogs2_audio_kind kind, int chan)
{
    if (kind == OGS2_AUDIO_BGM)
        return chan >= 0 && chan < OGS2_AUDIO_BGM_SLOTS ? &a->bgm[chan] : NULL;
    if (kind == OGS2_AUDIO_VOICE)
        return chan >= 0 && chan < OGS2_AUDIO_VOICE_SLOTS ? &a->voice_ch[chan] : NULL;
    return chan >= 0 && chan < a->se_slots ? &a->se[chan] : NULL;
}

ogs2_err ogs2_audio_play_chan(ogs2_audio *a, ogs2_audio_kind kind, int chan,
                              const uint8_t *data, size_t size, int loop,
                              int vol_atten, int pan, int32_t loop_point)
{
    voice *v; ogs2_err err;
    if (!a || !data || size == 0) return OGS2_ERR_INVAL;
    audio_lock(a);
    v = chan_voice(a, kind, chan);
    if (!v) { audio_unlock(a); return OGS2_ERR_RANGE; }
    err = voice_start(v, kind, data, size, loop, 0, ++a->seq_counter,
                      vol_atten, pan, loop_point);
    audio_unlock(a);
    return err;
}

void ogs2_audio_stop_chan(ogs2_audio *a, ogs2_audio_kind kind, int chan)
{
    voice *v;
    if (!a) return;
    audio_lock(a);
    v = chan_voice(a, kind, chan);
    if (v) voice_clear(v);
    audio_unlock(a);
}

int ogs2_audio_playing_chan(const ogs2_audio *a, ogs2_audio_kind kind, int chan)
{
    voice *v; int r = 0;
    if (!a) return 0;
    audio_lock((ogs2_audio *)a);
    v = chan_voice((ogs2_audio *)a, kind, chan);
    if (v) r = v->active;
    audio_unlock((ogs2_audio *)a);
    return r;
}

void ogs2_audio_fade_chan(ogs2_audio *a, ogs2_audio_kind kind, int chan,
                          int is_pan, int target, int dur_ms)
{
    voice *v;
    if (!a) return;
    if (dur_ms <= 0) dur_ms = 1000;
    audio_lock(a);
    v = chan_voice(a, kind, chan);
    if (v) {
        /* 原版槽淡变（FUN_0040e2e0/e800/ea80）：起点=槽字段旧值
           （中途再淡变以旧目标为起点），槽字段立即写目标，
           可听值按 16.16 斜率墙钟插值；此处以渲染帧步进近似。
           通道未播时槽仍登记（下次 PLAY 由参数覆盖）。 */
        float frames = dur_ms * (OGS2_AUDIO_RATE / 1000.0f);
        if (is_pan) {
            float start = v->slot_pan;
            v->pan_target = v->slot_pan =
                (float)(target < -10000 ? -10000 : target > 10000 ? 10000 : target);
            v->pan = start;
            v->pan_step = (v->pan_target - start) / frames;
        } else {
            float start = v->slot_vol;
            v->vol_target = v->slot_vol = (float)target;
            v->vol_atten = start;
            v->vol_step = (v->vol_target - start) / frames;
        }
    }
    audio_unlock(a);
}

void ogs2_audio_set_chan_slot(ogs2_audio *a, ogs2_audio_kind kind,
                              int chan, int pan, int vol)
{
    voice *v;
    if (!a) return;
    audio_lock(a);
    v = chan_voice(a, kind, chan);
    if (v) {
        v->slot_pan = (float)(pan < -10000 ? -10000 : pan > 10000 ? 10000 : pan);
        v->slot_vol = (float)vol;
        /* 可听值不变，取消进行中的淡变步进（原版 flags 清零） */
        v->pan_target = v->pan; v->pan_step = 0;
        v->vol_target = v->vol_atten; v->vol_step = 0;
    }
    audio_unlock(a);
}

ogs2_err ogs2_audio_play_preview(ogs2_audio *a, ogs2_audio_kind cfg_kind,
                                 const uint8_t *data, size_t size)
{
    voice *v; ogs2_err err;
    if (!a || !data || size == 0) return OGS2_ERR_INVAL;
    if (cfg_kind < 0 || cfg_kind > 2) return OGS2_ERR_RANGE;
    audio_lock(a);
    v = chan_voice(a, OGS2_AUDIO_SE, OGS2_AUDIO_UI_SE_CHAN);
    if (!v) { audio_unlock(a); return OGS2_ERR_RANGE; }
    /* voice.kind 决定 cfg 音量组，数组位置仍为 UI 独立通道。
       UI 音额外衰减 100（ds 公式 -10dB）：原版 vol=0 但走
       Windows 混音器主音量，移植主音量默认 80% 直出，按钮/
       悬停/确认音明显太吵；衰减后仍受 cfg25 开关与 SE
       滑杆控制，滑杆预览同路一并变轻。 */
    err = voice_start(v, cfg_kind, data, size, 0, 0, ++a->seq_counter,
                      100, 0, 0);
    audio_unlock(a);
    return err;
}

int ogs2_audio_chan_vol(const ogs2_audio *a, ogs2_audio_kind kind, int chan)
{
    voice *v; int r = 0;
    if (!a) return 0;
    audio_lock((ogs2_audio *)a);
    v = chan_voice((ogs2_audio *)a, kind, chan);
    if (v) r = (int)v->slot_vol;
    audio_unlock((ogs2_audio *)a);
    return r;
}

int ogs2_audio_chan_pan(const ogs2_audio *a, ogs2_audio_kind kind, int chan)
{
    voice *v; int r = 0;
    if (!a) return 0;
    audio_lock((ogs2_audio *)a);
    v = chan_voice((ogs2_audio *)a, kind, chan);
    if (v) r = (int)v->slot_pan;
    audio_unlock((ogs2_audio *)a);
    return r;
}

ogs2_err ogs2_audio_play(ogs2_audio *a, ogs2_audio_kind kind,
                         const uint8_t *data, size_t size,
                         int loop, int fade_ms)
{
    voice *v; ogs2_err err; int chan = 0;
    if (!a || !data || size == 0) return OGS2_ERR_INVAL;
    if (kind == OGS2_AUDIO_SE) {
        int i, oldest = 0;
        chan = -1;
        audio_lock(a);
        for (i = 0; i < a->se_slots - 1; i++) { /* 不占 UI 通道 */
            if (!a->se[i].active) { chan = i; break; }
            if (a->se[i].seq < a->se[oldest].seq) oldest = i;
        }
        if (chan < 0) chan = oldest; /* 满槽顶掉最旧一路 */
        v = &a->se[chan];
        err = voice_start(v, kind, data, size, loop, fade_ms,
                          ++a->seq_counter, 0, 0, 0);
        audio_unlock(a);
        return err;
    }
    audio_lock(a);
    v = chan_voice(a, kind, chan);
    if (!v) { audio_unlock(a); return OGS2_ERR_RANGE; }
    err = voice_start(v, kind, data, size, loop, fade_ms,
                      ++a->seq_counter, 0, 0, 0);
    audio_unlock(a);
    return err;
}

void ogs2_audio_stop(ogs2_audio *a, ogs2_audio_kind kind, int fade_ms)
{
    if (!a) return;
    int i, n = kind == OGS2_AUDIO_BGM ? OGS2_AUDIO_BGM_SLOTS
             : kind == OGS2_AUDIO_VOICE ? OGS2_AUDIO_VOICE_SLOTS
             : a->se_slots;
    audio_lock(a);
    for (i = 0; i < n; i++) {
        voice *v = chan_voice(a, kind, i);
        if (v) voice_stop(v, fade_ms);
    }
    audio_unlock(a);
}

void ogs2_audio_stop_all(ogs2_audio *a)
{
    int i;
    if (!a) return;
    audio_lock(a);
    for (i = 0; i < OGS2_AUDIO_BGM_SLOTS; i++) voice_clear(&a->bgm[i]);
    for (i = 0; i < OGS2_AUDIO_VOICE_SLOTS; i++) voice_clear(&a->voice_ch[i]);
    for (i = 0; i < a->se_slots; i++) voice_clear(&a->se[i]);
    audio_unlock(a);
}

int ogs2_audio_playing(const ogs2_audio *a, ogs2_audio_kind kind)
{
    if (!a) return 0;
    int i, n = kind == OGS2_AUDIO_BGM ? OGS2_AUDIO_BGM_SLOTS
             : kind == OGS2_AUDIO_VOICE ? OGS2_AUDIO_VOICE_SLOTS
             : a->se_slots;
    for (i = 0; i < n; i++)
        if (ogs2_audio_playing_chan(a, kind, i)) return 1;
    return 0;
}

static int clamp_vol(int vol)
{
    return vol < 0 ? 0 : vol > 100 ? 100 : vol;
}

void ogs2_audio_set_volume(ogs2_audio *a, ogs2_audio_kind kind, int vol)
{
    /* 百分比兼容入口：换算回原版 config 偏移（滑杆 vol*256/100-256） */
    if (a && kind >= 0 && kind < 3)
        a->cfg_volume[kind] = clamp_vol(vol) * 256 / 100 - 256;
}

void ogs2_audio_set_cfg_volume(ogs2_audio *a, ogs2_audio_kind kind, int cfg)
{
    if (a && kind >= 0 && kind < 3)
        a->cfg_volume[kind] = cfg;
}

void ogs2_audio_set_master_volume(ogs2_audio *a, int vol)
{
    if (a)
        a->master = clamp_vol(vol);
}

/* ---------- 混音渲染 ---------- */

/* 取一帧立体声样本并推进；播完（非循环）返回 0。 */
static int voice_next(voice *v, float *l, float *r)
{
    uint32_t frame = (uint32_t)v->pos;
    double frac = v->pos - frame;
    float s0l, s0r, s1l, s1r;
    if (v->is_wav) {
        if (frame >= v->total_frames) {
            if (!v->loop)
                return 0;
            v->pos = v->loop_point < (int32_t)v->total_frames ? v->loop_point : 0;
            frame = (uint32_t)v->pos;
            frac = 0;
        }
        s0l = wav_sample(v, frame, 0);
        s0r = wav_sample(v, frame, 1);
        s1l = wav_sample(v, frame + 1, 0);
        s1r = wav_sample(v, frame + 1, 1);
    } else {
        if (!vorbis_ensure(v, frame)) {
            if (!v->loop)
                return 0;
            if (v->loop_point > 0) {
                if (!stb_vorbis_seek(v->vorbis, (uint32_t)v->loop_point))
                    stb_vorbis_seek_start(v->vorbis);
                else
                    v->pos = v->loop_point;
            } else if (!stb_vorbis_seek_start(v->vorbis))
                return 0;
            if (v->loop_point <= 0) v->pos = 0;
            v->vbuf_start = (uint32_t)v->pos;
            v->vbuf_frames = 0;
            v->v_eof = 0;
            frame = (uint32_t)v->pos;
            frac = 0;
            if (!vorbis_ensure(v, frame))
                return 0;
        }
        s0l = vorbis_sample(v, frame, 0);
        s0r = vorbis_sample(v, frame, 1);
        s1l = vorbis_sample(v, frame + 1, 0);
        s1r = vorbis_sample(v, frame + 1, 1);
    }
    *l = (float)(s0l + (s1l - s0l) * frac);
    *r = (float)(s0r + (s1r - s0r) * frac);
    v->pos += v->step;
    /* 淡变步进 */
    if (v->fade_step > 0) {
        if (v->gain < v->fade_target) {
            v->gain += v->fade_step;
            if (v->gain >= v->fade_target) {
                v->gain = v->fade_target;
                v->fade_step = 0;
            }
        } else if (v->gain > v->fade_target) {
            v->gain -= v->fade_step;
            if (v->gain <= v->fade_target) {
                v->gain = v->fade_target;
                v->fade_step = 0;
                if (v->stop_after_fade)
                    return 0;
            }
        }
    }
    if (v->vol_step != 0) {
        v->vol_atten += v->vol_step;
        if ((v->vol_step > 0 && v->vol_atten >= v->vol_target) ||
            (v->vol_step < 0 && v->vol_atten <= v->vol_target)) {
            v->vol_atten = v->vol_target; v->vol_step = 0;
        }
    }
    if (v->pan_step != 0) {
        v->pan += v->pan_step;
        if ((v->pan_step > 0 && v->pan >= v->pan_target) ||
            (v->pan_step < 0 && v->pan <= v->pan_target)) {
            v->pan = v->pan_target; v->pan_step = 0;
        }
    }
    return 1;
}

static void render_voice(ogs2_audio *a, voice *v, float *mix, size_t frames)
{
    float vol;
    size_t i;
    if (!v->active)
        return;
    vol = a->master / 100.0f; /* 主音量：原版走 Windows 混音器，此处百分比近似 */
    for (i = 0; i < frames; i++) {
        float l, r, g;
        if (!voice_next(v, &l, &r)) {
            voice_clear(v);
            return;
        }
        {
            /* 原版 DirectSound 音量（GsWin5 FUN_0044c400 确证，
               GsWin2 通道层 FUN_00423d30/423f30/4241b0 同式）：
               SetVolume(clamp((3*cfg-脚本vol)*10,-10000,0))，单位
               0.01dB。声像 SetPan(clamp(pan,-10000,10000)) 同为
               0.01dB 对侧衰减。 */
            float ds = (3.0f * a->cfg_volume[v->kind] - v->vol_atten) * 10.0f;
            float ag, pl, pr;
            if (ds > 0.0f) ds = 0.0f;
            if (ds < -10000.0f) ds = -10000.0f;
            ag = powf(10.0f, ds / 2000.0f);
            pl = v->pan > 0 ? powf(10.0f, -v->pan / 2000.0f) : 1.0f;
            pr = v->pan < 0 ? powf(10.0f, v->pan / 2000.0f) : 1.0f;
            g = vol * v->gain * ag;
            mix[i * 2] += l * g * pl;
            mix[i * 2 + 1] += r * g * pr;
        }
    }
}

void ogs2_audio_render(ogs2_audio *a, int16_t *out, size_t frames)
{
    size_t done = 0;
    if (!out || frames == 0)
        return;
    if (!a) {
        memset(out, 0, frames * 2 * sizeof(int16_t));
        return;
    }
    audio_lock(a);
    while (done < frames) {
        size_t chunk = frames - done, i;
        int s;
        if (chunk > MIX_CHUNK)
            chunk = MIX_CHUNK;
        memset(a->mix, 0, chunk * 2 * sizeof(float));
        for (s = 0; s < OGS2_AUDIO_BGM_SLOTS; s++)
            render_voice(a, &a->bgm[s], a->mix, chunk);
        for (s = 0; s < OGS2_AUDIO_VOICE_SLOTS; s++)
            render_voice(a, &a->voice_ch[s], a->mix, chunk);
        for (s = 0; s < a->se_slots; s++)
            render_voice(a, &a->se[s], a->mix, chunk);
        for (i = 0; i < chunk * 2; i++) {
            float x = a->mix[i];
            if (x > 1.0f)
                x = 1.0f;
            else if (x < -1.0f)
                x = -1.0f;
            out[done * 2 + i] = (int16_t)(x * 32767.0f);
        }
        done += chunk;
    }
    audio_unlock(a);
}
