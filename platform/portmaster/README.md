# OpenGsWin (PortMaster)

开源 GsWin 视觉小说引擎复刻（GsWin2/GsWin5），SDL2 软件渲染。
**不含任何游戏数据，pak 自备。** 支持 aarch64 与 armhf（armv7 硬浮点）掌机，
运行时用系统 libSDL2。

## 安装

1. 把 `opengswin.zip` 解压到 `roms/ports/`，得到 `OpenGsWin.sh` 与
   `opengswin/` 文件夹（或用 PortMaster 安装 zip）。
2. 把原版游戏 pak 放进 `opengswin/game/`：
   - 推荐每游戏一个子文件夹，内含 pak（GsWin2 例：
     `SCR.pak GRP.pak BGM.pak SE.pak VOICE.pak`，`chs.pak` 可选）
     与可选 `game.ini`（显示名/封面/引擎/入口/编码，格式见
     仓库 `docs/launcher.md`）；
   - 旧平铺方式也认：pak 直接放 `opengswin/game/` 根目录。
3. 在 Ports 菜单启动 OpenGsWin。单游戏直进；多游戏先出启动列表，
   方向键 + A 选中。

存档与设置在 `opengswin/conf/`（及各游戏存档子目录），升级覆盖
二进制/`OpenGsWin.sh` 时别删 `game/` 与 `conf/`。

## 按键

- A / 回车：确认、推进对话
- B / Esc：取消、退出
- 方向键：选选择肢、菜单
- Start / M：设置小菜单（编码 CP932/CP936/UTF-8、文字速度、缩放、音量）
- Select + Start：强制退出（gptokeyb 热键）
- 鼠标/触摸点按也可操作

## 排错

启动日志写在 `opengswin/log.txt`（含架构探测与退出码）。打不开先看它：
二进制缺失、架构不对（aarch64/armhf 选错）、系统缺 libSDL2 都会记在里面。
脚本会自动给二进制补执行权限；若 SD 卡文件系统不支持权限位，
在电脑上解压时保持 zip 内的可执行位即可。

## 封面图

`screenshot.png` / `cover.png`（640×480）为程序绘制的标题占位图
（`make_cover.py` 生成，无游戏素材）；向 PortMaster 上游投稿前
应换成实跑截图。
