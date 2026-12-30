#include <stdlib.h>
#include <string.h>
#include "ogs_backend.h"
#include "ogs_gswin5.h"

/* GsWin5 后端：包读取/脚本/VM 已落地（pak5/scw5/img5/vm5），
   渲染/音频/菜单事件接线待壳层资源接口。create 给 800x600 空帧
   安全空转；attach 脚本包+入口脚本（ini 指定，不硬编码）后
   update 以固定步数推进 VM、事件计数，tap 推进等待/选第一项。 */

typedef struct {
    ogs2_fb fb;
    uint16_t *pixels;
    uint32_t gen;
    const uint8_t *pak_data;
    ogs5_pak pak;
    ogs5_vm vm;
    int vm_ready;
    int waiting;
    uint64_t events;
} impl5;

static int detect(const uint8_t *data, size_t size)
{
    static const char magic[] = "DataPack5";
    return size >= sizeof(magic) - 1 &&
           memcmp(data, magic, sizeof(magic) - 1) == 0;
}
static void *create(void)
{
    impl5 *im = (impl5 *)calloc(1, sizeof(*im));
    if (!im)
        return NULL;
    im->pixels = (uint16_t *)calloc(800 * 600, sizeof(uint16_t));
    if (!im->pixels) {
        free(im);
        return NULL;
    }
    im->fb.width = 800;
    im->fb.height = 600;
    im->fb.px = im->pixels;
    im->gen = 1;
    return im;
}
static void destroy(void *p)
{
    impl5 *im = (impl5 *)p;
    if (!im)
        return;
    if (im->vm_ready) {
        ogs5_vm_free(&im->vm);
        ogs5_pak_close(&im->pak);
    }
    free(im->pixels);
    free(im);
}
static void update(void *p, uint32_t dt_ms)
{
    impl5 *im = (impl5 *)p;
    int i;
    (void)dt_ms;
    if (!im->vm_ready || im->waiting)
        return;
    for (i = 0; i < 64 && !im->vm.done; i++) {
        ogs5_event ev;
        if (ogs5_vm_step(&im->vm, &ev) != OGS2_OK || ev.opcode == 0)
            break;
        im->events++;
        if (ev.wait) {
            im->waiting = 1;
            break;
        }
    }
}
static void tap(void *p, int x, int y)
{
    impl5 *im = (impl5 *)p;
    (void)x; (void)y;
    if (im->vm.sel_waiting)
        ogs5_vm_choose(&im->vm, 0);
    im->waiting = 0;
}
static int done(void *p)
{
    impl5 *im = (impl5 *)p;
    return im->vm_ready && im->vm.done;
}
static const ogs2_fb *frame(void *p) { return &((impl5 *)p)->fb; }
static uint32_t frame_gen(void *p) { return ((impl5 *)p)->gen; }

const ogs_backend_ops ogs_gswin5_ops = {
    OGS_VERSION_GSWIN5, "GsWin5", detect, create, destroy, update,
    tap, NULL, NULL, NULL, NULL, NULL, done, frame, frame_gen
};

/* 壳层 attach：脚本包数据（调用方持有）+ 入口脚本名（ini 指定）。 */
ogs2_err ogs5_backend_attach(void *impl, const uint8_t *pak_data,
                             size_t pak_size, const char *entry_script)
{
    impl5 *im = (impl5 *)impl;
    ogs2_err err;
    if (!im || !pak_data || !entry_script)
        return OGS2_ERR_INVAL;
    err = ogs5_pak_open(pak_data, pak_size, &im->pak);
    if (err != OGS2_OK)
        return err;
    if (im->vm_ready) {
        ogs5_vm_free(&im->vm);
        ogs5_pak_close(&im->pak);
    }
    err = ogs5_vm_init(&im->vm, &im->pak);
    if (err != OGS2_OK)
        return err;
    err = ogs5_vm_start(&im->vm, entry_script);
    if (err != OGS2_OK)
        return err;
    im->pak_data = pak_data;
    im->vm_ready = 1;
    im->waiting = 0;
    return OGS2_OK;
}
