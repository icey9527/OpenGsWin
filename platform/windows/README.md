# OpenGsWin Windows 版

单文件 `OpenGsWin.exe`（原生 Win32 + GDI + waveOut，无 SDL、无需装运行时，约 250KB），游戏资源外置。只依赖系统 DLL（gdi32/user32/winmm/shell32 + C 运行时）。

## 用法

1. 解压 zip。
2. 把游戏 pak 直接放 exe 同目录（原版游戏文件夹形态），或放 `game/`：一游戏一文件夹 `game/<游戏名>/`（含 `game.ini` + pak），或平铺 `game/`。两处都认，同名 pak 以 exe 同目录优先。汉化 `chs.pak` 同目录覆盖优先。
3. 双击 `OpenGsWin.exe`。多游戏先出启动列表，单游戏直接进；没找到游戏会显示提示画面。

存档在 exe 同目录 `saves/`，原版格式，与 PC 原版互通。

命令行（在 cmd/PowerShell 里运行，输出打到控制台）：`--list-games` 列出扫到的游戏，`--game <id>` 直接启动指定游戏，`--game-dir <目录>` 额外指定资源根，`--frames <N>` 跑 N 帧后退出（冒烟测试）。

## 操作

- 鼠标点按推进/选择，滚轮上=回想、下=推进，右键=隐藏窗口/取消，中键=确认
- Enter/空格/Z 确认，Esc/X 取消，方向键选择
- F1 存档画面 F2 读档画面 F3 设置，A 自动 K 快进 S 快存 L 快读 T 回标题，Ctrl 按住快进
- M/Tab 折叠菜单（编码/文字速度/缩放/音量/退出）
- Alt+Enter / F5 全屏，窗口可拖拽缩放（等比例填充，菜单可切整数倍）
- Q 退出；关窗口先弹原版退出确认框
- 手柄：不支持（原生壳已舍弃，键盘/鼠标操作）

## 构建

mingw-w64 交叉编译，见 `build.sh` 与 `.github/workflows/windows.yml`（CI 只装 mingw，无 SDL 依赖）。
