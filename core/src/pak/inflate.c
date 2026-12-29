/* raw DEFLATE (RFC1951) 解码：重打包格式用。C99、全边界检查、
   无分配（调用方给输出缓冲）。只解不压，压缩在 tools/repack.py。 */
#include "ogs2_inflate.h"

#include <string.h>

typedef struct bitreader {
    const uint8_t *data;
    size_t size;
    size_t pos;   /* 字节位置 */
    uint32_t bits;
    int nbits;
} bitreader;

static int br_bits(bitreader *br, int n)
{
    while (br->nbits < n) {
        if (br->pos >= br->size)
            return -1;
        br->bits |= (uint32_t)br->data[br->pos++] << br->nbits;
        br->nbits += 8;
    }
    {
        int v = (int)(br->bits & ((1u << n) - 1u));
        br->bits >>= n;
        br->nbits -= n;
        return v;
    }
}

#define MAX_CODES 288
typedef struct huffman {
    uint16_t counts[16];
    uint16_t symbols[MAX_CODES];
} huffman;

static int huff_build(huffman *h, const uint8_t *lengths, int n)
{
    int i, len, offs[16];
    memset(h->counts, 0, sizeof(h->counts));
    for (i = 0; i < n; i++)
        h->counts[lengths[i]]++;
    if (h->counts[0] == n)
        return -1;
    /* 过订阅检查 */
    {
        int left = 1;
        for (len = 1; len < 16; len++) {
            left <<= 1;
            left -= h->counts[len];
            if (left < 0)
                return -1;
        }
    }
    offs[1] = 0;
    for (len = 1; len < 15; len++)
        offs[len + 1] = offs[len] + h->counts[len];
    for (i = 0; i < n; i++)
        if (lengths[i])
            h->symbols[offs[lengths[i]]++] = (uint16_t)i;
    return 0;
}

static int huff_decode(bitreader *br, const huffman *h)
{
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len < 16; len++) {
        int bit = br_bits(br, 1);
        int count;
        if (bit < 0)
            return -1;
        code |= bit;
        count = h->counts[len];
        if (code - first < count)
            return h->symbols[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

static const uint16_t len_base[29] = {
    3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,
    131,163,195,227,258
};
static const uint8_t len_extra[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
};
static const uint16_t dist_base[30] = {
    1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,
    1537,2049,3073,4097,6145,8193,12289,16385,24577
};
static const uint8_t dist_extra[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
};

ogs2_err ogs2_inflate(const uint8_t *data, size_t size,
                      uint8_t *out, size_t out_size, size_t *out_len)
{
    bitreader br;
    size_t produced = 0;
    int final_block = 0;

    if (!data || !out)
        return OGS2_ERR_INVAL;
    br.data = data; br.size = size; br.pos = 0; br.bits = 0; br.nbits = 0;

    while (!final_block) {
        int type;
        final_block = br_bits(&br, 1);
        type = br_bits(&br, 2);
        if (final_block < 0 || type < 0)
            return OGS2_ERR_TRUNCATED;
        if (type == 0) {
            uint32_t len, nlen;
            br.bits = 0; br.nbits = 0; /* 对齐字节 */
            if (br.pos + 4 > br.size)
                return OGS2_ERR_TRUNCATED;
            len = br.data[br.pos] | (br.data[br.pos + 1] << 8);
            nlen = br.data[br.pos + 2] | (br.data[br.pos + 3] << 8);
            br.pos += 4;
            if (len != (nlen ^ 0xFFFFu))
                return OGS2_ERR_FORMAT;
            if (br.pos + len > br.size || produced + len > out_size)
                return OGS2_ERR_TRUNCATED;
            memcpy(out + produced, br.data + br.pos, len);
            br.pos += len;
            produced += len;
        } else if (type == 1 || type == 2) {
            huffman lit, dist;
            uint8_t lengths[MAX_CODES + 32];
            int nlit, ndist, i;
            if (type == 1) {
                nlit = 288; ndist = 32;
                for (i = 0; i < 144; i++) lengths[i] = 8;
                for (; i < 256; i++) lengths[i] = 9;
                for (; i < 280; i++) lengths[i] = 7;
                for (; i < 288; i++) lengths[i] = 8;
                for (i = 0; i < 32; i++) lengths[288 + i] = 5;
            } else {
                static const uint8_t order[19] = {
                    16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
                };
                uint8_t clen[19];
                huffman ch;
                int hclen;
                nlit = br_bits(&br, 5) + 257;
                ndist = br_bits(&br, 5) + 1;
                hclen = br_bits(&br, 4) + 4;
                if (nlit > 288 || ndist > 32 || hclen > 19)
                    return OGS2_ERR_FORMAT;
                memset(clen, 0, sizeof(clen));
                for (i = 0; i < hclen; i++) {
                    int v = br_bits(&br, 3);
                    if (v < 0)
                        return OGS2_ERR_TRUNCATED;
                    clen[order[i]] = (uint8_t)v;
                }
                if (huff_build(&ch, clen, 19) != 0)
                    return OGS2_ERR_FORMAT;
                i = 0;
                while (i < nlit + ndist) {
                    int sym = huff_decode(&br, &ch);
                    if (sym < 0)
                        return OGS2_ERR_FORMAT;
                    if (sym < 16) {
                        lengths[i++] = (uint8_t)sym;
                    } else if (sym == 16) {
                        int rep, prev;
                        if (i == 0)
                            return OGS2_ERR_FORMAT;
                        rep = br_bits(&br, 2) + 3;
                        prev = lengths[i - 1];
                        if (i + rep > nlit + ndist)
                            return OGS2_ERR_FORMAT;
                        while (rep--) lengths[i++] = (uint8_t)prev;
                    } else if (sym == 17) {
                        int rep = br_bits(&br, 3) + 3;
                        if (i + rep > nlit + ndist)
                            return OGS2_ERR_FORMAT;
                        while (rep--) lengths[i++] = 0;
                    } else {
                        int rep = br_bits(&br, 7) + 11;
                        if (i + rep > nlit + ndist)
                            return OGS2_ERR_FORMAT;
                        while (rep--) lengths[i++] = 0;
                    }
                }
            }
            if (huff_build(&lit, lengths, nlit) != 0 ||
                huff_build(&dist, lengths + nlit, ndist) != 0)
                return OGS2_ERR_FORMAT;
            for (;;) {
                int sym = huff_decode(&br, &lit);
                if (sym < 0)
                    return OGS2_ERR_FORMAT;
                if (sym < 256) {
                    if (produced >= out_size)
                        return OGS2_ERR_RANGE;
                    out[produced++] = (uint8_t)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257, length, dsym, distance, k;
                    if (li >= 29)
                        return OGS2_ERR_FORMAT;
                    length = len_base[li];
                    if (len_extra[li]) {
                        int e = br_bits(&br, len_extra[li]);
                        if (e < 0)
                            return OGS2_ERR_TRUNCATED;
                        length += e;
                    }
                    dsym = huff_decode(&br, &dist);
                    if (dsym < 0 || dsym >= 30)
                        return OGS2_ERR_FORMAT;
                    distance = dist_base[dsym];
                    if (dist_extra[dsym]) {
                        int e = br_bits(&br, dist_extra[dsym]);
                        if (e < 0)
                            return OGS2_ERR_TRUNCATED;
                        distance += e;
                    }
                    if ((size_t)distance > produced ||
                        produced + (size_t)length > out_size)
                        return OGS2_ERR_RANGE;
                    for (k = 0; k < length; k++) {
                        out[produced] = out[produced - distance];
                        produced++;
                    }
                }
            }
        } else {
            return OGS2_ERR_FORMAT;
        }
    }
    if (out_len)
        *out_len = produced;
    return produced == out_size ? OGS2_OK : OGS2_ERR_FORMAT;
}
