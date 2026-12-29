# OpenGsWin2

GsWin2 引擎的开源跨平台重实现，目标是极低配置老设备也能流畅运行。

An open-source, cross-platform reimplementation of the GsWin2 visual novel
engine, targeting very low-end hardware.

## 目标平台 / Targets

- Android 4.4+ (armeabi-v7a)
- iOS 4 / 6 / 15.6 (armv7 / arm64)
- PlayStation Vita
- Desktop (Windows / Linux / macOS, for development and debugging)

## 设计 / Design

- 纯 C99 核心：PAK 读取、SCW 脚本虚拟机、表达式求值、图层合成、存档
- 软件渲染 RGB565 帧缓冲，只在画面变化时重绘
- 离线字形图集，不依赖运行时系统字体排版
- 内存预算 32MB 以内，资源按需读取
- 平台层只负责文件、贴屏、声音、输入四件事，加平台不动核心
- 两种形态：通用运行器（原版 pak 放数据目录）/ 单游戏版（资源打进 bundle，仅本地包）；chs.pak 覆盖优先

## 目录 / Layout

- `core/include/` 公共头文件；`core/src/` 按模块分：`pak/`、`scw/`，后续 `vm/`、`render/`、`audio/`
- `platform/` 各平台壳：`android/`、`ios/`、`psv/`、`desktop/`
- `docs/` 文档；`tests/` 测试；`tools/` 离线工具

## 状态 / Status

无头核心已通：PAK 读取、LZSS、SCW 加载与指令迭代，SCR.pak 全量解析
298 脚本 / 49,096 指令 / 55 种 opcode / 0 错误（`make test PAK=...`）。
opcode 普查见 [docs/opcode-census.md](docs/opcode-census.md)。

不含游戏数据，自备。

## 相关项目 / Related

- [icey9527/yami](https://github.com/icey9527/yami) — GsWin2 解包封包与脚本工具、opcode 逆向参考
