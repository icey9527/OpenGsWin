#include "ogs2_lzss.h"

#include <string.h>

#define OGS2_LZSS_WINDOW 0x1000u
#define OGS2_LZSS_MASK (OGS2_LZSS_WINDOW - 1u)
#define OGS2_LZSS_INIT_POS 0xFEEu
#define OGS2_LZSS_MIN_MATCH 3u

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
