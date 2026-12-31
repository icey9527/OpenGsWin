#include <string.h>
#include "ogs_backend.h"
#include "ogs2_engine.h"

/* GsWin2 适配层：现有实现暂在 core/src/{pak,scw,vm,engine}，
   本文件只把 ogs2_engine 暴露成通用后端接口，行为零变化。
   物理搬移进 core/gswin2/ 分阶段做，见 docs/architecture.md。 */

static int detect(const uint8_t *data, size_t size)
{
    static const char magic[] = "GswSys PACK 2.0";
    return size >= sizeof(magic) - 1 &&
           memcmp(data, magic, sizeof(magic) - 1) == 0;
}
static void *create(void) { return ogs2_engine_new(); }
static void destroy(void *impl) { ogs2_engine_free((ogs2_engine *)impl); }
static void update(void *impl, uint32_t dt) { ogs2_engine_update((ogs2_engine *)impl, dt); }
static void tap(void *impl, int x, int y) { ogs2_engine_tap((ogs2_engine *)impl, x, y); }
static void cancel(void *impl, int x, int y) { ogs2_engine_cancel((ogs2_engine *)impl, x, y); }
static void wheel(void *impl, int dir, int x, int y) { ogs2_engine_wheel((ogs2_engine *)impl, dir, x, y); }
static void hover(void *impl, int x, int y) { ogs2_engine_hover((ogs2_engine *)impl, x, y); }
static void press(void *impl, int x, int y) { ogs2_engine_press((ogs2_engine *)impl, x, y); }
static int command(void *impl, int cmd) { return ogs2_engine_command((ogs2_engine *)impl, cmd); }
static int done(void *impl) { return ogs2_engine_done((ogs2_engine *)impl); }
static const ogs2_fb *frame(void *impl) { return ogs2_engine_frame((ogs2_engine *)impl); }
static uint32_t frame_gen(void *impl) { return ogs2_engine_frame_gen((ogs2_engine *)impl); }

const ogs_backend_ops ogs_gswin2_ops = {
    OGS_VERSION_GSWIN2, "GsWin2", detect, create, destroy, update,
    tap, cancel, wheel, hover, press, command, done, frame, frame_gen
};
