# ios

UIKit 壳（ObjC 手动内存管理，无 ARC/AutoLayout/Swift），arm64、部署目标 iOS 7.0（arm64 下限，兼容 iPadOS 15.6； iOS 6 需旧工具链编 armv7）。
通用版：每游戏一个子文件夹（game.ini + pak）复制到 Documents/game/（文件共享已开），旧平铺 pak 直接放 Documents/game/ 或 Documents 根也认；单游戏直进、多游戏出启动列表（封面+名字点选），格式见 docs/launcher.md。单游戏版：`BUNDLE_GAME_DIR=游戏目录 ./build_ipa.sh` 资源打进 bundle game/（可含 game.ini），仅本地包。
查找：Documents/game/ > Documents 根平铺 > bundle game/，chs.pak 覆盖优先；资源无扩展名按 PAK 类别判定。多游戏存档各进 Documents/saves/<save_dir>/。
诊断：每次启动在 Documents/opengswin.log 截断重写诊断日志（build hash、游戏条目、roots、每 pak 路径/类别/大小、System.sav 路径、图片失败名、启动/命令失败原因）；折叠菜单顶部与启动列表标题显示 build hash，命令区最前有「重播logo」「首运行重置」（后者清 G70+G100 回 TITLE），命令被挡下会 flash 提示。单游戏启动失败/零游戏显示启动列表 + 中文原因，补齐文件后点「重新扫描」即可，不用杀进程。pak 只载游戏 root 本层（不递归子目录，防平铺根把别的游戏 pak 串进来）。
