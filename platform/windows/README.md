# OpenGsWin Windows 版

单文件 `OpenGsWin.exe`（原生 Win32 + GDI + waveOut，无 SDL、无需装运行时，约 260KB），游戏资源外置。只依赖系统 DLL（gdi32/user32/winmm/shell32 + C 运行时）。

## 用法

1. 解压 zip。
2. 把游戏 pak 直接放 exe 同目录（原版游戏文件夹形态），或放 `game/`：一游戏一文件夹 `game/<游戏名>/`（含 `game.ini` + pak），或平铺 `game/`。两处都认，同名 pak 以 exe 同目录优先。汉化 `chs.pak` 同目录覆盖优先。
3. 双击 `OpenGsWin.exe`。多游戏先出启动列表，单游戏直接进；没找到游戏会显示提示画面。

存档在 exe 同目录 `saves/`，原版格式，与 PC 原版互通。

GsWin5 游戏（DataPack5 包，如外传）同样支持：pak 放法同上（平铺或 `game/<游戏名>/` + `game.ini`，入口脚本缺省 `SysEntry`，编码缺省 CP936，ini 可改），多包按资源根低→高、根内文件名字序加载。存档在 `saves/[游戏存档子目录/]SAVE/`：`data%03d.sav`（快存为 `data127.sav`）+ `SysFlag.dat`/`SysEnv.dat`/`SysMsgFlag.dat`，存档时与退出/切游戏时写，启动时读回。文字靠 `font.atlas` 图集在帧内绘制，无图集时为占位方块（不叠系统字体）。Tab 面板与快捷键（F1/F2/F3/A/K/S/L/T/F7/Ctrl 按住快进）同 GsWin2 编号分发到 GsWin5 后端；当前时机不可用的命令会底部提示，不推进游戏。

文字用系统自带黑体（SimHei，缺失回退微软雅黑/MS Gothic）绘制，不用自备字体。有 `chs.pak` 时编码自动切 CP936，无则 CP932；手动改过后记住你的选择。

命令行（在 cmd/PowerShell 里运行，输出打到控制台）：`--list-games` 列出扫到的游戏，`--game <id>` 直接启动指定游戏，`--game-dir <目录>` 额外指定资源根，`--frames <N>` 跑 N 帧后退出（冒烟测试）。

## 操作

- 鼠标点按推进/选择，滚轮上=回想、下=推进，右键=隐藏窗口/取消，中键=确认
- Enter/空格/Z 确认，Esc/X 取消，方向键选择
- F1 存档画面 F2 读档画面 F7 鉴赏，A 自动 K 快进 S 快存 L 快读 T 回标题，Ctrl 按住快进，Ctrl+R 上一选择肢，小键盘0 强制越过未读
- **Tab = 移植设置**：编码/文字速度/缩放/全屏/主音量/菜单语言（中文/日文/英文），方向键或鼠标操作，Esc/Tab 关闭，打开时暂停游戏
- **F3 = 原版游戏设置**（也可从游戏主菜单「设置」进入）：原版滑杆/开关画面，与 Tab 移植设置是两个入口
- Alt+Enter / F5 全屏，窗口可拖拽缩放（等比例填充，菜单可切整数倍）
- Q / 关窗口 / Alt+F4 都先弹原版退出确认框，确认后才退
- 手柄：不支持（原生壳已舍弃，键盘/鼠标操作）

## 构建

mingw-w64 交叉编译，见 `build.sh` 与 `.github/workflows/windows.yml`（CI 只装 mingw，无 SDL 依赖）。
