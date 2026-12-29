# Linux / PortMaster

SDL2 壳，软件渲染。构建：`make linux`（需 SDL2 开发库，动态链接系统 libSDL2）。
资源放可执行文件同目录 `game/`，或 `~/.local/share/opengswin/game/`；
原版 pak（SCR/GRP/BGM/SE/VOICE，chs.pak 可选）自备，不含游戏数据。
按键：A/回车确认推进，B/Esc 取消或退出，方向键选选择肢与菜单，
Start/M 开小菜单（编码 CP932/CP936/UTF-8、文字速度、缩放、音量）；
鼠标/触摸点按也可。冒烟测试：`./build/opengswin --frames 60 --game-dir <目录>`。
