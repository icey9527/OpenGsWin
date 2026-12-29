# ios

UIKit 壳（ObjC 手动内存管理，无 ARC/AutoLayout/Swift），arm64、部署目标 iOS 7.0（arm64 下限，兼容 iPadOS 15.6； iOS 6 需旧工具链编 armv7）。
通用版：原版 pak 复制到 Documents/game/（文件共享已开）；单游戏版：`BUNDLE_GAME_DIR=游戏目录 ./build_ipa.sh` 资源打进 bundle game/，仅本地包。
查找：Documents/game/ > bundle game/，chs.pak 覆盖优先；资源无扩展名按 PAK 类别判定。声音打桩。
