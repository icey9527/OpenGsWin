#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_audio.h"
#include "ogg_sample.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v)
{
    wr16(p, (uint16_t)v);
    wr16(p + 2, (uint16_t)(v >> 16));
}

/* 生成 16-bit PCM WAVE：rate 采样率、channels 声道、frames 帧正弦。 */
static uint8_t *make_wav(int rate, int channels, int frames, int amp,
                         size_t *out_size)
{
    size_t data_bytes = (size_t)frames * channels * 2;
    uint8_t *buf = (uint8_t *)malloc(44 + data_bytes);
    int i, ch;
    memcpy(buf, "RIFF", 4);
    wr32(buf + 4, (uint32_t)(36 + data_bytes));
    memcpy(buf + 8, "WAVEfmt ", 8);
    wr32(buf + 16, 16);
    wr16(buf + 20, 1);
    wr16(buf + 22, (uint16_t)channels);
    wr32(buf + 24, (uint32_t)rate);
    wr32(buf + 28, (uint32_t)(rate * channels * 2));
    wr16(buf + 32, (uint16_t)(channels * 2));
    wr16(buf + 34, 16);
    memcpy(buf + 36, "data", 4);
    wr32(buf + 40, (uint32_t)data_bytes);
    for (i = 0; i < frames; i++)
        for (ch = 0; ch < channels; ch++) {
            double t = (double)i / rate;
            int16_t s = (int16_t)(amp * sin(2 * 3.14159265 * 440 * t));
            wr16(buf + 44 + ((size_t)i * channels + ch) * 2, (uint16_t)s);
        }
    *out_size = 44 + data_bytes;
    return buf;
}

static long peak(const int16_t *pcm, size_t frames)
{
    long m = 0;
    size_t i;
    for (i = 0; i < frames * 2; i++) {
        long v = pcm[i] < 0 ? -(long)pcm[i] : pcm[i];
        if (v > m)
            m = v;
    }
    return m;
}

static long peak_ch(const int16_t *pcm, size_t frames, int ch)
{
    long m = 0;
    size_t i;
    for (i = 0; i < frames; i++) {
        long v = pcm[i * 2 + ch] < 0 ? -(long)pcm[i * 2 + ch]
                                     : pcm[i * 2 + ch];
        if (v > m)
            m = v;
    }
    return m;
}

int main(void)
{
    ogs2_audio *a = ogs2_audio_new();
    static int16_t pcm[44100 * 2];
    uint8_t *wav;
    size_t wav_size;
    CHECK(a != NULL);

    /* 静音渲染 */
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak(pcm, 4410) == 0);
    CHECK(!ogs2_audio_playing(a, OGS2_AUDIO_BGM));

    /* WAVE BGM 循环：22050Hz 0.25s，渲染 1s 应一直有声（循环+重采样） */
    wav = make_wav(22050, 1, 5512, 16000, &wav_size);
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_BGM, wav, wav_size, 1, 0) == OGS2_OK);
    CHECK(ogs2_audio_playing(a, OGS2_AUDIO_BGM));
    ogs2_audio_render(a, pcm, 44100);
    CHECK(peak(pcm, 44100) > 8000);
    CHECK(ogs2_audio_playing(a, OGS2_AUDIO_BGM)); /* 循环未停 */
    /* 淡出停止 */
    ogs2_audio_stop(a, OGS2_AUDIO_BGM, 100);
    ogs2_audio_render(a, pcm, 44100);
    CHECK(!ogs2_audio_playing(a, OGS2_AUDIO_BGM));
    CHECK(peak(pcm + 22050 * 2, 22050) == 0);
    free(wav);

    /* SE 多路 + 播完自动停 */
    wav = make_wav(44100, 2, 4410, 12000, &wav_size); /* 0.1s */
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, wav, wav_size, 0, 0) == OGS2_OK);
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, wav, wav_size, 0, 0) == OGS2_OK);
    CHECK(ogs2_audio_playing(a, OGS2_AUDIO_SE));
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak(pcm, 4410) > 8000);
    ogs2_audio_render(a, pcm, 44100);
    CHECK(!ogs2_audio_playing(a, OGS2_AUDIO_SE));
    free(wav);

    /* 音量：主音量 0 静音，分路音量生效 */
    wav = make_wav(44100, 1, 44100, 16000, &wav_size);
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_VOICE, wav, wav_size, 0, 0) == OGS2_OK);
    ogs2_audio_set_master_volume(a, 0);
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak(pcm, 4410) == 0);
    ogs2_audio_set_master_volume(a, 100);
    /* 原版增益：cfg=-40、脚本vol=0 -> SetVolume(-1200)= -12dB，
       峰值 16000*10^(-12/20)≈4019 */
    ogs2_audio_set_cfg_volume(a, OGS2_AUDIO_VOICE, -40);
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak(pcm, 4410) > 3600 && peak(pcm, 4410) < 4400);
    ogs2_audio_set_cfg_volume(a, OGS2_AUDIO_VOICE, 0);
    ogs2_audio_stop_all(a);
    CHECK(!ogs2_audio_playing(a, OGS2_AUDIO_VOICE));
    free(wav);

    /* OGG Vorbis 流式解码（合成样本） */
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_BGM, ogg_sample,
                          sizeof(ogg_sample), 0, 0) == OGS2_OK);
    ogs2_audio_render(a, pcm, 22050); /* 0.5s 源 22050Hz，渲染 0.5s */
    CHECK(peak(pcm, 22050) > 4000);
    ogs2_audio_render(a, pcm, 44100);
    CHECK(!ogs2_audio_playing(a, OGS2_AUDIO_BGM)); /* 非循环播完 */
    /* OGG 循环 */
    CHECK(ogs2_audio_play(a, OGS2_AUDIO_BGM, ogg_sample,
                          sizeof(ogg_sample), 1, 0) == OGS2_OK);
    ogs2_audio_render(a, pcm, 44100);
    CHECK(ogs2_audio_playing(a, OGS2_AUDIO_BGM));
    CHECK(peak(pcm + 33075 * 2, 11025) > 1000); /* 第二圈仍有声 */
    ogs2_audio_stop_all(a);

    /* 通道增益/声像/淡变（原版 DirectSound 0.01dB 语义） */
    wav = make_wav(44100, 1, 44100, 16000, &wav_size);
    ogs2_audio_set_cfg_volume(a, OGS2_AUDIO_SE, 0);
    /* 脚本 vol=100 -> -10dB；pan=+10000 -> 左声道 -100dB 近静音 */
    CHECK(ogs2_audio_play_chan(a, OGS2_AUDIO_SE, 2, wav, wav_size,
                               1, 100, 10000, 0) == OGS2_OK);
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak_ch(pcm, 4410, 1) > 4500 && peak_ch(pcm, 4410, 1) < 5600);
    CHECK(peak_ch(pcm, 4410, 0) < 10);
    CHECK(ogs2_audio_chan_vol(a, OGS2_AUDIO_SE, 2) == 100);
    CHECK(ogs2_audio_chan_pan(a, OGS2_AUDIO_SE, 2) == 10000);
    /* 音量淡变：槽字段立即=目标；渲染 100ms 后可听值到达 */
    ogs2_audio_fade_chan(a, OGS2_AUDIO_SE, 2, 0, 0, 100);
    CHECK(ogs2_audio_chan_vol(a, OGS2_AUDIO_SE, 2) == 0);
    ogs2_audio_render(a, pcm, 4410);
    CHECK(peak_ch(pcm + 4000 * 2, 410, 1) > 14000);
    /* 中途再淡变以旧目标为起点：先淡到 200（1s），未渲染即改淡回 0，
       起点应为 200 而非当前可听 0，首帧近静音 */
    ogs2_audio_fade_chan(a, OGS2_AUDIO_SE, 2, 0, 200, 1000);
    ogs2_audio_fade_chan(a, OGS2_AUDIO_SE, 2, 0, 0, 1000);
    ogs2_audio_render(a, pcm, 441);
    CHECK(peak_ch(pcm, 441, 1) < 3000);
    ogs2_audio_stop_chan(a, OGS2_AUDIO_SE, 2);
    /* 未播通道淡变只登记槽，不产生声音 */
    ogs2_audio_fade_chan(a, OGS2_AUDIO_SE, 3, 0, 55, 100);
    CHECK(ogs2_audio_chan_vol(a, OGS2_AUDIO_SE, 3) == 55);
    CHECK(!ogs2_audio_playing_chan(a, OGS2_AUDIO_SE, 3));
    /* dur<=0 按原版 1000ms */
    CHECK(ogs2_audio_play_chan(a, OGS2_AUDIO_SE, 3, wav, wav_size,
                               1, 0, 0, 0) == OGS2_OK);
    ogs2_audio_fade_chan(a, OGS2_AUDIO_SE, 3, 0, 100, 0);
    ogs2_audio_render(a, pcm, 4410); /* 100ms 后仅走完 1/10 */
    CHECK(peak_ch(pcm + 4000 * 2, 410, 1) > 12000);
    ogs2_audio_stop_all(a);
    /* SE 满槽顶最旧：填满 0..4 后再播，通道 0 被顶、其余保留 */
    {
        int i;
        for (i = 0; i < 5; i++)
            CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, wav, wav_size,
                                  1, 0) == OGS2_OK);
        CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, wav, wav_size,
                              1, 0) == OGS2_OK);
        for (i = 0; i < 5; i++)
            CHECK(ogs2_audio_playing_chan(a, OGS2_AUDIO_SE, i));
        CHECK(!ogs2_audio_playing_chan(a, OGS2_AUDIO_SE,
                                       OGS2_AUDIO_UI_SE_CHAN));
        ogs2_audio_stop_all(a);
    }
    /* skip 淡变只登记槽：可听声像不变，槽值更新（下次淡变起点） */
    {
        uint8_t *w2 = make_wav(44100, 1, 44100, 16000, &wav_size);
        CHECK(ogs2_audio_play_chan(a, OGS2_AUDIO_SE, 0, w2, wav_size,
                                   1, 0, 0, 0) == OGS2_OK);
        ogs2_audio_set_chan_slot(a, OGS2_AUDIO_SE, 0, -10000, -6000);
        CHECK(ogs2_audio_chan_pan(a, OGS2_AUDIO_SE, 0) == -10000);
        CHECK(ogs2_audio_chan_vol(a, OGS2_AUDIO_SE, 0) == -6000);
        ogs2_audio_render(a, pcm, 4410);
        /* 可听仍居中：左右峰值接近（若误改可听则右声道近零） */
        CHECK(peak_ch(pcm, 4410, 1) > peak_ch(pcm, 4410, 0) / 2);
        ogs2_audio_stop_all(a);
        /* 预览音按 cfg 类别取音量：BGM cfg 静音偏移时预览近无声，
           SE 类别则正常（滑杆预览 FUN_00417c30） */
        ogs2_audio_set_cfg_volume(a, OGS2_AUDIO_BGM, -10000);
        ogs2_audio_set_cfg_volume(a, OGS2_AUDIO_SE, 0);
        CHECK(ogs2_audio_play_preview(a, OGS2_AUDIO_BGM, w2,
                                      wav_size) == OGS2_OK);
        ogs2_audio_render(a, pcm, 4410);
        CHECK(peak(pcm, 4410) < 100);
        CHECK(ogs2_audio_play_preview(a, OGS2_AUDIO_SE, w2,
                                      wav_size) == OGS2_OK);
        ogs2_audio_render(a, pcm, 4410);
        /* UI 音额外 -10dB：有声但明显轻于满幅（按钮太吵修复） */
        CHECK(peak(pcm, 4410) > 2000);
        CHECK(peak(pcm, 4410) < 9000);
        ogs2_audio_stop_all(a);
        free(w2);
    }
    free(wav);

    /* 坏数据被拒不崩 */
    {
        const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8};
        const uint8_t ogg_junk[] = {'O', 'g', 'g', 'S', 0, 0, 0, 0};
        CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, junk, sizeof(junk),
                              0, 0) == OGS2_ERR_FORMAT);
        CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, ogg_junk, sizeof(ogg_junk),
                              0, 0) == OGS2_ERR_FORMAT);
        CHECK(ogs2_audio_play(a, OGS2_AUDIO_SE, NULL, 0, 0, 0) ==
              OGS2_ERR_INVAL);
    }

    ogs2_audio_free(a);
    if (failures) {
        printf("audio_test: %d failures\n", failures);
        return 1;
    }
    printf("audio_test: ok\n");
    return 0;
}
