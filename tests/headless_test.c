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
