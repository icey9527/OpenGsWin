# 架构：通用核心 + 版本文件夹

壳层（iOS/Linux/PortMaster/安卓/PSV）只认通用后端接口
`core/include/ogs_backend.h`，按包头 magic 选版本。

```
core/
  include/   公共头（ogs_backend.h 为通用接口，其余 ogs2_* 为 GsWin2 现有）
  common/    通用核心：LZSS/inflate、RGB565 渲染与贴图模式、音频混音、
             文本解码/图集、触摸原语、后端注册表、存档落盘框架
  gswin2/    GsWin2 具体实现：PACK 2.0、SCW 3.0.0.3、55 opcode、
             exe 写死系统 UI、原版存档
  gswin5/    GsWin5 具体实现：DataPack5、Scw5.x、IMG5、99 opcode
  src/       现有实现（搬移前暂留，见下）
```

## 模块归属

| 现有 | 归属 | 说明 |
|---|---|---|
| src/pak/lzss.c、inflate.c | common | 两版本 LZSS 窗口算法相同 |
| src/pak/pak.c | gswin2 | PACK 2.0；GsWin5 另写 DataPack5 |
| src/render/render.c | common 为主 | 贴图模式通用；GRP 头解析属 gswin2，IMG5 属 gswin5 |
| src/audio/audio.c | common | 混音/OGG/WAV 通用，通道语义各版本接线 |
| src/text/text.c | common | 编码解码/图集通用 |
| src/scw/scw.c、src/vm/vm.c | gswin2 | Scw5.x 参数 token 流完全不同，另写 |
| src/engine/engine.c | gswin2 为主 | 系统 UI 写死 exe；通用部分（帧脏标记、触摸原语）后续抽 common |
| 存档 | 框架 common、格式各版本 | 落盘回调通用，内部格式互不兼容 |

## 落地状态（refactor/arch-common）

- `ogs_backend.h` 通用接口 + `core/common/backend/backend.c` 注册表/探测。
- `core/gswin2/backend.c` 适配现有 ogs2_engine，行为零变化。
- `core/gswin5/backend.c` 只探测 DataPack5，create 返回 NULL（未实现）。
- 测试 `tests/arch_test.c`：探测两版本 magic、GsWin2 经接口创建/更新/取帧、
  GsWin5 未实现安全返回。

## 分阶段搬移（不一次大改）

1. 本骨架（接口+适配+探测），现有路径与 CI 不动。
2. GsWin5 实现时新代码直接进 core/gswin5/，通用算法抽到 core/common/
   并让 GsWin2 改用同一份（每抽一个跑全量回归）。
3. GsWin2 文件物理搬入 core/gswin2/（git mv 保历史，同步 Makefile 与
   iOS/Linux 构建脚本源列表），搬完删 core/src/。
4. 壳层改走 ogs_backend 接口选版本，ogs2_* 直调逐步退场。

## 等待输入

GsWin5 实现需 LILITH.EXE + 外传 SCR 等 pak：先 opcode 普查锁定实际用到集，
再按 opcode5 分支伪 C 逐个实现。
