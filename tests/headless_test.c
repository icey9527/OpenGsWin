/* 无头测试：打开 PAK，解析全部 SCW，只打印聚合统计。
   用法：headless_test <SCR.pak> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ogs2_lzss.h"
#include "ogs2_pak.h"
#include "ogs2_scw.h"

static uint8_t *read_all(const char *path, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    long size;
    uint8_t *buf;
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    buf = (uint8_t *)malloc(size ? (size_t)size : 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, fp) != (size_t)size) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)size;
    return buf;
}

/* 坏数据必须返回错误码，不能崩。 */
static int negative_tests(void)
{
    static const uint8_t bad_magic[64] = {0};
    static const uint8_t lzss_overflow[] = {0x00, 0x00, 0x0F}; /* 匹配 18 字节 */
    static const uint8_t lzss_truncated[] = {0x00, 0x00};     /* 缺匹配第二字节 */
    uint8_t small[4];
    size_t out_len = 0;
    ogs2_pak pak;
    ogs2_scw scw;
    int fails = 0;

    uint8_t raw_pak[0x1c + 0x28 + 1] = "GswSys PACK 2.0";
    ogs2_pak_entry entry;
    raw_pak[0x14] = 1;
    raw_pak[0x18] = sizeof(raw_pak) - 1;
    raw_pak[0x1c] = 'T';
    raw_pak[0x1c + 0x24] = 1;
    raw_pak[sizeof(raw_pak) - 1] = 42;
    if (ogs2_pak_open(raw_pak, sizeof(raw_pak), &pak) != OGS2_OK ||
        ogs2_pak_find(&pak, "T", &entry) != OGS2_OK ||
        entry.size != 1 || entry.data[0] != 42)
        fails++;
    ogs2_pak_close(&pak);
    /* 文件后端：只经 read_at 读头/索引/条目，不整包进内存 */
    {
        extern int ogs_test_read_at(void *, size_t, uint8_t *, size_t);
        /* 用下方静态包装（见文件尾） */
        if (ogs2_pak_open_file(ogs_test_read_at, raw_pak,
                               sizeof(raw_pak), &pak) != OGS2_OK ||
            ogs2_pak_find(&pak, "T", &entry) != OGS2_OK ||
            entry.size != 1 || entry.data[0] != 42)
            fails++;
        ogs2_pak_close(&pak);
    }
    raw_pak[0x18] = 0x1c;
    if (ogs2_pak_open(raw_pak, sizeof(raw_pak) - 2, &pak) == OGS2_OK)
        fails++;
    ogs2_pak_close(&pak);
    uint8_t stored[0x1c + 0x30 + 1] = "OGS2 PACK 1.0";
    stored[0x14] = 1;
    stored[0x18] = sizeof(stored) - 1;
    stored[0x1c + 0x24] = 1;
    stored[0x1c + 0x28] = 2;
    if (ogs2_pak_open(stored, sizeof(stored), &pak) == OGS2_OK)
        fails++;
    ogs2_pak_close(&pak);

    uint8_t mixed[0x1c + 2 * 0x30 + 2] = "OGS2 PACK 1.0";
    uint8_t *first = mixed + 0x1c;
    uint8_t *second = first + 0x30;
    mixed[0x14] = 2;
    mixed[0x18] = sizeof(mixed) - 2;
    memcpy(first, "broken", 6);
    first[0x24] = first[0x28] = first[0x2c] = 1;
    memcpy(second, "abcdefghijklmnopqrstuvwxyz012345", 32);
    second[0x20] = second[0x24] = second[0x28] = 1;
    mixed[sizeof(mixed) - 2] = 7;
    mixed[sizeof(mixed) - 1] = 42;
    if (ogs2_pak_open(mixed, sizeof(mixed), &pak) != OGS2_OK ||
        ogs2_pak_find(&pak, "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345", &entry) != OGS2_OK ||
        entry.size != 1 || entry.data[0] != 42 || pak.cache ||
        ogs2_pak_find(&pak, "abcdefghijklmnopqrstuvwxyz0123456", &entry) != OGS2_ERR_RANGE ||
        ogs2_pak_find(&pak, "BROKEN", &entry) != OGS2_ERR_FORMAT)
        fails++;
    ogs2_pak_close(&pak);

    if (ogs2_pak_open(bad_magic, sizeof(bad_magic), &pak) == OGS2_OK)
        fails++;
    if (ogs2_pak_open(bad_magic, 8, &pak) == OGS2_OK)
        fails++;
    if (ogs2_scw_load(bad_magic, sizeof(bad_magic), &scw) == OGS2_OK)
        fails++;
    if (ogs2_lzss_decompress(lzss_overflow, sizeof(lzss_overflow),
                             small, sizeof(small), &out_len) != OGS2_ERR_RANGE)
        fails++;
    if (ogs2_lzss_decompress(lzss_truncated, sizeof(lzss_truncated),
                             small, sizeof(small), &out_len) !=
        OGS2_ERR_TRUNCATED)
        fails++;
    printf("negative tests: %s\n", fails ? "FAIL" : "ok");
    return fails;
}

int main(int argc, char **argv)
{
    uint8_t *data;
    size_t size = 0;
    ogs2_pak pak;
    ogs2_err err;
    uint32_t i;
    unsigned long scw_count = 0, instr_total = 0, string_total = 0;
    unsigned long label_total = 0, errors = 0;
    uint8_t seen[1024];
    unsigned distinct = 0;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <SCR.pak>\n", argv[0]);
        return 2;
    }
    if (negative_tests() != 0)
        return 1;

    data = read_all(argv[1], &size);
    if (!data) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    err = ogs2_pak_open(data, size, &pak);
    if (err != OGS2_OK) {
        fprintf(stderr, "pak open: %s\n", ogs2_err_str(err));
        free(data);
        return 1;
    }

    memset(seen, 0, sizeof(seen));
    for (i = 0; i < pak.count; i++) {
        ogs2_pak_entry entry;
        ogs2_scw scw;
        uint32_t j;
        if (ogs2_pak_entry_at(&pak, i, &entry) != OGS2_OK) {
            errors++;
            continue;
        }
        err = ogs2_scw_load(entry.data, entry.size, &scw);
        if (err != OGS2_OK) {
            fprintf(stderr, "entry %u (%s): %s\n", i, entry.name,
                    ogs2_err_str(err));
            errors++;
            continue;
        }
        scw_count++;
        instr_total += scw.instr_count;
        string_total += scw.string_count;
        label_total += scw.label_count;
        for (j = 0; j < scw.instr_count; j++) {
            ogs2_instr instr;
            if (ogs2_scw_instr_at(&scw, j, &instr) != OGS2_OK ||
                instr.opcode >= sizeof(seen)) {
                errors++;
                continue;
            }
            if (!seen[instr.opcode]) {
                seen[instr.opcode] = 1;
                distinct++;
            }
        }
        ogs2_scw_free(&scw);
    }

    printf("entries: %u\n", pak.count);
    printf("scw scripts: %lu\n", scw_count);
    printf("instructions: %lu\n", instr_total);
    printf("strings: %lu\n", string_total);
    printf("labels: %lu\n", label_total);
    printf("distinct opcodes: %u\n", distinct);
    printf("errors: %lu\n", errors);

    ogs2_pak_close(&pak);
    free(data);
    return errors ? 1 : 0;
}

/* 文件后端测试的 read_at：user 指向内存镜像，模拟按偏移读文件。 */
int ogs_test_read_at(void *user, size_t off, uint8_t *buf, size_t len)
{
    memcpy(buf, (const uint8_t *)user + off, len);
    return 1;
}
