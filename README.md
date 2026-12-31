# OpenGsWin

GsWin 引擎的开源跨平台重实现，当前支持 GsWin2，以后扩展其他版本，目标是极低配置老设备也能流畅运行。

An open-source, cross-platform reimplementation of the GsWin visual novel
engine (GsWin2 first, other versions later), targeting very low-end hardware.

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

- `core/include/` 公共头；`core/common/` 通用算法、`core/gswin2/`、`core/gswin5/` 版本实现，内按 pak/scw/vm/render/text/audio/engine/ui/effect/save/backend/launcher 分模块，各模块 README 一行职责，错误状态带 [模块] 前缀
- 启动界面：`game/<游戏>/game.ini` 分层多游戏（名/封面/引擎/入口/编码），
  旧平铺兼容，单游戏直进、多游戏列表选，见 [docs/launcher.md](docs/launcher.md)
- `platform/` 各平台壳：`android/`、`ios/`、`linux/`（SDL2）、`portmaster/`（Ports 打包）、`psv/`、`desktop/`
- `docs/` 文档；`tests/` 测试；`tools/` 离线工具

## 状态 / Status

核心已通：PAK/LZSS/SCW 298 脚本 / 49,096 指令 / 0 错误；VM+渲染+文字+引擎
可连跑剧情（BG/CHARA/MSG/选择肢）；声音混音（BGM 循环/SE 8 路/语音，
OGG Vorbis+WAVE，淡入淡出）与存读档（原版 System.sav/data%02d.sav 格式，旧自定格式迁移读取）已接；iOS 壳 CI 出 IPA，
Linux SDL2 壳 CI 出 PortMaster zip（aarch64/armhf）。入口 TITLE（logo+主菜单），
默认等比例铺满屏幕。
`make test PAK=...` 全量 ASan 测试。
opcode 普查见 [docs/opcode-census.md](docs/opcode-census.md)。

不含游戏数据，自备。

## 相关项目 / Related

- [icey9527/yami](https://github.com/icey9527/yami) — GsWin2 解包封包与脚本工具、opcode 逆向参考
