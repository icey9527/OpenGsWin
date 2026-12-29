#ifndef OGS2_LZSS_H
#define OGS2_LZSS_H

#include "opengswin2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GsWin2 的 XOR 混淆：byte[i] ^= i & 0xFF，原地进行。 */
void ogs2_xor_inplace(uint8_t *buf, size_t len);

/* LZSS 解压（窗口 0x1000，初始位置 0xFEE，匹配 3..18）。
   输出超过 dst_cap 返回 OGS2_ERR_RANGE，输入截断返回 OGS2_ERR_TRUNCATED。 */
ogs2_err ogs2_lzss_decompress(const uint8_t *src, size_t src_len,
                              uint8_t *dst, size_t dst_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
