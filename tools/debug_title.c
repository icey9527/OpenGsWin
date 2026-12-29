/* 调试工具（debug 分支专用，不进正式分支）：
   从 TITLE 跑 VM，打印 opcode 轨迹与 G[70]/G[100]，不打印剧本文本。
   用法：cc -Icore/include tools/debug_title.c -L. -lopengswin2 -o /tmp/debug_title
         /tmp/debug_title SCR.pak [脚本名] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ogs2_pak.h"
#include "ogs2_vm.h"

static ogs2_pak pak;
static ogs2_scw scripts[320];
static char names[320][33];
static uint32_t count;

static ogs2_err load(void *user, const uint8_t *name, size_t len,
                     const ogs2_scw **out)
{
    uint32_t i;
    (void)user;
    for (i = 0; i < count; i++)
        if (strlen(names[i]) == len && memcmp(names[i], name, len) == 0) {
            *out = &scripts[i];
            return OGS2_OK;
        }
    return OGS2_ERR_RANGE;
}

int main(int argc, char **argv)
{
    FILE *f;
    long n;
    uint8_t *data;
    uint32_t i;
    ogs2_vm_host host;
    ogs2_vm *vm;
    int step;
    if (argc < 2)
        return 1;
    f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n);
    if (fread(data, 1, (size_t)n, f) != (size_t)n)
        return 1;
    fclose(f);
    if (ogs2_pak_open(data, (size_t)n, &pak) != OGS2_OK)
        return 1;
    for (i = 0; i < pak.count && count < 320; i++) {
        ogs2_pak_entry e;
        if (ogs2_pak_entry_at(&pak, i, &e) != OGS2_OK)
            continue;
        snprintf(names[count], 33, "%s", e.name);
        if (ogs2_scw_load(e.data, e.size, &scripts[count]) == OGS2_OK)
            count++;
    }
    host.user = NULL;
    host.load_script = load;
    vm = ogs2_vm_new(&host);
    printf("start %s -> %d\n", argc > 2 ? argv[2] : "TITLE",
           ogs2_vm_start(vm, argc > 2 ? argv[2] : "TITLE"));
    for (step = 0; step < 200; step++) {
        ogs2_vm_event ev;
        ogs2_vm_status st = ogs2_vm_step(vm, &ev);
        int32_t g70 = -1, g100 = -1;
        ogs2_vm_get_var(vm, 8, 70, &g70);
        ogs2_vm_get_var(vm, 8, 100, &g100);
        printf("%d st=%d op=%u script=%s G70=%d G100=%d arg=%d argc=%u\n",
               step, (int)st, ev.opcode, ogs2_vm_script_name(vm),
               g70, g100, ev.arg, ev.arg_count);
        if (st == OGS2_VM_CHOICE || st == OGS2_VM_DONE ||
            st == OGS2_VM_ERROR)
            break;
        if (ev.opcode == 174)
            break; /* MENU_RUN */
    }
    return 0;
}
