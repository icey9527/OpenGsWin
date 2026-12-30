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

/* LZSS 压缩（奥村二叉树搜索、窗口初值全零，与原版存档段逐字节
   一致；真实档 7 段验证）。
   dst 为 NULL 时只算大小（*out_len）；缓冲不足返回 OGS2_ERR_RANGE
   且 *out_len 为所需大小。最坏输出 src_len + src_len/8 + 1。 */
ogs2_err ogs2_lzss_compress(const uint8_t *src, size_t src_len,
                            uint8_t *dst, size_t dst_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
