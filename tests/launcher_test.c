#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ogs_launcher.h"

/* 合成内存文件系统：不依赖真实游戏数据。 */
static int fails;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

typedef struct { const char *path; const char *data; size_t size; } memfile;
typedef struct { const memfile *files; int count; } memfs;

#define F(p, s) { p, s, sizeof(s) - 1 }

static int mem_list(void *user, const char *rel,
                    ogs_launcher_list_cb cb, void *cb_user)
{
    memfs *fs = (memfs *)user;
    size_t rel_len = strlen(rel);
    int i, any = 0;
    char seen[64][128];
    int seen_n = 0;
    for (i = 0; i < fs->count; i++) {
        const char *p = fs->files[i].path;
        const char *rest, *slash;
        char name[128];
        size_t n;
        int is_dir, j, dup = 0;
        if (rel_len) {
            if (strncmp(p, rel, rel_len) != 0 || p[rel_len] != '/')
                continue;
            rest = p + rel_len + 1;
        } else rest = p;
        slash = strchr(rest, '/');
        n = slash ? (size_t)(slash - rest) : strlen(rest);
        if (n >= sizeof(name)) continue;
        memcpy(name, rest, n);
        name[n] = '\0';
        is_dir = slash != NULL;
        for (j = 0; j < seen_n; j++)
            if (strcmp(seen[j], name) == 0) dup = 1;
        if (dup) continue;
        if (seen_n < 64) strcpy(seen[seen_n++], name);
        any = 1;
        if (cb(cb_user, name, is_dir)) break;
    }
    return any;
}

static const memfile *mem_find(memfs *fs, const char *rel)
{
    int i;
    for (i = 0; i < fs->count; i++)
        if (strcmp(fs->files[i].path, rel) == 0) return &fs->files[i];
    return NULL;
}

static int mem_read(void *user, const char *rel, uint8_t **out, size_t *size)
{
    const memfile *f = mem_find((memfs *)user, rel);
    if (!f) return 0;
    *out = (uint8_t *)malloc(f->size ? f->size : 1);
    memcpy(*out, f->data, f->size);
    *size = f->size;
    return 1;
}

static int mem_head(void *user, const char *rel, uint8_t *buf, size_t cap,
                    size_t *out)
{
    const memfile *f = mem_find((memfs *)user, rel);
    if (!f) return 0;
    *out = f->size < cap ? f->size : cap;
    memcpy(buf, f->data, *out);
    return 1;
}

static ogs_launcher_fs make_fs(memfs *m)
{
    ogs_launcher_fs fs;
    fs.user = m;
    fs.list_dir = mem_list;
    fs.read_file = mem_read;
    fs.read_head = mem_head;
    return fs;
}

static const char PACK2[] = "GswSys PACK 2.0\0\0\0\0";
static const char PACK_OGS[] = "OGS2 PACK 1.0\0\0\0\0";
static const char PACK5[] = "DataPack5\0\0\0\0";

static void test_parse(void)
{
    ogs_launcher_entry e;
    char err[128];
    static const char ini[] =
        "\xEF\xBB\xBF; comment\r\n"
        "[game]\r\n"
        "name = \"示例游戏 Example\"\r\n"
        "engine = gswin5\n"
        "entry = TITLE5\n"
        "encoding = GBK\n"
        "cover = art/cover.bmp\n"
        "description = 外传 ; 行内注释\n"
        "order = -2\n"
        "hidden = no\n"
        "unknown_future_key = whatever\n"
        "[other]\n"
        "name = 不应覆盖\n";
    memset(&e, 0, sizeof(e));
    strcpy(e.id, "ex");
    strcpy(e.name, "ex");
    CHECK(ogs_launcher_parse_ini((const uint8_t *)ini, sizeof(ini) - 1,
                                 &e, err, sizeof(err)) == 1);
    CHECK(strcmp(e.name, "示例游戏 Example") == 0);
    CHECK(e.engine == OGS_VERSION_GSWIN5 && !e.engine_auto);
    CHECK(strcmp(e.entry_script, "TITLE5") == 0);
    CHECK(e.has_encoding && e.encoding == OGS2_ENCODING_CP936);
    CHECK(strcmp(e.cover, "art/cover.bmp") == 0);
    CHECK(strcmp(e.description, "外传") == 0);
    CHECK(e.order == -2 && !e.hidden);

    /* 非法值整份失败并报键名 */
    {
        static const char bad[] = "[game]\nengine=gswin9\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
        CHECK(strstr(err, "engine") != NULL);
    }
    {
        static const char bad[] = "cover=../secret.bmp\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
    }
    {
        static const char bad[] = "save_dir=a/b\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
    }
    {
        static const char bad[] = "entry=../TITLE\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
    }
    {
        static const char bad[] = "entry=..\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
    }
    {
        static const char bad[] = "order=1abc\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)bad, sizeof(bad) - 1,
                                     &e, err, sizeof(err)) == 0);
    }
    /* auto / 别名 / 无节头 */
    {
        static const char ok[] = "engine=auto\nencoding=utf8\n";
        CHECK(ogs_launcher_parse_ini((const uint8_t *)ok, sizeof(ok) - 1,
                                     &e, err, sizeof(err)) == 1);
        CHECK(e.engine_auto && e.encoding == OGS2_ENCODING_UTF8);
    }
}

static void test_scan_multi(void)
{
    static const memfile files[] = {
        F("alpha/game.ini",
          "[game]\nname=Alpha Game\nengine=gswin2\nentry=TITLE\n"
          "encoding=cp932\ncover=cover.bmp\norder=2\n"),
        { "alpha/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        { "alpha/GRP.pak", PACK2, sizeof(PACK2) - 1 },
        F("beta/game.ini",
          "[game]\nname=Beta\nengine=auto\nencoding=utf-8\norder=1\n"),
        { "beta/data01.dat", PACK5, sizeof(PACK5) - 1 },
        { "gamma/SCR.pak", PACK_OGS, sizeof(PACK_OGS) - 1 },
        F("broken/game.ini", "[game]\nengine=nope\n"),
        { "broken/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        F("empty/readme.txt", "nothing here"),
        F("hidden1/game.ini", "[game]\nname=Secret\nhidden=1\n"),
        { "hidden1/SCR.pak", PACK2, sizeof(PACK2) - 1 },
    };
    memfs m = { files, (int)(sizeof(files) / sizeof(files[0])) };
    ogs_launcher_fs fs = make_fs(&m);
    ogs_launcher_list *list =
        (ogs_launcher_list *)calloc(1, sizeof(*list));
    const ogs_launcher_entry *a, *b, *g;
    ogs_launcher_list_init(list);
    CHECK(ogs_launcher_scan(list, &fs, "/data/game", NULL) == 4);
    CHECK(list->error_count == 1);
    CHECK(strstr(list->last_error, "broken") != NULL);
    ogs_launcher_finalize(list);
    CHECK(list->count == 4);
    CHECK(ogs_launcher_visible_count(list) == 3);
    /* order 排序：beta(1) 在 alpha(2) 前，gamma/hidden order 0 更前 */
    a = ogs_launcher_find(list, "alpha");
    b = ogs_launcher_find(list, "beta");
    g = ogs_launcher_find(list, "gamma");
    CHECK(a && a->engine == OGS_VERSION_GSWIN2);
    CHECK(a && strcmp(a->roots[0], "/data/game/alpha") == 0);
    CHECK(a && strcmp(a->save_dir, "alpha") == 0);
    CHECK(b && b->engine == OGS_VERSION_GSWIN5 && b->engine_auto);
    CHECK(g && g->auto_detected && g->engine == OGS_VERSION_GSWIN2);
    CHECK(g && strcmp(g->name, "gamma") == 0);
    CHECK(ogs_launcher_find(list, "broken") == NULL);
    CHECK(ogs_launcher_find(list, "empty") == NULL);
    free(list);
}

static void test_scan_legacy_and_merge(void)
{
    /* 旧平铺：根直接放 pak -> legacy 一项，save_dir 空（旧位置） */
    static const memfile flat[] = {
        { "SCR.pak", PACK2, sizeof(PACK2) - 1 },
        { "chs.pak", PACK2, sizeof(PACK2) - 1 },
        F("font.atlas", "OGS2ATLAS1"),
    };
    memfs m = { flat, 3 };
    ogs_launcher_fs fs = make_fs(&m);
    ogs_launcher_list *list =
        (ogs_launcher_list *)calloc(1, sizeof(*list));
    ogs_launcher_list_init(list);
    CHECK(ogs_launcher_scan(list, &fs, "/x/game", "My Game") == 1);
    /* 第二个根平铺累积 roots（低->高优先，旧合并） */
    CHECK(ogs_launcher_scan(list, &fs, "/y/game", "My Game") == 1);
    ogs_launcher_finalize(list);
    CHECK(list->count == 1);
    CHECK(list->entries[0].legacy);
    CHECK(strcmp(list->entries[0].name, "My Game") == 0);
    CHECK(list->entries[0].root_count == 2);
    CHECK(strcmp(list->entries[0].roots[0], "/x/game") == 0);
    CHECK(strcmp(list->entries[0].roots[1], "/y/game") == 0);
    CHECK(list->entries[0].save_dir[0] == '\0');
    CHECK(list->entries[0].engine == OGS_VERSION_GSWIN2);
    free(list);

    /* 单 ini 游戏 + 平铺 legacy -> 并入 roots，不出第二项 */
    {
        static const memfile bundle[] = {
            F("solo/game.ini", "[game]\nname=Solo\nengine=gswin2\n"),
            { "solo/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs mb = { bundle, 2 };
        ogs_launcher_fs fsb = make_fs(&mb);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_scan(list, &fsb, "/bundle/game", NULL);
        ogs_launcher_scan(list, &fs, "/docs/game", NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(strcmp(list->entries[0].name, "Solo") == 0);
        CHECK(list->entries[0].root_count == 2);
        CHECK(strcmp(list->entries[0].roots[1], "/docs/game") == 0);
        /* 单游戏非显式 save_dir 清空 -> 旧存档位置 */
        CHECK(list->entries[0].save_dir[0] == '\0');
        free(list);
    }

    /* 根 game.ini（单游戏 bundle）：子目录不误扫 */
    {
        static const memfile rootini[] = {
            F("game.ini", "[game]\nname=Root Game\nengine=gswin2\n"),
            { "SCR.pak", PACK2, sizeof(PACK2) - 1 },
            { "BGM/track.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs mr = { rootini, 3 };
        ogs_launcher_fs fsr = make_fs(&mr);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        CHECK(ogs_launcher_scan(list, &fsr, "/bundle/game", NULL) == 1);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(strcmp(list->entries[0].name, "Root Game") == 0);
        CHECK(strcmp(list->entries[0].roots[0], "/bundle/game") == 0);
        free(list);
    }

    /* 同 id 高优先根整体替换 */
    {
        static const memfile lo[] = {
            F("g/game.ini", "[game]\nname=Old\nengine=gswin2\n"),
            { "g/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        static const memfile hi[] = {
            F("g/game.ini", "[game]\nname=New\nengine=gswin2\n"),
            { "g/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs ml = { lo, 2 }, mh = { hi, 2 };
        ogs_launcher_fs fsl = make_fs(&ml), fsh = make_fs(&mh);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_scan(list, &fsl, "/bundle/game", NULL);
        ogs_launcher_scan(list, &fsh, "/docs/game", NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(strcmp(list->entries[0].name, "New") == 0);
        CHECK(strcmp(list->entries[0].roots[0], "/docs/game/g") == 0);
        free(list);
    }

    /* 根 game.ini(id="") + 平铺 legacy 同 id 合并：ini 字段与
       两根都保留，roots 低->高（bundle 根在前、平铺在后） */
    {
        static const memfile rootini[] = {
            F("game.ini", "[game]\nname=Root Game\nengine=gswin2\n"
                          "entry=TITLE\nencoding=cp936\n"),
            { "SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs mr = { rootini, 2 };
        ogs_launcher_fs fsr = make_fs(&mr);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_scan(list, &fsr, "/bundle/game", NULL);
        ogs_launcher_add_legacy(list, "/docs", OGS_VERSION_GSWIN2, NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(strcmp(list->entries[0].name, "Root Game") == 0);
        CHECK(strcmp(list->entries[0].entry_script, "TITLE") == 0);
        CHECK(list->entries[0].has_encoding &&
              list->entries[0].encoding == OGS2_ENCODING_CP936);
        CHECK(!list->entries[0].legacy);
        CHECK(list->entries[0].root_count == 2);
        CHECK(strcmp(list->entries[0].roots[0], "/bundle/game") == 0);
        CHECK(strcmp(list->entries[0].roots[1], "/docs") == 0);
        free(list);
    }

    /* 平铺 legacy 先扫、根 game.ini 后扫：roots 仍按扫描先后 */
    {
        static const memfile rootini[] = {
            F("game.ini", "[game]\nname=Docs Game\nengine=gswin2\n"),
            { "SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs mr = { rootini, 2 };
        ogs_launcher_fs fsr = make_fs(&mr);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_add_legacy(list, "/docs", OGS_VERSION_GSWIN2, NULL);
        ogs_launcher_scan(list, &fsr, "/docs/game", NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(strcmp(list->entries[0].name, "Docs Game") == 0);
        CHECK(list->entries[0].root_count == 2);
        CHECK(strcmp(list->entries[0].roots[0], "/docs") == 0);
        CHECK(strcmp(list->entries[0].roots[1], "/docs/game") == 0);
        free(list);
    }

    /* legacy 先于子文件夹游戏出现：合并后 legacy 根在前，
       不覆盖游戏文件夹的包 */
    {
        static const memfile solo[] = {
            F("solo/game.ini", "[game]\nname=Solo\nengine=gswin2\n"),
            { "solo/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs ms = { solo, 2 };
        ogs_launcher_fs fss = make_fs(&ms);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_add_legacy(list, "/docs", OGS_VERSION_GSWIN2, NULL);
        ogs_launcher_scan(list, &fss, "/docs/game", NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 1);
        CHECK(list->entries[0].root_count == 2);
        CHECK(strcmp(list->entries[0].roots[0], "/docs") == 0);
        CHECK(strcmp(list->entries[0].roots[1], "/docs/game/solo") == 0);
        free(list);
    }

    /* 唯一非 legacy 是 hidden：平铺 legacy 不被吞，可见数仍 1 */
    {
        static const memfile hid[] = {
            F("secret/game.ini",
              "[game]\nname=Secret\nhidden=1\nengine=gswin2\n"),
            { "secret/SCR.pak", PACK2, sizeof(PACK2) - 1 },
        };
        memfs mh = { hid, 2 };
        ogs_launcher_fs fsh = make_fs(&mh);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        ogs_launcher_scan(list, &fsh, "/docs/game", NULL);
        ogs_launcher_add_legacy(list, "/docs", OGS_VERSION_GSWIN2, NULL);
        ogs_launcher_finalize(list);
        CHECK(list->count == 2);
        CHECK(ogs_launcher_visible_count(list) == 1);
        free(list);
    }

    /* 空目录 / 不存在：0 项不崩 */
    {
        memfs me = { NULL, 0 };
        ogs_launcher_fs fse = make_fs(&me);
        list = (ogs_launcher_list *)calloc(1, sizeof(*list));
        ogs_launcher_list_init(list);
        CHECK(ogs_launcher_scan(list, &fse, "/nope/game", NULL) == 0);
        ogs_launcher_finalize(list);
        CHECK(list->count == 0);
        free(list);
    }
}

static int started2, started5;
static int cb2(void *user, const ogs_launcher_entry *e)
{
    (void)user; (void)e; started2++; return 1;
}
static int cb5(void *user, const ogs_launcher_entry *e)
{
    (void)user; (void)e; started5++; return 0; /* 未实现：留在列表 */
}

static void test_launch_and_ui(void)
{
    ogs_launcher_list *list =
        (ogs_launcher_list *)calloc(1, sizeof(*list));
    ogs_launcher_launch_cb cb;
    ogs_launcher_ui ui;
    ogs2_fb fb;
    int i, x, y, w, h;
    ogs_launcher_list_init(list);
    for (i = 0; i < 10; i++) {
        ogs_launcher_entry *e = &list->entries[list->count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->id, sizeof(e->id), "g%d", i);
        snprintf(e->name, sizeof(e->name), "Game %d", i);
        e->engine = i % 2 ? OGS_VERSION_GSWIN5 : OGS_VERSION_GSWIN2;
        e->order = i;
    }
    list->entries[3].hidden = 1;
    ogs_launcher_finalize(list);

    cb.user = NULL; cb.start_gswin2 = cb2; cb.start_gswin5 = cb5;
    CHECK(ogs_launcher_launch(&list->entries[0], &cb) == 1 && started2 == 1);
    CHECK(ogs_launcher_launch(&list->entries[1], &cb) == 0 && started5 == 1);
    CHECK(ogs_launcher_backend_ops(&list->entries[0]) != NULL);
    CHECK(ogs_launcher_backend_ops(&list->entries[0])->version ==
          OGS_VERSION_GSWIN2);

    ogs_launcher_ui_init(&ui, list, 800, 600);
    CHECK(ui.count == 9); /* hidden 不进 UI */
    CHECK(ui.cols == 4);
    CHECK(ogs_launcher_ui_selected(&ui) == &list->entries[0]);
    ogs_launcher_ui_move(&ui, 1, 0);
    CHECK(ui.selected == 1);
    ogs_launcher_ui_move(&ui, 0, 1);
    CHECK(ui.selected == 5);
    ogs_launcher_ui_move(&ui, 0, 99); /* 钳到末项并滚动 */
    CHECK(ui.selected == ui.count - 1);
    CHECK(ui.scroll_row > 0);
    ogs_launcher_ui_wheel(&ui, -1);
    CHECK(ui.selected == ui.count - 1 - ui.cols);
    /* 点按首卡 */
    ui.selected = 0; ui.scroll_row = 0;
    CHECK(ogs_launcher_ui_card_rect(&ui, 0, &x, &y, &w, &h) == 1);
    CHECK(ogs_launcher_ui_tap(&ui, x + w / 2, y + h / 2) == 0);
    CHECK(ogs_launcher_ui_tap(&ui, 2, 2) == -1);

    /* 帧缓冲绘制：占位封面 + 选中边框像素可查 */
    memset(&fb, 0, sizeof(fb));
    CHECK(ogs2_fb_init(&fb, 800, 600) == OGS2_OK);
    ogs_launcher_ui_draw(&ui, &fb, NULL, 0, NULL, NULL);
    CHECK(fb.px[y * 800 + x] == ogs2_rgb565(255, 220, 80));
    CHECK(fb.px[10 * 800 + 10] == ogs2_rgb565(18, 18, 32));
    ogs2_fb_free(&fb);
    free(list);
}

static void test_cover_bmp(void)
{
    /* 2x2 24bpp BMP（底行在前）：红绿/蓝白 */
    uint8_t bmp[54 + 16];
    ogs2_image img;
    memset(bmp, 0, sizeof(bmp));
    bmp[0] = 'B'; bmp[1] = 'M';
    bmp[10] = 54;              /* data offset */
    bmp[14] = 40;              /* DIB size */
    bmp[18] = 2;               /* width */
    bmp[22] = 2;               /* height */
    bmp[26] = 1;               /* planes */
    bmp[28] = 24;              /* bpp */
    /* 底行：蓝(BGR FF0000) 白(FFFFFF) + 2B padding */
    bmp[54] = 255; bmp[57] = 255; bmp[58] = 255; bmp[59] = 255;
    /* 顶行：红(0000FF) 绿(00FF00) */
    bmp[64] = 255; bmp[66] = 255;
    CHECK(ogs_launcher_cover_decode(bmp, sizeof(bmp), &img) == 1);
    CHECK(img.width == 2 && img.height == 2);
    CHECK(img.px[0] == ogs2_rgb565(255, 0, 0));
    CHECK(img.px[1] == ogs2_rgb565(0, 255, 0));
    CHECK(img.px[2] == ogs2_rgb565(0, 0, 255));
    CHECK(img.px[3] == ogs2_rgb565(255, 255, 255));
    ogs2_image_free(&img);
    CHECK(ogs_launcher_cover_decode((const uint8_t *)"junk", 4, &img) == 0);
    /* BMP 高度 INT_MIN：取负 UB，必须先挡下（ASan/UBSan 回归） */
    bmp[22] = 0; bmp[23] = 0; bmp[24] = 0; bmp[25] = 0x80;
    CHECK(ogs_launcher_cover_decode(bmp, sizeof(bmp), &img) == 0);
}

int main(void)
{
    test_parse();
    test_scan_multi();
    test_scan_legacy_and_merge();
    test_launch_and_ui();
    test_cover_bmp();
    printf(fails ? "launcher_test FAILED %d\n" : "launcher_test ok\n", fails);
    return fails != 0;
}
