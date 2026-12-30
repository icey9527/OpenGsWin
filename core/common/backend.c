#include <stdlib.h>
#include "ogs_backend.h"

static const ogs_backend_ops *const registry[] = {
    &ogs_gswin2_ops,
    &ogs_gswin5_ops
};

const ogs_backend_ops *const *ogs_backends(size_t *count)
{
    if (count) *count = sizeof(registry) / sizeof(registry[0]);
    return registry;
}

const ogs_backend_ops *ogs_backend_detect(const uint8_t *data, size_t size)
{
    size_t i;
    if (!data) return NULL;
    for (i = 0; i < sizeof(registry) / sizeof(registry[0]); i++) {
        if (registry[i]->detect && registry[i]->detect(data, size))
            return registry[i];
    }
    return NULL;
}

ogs_backend *ogs_backend_new(const ogs_backend_ops *ops)
{
    ogs_backend *be;
    if (!ops || !ops->create) return NULL;
    be = (ogs_backend *)calloc(1, sizeof(*be));
    if (!be) return NULL;
    be->ops = ops;
    be->impl = ops->create();
    if (!be->impl) { free(be); return NULL; }
    return be;
}

void ogs_backend_free(ogs_backend *be)
{
    if (!be) return;
    if (be->ops && be->ops->destroy) be->ops->destroy(be->impl);
    free(be);
}
