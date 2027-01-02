/* 壳系统菜单 + opengswin.cfg 持久化（移植壳设置专用）。
   六项同存此 cfg：encoding=0|1|2（CP932/CP936/UTF-8，仅用户
   手动改过才写，缺键走 chs.pak 自动 CP936 > game.ini >
   系统语言推断（zh->CP936/ja->CP932）> CP932）、
   text_speed_level=0..3、scale=0|1（整数倍/等比铺满）、
   volume=0..100、fullscreen=0|1（桌面；手机恒全屏不写）、
   menu_language=zh|ja|en（默认中文）。
   速度/音量同时镜像进原版 System.sav config 260/268 保 PC
   互通；读回时 cfg 优先于 System.sav（壳菜单改的值重启不丢），
   原版设置画面改速度/音量经 system_write_cb 同步刷新 cfg，
   两边不打架。旧 opengswin.ini 兼容读（桌面逐键兜底）。 */
#ifndef OGS_SHELL_CFG_H
#define OGS_SHELL_CFG_H
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum { OGS_MENU_LANG_ZH = 0, OGS_MENU_LANG_JA = 1, OGS_MENU_LANG_EN = 2 };
/* 菜单项 id：0..13 与各端既有顺序一致，14=菜单语言，15=退出，
   16 起手机/掌机额外项 */
enum {
    OGS_MI_ENCODING = 0, OGS_MI_SPEED, OGS_MI_SCALE, OGS_MI_FULLSCREEN,
    OGS_MI_VOLUME, OGS_MI_AUTO, OGS_MI_SKIP, OGS_MI_SAVE, OGS_MI_LOAD,
    OGS_MI_BACKLOG, OGS_MI_HIDE, OGS_MI_TITLE, OGS_MI_GALLERY,
    OGS_MI_GAME_SETTINGS, OGS_MI_LANGUAGE, OGS_MI_QUIT,
    OGS_MI_HOLD_FF, OGS_MI_QUICK_SAVE, OGS_MI_QUICK_LOAD,
    OGS_MI_GAME_LIST, OGS_MI_LONG_PRESS_CANCEL, OGS_MI_COUNT
};

static const char *const ogs_menu_strings[3][OGS_MI_COUNT] = {
    { /* zh */
        "文字编码", "文字速度", "画面缩放", "全屏", "主音量",
        "自动阅读（A）", "跳过（K）", "存档画面", "读档画面", "回想",
        "隐藏窗口", "回标题", "CG鉴赏", "原版游戏设置", "菜单语言",
        "退出游戏", "按住快进", "快存", "快读", "返回游戏列表",
        "长按返回上级"
    },
    { /* ja */
        "文字コード", "文字速度", "画面スケール", "フルスクリーン",
        "主音量", "オート（A）", "スキップ（K）", "セーブ画面",
        "ロード画面", "バックログ", "ウィンドウ非表示", "タイトルへ",
        "CG鑑賞", "原版ゲーム設定", "メニュー言語", "ゲーム終了",
        "長押し早送り", "クイックセーブ", "クイックロード",
        "ゲーム一覧へ", "長押しで戻る"
    },
    { /* en */
        "Encoding", "Text speed", "Scale", "Fullscreen", "Volume",
        "Auto (A)", "Skip (K)", "Save", "Load", "Backlog",
        "Hide window", "Title", "CG Gallery", "Game settings",
        "Menu language", "Quit", "Hold fast-forward", "Quick save",
        "Quick load", "Game list", "Long-press back"
    }
};
static const char *const ogs_menu_title[3] = {
    "系统菜单", "システムメニュー", "SYSTEM MENU"
};
static const char *const ogs_menu_lang_name[3] = {
    "中文", "日本語", "English"
};
static const char *const ogs_menu_on[3] = { "开", "オン", "On" };
static const char *const ogs_menu_off[3] = { "关", "オフ", "Off" };
static const char *const ogs_menu_fit[3] = {
    "等比铺满", "フィット", "Fit"
};
static const char *const ogs_menu_integer[3] = {
    "整数倍", "整数倍", "Integer"
};
static const char *const ogs_menu_footer[3] = {
    "Tab 关闭 · F3 原版设置",
    "Tab 閉じる · F3 原版設定",
    "Tab close · F3 game settings"
};

/* 系统语言推断编码：zh/936/GBK/Chinese -> 1(CP936)，
   ja/932/Shift_JIS/Japanese -> 0(CP932)，其余 -1 不推断。
   壳层传系统 locale/代码页字符串，缺手动记录时作默认，
   用户不必每次进菜单重设编码。 */
static int ogs_encoding_from_locale(const char *s)
{
    char buf[64];
    size_t i, n;
    if (!s || !s[0]) return -1;
    n = strlen(s);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    for (i = 0; i < n; i++) {
        char c = s[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    buf[n] = '\0';
    if (strncmp(buf, "zh", 2) == 0 || strstr(buf, "936") ||
        strstr(buf, "gbk") || strstr(buf, "gb2312") ||
        strstr(buf, "chinese") || strstr(buf, "hans") ||
        strstr(buf, "hant"))
        return 1;
    if (strncmp(buf, "ja", 2) == 0 || strstr(buf, "932") ||
        strstr(buf, "shift") || strstr(buf, "japanese") ||
        strstr(buf, "sjis"))
        return 0;
    return -1;
}
static int ogs_menu_lang_clamp(int lang)
{
    return (lang < 0 || lang > 2) ? OGS_MENU_LANG_ZH : lang;
}
static const char *ogs_menu_str(int lang, int item)
{
    if (item < 0 || item >= OGS_MI_COUNT) return "";
    return ogs_menu_strings[ogs_menu_lang_clamp(lang)][item];
}
static const char *ogs_menu_lang_code(int lang)
{
    return lang == OGS_MENU_LANG_JA ? "ja"
           : lang == OGS_MENU_LANG_EN ? "en" : "zh";
}
static int ogs_menu_lang_from_code(const char *s)
{
    if (s && (strcmp(s, "ja") == 0 || strcmp(s, "jp") == 0))
        return OGS_MENU_LANG_JA;
    if (s && strcmp(s, "en") == 0) return OGS_MENU_LANG_EN;
    return OGS_MENU_LANG_ZH;
}

/* cfg 文本取 key=value（行首匹配，容忍空格/CRLF）；找到返回 1 */
static int ogs_cfg_get(const char *text, const char *key,
                       char *out, int out_size)
{
    int klen;
    const char *p = text;
    if (!text || !key || !out || out_size < 2) return 0;
    klen = (int)strlen(key);
    while (*p) {
        const char *eol = strchr(p, '\n');
        int llen = eol ? (int)(eol - p) : (int)strlen(p);
        const char *s = p;
        while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
        if (llen > klen && strncmp(s, key, klen) == 0) {
            const char *v = s + klen;
            int rem = llen - klen, n = 0;
            while (rem > 0 && (*v == ' ' || *v == '\t')) { v++; rem--; }
            if (rem > 0 && *v == '=') {
                v++; rem--;
                while (rem > 0 && (*v == ' ' || *v == '\t')) { v++; rem--; }
                while (rem > 0 && v[rem - 1] == '\r') rem--;
                while (rem > 0 && (v[rem - 1] == ' ' ||
                       v[rem - 1] == '\t')) rem--;
                while (n < rem && n < out_size - 1) { out[n] = v[n]; n++; }
                out[n] = '\0';
                return 1;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    out[0] = '\0';
    return 0;
}
static int ogs_cfg_get_int(const char *text, const char *key, int dflt)
{
    char buf[32];
    return ogs_cfg_get(text, key, buf, sizeof(buf)) ? atoi(buf) : dflt;
}

/* 壳设置六项；-1=缺键/无效（不覆盖现值）。各端同键同义，
   解析/格式化单源，防各端手写 fprintf 漂移丢键。 */
typedef struct {
    int encoding;         /* 0 CP932 / 1 CP936 / 2 UTF-8 */
    int text_speed_level; /* 0..3（0/20/40/60 ms/字） */
    int scale;            /* 0 整数倍 / 1 等比铺满 */
    int volume;           /* 0..100 */
    int fullscreen;       /* 0/1，手机恒全屏为 -1 不写 */
    int menu_language;    /* OGS_MENU_LANG_* */
    int long_press_cancel; /* 触屏长按=取消/返回上级 0/1，缺键默认开；
                              backlog 长按回跳与 CG鉴赏长按不受此开关 */
} ogs_shell_cfg;

static void ogs_shell_cfg_init(ogs_shell_cfg *cfg)
{
    cfg->encoding = cfg->text_speed_level = cfg->scale = -1;
    cfg->volume = cfg->fullscreen = cfg->menu_language = -1;
    cfg->long_press_cancel = -1;
}
/* 逐键合并解析（桌面 ini 先读 cfg 覆盖靠多次调用）；无效值丢弃 */
static void ogs_shell_cfg_parse(const char *text, ogs_shell_cfg *cfg)
{
    char buf[32];
    int v;
    if (!text || !cfg) return;
    v = ogs_cfg_get_int(text, "encoding", -1);
    if (v >= 0 && v <= 2) cfg->encoding = v;
    v = ogs_cfg_get_int(text, "text_speed_level", -1);
    if (v >= 0 && v <= 3) cfg->text_speed_level = v;
    v = ogs_cfg_get_int(text, "scale", -1);
    if (v == 0 || v == 1) cfg->scale = v;
    v = ogs_cfg_get_int(text, "volume", -1);
    if (v >= 0 && v <= 100) cfg->volume = v;
    v = ogs_cfg_get_int(text, "fullscreen", -1);
    if (v >= 0) cfg->fullscreen = v != 0;
    if (ogs_cfg_get(text, "menu_language", buf, sizeof(buf)))
        cfg->menu_language = ogs_menu_lang_from_code(buf);
    v = ogs_cfg_get_int(text, "long_press_cancel", -1);
    if (v >= 0) cfg->long_press_cancel = v != 0;
}
/* 写出全部已设键（-1 跳过）；返回字节数，缓冲不足返回 -1 */
static int ogs_shell_cfg_format(const ogs_shell_cfg *cfg,
                                char *out, int out_size)
{
    int n = 0;
    if (!cfg || !out || out_size < 2) return -1;
    out[0] = '\0';
#define OGS_CFG_PUT(...) do { \
        int w = snprintf(out + n, (size_t)(out_size - n), __VA_ARGS__); \
        if (w < 0 || w >= out_size - n) return -1; \
        n += w; \
    } while (0)
    OGS_CFG_PUT("# OpenGsWin shell settings\n");
    if (cfg->encoding >= 0 && cfg->encoding <= 2)
        OGS_CFG_PUT("encoding=%d\n", cfg->encoding);
    if (cfg->text_speed_level >= 0 && cfg->text_speed_level <= 3)
        OGS_CFG_PUT("text_speed_level=%d\n", cfg->text_speed_level);
    if (cfg->scale == 0 || cfg->scale == 1)
        OGS_CFG_PUT("scale=%d\n", cfg->scale);
    if (cfg->volume >= 0 && cfg->volume <= 100)
        OGS_CFG_PUT("volume=%d\n", cfg->volume);
    if (cfg->fullscreen >= 0)
        OGS_CFG_PUT("fullscreen=%d\n", cfg->fullscreen ? 1 : 0);
    if (cfg->menu_language >= 0)
        OGS_CFG_PUT("menu_language=%s\n",
                    ogs_menu_lang_code(cfg->menu_language));
    if (cfg->long_press_cancel >= 0)
        OGS_CFG_PUT("long_press_cancel=%d\n",
                    cfg->long_press_cancel ? 1 : 0);
#undef OGS_CFG_PUT
    return n;
}
#endif
