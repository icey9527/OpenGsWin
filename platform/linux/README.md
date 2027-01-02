# Linux / PortMaster

SDL2 壳，软件渲染。构建：`make linux`（需 SDL2 开发库，动态链接系统 libSDL2）。
资源放可执行文件同目录 `game/`，或 `~/.local/share/opengswin/game/`；
每游戏一个子文件夹 + `game.ini`（名/封面/引擎/入口/编码），
旧平铺 pak 直接放 `game/` 也认；单游戏直进、多游戏出启动列表，
格式见 docs/launcher.md。原版 pak 自备，不含游戏数据。
`--list-games` 列游戏，`--game <id>` 跳过列表直启。
按键：A/回车确认推进，B/Esc 取消或退出，方向键选选择肢与菜单，
Start/M/Tab 开系统菜单（默认中文，可切日文/英文；编码 CP932/CP936/UTF-8、
文字速度、缩放、全屏、音量、菜单语言，存 saves 下 opengswin.cfg）；
鼠标/触摸点按也可。冒烟测试：`./build/opengswin --frames 60 --game-dir <目录>`。
正文叠字（无 font.atlas 时）需系统 libSDL2_ttf + 中文字体
（Noto Sans CJK / 文泉驿等），缺失时日志会提示且正文无字；
可用 OGS_FONT=/path/to/font.ttf 指定字体。
