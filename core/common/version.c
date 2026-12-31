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
    settings->text_speed = 40; /* 原版速度档2：40ms/字 */
    settings->scale = OGS2_SCALE_FIT; /* 默认等比例铺满，整数倍为菜单选项 */
    settings->volume = 80;
    settings->bgm_volume = 216;
    settings->se_volume = 236;
    settings->voice_volume = 256;
    settings->bgm_enabled = 1;
    settings->se_enabled = 1;
    settings->voice_enabled = 1;
    settings->auto_speed_level = 2; /* 组A 自动等待 */
    settings->text_speed_level = 2; /* 组B 文字速度 tick=1 => 40ms/字 */
    settings->text_shadow = 1;      /* config 字节9 */
    settings->fullscreen = 1;
    settings->switches[0] = 0; /* config 字节16 默认1、极性相反 */
    settings->switches[1] = 1;
    settings->switches[2] = 1;
    settings->switches[3] = 1;
    settings->switches[4] = 1;
}
