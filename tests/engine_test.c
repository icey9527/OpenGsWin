#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_engine.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void test_text(void)
{
    size_t adv;
    /* UTF-8: あ = E3 81 82 */
    const uint8_t u[] = {0xE3, 0x81, 0x82, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_UTF8, u, 4, &adv) == 0x3042);
    CHECK(adv == 3);
    CHECK(ogs2_text_count(OGS2_ENCODING_UTF8, u, 4) == 2);
    /* CP932: あ = 82 A0，半角 ｱ = B1 */
    const uint8_t s[] = {0x82, 0xA0, 0xB1, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_CP932, s, 4, &adv) == 0x82A0);
    CHECK(adv == 2);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP932, s, 4) == 3);
    /* CP936: 中 = D6 D0 */
    const uint8_t g[] = {0xD6, 0xD0, 'A'};
    CHECK(ogs2_text_decode_next(OGS2_ENCODING_CP936, g, 3, &adv) == 0xD6D0);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP936, g, 3) == 2);
    /* 坏字节不崩 */
    const uint8_t bad[] = {0xFF, 0x82};
    CHECK(ogs2_text_count(OGS2_ENCODING_UTF8, bad, 2) == 2);
    CHECK(ogs2_text_count(OGS2_ENCODING_CP932, bad, 2) == 2);

    /* 对话框逐字 + 点按 */
    ogs2_textbox box;
    memset(&box, 0, sizeof(box));
    ogs2_textbox_set(&box, u, 4, OGS2_ENCODING_UTF8);
    CHECK(box.total_chars == 2);
    CHECK(ogs2_textbox_update(&box, 100, 100) == 0);
    CHECK(box.shown_chars == 1);
    CHECK(ogs2_textbox_tap(&box) == 0);
    CHECK(ogs2_textbox_done(&box));
    CHECK(ogs2_textbox_tap(&box) == 1);

    /* 名字解析 #F【名前】#F\n正文（CP932） */
    {
        const uint8_t m[] = {'#','F',0x81,0x79,0x96,0xBC,0x81,0x7A,
                             '#','F','\n','A','B'};
        const uint8_t *name, *body;
        size_t name_len, body_len;
        CHECK(ogs2_msg_parse_name(OGS2_ENCODING_CP932, m, sizeof(m),
                                  &name, &name_len, &body, &body_len) == 1);
        CHECK(name_len == 2 && body_len == 2 && body[0] == 'A');
        CHECK(ogs2_msg_parse_name(OGS2_ENCODING_CP932, u, 4,
                                  &name, &name_len, &body, &body_len) == 0);
        ogs2_textbox_set(&box, m, sizeof(m), OGS2_ENCODING_CP932);
        CHECK(box.name_len == 2 && box.total_chars == 2);
    }

    /* 无图集绘制占位不崩，坏图集被拒 */
    ogs2_fb fb;
    ogs2_atlas atlas;
    CHECK(ogs2_fb_init(&fb, 800, 600) == OGS2_OK);
    ogs2_textbox_draw(&fb, &box, NULL, 16, 452, 768, 132);
    {   /* 缺字不画占位格子：整帧仍全黑 */
        int i, any = 0;
        for (i = 0; i < 800 * 600; i++) if (fb.px[i]) any = 1;
        CHECK(!any);
    }
    CHECK(ogs2_atlas_load(u, 4, &atlas) == OGS2_ERR_FORMAT);
    ogs2_fb_free(&fb);
}

int main(int argc, char **argv)
{
    test_text();
    if (argc >= 2) {
        FILE *f = fopen(argv[1], "rb");
        long size;
        uint8_t *data;
        ogs2_engine *eng;
        int i, msgs = 0, named = 0, menus = 0, books = 0;
        CHECK(f != NULL);
        if (!f) return 1;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        data = (uint8_t *)malloc((size_t)size);
        CHECK(fread(data, 1, (size_t)size, f) == (size_t)size);
        fclose(f);
        eng = ogs2_engine_new();
        CHECK(eng != NULL);
        CHECK(ogs2_engine_add_pak(eng, OGS2_PAK_SCR, data,
                                  (size_t)size) == OGS2_OK);
        /* 入口 TITLE：logo 后脚本进 MAINLOOP 或主菜单，菜单选首项继续 */
        CHECK(ogs2_engine_start_script(eng, "TITLE") == OGS2_OK);
        ogs2_engine_settings(eng)->text_speed = 0;
        for (i = 0; i < 30000 && !ogs2_engine_done(eng); i++) {
            ogs2_engine_update(eng, 16);
            if (ogs2_engine_msg_active(eng)) {
                size_t nl;
                msgs++;
                if (ogs2_engine_msg_name(eng, &nl))
                    named++;
            }
            if (ogs2_engine_menu_active(eng)) {
                int x, y, w, h;
                menus++;
                ogs2_engine_menu_chip_rect(eng, 0, &x, &y, &w, &h);
                ogs2_engine_tap(eng, x + w / 2, y + h / 2);
                continue;
            }
            if (ogs2_engine_book_active(eng)) {
                books++;
                ogs2_engine_tap(eng, 400, 110);
                continue;
            }
            if (ogs2_engine_choice_count(eng) > 0) {
                int x, y, w, h;
                ogs2_engine_choice_rect(eng, 0, &x, &y, &w, &h);
                ogs2_engine_tap(eng, x + w / 2, y + h / 2);
            } else {
                ogs2_engine_tap(eng, 400, 300);
            }
            if (i % 500 == 0) (void)ogs2_engine_frame(eng);
        }
        printf("engine: msgs=%d named=%d menus=%d books=%d done=%d status=%s\n", msgs, named, menus, books,
               ogs2_engine_done(eng), ogs2_engine_status(eng));
        CHECK(msgs > 0);
        CHECK(named > 0);
        /* TITLE 菜单路径：MENU_INIT/BG/BTN/FREE/RUN 应等点击 */
        {
            ogs2_engine *e2 = ogs2_engine_new();
            int j, menu_seen = 0;
            CHECK(e2 != NULL);
            CHECK(ogs2_engine_add_pak(e2, OGS2_PAK_SCR, data,
                                      (size_t)size) == OGS2_OK);
            if (ogs2_engine_start_script(e2, "TITLE") == OGS2_OK) {
                for (j = 0; j < 2000 && !ogs2_engine_done(e2); j++) {
                    ogs2_engine_update(e2, 16);
                    if (ogs2_engine_menu_active(e2)) {
                        int x, y, w, h;
                        menu_seen = 1;
                        CHECK(ogs2_engine_menu_chip_count(e2) >= 1);
                        CHECK(ogs2_engine_menu_count(e2) ==
                              ogs2_engine_menu_chip_count(e2));
                        CHECK(strcmp(ogs2_engine_script_name(e2),
                                     "TITLE") == 0);
                        ogs2_engine_menu_chip_rect(e2, 0, &x, &y, &w, &h);
                        CHECK(w > 0 && h > 0);
                        CHECK(ogs2_engine_menu_visible(e2));
                        (void)ogs2_engine_frame(e2);
                        {
                            uint32_t gen = ogs2_engine_frame_gen(e2);
                            ogs2_engine_tap(e2, x + w / 2, y + h / 2);
                            /* 点选后主菜单必须消失且帧更新（真机 bug 回归） */
                            CHECK(!ogs2_engine_menu_visible(e2));
                            CHECK(!ogs2_engine_menu_active(e2));
                            (void)ogs2_engine_frame(e2);
                            CHECK(ogs2_engine_frame_gen(e2) > gen);
                        }
                        break;
                    }
                    ogs2_engine_tap(e2, 400, 300);
                }
            }
            printf("engine: title menu_seen=%d chips=%u\n", menu_seen,
                   ogs2_engine_menu_chip_count(e2));
            CHECK(menu_seen);
            ogs2_engine_free(e2);
        }
        ogs2_engine_free(eng);
        free(data);
    }
    if (failures) {
        printf("engine_test: %d failures\n", failures);
        return 1;
    }
    printf("engine_test: ok\n");
    return 0;
}
