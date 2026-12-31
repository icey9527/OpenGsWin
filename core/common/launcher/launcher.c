#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "ogs_launcher.h"

/* 启动界面核心：扫描/解析/列表 UI。纯 C99，无平台 API，
   文件系统由壳层回调（见 ogs_launcher.h、docs/launcher.md）。 */

#define MAX_DIR_ENTRIES 512
#define MAX_INI_SIZE (64 * 1024)

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!cap) return;
    n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        a++; b++;
    }
    return *a == *b;
}

/* 相对路径合法性：非空、无绝对路径、无 .. 段、无反斜杠/冒号。 */
static int rel_path_ok(const char *p)
{
    const char *s = p;
    if (!p || !p[0] || p[0] == '/') return 0;
    while (*s) {
        const char *slash = strchr(s, '/');
        size_t len = slash ? (size_t)(slash - s) : strlen(s);
        if (len == 0) return 0;
        if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
        if (len == 1 && s[0] == '.') return 0;
        if (!slash) break;
        s = slash + 1;
    }
    return strchr(p, '\\') == NULL && strchr(p, ':') == NULL;
}

/* 单段名字（save_dir/id）：不含分隔符。 */
static int single_name_ok(const char *p)
{
    return p && p[0] && !strchr(p, '/') && !strchr(p, '\\') &&
           strcmp(p, ".") != 0 && strcmp(p, "..") != 0;
}

void ogs_launcher_list_init(ogs_launcher_list *list)
{
    if (list) memset(list, 0, sizeof(*list));
}

/* ---------- ini 解析 ---------- */

static void trim(char *s)
{
    char *e;
    while (*s && isspace((unsigned char)*s)) memmove(s, s + 1, strlen(s));
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
}

static int parse_engine(const char *v, ogs_launcher_entry *e)
{
    if (eq_ci(v, "auto") || v[0] == '\0') {
        e->engine = OGS_VERSION_UNKNOWN;
        e->engine_auto = 1;
    } else if (eq_ci(v, "gswin2") || strcmp(v, "2") == 0) {
        e->engine = OGS_VERSION_GSWIN2;
        e->engine_auto = 0;
    } else if (eq_ci(v, "gswin5") || strcmp(v, "5") == 0) {
        e->engine = OGS_VERSION_GSWIN5;
        e->engine_auto = 0;
    } else return 0;
    return 1;
}

static int parse_encoding(const char *v, ogs_launcher_entry *e)
{
    if (eq_ci(v, "cp932") || eq_ci(v, "shift_jis") || eq_ci(v, "sjis") ||
        eq_ci(v, "shift-jis"))
        e->encoding = OGS2_ENCODING_CP932;
    else if (eq_ci(v, "cp936") || eq_ci(v, "gbk") || eq_ci(v, "gb2312"))
        e->encoding = OGS2_ENCODING_CP936;
    else if (eq_ci(v, "utf-8") || eq_ci(v, "utf8"))
        e->encoding = OGS2_ENCODING_UTF8;
    else if (v[0] == '\0') { e->has_encoding = 0; return 1; }
    else return 0;
    e->has_encoding = 1;
    return 1;
}

static int parse_bool(const char *v, int *out)
{
    if (eq_ci(v, "1") || eq_ci(v, "true") || eq_ci(v, "yes") ||
        eq_ci(v, "on")) { *out = 1; return 1; }
    if (eq_ci(v, "0") || eq_ci(v, "false") || eq_ci(v, "no") ||
        eq_ci(v, "off") || v[0] == '\0') { *out = 0; return 1; }
    return 0;
}

int ogs_launcher_parse_ini(const uint8_t *data, size_t size,
                           ogs_launcher_entry *entry,
                           char *err, size_t err_cap)
{
    char *buf, *p, *line;
    int in_game = 1; /* 无节头也认；[game] 之外的节忽略其键 */
    if (err && err_cap) err[0] = '\0';
    if (!data || !entry || size > MAX_INI_SIZE) {
        if (err && err_cap) copy_str(err, err_cap, "ini too large or empty");
        return 0;
    }
    buf = (char *)malloc(size + 1);
    if (!buf) return 0;
    memcpy(buf, data, size);
    buf[size] = '\0';
    p = buf;
    if (size >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB &&
        (uint8_t)p[2] == 0xBF)
        p += 3; /* UTF-8 BOM */
    while (*p) {
        char *eq, *key, *val;
        line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = '\0';
        trim(line);
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            char *close = strchr(line, ']');
            if (close) {
                *close = '\0';
                trim(line + 1);
                in_game = eq_ci(line + 1, "game");
            }
            continue;
        }
        if (!in_game) continue;
        eq = strchr(line, '=');
        if (!eq) continue; /* 无 = 的行忽略，不整份失败 */
        *eq = '\0';
        key = line; val = eq + 1;
        trim(key); trim(val);
        /* 去掉成对引号；行内注释只认 " ;"（值里可含 ; 本身） */
        if (val[0] == '"' && strlen(val) >= 2 &&
            val[strlen(val) - 1] == '"') {
            val[strlen(val) - 1] = '\0';
            val++;
        } else {
            char *c;
            for (c = val; *c; c++)
                if (*c == ';' && c > val &&
                    isspace((unsigned char)c[-1])) { *c = '\0'; break; }
            trim(val);
        }
        if (eq_ci(key, "name")) {
            if (val[0]) copy_str(entry->name, sizeof(entry->name), val);
        } else if (eq_ci(key, "description") || eq_ci(key, "desc")) {
            copy_str(entry->description, sizeof(entry->description), val);
        } else if (eq_ci(key, "cover")) {
            if (val[0] && !rel_path_ok(val)) goto bad;
            copy_str(entry->cover, sizeof(entry->cover), val);
        } else if (eq_ci(key, "engine")) {
            if (!parse_engine(val, entry)) goto bad;
        } else if (eq_ci(key, "entry") || eq_ci(key, "entry_script") ||
                   eq_ci(key, "script")) {
            size_t i;
            if (strcmp(val, ".") == 0 || strcmp(val, "..") == 0)
                goto bad;
            for (i = 0; val[i]; i++)
                if (!isalnum((unsigned char)val[i]) && val[i] != '_' &&
                    val[i] != '-' && val[i] != '.') goto bad;
            copy_str(entry->entry_script, sizeof(entry->entry_script), val);
        } else if (eq_ci(key, "encoding")) {
            if (!parse_encoding(val, entry)) goto bad;
        } else if (eq_ci(key, "save_dir")) {
            if (val[0] && !single_name_ok(val)) goto bad;
            copy_str(entry->save_dir, sizeof(entry->save_dir), val);
            entry->save_dir_explicit = val[0] != '\0';
        } else if (eq_ci(key, "order")) {
            char *end = NULL;
            long v = strtol(val, &end, 10);
            if (end == val || *end != '\0') goto bad;
            if (v > 100000) v = 100000;
            if (v < -100000) v = -100000;
            entry->order = (int)v;
        } else if (eq_ci(key, "hidden")) {
            if (!parse_bool(val, &entry->hidden)) goto bad;
        }
        /* 未知键忽略：向前兼容新字段 */
        continue;
    bad:
        if (err && err_cap) {
            copy_str(err, err_cap, "bad value for key: ");
            strncat(err, key, err_cap - strlen(err) - 1);
        }
        free(buf);
        return 0;
    }
    free(buf);
    return 1;
}

/* ---------- 目录收集与包头探测 ---------- */

typedef struct {
    char names[MAX_DIR_ENTRIES][128];
    int is_dir[MAX_DIR_ENTRIES];
    int count;
} dir_list;

static int collect_cb(void *user, const char *name, int is_dir)
{
    dir_list *d = (dir_list *)user;
    if (!name || !name[0] || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0)
        return 0;
    if (d->count >= MAX_DIR_ENTRIES) return 1;
    copy_str(d->names[d->count], sizeof(d->names[0]), name);
    d->is_dir[d->count] = is_dir;
    d->count++;
    return 0;
}

static int collect(const ogs_launcher_fs *fs, const char *rel, dir_list *d)
{
    int i, j;
    d->count = 0;
    if (!fs || !fs->list_dir) return 0;
    if (!fs->list_dir(fs->user, rel, collect_cb, d)) return 0;
    /* 排序保证探测/扫描顺序与文件系统枚举顺序无关 */
    for (i = 1; i < d->count; i++) {
        char name[128];
        int is_dir = d->is_dir[i];
        copy_str(name, sizeof(name), d->names[i]);
        for (j = i - 1; j >= 0 && strcmp(d->names[j], name) > 0; j--) {
            copy_str(d->names[j + 1], sizeof(d->names[0]), d->names[j]);
            d->is_dir[j + 1] = d->is_dir[j];
        }
        copy_str(d->names[j + 1], sizeof(d->names[0]), name);
        d->is_dir[j + 1] = is_dir;
    }
    return 1;
}

static void join_rel(char *out, size_t cap, const char *a, const char *b)
{
    if (!a || !a[0]) { copy_str(out, cap, b); return; }
    if (!b || !b[0]) { copy_str(out, cap, a); return; }
    copy_str(out, cap, a);
    strncat(out, "/", cap - strlen(out) - 1);
    strncat(out, b, cap - strlen(out) - 1);
}

static ogs_version detect_head(const uint8_t *data, size_t size)
{
    const ogs_backend_ops *ops;
    /* 重打包格式只有 GsWin2 有，通用探测表未收，启动层补认 */
    if (size >= 13 && memcmp(data, "OGS2 PACK 1.0", 13) == 0)
        return OGS_VERSION_GSWIN2;
    ops = ogs_backend_detect(data, size);
    return ops ? ops->version : OGS_VERSION_UNKNOWN;
}

ogs_version ogs_launcher_probe_engine(const ogs_launcher_fs *fs,
                                      const char *rel_dir, int *mixed)
{
    dir_list *d;
    ogs_version found = OGS_VERSION_UNKNOWN;
    int i;
    if (mixed) *mixed = 0;
    if (!fs || !fs->read_head) return OGS_VERSION_UNKNOWN;
    d = (dir_list *)calloc(1, sizeof(*d));
    if (!d) return OGS_VERSION_UNKNOWN;
    if (collect(fs, rel_dir ? rel_dir : "", d)) {
        for (i = 0; i < d->count; i++) {
            char rel[512];
            uint8_t head[32];
            size_t got = 0;
            ogs_version v;
            if (d->is_dir[i]) continue;
            if (eq_ci(d->names[i], "game.ini") ||
                eq_ci(d->names[i], "font.atlas"))
                continue;
            join_rel(rel, sizeof(rel), rel_dir, d->names[i]);
            if (!fs->read_head(fs->user, rel, head, sizeof(head), &got))
                continue;
            v = detect_head(head, got);
            if (v == OGS_VERSION_UNKNOWN) continue;
            if (found == OGS_VERSION_UNKNOWN) found = v;
            else if (v != found && mixed) *mixed = 1;
        }
    }
    free(d);
    return found;
}

/* ---------- 条目合并 ---------- */

static const char *base_name(const char *path)
{
    const char *s;
    if (!path || !path[0]) return "";
    s = path + strlen(path);
    while (s > path && s[-1] == '/') s--;
    while (s > path && s[-1] != '/') s--;
    return s;
}

/* roots 按扫描先后（低->高优先）去重累积。 */
static void roots_append(ogs_launcher_entry *dst,
                         const ogs_launcher_entry *src)
{
    int r, k;
    for (r = 0; r < src->root_count &&
                dst->root_count < OGS_LAUNCHER_MAX_ROOTS; r++) {
        int dup = 0;
        for (k = 0; k < dst->root_count; k++)
            if (strcmp(dst->roots[k], src->roots[r]) == 0) dup = 1;
        if (!dup)
            copy_str(dst->roots[dst->root_count++],
                     sizeof(dst->roots[0]), src->roots[r]);
    }
}

/* 加入或按 id 替换。legacy 与 ini/自动条目同 id（根 game.ini 的
   id="" 与平铺 legacy 相撞）时合并 roots 并保留 ini 字段，不整项
   替换——否则 bundle 根 ini 游戏会被 Documents 平铺项吞掉，
   name/entry/encoding 与 bundle 资源根全丢。两非 legacy 同 id
   仍高优先根整体替换。返回下标，满返回 -1。 */
static int list_put(ogs_launcher_list *list, const ogs_launcher_entry *e)
{
    int i;
    for (i = 0; i < list->count; i++) {
        ogs_launcher_entry *dst = &list->entries[i];
        if (strcmp(dst->id, e->id) != 0) continue;
        if (e->legacy && dst->legacy) {
            roots_append(dst, e);
            if (dst->engine == OGS_VERSION_UNKNOWN)
                dst->engine = e->engine;
            if (e->mixed_engine) dst->mixed_engine = 1;
            return i;
        }
        if (e->legacy != dst->legacy) {
            ogs_launcher_entry merged = e->legacy ? *dst : *e;
            ogs_version legacy_engine =
                e->legacy ? e->engine : dst->engine;
            int mixed = dst->mixed_engine || e->mixed_engine;
            merged.root_count = 0;
            roots_append(&merged, dst); /* 先扫到的根优先级低 */
            roots_append(&merged, e);
            if (merged.engine == OGS_VERSION_UNKNOWN)
                merged.engine = legacy_engine;
            merged.mixed_engine = mixed;
            merged.legacy = 0;
            *dst = merged;
            return i;
        }
        *dst = *e; /* 高优先根整体替换，位置不变 */
        return i;
    }
    if (list->count >= OGS_LAUNCHER_MAX_GAMES) return -1;
    list->entries[list->count] = *e;
    return list->count++;
}

static void entry_defaults(ogs_launcher_entry *e, const char *id,
                           const char *root_path, const char *rel_dir)
{
    char root[512];
    memset(e, 0, sizeof(*e));
    copy_str(e->id, sizeof(e->id), id);
    copy_str(e->name, sizeof(e->name), id[0] ? id : "Game");
    e->engine = OGS_VERSION_UNKNOWN;
    e->engine_auto = 1;
    join_rel(root, sizeof(root), root_path, rel_dir);
    copy_str(e->roots[0], sizeof(e->roots[0]), root);
    e->root_count = 1;
    if (id[0]) copy_str(e->save_dir, sizeof(e->save_dir), id);
}

static int scan_one_ini(ogs_launcher_list *list, const ogs_launcher_fs *fs,
                        const char *root_path, const char *rel_dir,
                        const char *id)
{
    char rel[512], err[128];
    uint8_t *data = NULL;
    size_t size = 0;
    ogs_launcher_entry e;
    join_rel(rel, sizeof(rel), rel_dir, "game.ini");
    if (!fs->read_file || !fs->read_file(fs->user, rel, &data, &size))
        return 0;
    entry_defaults(&e, id, root_path, rel_dir);
    if (!ogs_launcher_parse_ini(data, size, &e, err, sizeof(err))) {
        list->error_count++;
        copy_str(list->last_error, sizeof(list->last_error), rel);
        strncat(list->last_error, ": ",
                sizeof(list->last_error) - strlen(list->last_error) - 1);
        strncat(list->last_error, err,
                sizeof(list->last_error) - strlen(list->last_error) - 1);
        free(data);
        return 0;
    }
    free(data);
    if (e.engine_auto)
        e.engine = ogs_launcher_probe_engine(fs, rel_dir, &e.mixed_engine);
    return list_put(list, &e) >= 0;
}

int ogs_launcher_scan(ogs_launcher_list *list, const ogs_launcher_fs *fs,
                      const char *root_path, const char *legacy_name)
{
    dir_list *d;
    int i, added = 0, has_root_ini = 0;
    if (!list || !fs || !fs->list_dir) return -1;
    if (!root_path) root_path = "";
    d = (dir_list *)calloc(1, sizeof(*d));
    if (!d) return -1;
    if (!collect(fs, "", d)) { free(d); return 0; }
    for (i = 0; i < d->count; i++)
        if (!d->is_dir[i] && eq_ci(d->names[i], "game.ini"))
            has_root_ini = 1;
    if (has_root_ini) {
        /* 根即游戏文件夹（单游戏 bundle）：只认根 ini，不扫子目录，
           免得包内散文件子目录被误认成别的游戏。 */
        const char *id = base_name(root_path);
        added = scan_one_ini(list, fs, root_path, "",
                             strcmp(id, "game") == 0 ? "" : id);
        free(d);
        return added;
    }
    for (i = 0; i < d->count; i++) {
        char rel[256];
        dir_list *sub;
        int j, sub_ini = 0;
        ogs_version v;
        int mixed = 0;
        ogs_launcher_entry e;
        if (!d->is_dir[i]) continue;
        copy_str(rel, sizeof(rel), d->names[i]);
        sub = (dir_list *)calloc(1, sizeof(*sub));
        if (!sub) continue;
        if (collect(fs, rel, sub))
            for (j = 0; j < sub->count; j++)
                if (!sub->is_dir[j] && eq_ci(sub->names[j], "game.ini"))
                    sub_ini = 1;
        free(sub);
        if (sub_ini) {
            added += scan_one_ini(list, fs, root_path, rel, rel);
            continue;
        }
        v = ogs_launcher_probe_engine(fs, rel, &mixed);
        if (v == OGS_VERSION_UNKNOWN) continue;
        entry_defaults(&e, rel, root_path, rel);
        e.engine = v;
        e.engine_auto = 1;
        e.auto_detected = 1;
        e.mixed_engine = mixed;
        if (list_put(list, &e) >= 0) added++;
    }
    /* 根平铺 pak -> legacy 一项 */
    {
        int mixed = 0;
        ogs_version v = ogs_launcher_probe_engine(fs, "", &mixed);
        if (v != OGS_VERSION_UNKNOWN) {
            ogs_launcher_entry e;
            entry_defaults(&e, "", root_path, "");
            e.engine = v;
            e.legacy = 1;
            e.mixed_engine = mixed;
            e.save_dir[0] = '\0';
            if (legacy_name && legacy_name[0])
                copy_str(e.name, sizeof(e.name), legacy_name);
            else if (base_name(root_path)[0] &&
                     strcmp(base_name(root_path), "game") != 0)
                copy_str(e.name, sizeof(e.name), base_name(root_path));
            if (list_put(list, &e) >= 0) added++;
        }
    }
    free(d);
    return added;
}

int ogs_launcher_add_legacy(ogs_launcher_list *list, const char *root_path,
                            ogs_version engine, const char *name)
{
    ogs_launcher_entry e;
    if (!list || engine == OGS_VERSION_UNKNOWN) return -1;
    entry_defaults(&e, "", root_path ? root_path : "", "");
    e.engine = engine;
    e.legacy = 1;
    e.save_dir[0] = '\0';
    if (name && name[0]) copy_str(e.name, sizeof(e.name), name);
    return list_put(list, &e);
}

void ogs_launcher_finalize(ogs_launcher_list *list)
{
    int i, j, legacy_idx = -1, non_legacy = 0, non_legacy_idx = -1;
    if (!list) return;
    for (i = 0; i < list->count; i++) {
        if (list->entries[i].legacy) legacy_idx = i;
        else { non_legacy++; non_legacy_idx = i; }
    }
    /* 单个 ini/自动游戏 + 平铺 legacy：并入为额外资源根（旧合并）。
       多个游戏时 legacy 独立成项，用户自己选。唯一非 legacy 是
       hidden 时不合并：可见的平铺游戏不能被隐藏项吞掉变零游戏。
       roots 顺序按条目出现先后（扫描低->高优先）：legacy 先出现
       （如 Documents 根平铺在 Documents/game/<游戏> 之前扫到）
       其根排在游戏根之前，不反客为主覆盖游戏文件夹的包。 */
    if (legacy_idx >= 0 && non_legacy == 1 &&
        !list->entries[non_legacy_idx].hidden) {
        ogs_launcher_entry *dst = &list->entries[non_legacy_idx];
        ogs_launcher_entry *src = &list->entries[legacy_idx];
        ogs_launcher_entry merged = *dst;
        merged.root_count = 0;
        if (legacy_idx < non_legacy_idx) {
            roots_append(&merged, src);
            roots_append(&merged, dst);
        } else {
            roots_append(&merged, dst);
            roots_append(&merged, src);
        }
        if (merged.engine == OGS_VERSION_UNKNOWN)
            merged.engine = src->engine;
        if (src->mixed_engine) merged.mixed_engine = 1;
        *dst = merged;
        memmove(&list->entries[legacy_idx], &list->entries[legacy_idx + 1],
                (size_t)(list->count - legacy_idx - 1) *
                    sizeof(list->entries[0]));
        list->count--;
    }
    if (list->count == 1 && !list->entries[0].save_dir_explicit)
        list->entries[0].save_dir[0] = '\0'; /* 单游戏用旧存档位置 */
    /* 插入排序：order -> name -> id（条目少，低配无妨） */
    for (i = 1; i < list->count; i++) {
        ogs_launcher_entry tmp = list->entries[i];
        for (j = i - 1; j >= 0; j--) {
            ogs_launcher_entry *a = &list->entries[j];
            int cmp = a->order != tmp.order
                          ? (a->order < tmp.order ? -1 : 1)
                      : strcmp(a->name, tmp.name) != 0
                          ? strcmp(a->name, tmp.name)
                          : strcmp(a->id, tmp.id);
            if (cmp <= 0) break;
            list->entries[j + 1] = *a;
        }
        list->entries[j + 1] = tmp;
    }
}

const ogs_launcher_entry *ogs_launcher_find(const ogs_launcher_list *list,
                                            const char *id)
{
    int i;
    if (!list || !id) return NULL;
    for (i = 0; i < list->count; i++)
        if (strcmp(list->entries[i].id, id) == 0)
            return &list->entries[i];
    return NULL;
}

int ogs_launcher_visible_count(const ogs_launcher_list *list)
{
    int i, n = 0;
    if (!list) return 0;
    for (i = 0; i < list->count; i++)
        if (!list->entries[i].hidden) n++;
    return n;
}

int ogs_launcher_launch(const ogs_launcher_entry *entry,
                        const ogs_launcher_launch_cb *cb)
{
    if (!entry || !cb) return -1;
    if (entry->engine == OGS_VERSION_GSWIN2 && cb->start_gswin2)
        return cb->start_gswin2(cb->user, entry);
    if (entry->engine == OGS_VERSION_GSWIN5 && cb->start_gswin5)
        return cb->start_gswin5(cb->user, entry);
    return -1;
}

const ogs_backend_ops *ogs_launcher_backend_ops(
    const ogs_launcher_entry *entry)
{
    size_t n = 0, i;
    const ogs_backend_ops *const *all;
    if (!entry) return NULL;
    all = ogs_backends(&n);
    for (i = 0; i < n; i++)
        if (all[i]->version == entry->engine) return all[i];
    return NULL;
}

/* ---------- 封面解码（BMP / GRP） ---------- */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int cover_decode_bmp(const uint8_t *data, size_t size,
                            ogs2_image *img)
{
    uint32_t off, dib, w, hgt, compression;
    int bpp, top_down, x, y;
    size_t stride;
    if (size < 54 || data[0] != 'B' || data[1] != 'M') return 0;
    off = rd32(data + 10);
    dib = rd32(data + 14);
    if (dib < 40) return 0;
    w = rd32(data + 18);
    hgt = rd32(data + 22);
    top_down = (int32_t)hgt < 0;
    if (hgt == 0x80000000u) return 0; /* -INT_MIN 是 UB，先挡 */
    if (top_down) hgt = (uint32_t)(-(int32_t)hgt);
    bpp = rd16(data + 28);
    compression = rd32(data + 30);
    if ((bpp != 24 && bpp != 32) || compression != 0 ||
        w == 0 || hgt == 0 || w > 1024 || hgt > 1024)
        return 0;
    stride = ((size_t)w * (size_t)(bpp / 8) + 3) & ~(size_t)3;
    if (off > size || stride * hgt > size - off) return 0;
    memset(img, 0, sizeof(*img));
    img->width = (int)w;
    img->height = (int)hgt;
    img->px = (uint16_t *)malloc((size_t)w * hgt * sizeof(uint16_t));
    if (!img->px) return 0;
    for (y = 0; y < (int)hgt; y++) {
        int sy = top_down ? y : (int)hgt - 1 - y;
        const uint8_t *row = data + off + (size_t)sy * stride;
        for (x = 0; x < (int)w; x++) {
            const uint8_t *px = row + (size_t)x * (bpp / 8);
            img->px[(size_t)y * w + x] = ogs2_rgb565(px[2], px[1], px[0]);
        }
    }
    return 1;
}

int ogs_launcher_cover_decode(const uint8_t *data, size_t size,
                              ogs2_image *img)
{
    if (!data || !img) return 0;
    memset(img, 0, sizeof(*img));
    if (cover_decode_bmp(data, size, img)) return 1;
    if (ogs2_grp_decode(data, size, img) == OGS2_OK &&
        img->width <= 1024 && img->height <= 1024)
        return 1;
    ogs2_image_free(img);
    memset(img, 0, sizeof(*img));
    return 0;
}

/* ---------- 列表 UI ---------- */

void ogs_launcher_ui_init(ogs_launcher_ui *ui,
                          const ogs_launcher_list *list,
                          int width, int height)
{
    int i;
    memset(ui, 0, sizeof(*ui));
    ui->list = list;
    ui->width = width;
    ui->height = height;
    ui->margin = 24;
    ui->gap = 16;
    ui->header_h = 64;
    ui->card_w = 176;
    ui->card_h = 224;
    ui->cols = (width - ui->margin * 2 + ui->gap) /
               (ui->card_w + ui->gap);
    if (ui->cols < 1) ui->cols = 1;
    /* 窄屏缩卡片宽度凑满一行 */
    if (ui->cols == 1 && width - ui->margin * 2 < ui->card_w)
        ui->card_w = width - ui->margin * 2;
    ui->rows_visible = (height - ui->header_h - ui->margin + ui->gap) /
                       (ui->card_h + ui->gap);
    if (ui->rows_visible < 1) ui->rows_visible = 1;
    if (list)
        for (i = 0; i < list->count; i++)
            if (!list->entries[i].hidden)
                ui->visible[ui->count++] = i;
}

static void ui_ensure_visible(ogs_launcher_ui *ui)
{
    int row, rows;
    if (ui->count == 0) { ui->scroll_row = 0; return; }
    row = ui->selected / ui->cols;
    rows = (ui->count + ui->cols - 1) / ui->cols;
    if (row < ui->scroll_row) ui->scroll_row = row;
    if (row >= ui->scroll_row + ui->rows_visible)
        ui->scroll_row = row - ui->rows_visible + 1;
    if (ui->scroll_row > rows - ui->rows_visible)
        ui->scroll_row = rows - ui->rows_visible;
    if (ui->scroll_row < 0) ui->scroll_row = 0;
}

void ogs_launcher_ui_move(ogs_launcher_ui *ui, int dx, int dy)
{
    int n;
    if (!ui || ui->count == 0) return;
    n = ui->selected + dx + dy * ui->cols;
    if (n < 0) n = 0;
    if (n >= ui->count) n = ui->count - 1;
    ui->selected = n;
    ui_ensure_visible(ui);
}

void ogs_launcher_ui_wheel(ogs_launcher_ui *ui, int dir)
{
    if (!ui || ui->count == 0) return;
    ui->scroll_row += dir > 0 ? 1 : -1;
    ui->selected += (dir > 0 ? 1 : -1) * ui->cols;
    if (ui->selected < 0) ui->selected = 0;
    if (ui->selected >= ui->count) ui->selected = ui->count - 1;
    ui_ensure_visible(ui);
}

int ogs_launcher_ui_card_rect(const ogs_launcher_ui *ui, int visible_index,
                              int *x, int *y, int *w, int *h)
{
    int col, row;
    if (!ui || visible_index < 0 || visible_index >= ui->count)
        return 0;
    col = visible_index % ui->cols;
    row = visible_index / ui->cols - ui->scroll_row;
    if (row < 0 || row >= ui->rows_visible) return 0;
    *x = ui->margin + col * (ui->card_w + ui->gap);
    *y = ui->header_h + row * (ui->card_h + ui->gap);
    *w = ui->card_w;
    *h = ui->card_h;
    return 1;
}

int ogs_launcher_ui_tap(ogs_launcher_ui *ui, int x, int y)
{
    int i;
    if (!ui) return -1;
    for (i = 0; i < ui->count; i++) {
        int cx, cy, cw, ch;
        if (!ogs_launcher_ui_card_rect(ui, i, &cx, &cy, &cw, &ch))
            continue;
        if (x >= cx && x < cx + cw && y >= cy && y < cy + ch) {
            ui->selected = i;
            return ui->visible[i];
        }
    }
    return -1;
}

const ogs_launcher_entry *ogs_launcher_ui_selected(
    const ogs_launcher_ui *ui)
{
    if (!ui || ui->count == 0 || !ui->list) return NULL;
    return &ui->list->entries[ui->visible[ui->selected]];
}

/* UTF-8 文字绘制（图集字形）：半角 cell=px/2，全角=px，超宽截断。 */
static void draw_text_utf8(ogs2_fb *fb, const ogs2_atlas *atlas,
                           int x, int y, int max_w, int px,
                           const char *s, uint16_t color)
{
    int cx = x;
    size_t len = strlen(s), pos = 0;
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(OGS2_ENCODING_UTF8,
                                             (const uint8_t *)s + pos,
                                             len - pos, &adv);
        int cell = key < 0x80 ? px / 2 : px;
        if (cx + cell > x + max_w) break;
        if (key != ' ')
            ogs2_text_draw_glyph(fb, atlas, key, cx, y, cell, px, color);
        cx += cell;
        pos += adv ? adv : 1;
    }
}

/* 封面等比裁切填满目标矩形（最近邻，低配够用）。 */
static void blit_cover_fill(ogs2_fb *fb, const ogs2_image *img,
                            int dx, int dy, int dw, int dh)
{
    int x, y, sw, sh, sx0, sy0;
    if (!img || !img->px || img->width <= 0 || img->height <= 0) return;
    /* 源裁切窗口与目标同宽高比，居中 */
    if (img->width * dh > img->height * dw) {
        sh = img->height;
        sw = img->height * dw / dh;
    } else {
        sw = img->width;
        sh = img->width * dh / dw;
    }
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    sx0 = (img->width - sw) / 2;
    sy0 = (img->height - sh) / 2;
    for (y = 0; y < dh; y++) {
        int py = dy + y;
        int sy;
        if (py < 0 || py >= fb->height) continue;
        sy = sy0 + y * sh / dh;
        for (x = 0; x < dw; x++) {
            int px = dx + x;
            if (px < 0 || px >= fb->width) continue;
            fb->px[py * fb->width + px] =
                img->px[sy * img->width + sx0 + x * sw / dw];
        }
    }
}

static uint16_t placeholder_color(const char *name)
{
    static const uint16_t palette[] = {
        0x2A6B, 0x5A2B, 0x2B5A, 0x6B2A, 0x3A6B, 0x6B3A, 0x2B6B, 0x5B4A
    };
    unsigned h = 5381;
    while (*name) h = h * 33 + (unsigned char)*name++;
    return palette[h % (sizeof(palette) / sizeof(palette[0]))];
}

void ogs_launcher_ui_draw(const ogs_launcher_ui *ui, ogs2_fb *fb,
                          const ogs2_atlas *atlas, int draw_text,
                          ogs_launcher_cover_cb cover_cb, void *cover_user)
{
    int i, name_h = 56;
    if (!ui || !fb || !fb->px) return;
    ogs2_fb_clear(fb, ogs2_rgb565(18, 18, 32));
    if (draw_text)
        draw_text_utf8(fb, atlas, ui->margin, 18, ui->width - ui->margin * 2,
                       28, "OpenGsWin", ogs2_rgb565(255, 220, 80));
    for (i = 0; i < ui->count; i++) {
        int x, y, w, h, cover_h;
        const ogs_launcher_entry *e;
        const ogs2_image *cover = NULL;
        if (!ogs_launcher_ui_card_rect(ui, i, &x, &y, &w, &h))
            continue;
        e = &ui->list->entries[ui->visible[i]];
        cover_h = h - name_h;
        ogs2_fb_fill_rect(fb, x, y, w, h, ogs2_rgb565(36, 36, 56));
        if (cover_cb) cover = cover_cb(cover_user, e, ui->visible[i]);
        if (cover)
            blit_cover_fill(fb, cover, x + 2, y + 2, w - 4, cover_h - 2);
        else
            ogs2_fb_fill_rect(fb, x + 2, y + 2, w - 4, cover_h - 2,
                              placeholder_color(e->name));
        if (i == ui->selected) {
            uint16_t c = ogs2_rgb565(255, 220, 80);
            ogs2_fb_fill_rect(fb, x, y, w, 3, c);
            ogs2_fb_fill_rect(fb, x, y + h - 3, w, 3, c);
            ogs2_fb_fill_rect(fb, x, y, 3, h, c);
            ogs2_fb_fill_rect(fb, x + w - 3, y, 3, h, c);
        }
        if (draw_text) {
            char sub[320];
            draw_text_utf8(fb, atlas, x + 8, y + cover_h + 4, w - 16, 20,
                           e->name, ogs2_rgb565(255, 255, 255));
            copy_str(sub, sizeof(sub),
                     e->engine == OGS_VERSION_GSWIN5 ? "GsWin5" :
                     e->engine == OGS_VERSION_GSWIN2 ? "GsWin2" : "?");
            if (e->description[0]) {
                strncat(sub, "  ", sizeof(sub) - strlen(sub) - 1);
                strncat(sub, e->description,
                        sizeof(sub) - strlen(sub) - 1);
            }
            draw_text_utf8(fb, atlas, x + 8, y + cover_h + 30, w - 16, 16,
                           sub, ogs2_rgb565(170, 170, 190));
        }
    }
    /* 滚动条 */
    {
        int rows = (ui->count + ui->cols - 1) / (ui->cols ? ui->cols : 1);
        if (rows > ui->rows_visible) {
            int track_h = ui->height - ui->header_h - ui->margin;
            int thumb_h = track_h * ui->rows_visible / rows;
            int thumb_y = ui->header_h +
                (track_h - thumb_h) * ui->scroll_row /
                    (rows - ui->rows_visible);
            ogs2_fb_fill_rect(fb, ui->width - 10, ui->header_h, 4, track_h,
                              ogs2_rgb565(60, 60, 80));
            ogs2_fb_fill_rect(fb, ui->width - 10, thumb_y, 4, thumb_h,
                              ogs2_rgb565(255, 220, 80));
        }
    }
}
