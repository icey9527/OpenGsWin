#include "opengswin2.h"

const char *ogs2_version(void)
{
    return "0.1.0";
}

const char *ogs2_err_str(ogs2_err err)
{
    switch (err) {
    case OGS2_OK: return "ok";
    case OGS2_ERR_INVAL: return "invalid argument";
    case OGS2_ERR_NOMEM: return "out of memory";
    case OGS2_ERR_FORMAT: return "bad format";
    case OGS2_ERR_TRUNCATED: return "truncated data";
    case OGS2_ERR_RANGE: return "out of range";
    }
    return "unknown error";
}

void ogs2_settings_default(ogs2_settings *settings)
{
    if (!settings)
        return;
    settings->encoding = OGS2_ENCODING_CP932;
    settings->text_speed = 30;
    settings->scale = OGS2_SCALE_FIT; /* 默认等比例铺满，整数倍为菜单选项 */
    settings->volume = 80;
}
