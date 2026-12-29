#include "ogs2_audio.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"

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
    float gain;            /* 淡入淡出当前增益 0..1 */
    float fade_target;
    float fade_step;       /* 每输出帧增益变化，0=无淡变 */
    int stop_after_fade;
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

struct ogs2_audio {
    voice bgm;
    voice se[OGS2_AUDIO_SE_SLOTS];
    voice voice_ch;
    int volume[3];
    int master;
    uint32_t seq_counter;
    volatile int lock;
    float *mix;          /* 渲染 scratch，复用避免每回调分配 */
    size_t mix_cap;      /* 以 float 个数计 */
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
    ogs2_audio *a = (ogs2_audio *)calloc(1, sizeof(*a));
    int i;
    if (!a)
        return NULL;
    for (i = 0; i < 3; i++)
        a->volume[i] = 100;
    a->master = 100;
    return a;
}

void ogs2_audio_free(ogs2_audio *a)
{
    int i;
    if (!a)
        return;
    voice_clear(&a->bgm);
    voice_clear(&a->voice_ch);
    for (i = 0; i < OGS2_AUDIO_SE_SLOTS; i++)
        voice_clear(&a->se[i]);
    free(a->mix);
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
                            uint32_t seq)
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

ogs2_err ogs2_audio_play(ogs2_audio *a, ogs2_audio_kind kind,
                         const uint8_t *data, size_t size,
                         int loop, int fade_ms)
{
    voice *v;
    ogs2_err err;
    int i;
    if (!a || !data || size == 0)
        return OGS2_ERR_INVAL;
    audio_lock(a);
    if (kind == OGS2_AUDIO_BGM)
        v = &a->bgm;
    else if (kind == OGS2_AUDIO_VOICE)
        v = &a->voice_ch;
    else {
        v = NULL;
        for (i = 0; i < OGS2_AUDIO_SE_SLOTS; i++)
            if (!a->se[i].active) {
                v = &a->se[i];
                break;
            }
        if (!v) { /* 满槽顶最旧 */
            v = &a->se[0];
            for (i = 1; i < OGS2_AUDIO_SE_SLOTS; i++)
                if (a->se[i].seq < v->seq)
                    v = &a->se[i];
        }
    }
    err = voice_start(v, kind, data, size, loop, fade_ms, ++a->seq_counter);
    audio_unlock(a);
    return err;
}

void ogs2_audio_stop(ogs2_audio *a, ogs2_audio_kind kind, int fade_ms)
{
    int i;
    if (!a)
        return;
    audio_lock(a);
    if (kind == OGS2_AUDIO_BGM)
        voice_stop(&a->bgm, fade_ms);
    else if (kind == OGS2_AUDIO_VOICE)
        voice_stop(&a->voice_ch, fade_ms);
    else
        for (i = 0; i < OGS2_AUDIO_SE_SLOTS; i++)
            voice_stop(&a->se[i], fade_ms);
    audio_unlock(a);
}

void ogs2_audio_stop_all(ogs2_audio *a)
{
    int i;
    if (!a)
        return;
    audio_lock(a);
    voice_clear(&a->bgm);
    voice_clear(&a->voice_ch);
    for (i = 0; i < OGS2_AUDIO_SE_SLOTS; i++)
        voice_clear(&a->se[i]);
    audio_unlock(a);
}

int ogs2_audio_playing(const ogs2_audio *a, ogs2_audio_kind kind)
{
    int i, playing = 0;
    if (!a)
        return 0;
    audio_lock((ogs2_audio *)a);
    if (kind == OGS2_AUDIO_BGM)
        playing = a->bgm.active;
    else if (kind == OGS2_AUDIO_VOICE)
        playing = a->voice_ch.active;
    else
        for (i = 0; i < OGS2_AUDIO_SE_SLOTS; i++)
            playing |= a->se[i].active;
    audio_unlock((ogs2_audio *)a);
    return playing;
}

static int clamp_vol(int vol)
{
    return vol < 0 ? 0 : vol > 100 ? 100 : vol;
}

void ogs2_audio_set_volume(ogs2_audio *a, ogs2_audio_kind kind, int vol)
{
    if (a && kind >= 0 && kind < 3)
        a->volume[kind] = clamp_vol(vol);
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
            v->pos = 0;
            frame = 0;
            frac = 0;
        }
        s0l = wav_sample(v, frame, 0);
        s0r = wav_sample(v, frame, 1);
        s1l = wav_sample(v, frame + 1, 0);
        s1r = wav_sample(v, frame + 1, 1);
    } else {
        if (!vorbis_ensure(v, frame)) {
            if (!v->loop || !stb_vorbis_seek_start(v->vorbis))
                return 0;
            v->pos = 0;
            v->vbuf_start = 0;
            v->vbuf_frames = 0;
            v->v_eof = 0;
            frame = 0;
            frac = 0;
            if (!vorbis_ensure(v, 0))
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
    return 1;
}

static void render_voice(ogs2_audio *a, voice *v, float *mix, size_t frames)
{
    float vol;
    size_t i;
    if (!v->active)
        return;
    vol = a->volume[v->kind] / 100.0f * (a->master / 100.0f);
    for (i = 0; i < frames; i++) {
        float l, r, g;
        if (!voice_next(v, &l, &r)) {
            voice_clear(v);
            return;
        }
        g = vol * v->gain;
        mix[i * 2] += l * g;
        mix[i * 2 + 1] += r * g;
    }
}

void ogs2_audio_render(ogs2_audio *a, int16_t *out, size_t frames)
{
    size_t i;
    int s, any = 0;
    if (!out || frames == 0)
        return;
    if (!a) {
        memset(out, 0, frames * 2 * sizeof(int16_t));
        return;
    }
    audio_lock(a);
    if (a->bgm.active || a->voice_ch.active)
        any = 1;
    for (s = 0; s < OGS2_AUDIO_SE_SLOTS && !any; s++)
        any = a->se[s].active;
    if (!any) { /* 静音快路径：只清零，不走混音 */
        audio_unlock(a);
        memset(out, 0, frames * 2 * sizeof(int16_t));
        return;
    }
    if (a->mix_cap < frames * 2) { /* scratch 只增不减，稳态零分配 */
        float *nm = (float *)realloc(a->mix, frames * 2 * sizeof(float));
        if (!nm) {
            audio_unlock(a);
            memset(out, 0, frames * 2 * sizeof(int16_t));
            return;
        }
        a->mix = nm;
        a->mix_cap = frames * 2;
    }
    memset(a->mix, 0, frames * 2 * sizeof(float));
    render_voice(a, &a->bgm, a->mix, frames);
    render_voice(a, &a->voice_ch, a->mix, frames);
    for (s = 0; s < OGS2_AUDIO_SE_SLOTS; s++)
        render_voice(a, &a->se[s], a->mix, frames);
    audio_unlock(a);
    for (i = 0; i < frames * 2; i++) {
        float x = a->mix[i];
        if (x > 1.0f)
            x = 1.0f;
        else if (x < -1.0f)
            x = -1.0f;
        out[i] = (int16_t)(x * 32767.0f);
    }
}
