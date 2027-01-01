# OpenGsWin macOS 版

原生 Cocoa + AudioQueue，无 SDL、无需装运行时。universal 二进制
（Intel x86_64 + Apple Silicon arm64），Intel 最低 macOS 10.13、
Apple Silicon 最低 macOS 11。游戏资源外置，不含游戏数据。

## 用法

1. 解压 zip，得到 `OpenGsWin.app`。
2. 把游戏 pak 直接放 `OpenGsWin.app` 同目录（原版游戏文件夹形态），
   或放同目录 `game/`：一游戏一文件夹 `game/<游戏名>/`（含
   `game.ini` + pak），或平铺 `game/`。两处都认，同名 pak 以
   .app 同目录优先。汉化 `chs.pak` 同目录覆盖优先。
   也可以放 `~/Library/Application Support/OpenGsWin/game/`。
3. 双击 `OpenGsWin.app`。多游戏先出启动列表，单游戏直接进；
   没找到游戏会显示提示画面。

首次打开若被 Gatekeeper 拦（“无法验证开发者”）：右键点
`OpenGsWin.app` →「打开」→ 再点「打开」；或在终端执行
`xattr -dr com.apple.quarantine OpenGsWin.app`。

存档在 .app 同目录 `saves/`，原版格式，与 PC 原版互通；
.app 所在目录不可写（如装在 /Applications）时自动改放
`~/Library/Application Support/OpenGsWin/saves/`。

GsWin5 游戏（DataPack5 包，如外传）同样支持：放法同上，
`game.ini` 可指定入口脚本（缺省 `SysEntry`）与编码（缺省
CP936，Tab 面板手动改过后以手动为准）。存档在
`saves/<游戏>/SAVE/` 下：`dataNNN.sav`（快存为 `data127.sav`）
与 `SysFlag.dat`/`SysEnv.dat`/`SysMsgFlag.dat`，原版格式。
文字靠游戏文件夹里的 `font.atlas` 图集绘制（无图集时为占位
方块，请把图集与 pak 放一起）。

文字用系统自带黑体（PingFang SC，缺失回退 Heiti SC）绘制，
不用自备字体。有 `chs.pak` 时编码自动切 CP936，无则 CP932；
手动改过后记住你的选择。

命令行（在终端运行 .app 内的可执行文件）：
`OpenGsWin.app/Contents/MacOS/OpenGsWin --list-games` 列出扫到的
游戏，`--game <id>` 直接启动指定游戏，`--game-dir <目录>`
额外指定资源根，`--frames <N>` 跑 N 帧后退出（冒烟测试）。

## 操作

- 鼠标点按推进/选择，滚轮上=回想、下=推进，右键=隐藏窗口/取消，
  中键=确认
- Enter/空格/Z 确认，Esc/X 取消，方向键选择
- F1 存档画面 F2 读档画面，A 自动 K 快进 S 快存 L 快读
  T 回标题，Ctrl 按住快进
- **Tab = 移植设置**：编码/文字速度/缩放/全屏/主音量/菜单语言（中文/日文/英文），
  方向键或鼠标操作，Esc/Tab 关闭，打开时暂停游戏
- **F3 = 原版游戏设置**（也可从游戏主菜单「设置」进入）：
  原版滑杆/开关画面，与 Tab 移植设置是两个入口
- Cmd+F / Ctrl+Cmd+F / F5 / Option+Enter 全屏，窗口可拖拽缩放
  （等比例填充 letterbox，菜单可切整数倍）
- Q / Cmd+Q 退出；关窗口先弹原版退出确认框
- 手柄：不支持（键盘/鼠标操作）

## 构建

在 Mac 上 `./platform/mac/build.sh`（clang，产物
`build/mac/OpenGsWin.app`）；CI 见 `.github/workflows/mac.yml`
（macos runner 出 universal app zip artifact）。
