/* 壳系统菜单语言 + opengswin.cfg 持久化（移植壳设置专用，
   不塞原版 System.sav/存档）。菜单语言默认中文，可在系统
   菜单里切中文/日文/英文，存 cfg 的 menu_language=zh|ja|en。
   编码/缩放/全屏等壳设置同存此 cfg（旧 opengswin.ini 兼容读）。 */
#ifndef OGS_SHELL_CFG_H
#define OGS_SHELL_CFG_H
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
    OGS_MI_GAME_LIST, OGS_MI_COUNT
};

static const char *const ogs_menu_strings[3][OGS_MI_COUNT] = {
    { /* zh */
        "文字编码", "文字速度", "画面缩放", "全屏", "主音量",
        "自动阅读（A）", "跳过（K）", "存档画面", "读档画面", "回想",
        "隐藏窗口", "回标题", "鉴赏", "原版游戏设置", "菜单语言",
        "退出游戏", "按住快进", "快存", "快读", "返回游戏列表"
    },
    { /* ja */
        "文字コード", "文字速度", "画面スケール", "フルスクリーン",
        "主音量", "オート（A）", "スキップ（K）", "セーブ画面",
        "ロード画面", "バックログ", "ウィンドウ非表示", "タイトルへ",
        "鑑賞", "原版ゲーム設定", "メニュー言語", "ゲーム終了",
        "長押し早送り", "クイックセーブ", "クイックロード",
        "ゲーム一覧へ"
    },
    { /* en */
        "Encoding", "Text speed", "Scale", "Fullscreen", "Volume",
        "Auto (A)", "Skip (K)", "Save", "Load", "Backlog",
        "Hide window", "Title", "Gallery", "Game settings",
        "Menu language", "Quit", "Hold fast-forward", "Quick save",
        "Quick load", "Game list"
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
#endif
