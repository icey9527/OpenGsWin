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

## 状态 / Status

早期开发。已完成目标游戏全部 298 个 SCW 脚本的 opcode 普查
（见 [docs/opcode-census.md](docs/opcode-census.md)）：实际用到的
opcode 正好 55 个，调度器其余 70 个本游戏不用。

本仓库不包含任何游戏数据，需要自备正版游戏文件。

This repository contains no game data; you need your own copy of the game.

## 相关项目 / Related

- [icey9527/yami](https://github.com/icey9527/yami) — GsWin2 解包封包与脚本工具、opcode 逆向参考
