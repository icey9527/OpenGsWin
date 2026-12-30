#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_engine.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* 推进剧情：update+点按，选第一个可用选择肢，跑 steps 轮。 */
static int advance(ogs2_engine *eng, int steps)
{
    int i, msgs = 0;
    for (i = 0; i < steps && !ogs2_engine_done(eng); i++) {
        ogs2_engine_update(eng, 16);
        if (ogs2_engine_msg_active(eng))
            msgs++;
        if (ogs2_engine_menu_active(eng) &&
            ogs2_engine_menu_chip_count(eng) > 0) {
            int x, y, w, h;
            ogs2_engine_menu_chip_rect(eng, 0, &x, &y, &w, &h);
            ogs2_engine_tap(eng, x + w / 2, y + h / 2);
        } else if (ogs2_engine_choice_count(eng) > 0) {
            int x, y, w, h;
            ogs2_engine_choice_rect(eng, 0, &x, &y, &w, &h);
            ogs2_engine_tap(eng, x + w / 2, y + h / 2);
        } else {
            ogs2_engine_tap(eng, 400, 300);
        }
    }
    return msgs;
}

int main(int argc, char **argv)
{
    /* 坏存档被拒（无游戏数据也能测） */
    {
        ogs2_engine *eng = ogs2_engine_new();
        const uint8_t junk[] = {'X', 'X', 'X', 'X', 1, 2, 3, 4};
        CHECK(eng != NULL);
        CHECK(ogs2_engine_load(eng, junk, sizeof(junk)) == OGS2_ERR_FORMAT);
        ogs2_engine_free(eng);
    }
    if (argc >= 2) {
        FILE *f = fopen(argv[1], "rb");
        long size;
        uint8_t *data, *save;
        size_t save_size = 0, written = 0;
        ogs2_engine *eng, *eng2;
        int msgs_before, msgs_after;
        CHECK(f != NULL);
        if (!f)
            return 1;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        data = (uint8_t *)malloc((size_t)size);
        CHECK(fread(data, 1, (size_t)size, f) == (size_t)size);
        fclose(f);

        eng = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(eng, OGS2_PAK_SCR, data,
                                  (size_t)size) == OGS2_OK);
        CHECK(ogs2_engine_start(eng) == OGS2_OK);
        ogs2_engine_settings(eng)->text_speed = 0;
        ogs2_engine_settings(eng)->volume = 60;
        msgs_before = advance(eng, 12000); /* OP 开场 WAIT 绝对时刻 */
        CHECK(msgs_before > 0);

        /* 存档两段式 */
        CHECK(ogs2_engine_save(eng, NULL, 0, &save_size) == OGS2_OK);
        CHECK(save_size > 100 && save_size < 1024 * 1024);
        save = (uint8_t *)malloc(save_size);
        CHECK(ogs2_engine_save(eng, save, save_size, &written) == OGS2_OK);
        CHECK(written == save_size);
        /* 缓冲太小报错 */
        CHECK(ogs2_engine_save(eng, save, 16, &written) == OGS2_ERR_RANGE);

        /* 新引擎读档后继续推进 */
        eng2 = ogs2_engine_new();
        CHECK(ogs2_engine_add_pak(eng2, OGS2_PAK_SCR, data,
                                  (size_t)size) == OGS2_OK);
        CHECK(ogs2_engine_load(eng2, save, save_size) == OGS2_OK);
        /* 原版 data 档不含设置（在 System.sav），读档不改 volume */
        CHECK(ogs2_engine_settings(eng2)->volume == 80);
        CHECK(!ogs2_engine_done(eng2));
        msgs_after = advance(eng2, 12000);
        CHECK(msgs_after > 0);
        printf("save: size=%lu msgs before=%d after-load=%d status=%s\n",
               (unsigned long)save_size, msgs_before, msgs_after,
               ogs2_engine_status(eng2));

        /* 选择肢状态存档：推进到选择肢，存档，读档后选择肢仍在且能选 */
        {
            ogs2_engine *eng3 = ogs2_engine_new();
            int i;
            uint32_t choices = 0;
            CHECK(ogs2_engine_add_pak(eng3, OGS2_PAK_SCR, data,
                                      (size_t)size) == OGS2_OK);
            CHECK(ogs2_engine_start(eng3) == OGS2_OK);
            ogs2_engine_settings(eng3)->text_speed = 0;
            for (i = 0; i < 20000 && ogs2_engine_choice_count(eng3) == 0 &&
                        !ogs2_engine_done(eng3); i++) {
                ogs2_engine_update(eng3, 16);
                if (ogs2_engine_choice_count(eng3) == 0) {
                    if (ogs2_engine_menu_active(eng3) &&
                        ogs2_engine_menu_chip_count(eng3) > 0) {
                        int x, y, w, h;
                        ogs2_engine_menu_chip_rect(eng3, 0, &x, &y, &w, &h);
                        ogs2_engine_tap(eng3, x + w / 2, y + h / 2);
                    } else {
                        ogs2_engine_tap(eng3, 400, 300);
                    }
                }
            }
            choices = ogs2_engine_choice_count(eng3);
            CHECK(choices > 0);
            CHECK(ogs2_engine_save(eng3, NULL, 0, &save_size) == OGS2_OK);
            free(save);
            save = (uint8_t *)malloc(save_size);
            CHECK(ogs2_engine_save(eng3, save, save_size, &written) ==
                  OGS2_OK);
            CHECK(ogs2_engine_load(eng2, save, save_size) == OGS2_OK);
            /* 原版结构体无选择肢状态：ip 回退 SEL_START，推进后重新收集 */
            for (i = 0; i < 100 && ogs2_engine_choice_count(eng2) == 0; i++) {
                ogs2_engine_update(eng2, 16);
                if (ogs2_engine_choice_count(eng2) == 0)
                    ogs2_engine_tap(eng2, 400, 300);
            }
            CHECK(ogs2_engine_choice_count(eng2) == choices);
            {
                int x, y, w, h;
                ogs2_engine_choice_rect(eng2, 0, &x, &y, &w, &h);
                ogs2_engine_tap(eng2, x + w / 2, y + h / 2);
            }
            CHECK(advance(eng2, 12000) > 0);
            printf("save: choice-state choices=%u ok\n", choices);
            ogs2_engine_free(eng3);
        }

        /* 截断存档被拒不崩 */
        CHECK(ogs2_engine_load(eng2, save, save_size / 2) != OGS2_OK);

        ogs2_engine_free(eng);
        ogs2_engine_free(eng2);
        free(save);
        free(data);
    }
    if (failures) {
        printf("save_test: %d failures\n", failures);
        return 1;
    }
    printf("save_test: ok\n");
    return 0;
}
