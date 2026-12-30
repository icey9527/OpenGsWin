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

/* ---------- 编码器（奥村 LZSS 二叉树搜索，与原版逐字节一致） ----------
   真实存档段验证（System G / data V/S / backlog 共 7 段）：原版即
   经典 Okumura LZSS.C 形态（N=4096、F=18、THRESHOLD=2、r=N-F、
   标志 LSB 先行），但窗口初值全零（原作空格填充）；开头零串首个
   匹配引用 r-F=0xFDC（距离 18）即此形态指纹。贪心哈希链编码虽
   与解码互逆，匹配选择与原版不同（段长 +2..+174），故按原版
   InsertNode/DeleteNode 树搜索复刻，输出与原版逐字节相同。 */

#define LZSS_F 18u
#define LZSS_THRESHOLD 2u
#define LZSS_NIL OGS2_LZSS_WINDOW /* 4096，树空节点 */

typedef struct lzss_enc {
    uint8_t text[OGS2_LZSS_WINDOW + LZSS_F - 1];
    int32_t lson[OGS2_LZSS_WINDOW + 1];
    int32_t rson[OGS2_LZSS_WINDOW + 257];
    int32_t dad[OGS2_LZSS_WINDOW + 1];
    int32_t match_pos;
    uint32_t match_len;
} lzss_enc;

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

static void lzss_insert_node(lzss_enc *e, int32_t r)
{
    int cmp = 1;
    int32_t p = (int32_t)OGS2_LZSS_WINDOW + 1 + e->text[r];
    e->rson[r] = e->lson[r] = LZSS_NIL;
    e->match_len = 0;
    for (;;) {
        if (cmp >= 0) {
            if (e->rson[p] != LZSS_NIL)
                p = e->rson[p];
            else {
                e->rson[p] = r;
                e->dad[r] = p;
                return;
            }
        } else {
            if (e->lson[p] != LZSS_NIL)
                p = e->lson[p];
            else {
                e->lson[p] = r;
                e->dad[r] = p;
                return;
            }
        }
        {
            uint32_t i;
            for (i = 1; i < LZSS_F; i++) {
                cmp = (int)e->text[r + (int32_t)i] -
                      (int)e->text[p + (int32_t)i];
                if (cmp != 0)
                    break;
            }
            if (i > e->match_len) {
                e->match_pos = p;
                e->match_len = i;
                if (i >= LZSS_F)
                    break;
            }
        }
    }
    e->dad[r] = e->dad[p];
    e->lson[r] = e->lson[p];
    e->rson[r] = e->rson[p];
    e->dad[e->lson[p]] = r;
    e->dad[e->rson[p]] = r;
    if (e->rson[e->dad[p]] == p)
        e->rson[e->dad[p]] = r;
    else
        e->lson[e->dad[p]] = r;
    e->dad[p] = LZSS_NIL; /* p 被 r 顶替出树 */
}

static void lzss_delete_node(lzss_enc *e, int32_t p)
{
    int32_t q;
    if (e->dad[p] == LZSS_NIL)
        return; /* 不在树中 */
    if (e->rson[p] == LZSS_NIL)
        q = e->lson[p];
    else if (e->lson[p] == LZSS_NIL)
        q = e->rson[p];
    else {
        q = e->lson[p];
        if (e->rson[q] != LZSS_NIL) {
            do {
                q = e->rson[q];
            } while (e->rson[q] != LZSS_NIL);
            e->rson[e->dad[q]] = e->lson[q];
            e->dad[e->lson[q]] = e->dad[q];
            e->lson[q] = e->lson[p];
            e->dad[e->lson[p]] = q;
        }
        e->rson[q] = e->rson[p];
        e->dad[e->rson[p]] = q;
    }
    e->dad[q] = e->dad[p];
    if (e->rson[e->dad[p]] == p)
        e->rson[e->dad[p]] = q;
    else
        e->lson[e->dad[p]] = q;
    e->dad[p] = LZSS_NIL;
}

ogs2_err ogs2_lzss_compress(const uint8_t *src, size_t src_len,
                            uint8_t *dst, size_t dst_cap, size_t *out_len)
{
    lzss_writer w;
    lzss_enc *e;
    uint8_t code[1 + 8 * 2];
    int32_t s = 0, r = (int32_t)(OGS2_LZSS_WINDOW - LZSS_F);
    size_t len, pos, i;
    int code_ptr = 1, mask = 1;

    if (!out_len || (!src && src_len > 0))
        return OGS2_ERR_INVAL;
    *out_len = 0;
    w.dst = dst;
    w.cap = dst_cap;
    w.pos = 0;
    w.overflow = 0;
    if (src_len == 0)
        return OGS2_OK;
    e = (lzss_enc *)calloc(1, sizeof(*e)); /* 窗口初值全零（原版） */
    if (!e)
        return OGS2_ERR_NOMEM;
    for (i = OGS2_LZSS_WINDOW + 1; i < OGS2_LZSS_WINDOW + 257; i++)
        e->rson[i] = LZSS_NIL;
    for (i = 0; i < OGS2_LZSS_WINDOW; i++)
        e->dad[i] = LZSS_NIL;
    code[0] = 0;
    len = src_len < LZSS_F ? src_len : LZSS_F;
    memcpy(e->text + r, src, len);
    pos = len;
    for (i = 1; i <= LZSS_F; i++)
        lzss_insert_node(e, r - (int32_t)i);
    lzss_insert_node(e, r);
    for (;;) {
        uint32_t ml = e->match_len;
        uint32_t last;
        size_t k;
        if (ml > len)
            ml = (uint32_t)len;
        if (ml <= LZSS_THRESHOLD) {
            ml = 1;
            code[0] |= (uint8_t)mask;
            code[code_ptr++] = e->text[r];
        } else {
            code[code_ptr++] = (uint8_t)(e->match_pos & 0xFF);
            code[code_ptr++] =
                (uint8_t)(((e->match_pos >> 4) & 0xF0) |
                          (ml - (LZSS_THRESHOLD + 1)));
        }
        mask <<= 1;
        if (mask == 0x100) {
            for (k = 0; k < (size_t)code_ptr; k++)
                lzss_put(&w, code[k]);
            code[0] = 0;
            code_ptr = 1;
            mask = 1;
        }
        last = ml;
        for (k = 0; k < last; k++) {
            uint8_t c;
            if (pos >= src_len)
                break;
            c = src[pos++];
            lzss_delete_node(e, s);
            e->text[s] = c;
            if (s < (int32_t)LZSS_F - 1)
                e->text[s + (int32_t)OGS2_LZSS_WINDOW] = c;
            s = (s + 1) & (int32_t)OGS2_LZSS_MASK;
            r = (r + 1) & (int32_t)OGS2_LZSS_MASK;
            lzss_insert_node(e, r);
        }
        while (k < last) {
            lzss_delete_node(e, s);
            s = (s + 1) & (int32_t)OGS2_LZSS_MASK;
            r = (r + 1) & (int32_t)OGS2_LZSS_MASK;
            if (--len)
                lzss_insert_node(e, r);
            k++;
        }
        if (len == 0)
            break;
    }
    if (code_ptr > 1) {
        size_t k;
        for (k = 0; k < (size_t)code_ptr; k++)
            lzss_put(&w, code[k]);
    }
    free(e);
    *out_len = w.pos;
    return w.overflow ? OGS2_ERR_RANGE : OGS2_OK;
}
