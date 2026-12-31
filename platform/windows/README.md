# OpenGsWin Windows 版

单文件 `OpenGsWin.exe`（SDL2 静态链接，无需装运行时），游戏资源外置。

## 用法

1. 解压 zip。
2. 把游戏 pak 直接放 exe 同目录（原版游戏文件夹形态），或放 `game/`：一游戏一文件夹 `game/<游戏名>/`（含 `game.ini` + pak），或平铺 `game/`。两处都认，同名 pak 以 exe 同目录优先。汉化 `chs.pak` 同目录覆盖优先。
3. 双击 `OpenGsWin.exe`。多游戏先出启动列表，单游戏直接进。

存档在 exe 同目录 `saves/`，原版格式，与 PC 原版互通。

## 操作

- 鼠标点按推进/选择，滚轮上=回想、下=推进，右键=隐藏窗口/取消
- Enter/空格/Z 确认，Esc/X 取消，方向键选择
- F1 存档画面 F2 读档画面 F3 设置，A 自动 K 快进 T 回标题
- Alt+Enter / F5 全屏，窗口可拖拽缩放（等比例填充，菜单可切整数倍）
- 手柄：A 确认 B 取消 Start 菜单

## 构建

mingw-w64 交叉编译，见 `build.sh` 与 `.github/workflows/windows.yml`（CI 缓存 SDL2 mingw 包与 ccache）。
