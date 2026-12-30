#include <stdio.h>
#include <string.h>
#include "ogs_backend.h"

static int fails;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void)
{
    size_t n = 0;
    const ogs_backend_ops *const *all = ogs_backends(&n);
    const ogs_backend_ops *ops;
    ogs_backend *be;
    const ogs2_fb *fb;

    CHECK(n == 2 && all[0]->version == OGS_VERSION_GSWIN2 &&
          all[1]->version == OGS_VERSION_GSWIN5);

    ops = ogs_backend_detect((const uint8_t *)"GswSys PACK 2.0\0\0", 17);
    CHECK(ops && ops->version == OGS_VERSION_GSWIN2);
    ops = ogs_backend_detect((const uint8_t *)"DataPack5\0\0\0", 12);
    CHECK(ops && ops->version == OGS_VERSION_GSWIN5);
    CHECK(ogs_backend_detect((const uint8_t *)"XXXX", 4) == NULL);
    CHECK(ogs_backend_detect(NULL, 0) == NULL);

    /* GsWin2 经通用接口可用（无资源时引擎应安全空转）。 */
    be = ogs_backend_new(&ogs_gswin2_ops);
    CHECK(be != NULL);
    if (be) {
        be->ops->update(be->impl, 16);
        be->ops->tap(be->impl, 400, 300);
        fb = be->ops->frame(be->impl);
        CHECK(fb && fb->width == 800 && fb->height == 600);
        ogs_backend_free(be);
    }
    /* GsWin5 已实现骨架：可创建，800x600 空帧安全空转。 */
    be = ogs_backend_new(&ogs_gswin5_ops);
    CHECK(be != NULL);
    if (be) {
        CHECK(be->ops->frame(be->impl)->width == 800);
        ogs_backend_free(be);
    }
    ogs_backend_free(NULL);

    printf(fails ? "arch_test FAILED %d\n" : "arch_test ok\n", fails);
    return fails != 0;
}
