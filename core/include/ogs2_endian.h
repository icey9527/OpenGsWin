#ifndef OGS2_ENDIAN_H
#define OGS2_ENDIAN_H

#include <stdint.h>

/* 小端读取，调用方保证 p 处至少有对应字节数。 */
static inline uint16_t ogs2_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t ogs2_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#endif
