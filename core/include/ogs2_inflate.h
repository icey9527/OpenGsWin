#ifndef OGS2_INFLATE_H
#define OGS2_INFLATE_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* raw DEFLATE 解码到调用方缓冲（out_size 须为确切解压大小）。
   无分配、全边界检查；坏数据返回错误码。 */
ogs2_err ogs2_inflate(const uint8_t *data, size_t size,
                      uint8_t *out, size_t out_size, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
