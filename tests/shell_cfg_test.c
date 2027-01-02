/* 壳菜单语言 + opengswin.cfg 解析 + Linux 菜单 CJK 子集字形覆盖。
   子集须覆盖 zh/ja 全部菜单字符串（含 Linux 本地值字符串，
   与 tools/make_menu_font.py 的 EXTRA 同步），缺字即失败，
   防改字符串忘重跑生成工具导致菜单缺字。 */
#include <stdio.h>
#include <string.h>

#include "ogs_shell_cfg.h"
#include "../platform/linux/font_menu_cjk.h"

static int failures;
#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

/* Linux 壳本地菜单值（zh/ja），与 make_menu_font.py EXTRA 同步 */
static const char *const extra_strings[] = {
    "（中文）", "（中国語）", "（日文）", "（日本語）",
    "滚轮上", "ホイール上", "右键", "右クリック"
};

/* UTF-8 解一字，返回字节数；坏序列返回 1 且 cp=0xFFFD */
static int utf8_decode(const char *s, unsigned *cp)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((c & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80) {
        *cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    *cp = 0xFFFD;
    return 1;
}

static void check_coverage(const char *s)
{
    while (*s) {
        unsigned cp;
        int n = utf8_decode(s, &cp);
        if (cp > 127) {
            const uint8_t (*bits)[3] = ogs_menu_glyph(cp);
            int i, any = 0;
            if (!bits) {
                printf("FAIL 缺字形 U+%04X in \"%s\"\n", cp, s);
                failures++;
            } else {
                for (i = 0; i < OGS_MENU_GLYPH_H; i++)
                    any |= bits[i][0] | bits[i][1] | bits[i][2];
                CHECK(any != 0);
            }
        }
        s += n;
    }
}

int main(void)
{
    char buf[32];
    int lang, item;
    size_t i;

    /* 语言码往返 + 默认中文 + 越界钳制 */
    for (lang = 0; lang < 3; lang++)
        CHECK(ogs_menu_lang_from_code(ogs_menu_lang_code(lang)) == lang);
    CHECK(ogs_menu_lang_from_code(NULL) == OGS_MENU_LANG_ZH);
    CHECK(ogs_menu_lang_from_code("xx") == OGS_MENU_LANG_ZH);
    CHECK(ogs_menu_lang_clamp(-1) == OGS_MENU_LANG_ZH);
    CHECK(ogs_menu_lang_clamp(9) == OGS_MENU_LANG_ZH);
    CHECK(strcmp(ogs_menu_str(0, OGS_MI_LANGUAGE), "菜单语言") == 0);
    CHECK(strcmp(ogs_menu_str(1, OGS_MI_LANGUAGE),
                 "メニュー言語") == 0);
    CHECK(strcmp(ogs_menu_str(2, OGS_MI_QUIT), "Quit") == 0);
    CHECK(ogs_menu_str(0, -1)[0] == '\0');
    CHECK(ogs_menu_str(0, OGS_MI_COUNT)[0] == '\0');

    /* 系统语言推断编码 */
    CHECK(ogs_encoding_from_locale("zh_CN.UTF-8") == 1);
    CHECK(ogs_encoding_from_locale("zh-Hans") == 1);
    CHECK(ogs_encoding_from_locale("936") == 1);
    CHECK(ogs_encoding_from_locale("ja_JP.UTF-8") == 0);
    CHECK(ogs_encoding_from_locale("ja") == 0);
    CHECK(ogs_encoding_from_locale("en_US.UTF-8") == -1);
    CHECK(ogs_encoding_from_locale(NULL) == -1);
    CHECK(ogs_encoding_from_locale("") == -1);

    /* cfg 解析：空格/CRLF/行首匹配/缺键 */
    CHECK(ogs_cfg_get("encoding=1\nmenu_language=ja\n",
                      "menu_language", buf, sizeof(buf)) &&
          strcmp(buf, "ja") == 0);
    CHECK(ogs_cfg_get("  menu_language = en \r\nscale=2\r\n",
                      "menu_language", buf, sizeof(buf)) &&
          strcmp(buf, "en") == 0);
    CHECK(!ogs_cfg_get("menu_language_extra=ja\n", "menu_language",
                       buf, sizeof(buf)));
    CHECK(ogs_cfg_get_int("fullscreen=1\n", "fullscreen", 0) == 1);
    CHECK(ogs_cfg_get_int("", "fullscreen", 7) == 7);
    CHECK(ogs_cfg_get_int(NULL, "fullscreen", 7) == 7);

    /* 六项 cfg 解析/格式化往返：编码/速度/缩放/音量/全屏/语言 */
    {
        ogs_shell_cfg cfg, back;
        char text[512];
        int n;
        ogs_shell_cfg_init(&cfg);
        CHECK(cfg.encoding == -1 && cfg.menu_language == -1);
        ogs_shell_cfg_parse("", &cfg);
        CHECK(cfg.encoding == -1 && cfg.volume == -1);
        ogs_shell_cfg_parse(NULL, &cfg);
        /* 旧 cfg（只有语言 / 桌面旧四键）兼容 */
        ogs_shell_cfg_parse("# OpenGsWin shell settings\n"
                            "menu_language=ja\n", &cfg);
        CHECK(cfg.menu_language == OGS_MENU_LANG_JA);
        CHECK(cfg.encoding == -1 && cfg.text_speed_level == -1);
        ogs_shell_cfg_init(&cfg);
        ogs_shell_cfg_parse("encoding=1\nscale=0\nfullscreen=1\n"
                            "menu_language=en\n", &cfg);
        CHECK(cfg.encoding == 1 && cfg.scale == 0 &&
              cfg.fullscreen == 1 && cfg.volume == -1);
        /* 全六键 + 空格/CRLF + 无效值丢弃 */
        ogs_shell_cfg_init(&cfg);
        ogs_shell_cfg_parse(" encoding = 2 \r\ntext_speed_level=3\n"
                            "scale=1\nvolume=25\nfullscreen=0\n"
                            "menu_language=zh\nlong_press_cancel=0\n", &cfg);
        CHECK(cfg.encoding == 2 && cfg.text_speed_level == 3 &&
              cfg.scale == 1 && cfg.volume == 25 &&
              cfg.fullscreen == 0 &&
              cfg.menu_language == OGS_MENU_LANG_ZH &&
              cfg.long_press_cancel == 0);
        ogs_shell_cfg_parse("encoding=9\ntext_speed_level=4\n"
                            "scale=2\nvolume=101\n", &cfg);
        CHECK(cfg.encoding == 2 && cfg.text_speed_level == 3 &&
              cfg.scale == 1 && cfg.volume == 25);
        /* 逐键合并：ini 先读 cfg 覆盖（桌面） */
        ogs_shell_cfg_parse("volume=80\nmenu_language=ja\n", &cfg);
        CHECK(cfg.volume == 80 &&
              cfg.menu_language == OGS_MENU_LANG_JA &&
              cfg.encoding == 2);
        /* 格式化往返；-1 键不写（编码未手动/手机全屏） */
        n = ogs_shell_cfg_format(&cfg, text, sizeof(text));
        CHECK(n > 0 && (size_t)n == strlen(text));
        ogs_shell_cfg_init(&back);
        ogs_shell_cfg_parse(text, &back);
        CHECK(back.encoding == cfg.encoding &&
              back.text_speed_level == cfg.text_speed_level &&
              back.scale == cfg.scale && back.volume == cfg.volume &&
              back.fullscreen == cfg.fullscreen &&
              back.menu_language == cfg.menu_language &&
              back.long_press_cancel == 0);
        cfg.encoding = -1;
        cfg.fullscreen = -1;
        n = ogs_shell_cfg_format(&cfg, text, sizeof(text));
        CHECK(n > 0 && strstr(text, "encoding=") == NULL &&
              strstr(text, "fullscreen=") == NULL &&
              strstr(text, "text_speed_level=3") != NULL &&
              strstr(text, "volume=80") != NULL);
        CHECK(ogs_shell_cfg_format(&cfg, text, 8) == -1);
        CHECK(ogs_shell_cfg_format(NULL, text, sizeof(text)) == -1);
    }

    /* zh/ja 全部菜单字符串字形覆盖 */
    for (lang = 0; lang < 2; lang++) {
        for (item = 0; item < OGS_MI_COUNT; item++)
            check_coverage(ogs_menu_str(lang, item));
        check_coverage(ogs_menu_title[lang]);
        check_coverage(ogs_menu_lang_name[lang]);
        check_coverage(ogs_menu_on[lang]);
        check_coverage(ogs_menu_off[lang]);
        check_coverage(ogs_menu_fit[lang]);
        check_coverage(ogs_menu_integer[lang]);
        check_coverage(ogs_menu_footer[lang]);
    }
    for (i = 0; i < sizeof(extra_strings) / sizeof(extra_strings[0]); i++)
        check_coverage(extra_strings[i]);
    CHECK(ogs_menu_glyph(0x10FFFF) == NULL);

    if (failures) {
        printf("shell_cfg_test: %d failures\n", failures);
        return 1;
    }
    printf("shell_cfg_test: ok (%d glyphs)\n", OGS_MENU_GLYPH_COUNT);
    return 0;
}
