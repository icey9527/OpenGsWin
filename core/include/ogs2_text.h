#ifndef OGS2_TEXT_H
#define OGS2_TEXT_H

#include "ogs2_render.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 文字解码：把原始字节解成字形键（glyph key）。
   UTF-8 键=码点；CP932/CP936 键=编码字节打包（单字节原值，双字节 lead<<8|trail），
   图集生成工具按同一规则建索引。坏字节返回键 0xFFFD 并前进 1 字节，不崩。 */
uint32_t ogs2_text_decode_next(ogs2_text_encoding enc, const uint8_t *s,
                               size_t len, size_t *advance);
/* 统计字符数（按编码），控制标记 <...> 原样计入由调用方处理。 */
size_t ogs2_text_count(ogs2_text_encoding enc, const uint8_t *s, size_t len);

/* 字形图集：tools/make_atlas.py 生成。文件缺失/损坏时 load 返回错误，
   绘制自动用占位方块。格式：头 32B "OGS2ATLAS1\0" + glyph_w/h/count u32，
   索引 count*(key u32 + offset u32)，像素区每字形 w*h 字节 alpha。 */
typedef struct ogs2_atlas {
    uint8_t *data;
    size_t size;
    int glyph_w;
    int glyph_h;
    uint32_t count;
    const uint8_t *index;
    const uint8_t *pixels;
} ogs2_atlas;

ogs2_err ogs2_atlas_load(const uint8_t *data, size_t size, ogs2_atlas *atlas);
void ogs2_atlas_free(ogs2_atlas *atlas);
/* 画一个字形（color 为 RGB565，alpha 混合）；无图集/无此字画占位方块。
   cell_w/cell_h 为格子尺寸，图集字形居中缩放绘制（最近邻）。 */
void ogs2_text_draw_glyph(ogs2_fb *fb, const ogs2_atlas *atlas, uint32_t key,
                          int x, int y, int cell_w, int cell_h,
                          uint16_t color);
/* 同上并乘全局 alpha 0..255（选择肢文字与底图同 alpha）。 */
void ogs2_text_draw_glyph_alpha(ogs2_fb *fb, const ogs2_atlas *atlas,
                                uint32_t key, int x, int y,
                                int cell_w, int cell_h, uint16_t color,
                                int global_alpha);

/* MSG 名字解析：原版格式 #F【名字】#F\n正文（SCR.pak 19,811 条确证）。
   命中时 name/body 指向原字节内切片并返回 1；无名字头返回 0，body=全文。 */
int ogs2_msg_parse_name(ogs2_text_encoding enc, const uint8_t *s, size_t len,
                        const uint8_t **name, size_t *name_len,
                        const uint8_t **body, size_t *body_len);

/* MSG 控制码（零宽，不占逐字进度）：#F 即时段开关、#B 第二流、
   #N/#D/#S/#M/#W 零宽（#M 展开语义未确证，只零宽不展开）。 */
int ogs2_text_is_control(uint32_t key, uint8_t next);
int ogs2_text_is_kinsoku(ogs2_text_encoding enc, uint32_t key);

/* 对话框逐字显示状态机。 */
typedef struct ogs2_textbox {
    const uint8_t *text;   /* 正文原始字节（已剥名字头），调用方持有 */
    size_t text_len;
    const uint8_t *name;   /* 说话人名切片，无名字为 NULL */
    size_t name_len;
    ogs2_text_encoding enc;
    size_t total_chars;
    size_t shown_chars;
    size_t base_chars;   /* 分页起始显示字符（清屏继续时推进） */
    uint32_t elapsed_ms;
    int visible;
} ogs2_textbox;

void ogs2_textbox_set(ogs2_textbox *box, const uint8_t *text, size_t len,
                      ogs2_text_encoding enc);
void ogs2_textbox_clear(ogs2_textbox *box);
/* 推进时间；speed_ms_per_char=0 瞬间全显。返回 1 表示已全部显示。 */
int ogs2_textbox_update(ogs2_textbox *box, uint32_t dt_ms,
                        int speed_ms_per_char);
int ogs2_textbox_done(const ogs2_textbox *box);
/* 点按：未全显则全显并返回 0；已全显返回 1（可推进剧情）。 */
int ogs2_textbox_tap(ogs2_textbox *box);
/* 画对话框：半透明底 + 已显示字符（自动换行，\n 换行）。 */
void ogs2_textbox_draw(ogs2_fb *fb, const ogs2_textbox *box,
                       const ogs2_atlas *atlas, int x, int y, int w, int h);

#ifdef __cplusplus
}
#endif

#endif
