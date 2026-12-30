#include "ogs2_lzss.h"

#include <stdlib.h>
#include <string.h>

#define OGS2_LZSS_WINDOW 0x1000u
#define OGS2_LZSS_MASK (OGS2_LZSS_WINDOW - 1u)
#define OGS2_LZSS_INIT_POS 0xFEEu
#define OGS2_LZSS_MIN_MATCH 3u
#define OGS2_LZSS_MAX_MATCH 18u

void ogs2_xor_inplace(uint8_t *buf, size_t len)
{
    size_t i;
    if (!buf)
        return;
    for (i = 0; i < len; i++)
        buf[i] = (uint8_t)(buf[i] ^ (i & 0xFFu));
}

ogs2_err ogs2_lzss_decompress(const uint8_t *src, size_t src_len,
                              uint8_t *dst, size_t dst_cap, size_t *out_len)
{
    uint8_t win[OGS2_LZSS_WINDOW];
    size_t pos = 0, out = 0;
    uint32_t wp = OGS2_LZSS_INIT_POS;
    uint32_t flags = 0;

    if (!src || !dst || !out_len)
        return OGS2_ERR_INVAL;
    *out_len = 0;
    memset(win, 0, sizeof(win));

    while (pos < src_len) {
        flags >>= 1;
        if (!(flags & 0x100u))
            flags = 0xFF00u | src[pos++];

        if (flags & 1u) {
            uint8_t b;
            if (pos >= src_len)
                return OGS2_ERR_TRUNCATED;
            if (out >= dst_cap)
                return OGS2_ERR_RANGE;
            b = src[pos++];
            dst[out++] = b;
            win[wp] = b;
            wp = (wp + 1u) & OGS2_LZSS_MASK;
        } else {
            uint32_t off, len, i;
            if (src_len - pos < 2)
                return OGS2_ERR_TRUNCATED;
            off = src[pos] | ((uint32_t)(src[pos + 1] & 0xF0u) << 4);
            len = (src[pos + 1] & 0x0Fu) + OGS2_LZSS_MIN_MATCH;
            pos += 2;
            if (len > dst_cap - out)
                return OGS2_ERR_RANGE;
            for (i = 0; i < len; i++) {
                uint8_t b = win[(off + i) & OGS2_LZSS_MASK];
                dst[out++] = b;
                win[wp] = b;
                wp = (wp + 1u) & OGS2_LZSS_MASK;
            }
        }
    }

    *out_len = out;
    return OGS2_OK;
}

/* ---------- 编码器（贪心，Okumura LZSS，与上面解码严格互逆） ----------
   虚拟流 V[t]=0（t<0，窗口初值全零）、src[t]（t>=0）。输出位置 i 的
   窗口槽为 (0xFEE+i)&0xFFF；引用绝对位置 p 等价于距离
   dist=((0xFEE+i-p)&0xFFF)，dist=0 等价 4096。匹配源字节为
   V[i+k-dist]（重叠时即本匹配先前产出的字节，与解码逐字节一致）。
   三字节哈希链找最近候选，链长上限防退化；无结束标记（原版同）。 */

#define LZSS_HASH_BITS 15
#define LZSS_HASH_SIZE (1u << LZSS_HASH_BITS)
#define LZSS_CHAIN_MAX 64
/* 预置的负位置个数：足够覆盖开头零串的 18 字节匹配 */
#define LZSS_SEED_POS 18

typedef struct lzss_writer {
    uint8_t *dst;
    size_t cap;
    size_t pos;
    int overflow;
} lzss_writer;

static void lzss_put(lzss_writer *w, uint8_t b)
{
    if (w->dst) {
        if (w->pos < w->cap)
            w->dst[w->pos] = b;
        else
            w->overflow = 1;
    }
    w->pos++;
}

static uint8_t lzss_vbyte(const uint8_t *src, long t)
{
    return t < 0 ? 0 : src[t];
}

static uint32_t lzss_hash(const uint8_t *src, long t)
{
    uint32_t v = ((uint32_t)lzss_vbyte(src, t) << 16) |
                 ((uint32_t)lzss_vbyte(src, t + 1) << 8) |
                 (uint32_t)lzss_vbyte(src, t + 2);
    return (v * 2654435761u) >> (32 - LZSS_HASH_BITS);
}

ogs2_err ogs2_lzss_compress(const uint8_t *src, size_t src_len,
                            uint8_t *dst, size_t dst_cap, size_t *out_len)
{
    lzss_writer w;
    int32_t *head = NULL; /* 哈希 -> 最近位置（虚拟流下标） */
    int32_t *prev = NULL; /* 位置+LZSS_SEED_POS -> 前一同哈希位置 */
    size_t i = 0;
    /* 一组 8 项先攒后写：标志字节在前（LSB 先行） */
    uint8_t group[1 + 8 * 2];
    int group_items = 0;
    size_t group_len = 1;

    if (!out_len || (!src && src_len > 0))
        return OGS2_ERR_INVAL;
    *out_len = 0;
    w.dst = dst;
    w.cap = dst_cap;
    w.pos = 0;
    w.overflow = 0;
    if (src_len == 0)
        return OGS2_OK;

    head = (int32_t *)malloc(LZSS_HASH_SIZE * sizeof(int32_t));
    prev = (int32_t *)malloc((src_len + LZSS_SEED_POS) * sizeof(int32_t));
    if (!head || !prev) {
        free(head);
        free(prev);
        return OGS2_ERR_NOMEM;
    }
    {
        uint32_t h;
        long t;
        for (h = 0; h < LZSS_HASH_SIZE; h++)
            head[h] = -LZSS_SEED_POS - 1; /* 空链哨兵（距离必超窗） */
        for (t = -LZSS_SEED_POS; t < 0; t++) {
            uint32_t hh = lzss_hash(src, t);
            prev[t + LZSS_SEED_POS] = head[hh];
            head[hh] = (int32_t)t;
        }
    }

    group[0] = 0;
    while (i < src_len) {
        size_t best_len = 0;
        long best_dist = 0;
        size_t remain = src_len - i;
        size_t advance, k;

        if (remain >= OGS2_LZSS_MIN_MATCH) {
            uint32_t hh = lzss_hash(src, (long)i);
            long cand = head[hh];
            int chain = 0;
            size_t max_len = remain < OGS2_LZSS_MAX_MATCH
                                 ? remain : OGS2_LZSS_MAX_MATCH;
            while (cand >= -LZSS_SEED_POS &&
                   cand >= (long)i - (long)OGS2_LZSS_WINDOW &&
                   chain < LZSS_CHAIN_MAX) {
                long dist = (long)i - cand;
                size_t len = 0;
                if (dist >= 1) {
                    while (len < max_len &&
                           src[i + len] ==
                               lzss_vbyte(src, (long)(i + len) - dist))
                        len++;
                    if (len > best_len) {
                        best_len = len;
                        best_dist = dist;
                        if (len >= max_len)
                            break;
                    }
                }
                cand = prev[cand + LZSS_SEED_POS];
                chain++;
            }
        }

        if (best_len >= OGS2_LZSS_MIN_MATCH) {
            uint32_t p = (OGS2_LZSS_INIT_POS + (uint32_t)i -
                          (uint32_t)best_dist) & OGS2_LZSS_MASK;
            group[group_len++] = (uint8_t)(p & 0xFFu);
            group[group_len++] = (uint8_t)(((p >> 4) & 0xF0u) |
                                           (best_len - OGS2_LZSS_MIN_MATCH));
            advance = best_len;
        } else {
            group[0] |= (uint8_t)(1u << group_items);
            group[group_len++] = src[i];
            advance = 1;
        }
        group_items++;
        if (group_items == 8) {
            for (k = 0; k < group_len; k++)
                lzss_put(&w, group[k]);
            group[0] = 0;
            group_items = 0;
            group_len = 1;
        }
        /* 推进位置全部入链（解码窗口逐字节填充，匹配内位置同样可引） */
        for (k = 0; k < advance; k++) {
            long t = (long)(i + k);
            if (t + 2 < (long)src_len) {
                uint32_t hh = lzss_hash(src, t);
                prev[t + LZSS_SEED_POS] = head[hh];
                head[hh] = (int32_t)t;
            }
        }
        i += advance;
    }
    if (group_items > 0) {
        size_t k;
        for (k = 0; k < group_len; k++)
            lzss_put(&w, group[k]);
    }
    free(head);
    free(prev);
    *out_len = w.pos;
    return w.overflow ? OGS2_ERR_RANGE : OGS2_OK;
}
