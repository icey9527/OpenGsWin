# ios

UIKit 壳（ObjC 手动内存管理，无 ARC/AutoLayout/Swift），arm64、部署目标 iOS 7.0（arm64 下限，兼容 iPadOS 15.6； iOS 6 需旧工具链编 armv7）。
通用版：每游戏一个子文件夹（game.ini + pak）复制到 Documents/game/（文件共享已开），旧平铺 pak 直接放 Documents/game/ 或 Documents 根也认；单游戏直进、多游戏出启动列表（封面+名字点选），格式见 docs/launcher.md。单游戏版：`BUNDLE_GAME_DIR=游戏目录 ./build_ipa.sh` 资源打进 bundle game/（可含 game.ini），仅本地包。
查找：Documents/game/ > Documents 根平铺 > bundle game/，chs.pak 覆盖优先；资源无扩展名按 PAK 类别判定。多游戏存档各进 Documents/saves/<save_dir>/。
