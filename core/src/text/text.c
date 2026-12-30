#include "ogs2_text.h"

#include <stdlib.h>
#include <string.h>

#include "../common/ogs2_endian.h"

static int is_lead_cp932(uint8_t b)
{
    return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC);
}
static int is_lead_cp936(uint8_t b)
{
    return b >= 0x81 && b <= 0xFE;
}

uint32_t ogs2_text_decode_next(ogs2_text_encoding enc, const uint8_t *s,
                               size_t len, size_t *advance)
{
    uint8_t b;
    if (advance)
        *advance = 1;
    if (!s || len == 0)
        return 0;
    b = s[0];
    if (enc == OGS2_ENCODING_UTF8) {
        uint32_t cp;
        int need, i;
        if (b < 0x80)
            return b;
        if ((b & 0xE0) == 0xC0) { need = 1; cp = b & 0x1F; }
        else if ((b & 0xF0) == 0xE0) { need = 2; cp = b & 0x0F; }
        else if ((b & 0xF8) == 0xF0) { need = 3; cp = b & 0x07; }
        else return 0xFFFD;
        if (len < (size_t)need + 1)
            return 0xFFFD;
        for (i = 1; i <= need; i++) {
            if ((s[i] & 0xC0) != 0x80)
                return 0xFFFD;
            cp = (cp << 6) | (s[i] & 0x3F);
        }
        if (advance)
            *advance = (size_t)need + 1;
        return cp;
    }
    if (b < 0x80 || (enc == OGS2_ENCODING_CP932 && b >= 0xA1 && b <= 0xDF))
        return b; /* ASCII / 半角片假名单字节 */
    if ((enc == OGS2_ENCODING_CP932 && is_lead_cp932(b)) ||
        (enc == OGS2_ENCODING_CP936 && is_lead_cp936(b))) {
        if (len >= 2 && s[1] >= 0x40 && s[1] != 0x7F) {
            if (advance)
                *advance = 2;
            return ((uint32_t)b << 8) | s[1];
        }
        return 0xFFFD;
    }
    return 0xFFFD;
}

size_t ogs2_text_count(ogs2_text_encoding enc, const uint8_t *s, size_t len)
{
    size_t pos = 0, count = 0;
    while (pos < len) {
        size_t adv = 1;
        ogs2_text_decode_next(enc, s + pos, len - pos, &adv);
        if (adv == 0)
            adv = 1;
        pos += adv;
        count++;
    }
    return count;
}

ogs2_err ogs2_atlas_load(const uint8_t *data, size_t size, ogs2_atlas *atlas)
{
    uint32_t w, h, count;
    size_t index_off = 32, pixels_off;
    if (!data || !atlas)
        return OGS2_ERR_INVAL;
    memset(atlas, 0, sizeof(*atlas));
    if (size < 32 || memcmp(data, "OGS2ATLAS1", 10) != 0)
        return OGS2_ERR_FORMAT;
    w = ogs2_rd32(data + 12);
    h = ogs2_rd32(data + 16);
    count = ogs2_rd32(data + 20);
    if (w == 0 || h == 0 || w > 256 || h > 256 || count > 65536)
        return OGS2_ERR_FORMAT;
    pixels_off = index_off + (size_t)count * 8;
    if (pixels_off > size || (size_t)count * w * h > size - pixels_off)
        return OGS2_ERR_TRUNCATED;
    atlas->data = (uint8_t *)malloc(size);
    if (!atlas->data)
        return OGS2_ERR_NOMEM;
    memcpy(atlas->data, data, size);
    atlas->size = size;
    atlas->glyph_w = (int)w;
    atlas->glyph_h = (int)h;
    atlas->count = count;
    atlas->index = atlas->data + index_off;
    atlas->pixels = atlas->data + pixels_off;
    return OGS2_OK;
}

void ogs2_atlas_free(ogs2_atlas *atlas)
{
    if (!atlas)
        return;
    free(atlas->data);
    memset(atlas, 0, sizeof(*atlas));
}

static const uint8_t *atlas_glyph(const ogs2_atlas *atlas, uint32_t key)
{
    uint32_t lo = 0, hi;
    if (!atlas || !atlas->data)
        return NULL;
    hi = atlas->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t k = ogs2_rd32(atlas->index + (size_t)mid * 8);
        if (k == key) {
            uint32_t off = ogs2_rd32(atlas->index + (size_t)mid * 8 + 4);
            if ((size_t)off + (size_t)atlas->glyph_w * atlas->glyph_h >
                atlas->size - (size_t)(atlas->pixels - atlas->data))
                return NULL;
            return atlas->pixels + off;
        }
        if (k < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static void blend_px(ogs2_fb *fb, int x, int y, uint16_t color, int alpha)
{
    uint16_t dst;
    int r, g, b, dr, dg, db;
    if (x < 0 || y < 0 || x >= fb->width || y >= fb->height || alpha <= 0)
        return;
    if (alpha > 255)
        alpha = 255;
    dst = fb->px[y * fb->width + x];
    r = (color >> 11) & 31; g = (color >> 5) & 63; b = color & 31;
    dr = (dst >> 11) & 31; dg = (dst >> 5) & 63; db = dst & 31;
    r = dr + (r - dr) * alpha / 255;
    g = dg + (g - dg) * alpha / 255;
    b = db + (b - db) * alpha / 255;
    fb->px[y * fb->width + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

void ogs2_text_draw_glyph_alpha(ogs2_fb *fb, const ogs2_atlas *atlas,
                                uint32_t key, int x, int y,
                                int cell_w, int cell_h, uint16_t color,
                                int global_alpha)
{
    const uint8_t *glyph;
    int i, j;
    if (!fb || !fb->px || cell_w <= 0 || cell_h <= 0)
        return;
    glyph = atlas_glyph(atlas, key);
    if (!glyph)
        return; /* 缺字不画占位框（壳层原生文字叠加时避免双写格子） */
    for (j = 0; j < cell_h; j++) {
        int sy = j * atlas->glyph_h / cell_h;
        for (i = 0; i < cell_w; i++) {
            int sx = i * atlas->glyph_w / cell_w;
            blend_px(fb, x + i, y + j, color,
                     glyph[sy * atlas->glyph_w + sx] * global_alpha / 255);
        }
    }
}

void ogs2_text_draw_glyph(ogs2_fb *fb, const ogs2_atlas *atlas, uint32_t key,
                          int x, int y, int cell_w, int cell_h,
                          uint16_t color)
{
    ogs2_text_draw_glyph_alpha(fb, atlas, key, x, y, cell_w, cell_h,
                               color, 255);
}

/* 【 】在各编码下的字节序列 */
static const uint8_t *bracket_open(ogs2_text_encoding enc, size_t *n)
{
    static const uint8_t cp932[] = {0x81, 0x79};
    static const uint8_t cp936[] = {0xA1, 0xBE};
    static const uint8_t utf8[] = {0xE3, 0x80, 0x90};
    if (enc == OGS2_ENCODING_UTF8) { *n = 3; return utf8; }
    *n = 2;
    return enc == OGS2_ENCODING_CP936 ? cp936 : cp932;
}
static const uint8_t *bracket_close(ogs2_text_encoding enc, size_t *n)
{
    static const uint8_t cp932[] = {0x81, 0x7A};
    static const uint8_t cp936[] = {0xA1, 0xBF};
    static const uint8_t utf8[] = {0xE3, 0x80, 0x91};
    if (enc == OGS2_ENCODING_UTF8) { *n = 3; return utf8; }
    *n = 2;
    return enc == OGS2_ENCODING_CP936 ? cp936 : cp932;
}

int ogs2_msg_parse_name(ogs2_text_encoding enc, const uint8_t *s, size_t len,
                        const uint8_t **name, size_t *name_len,
                        const uint8_t **body, size_t *body_len)
{
    size_t on, cn, i;
    const uint8_t *open, *close;
    if (name) *name = NULL;
    if (name_len) *name_len = 0;
    if (body) *body = s;
    if (body_len) *body_len = len;
    if (!s || len < 8 || s[0] != '#' || s[1] != 'F')
        return 0;
    open = bracket_open(enc, &on);
    close = bracket_close(enc, &cn);
    if (len < 2 + on || memcmp(s + 2, open, on) != 0)
        return 0;
    for (i = 2 + on; i + cn + 3 <= len; i++) {
        if (memcmp(s + i, close, cn) == 0 &&
            s[i + cn] == '#' && s[i + cn + 1] == 'F' &&
            s[i + cn + 2] == '\n') {
            if (name) *name = s + 2 + on;
            if (name_len) *name_len = i - (2 + on);
            if (body) *body = s + i + cn + 3;
            if (body_len) *body_len = len - (i + cn + 3);
            return 1;
        }
        if (s[i] == '\n')
            break; /* 名字头必须在首行内闭合 */
    }
    return 0;
}

int ogs2_text_is_control(uint32_t key, uint8_t next)
{
    return key == '#' && (next == 'F' || next == 'B' || next == 'N' ||
                          next == 'D' || next == 'S' || next == 'M' ||
                          next == 'W');
}

/* 禁则：行首禁字（原版表 0x45fa28）。CP932 键为双字节打包值，
   UTF-8 键为码点，CP936 常见标点。 */
int ogs2_text_is_kinsoku(ogs2_text_encoding enc, uint32_t key)
{
    static const uint32_t cp932[] = {
        0x8141,0x8142,0x8143,0x8144,0x8145,0x8146,0x8147,0x8148,0x8149,
        0x815B,0x8163,0x8164,0x816A,0x816E,0x8170,0x8176,0x8178,0x817A,
        0x82A1,0x82A3,0x82A5,0x82A7,0x82A9,0x82C1,0x82E1,0x82E3,0x82E5,
        0x8340,0x8342,0x8344,0x8346,0x8348,
        0x8362,0x8383,0x8385,0x8387,0x838E,0x8395,0x8396
    };
    static const uint32_t utf8[] = {
        0x3001,0x3002,0x30FB,0xFF01,0xFF1F,0x300D,0x300F,0x3011,0xFF09,
        0xFF3D,0xFF5D,0xFF0C,0xFF0E,0xFF1A,0xFF1B,0x2026,0x2025,0x30FC,
        0x3041,0x3043,0x3045,0x3047,0x3049,0x3063,0x3083,0x3085,0x3087,
        0x308E,0x30A1,0x30A3,0x30A5,0x30A7,0x30A9,0x30C3,0x30E3,0x30E5,
        0x30E7,0x30EE,0x30F5,0x30F6,0x3005
    };
    static const uint32_t cp936[] = {
        0xA1A2,0xA1A3,0xA3AC,0xA3AE,0xA3A1,0xA3BF,0xA3A9,0xA3DD,0xA1B9,
        0xA1BB,0xA1BD,0xA3BA,0xA3BB
    };
    const uint32_t *tab;
    size_t i, n;
    if (enc == OGS2_ENCODING_UTF8) { tab = utf8; n = sizeof(utf8)/sizeof(utf8[0]); }
    else if (enc == OGS2_ENCODING_CP936) { tab = cp936; n = sizeof(cp936)/sizeof(cp936[0]); }
    else { tab = cp932; n = sizeof(cp932)/sizeof(cp932[0]); }
    for (i = 0; i < n; i++)
        if (tab[i] == key)
            return 1;
    return 0;
}

void ogs2_textbox_set(ogs2_textbox *box, const uint8_t *text, size_t len,
                      ogs2_text_encoding enc)
{
    if (!box)
        return;
    ogs2_msg_parse_name(enc, text, len, &box->name, &box->name_len,
                        &box->text, &box->text_len);
    box->enc = enc;
    /* total/shown 只计显示字符：#F/#B/#N 控制码不占逐字进度，
       壳层剥掉控制码后按 shown 截取才对齐。 */
    {
        size_t pos = 0, count = 0;
        while (pos < box->text_len) {
            size_t adv = 1;
            uint32_t key = ogs2_text_decode_next(enc, box->text + pos,
                                                 box->text_len - pos, &adv);
            pos += adv ? adv : 1;
            if (pos < box->text_len &&
                ogs2_text_is_control(key, box->text[pos])) {
                pos++;
                continue;
            }
            count++;
        }
        box->total_chars = count;
    }
    box->shown_chars = 0;
    box->base_chars = 0;
    box->elapsed_ms = 0;
    box->visible = 1;
}

void ogs2_textbox_clear(ogs2_textbox *box)
{
    if (!box)
        return;
    box->text = NULL;
    box->text_len = 0;
    box->name = NULL;
    box->name_len = 0;
    box->total_chars = 0;
    box->shown_chars = 0;
    box->base_chars = 0;
    box->elapsed_ms = 0;
}

int ogs2_textbox_done(const ogs2_textbox *box)
{
    return !box || box->shown_chars >= box->total_chars;
}

/* #F...#F 即时段：shown 落入段内（或段首）时整段一次显示。
   段外逐字；未闭合 #F 段到文末。 */
static size_t expand_instant(const ogs2_textbox *box, size_t shown)
{
    size_t pos = 0, count = 0;
    int instant = 0;
    size_t seg_start = 0;
    while (pos < box->text_len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(box->enc, box->text + pos,
                                             box->text_len - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < box->text_len &&
            ogs2_text_is_control(key, box->text[pos])) {
            if (box->text[pos] == 'F') {
                if (!instant) {
                    instant = 1;
                    seg_start = count;
                } else {
                    instant = 0;
                    if (shown > seg_start && shown < count)
                        return count;
                    if (shown == seg_start && count > seg_start)
                        return count;
                }
            }
            pos++;
            continue;
        }
        count++;
    }
    if (instant && shown >= seg_start && shown < count)
        return count;
    return shown;
}

int ogs2_textbox_update(ogs2_textbox *box, uint32_t dt_ms,
                        int speed_ms_per_char)
{
    if (!box)
        return 1;
    if (speed_ms_per_char <= 0) {
        box->shown_chars = box->total_chars;
        return 1;
    }
    box->elapsed_ms += dt_ms;
    {
        size_t want = box->base_chars +
                      box->elapsed_ms / (uint32_t)speed_ms_per_char;
        if (want > box->total_chars)
            want = box->total_chars;
        if (want > box->shown_chars)
            box->shown_chars = want;
    }
    box->shown_chars = expand_instant(box, box->shown_chars);
    if (box->shown_chars > box->total_chars)
        box->shown_chars = box->total_chars;
    return ogs2_textbox_done(box);
}

int ogs2_textbox_tap(ogs2_textbox *box)
{
    if (!box || ogs2_textbox_done(box))
        return 1;
    box->shown_chars = box->total_chars;
    return 0;
}

void ogs2_textbox_draw(ogs2_fb *fb, const ogs2_textbox *box,
                       const ogs2_atlas *atlas, int x, int y, int w, int h)
{
    int cell, cols, cx, cy;
    size_t pos = 0, shown = 0;
    if (!fb || !box || !box->visible || w <= 0 || h <= 0)
        return;
    /* 半透明黑底 */
    {
        int i, j;
        for (j = y; j < y + h; j++)
            for (i = x; i < x + w; i++)
                blend_px(fb, i, j, 0, 170);
    }
    cell = h / 4;
    if (cell < 12)
        cell = 12;
    if (cell > 28)
        cell = 28;
    cols = (w - 24) / cell;
    if (cols < 1)
        cols = 1;
    cx = 0;
    cy = 0;
    while (pos < box->text_len && shown < box->shown_chars) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(box->enc, box->text + pos,
                                             box->text_len - pos, &adv);
        pos += adv ? adv : 1;
        shown++;
        if (key == '\n') {
            cx = 0;
            cy++;
            continue;
        }
        if (key == '\r')
            continue;
        if (cx >= cols) {
            cx = 0;
            cy++;
        }
        if (y + 10 + (cy + 1) * (cell + 4) > y + h)
            break;
        ogs2_text_draw_glyph(fb, atlas, key, x + 12 + cx * cell,
                             y + 10 + cy * (cell + 4), cell - 2, cell - 2,
                             0xFFFF);
        cx++;
    }
}
