#include <string.h>
#include "ogs_backend.h"

/* GsWin5 骨架：只做包头探测，实现等 LILITH.EXE + 外传 SCR pak 到手后填。
   待写（见 docs/architecture.md）：DataPack5 读取（头 0x48/条目 0x68/
   名 0x40/索引只 LZSS）、Scw5.x 加载与 VM（opcode u16、参数 token 流）、
   IMG5 头解析（0x74B）、99 个已命名 opcode 语义（调度器 239 case）。
   通用核心复用：LZSS、渲染贴图模式、音频混音、文本、触摸原语。 */

static int detect(const uint8_t *data, size_t size)
{
    static const char magic[] = "DataPack5";
    return size >= sizeof(magic) - 1 &&
           memcmp(data, magic, sizeof(magic) - 1) == 0;
}
static void *create(void) { return NULL; } /* 未实现 */

const ogs_backend_ops ogs_gswin5_ops = {
    OGS_VERSION_GSWIN5, "GsWin5", detect, create,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};
