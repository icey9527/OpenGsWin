#!/bin/sh
# macOS 上构建 arm64 未签名 IPA（TrollStore 可装）。
# 单游戏版：BUNDLE_GAME_DIR=/path/to/game ./build_ipa.sh 把资源打进 bundle game/（仅本地包）。
set -eu
cd "$(dirname "$0")/../.."
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
# arm64 最低 iOS 7.0（现代 Xcode 已无 armv7）；iOS 6 需旧工具链单独编 armv7
MIN=${MIN_IOS:-7.0}
APP=build/ios/Payload/OpenGsWin.app
rm -rf build/ios
rm -f build/OpenGsWin.ipa
mkdir -p "$APP"
# stb_vorbis.c 由 audio.c 直接 include，不要单独编（会重复符号）
${CC:-clang} -arch arm64 -isysroot "$SDK" -miphoneos-version-min="$MIN" \
  -O2 -std=c99 -Wall -Wextra -Icore/include \
  core/common/version.c core/common/pak/lzss.c core/gswin2/pak/pak.c core/common/pak/inflate.c \
  core/gswin2/scw/scw.c core/common/render/render.c core/gswin2/vm/vm.c \
  core/common/text/text.c core/common/audio/audio.c core/gswin2/engine/engine.c core/common/backend/backend.c core/common/launcher/launcher.c core/gswin2/backend/backend.c core/gswin5/backend/backend.c core/gswin5/pak/pak5.c core/gswin5/scw/scw5.c core/gswin5/render/img5.c core/gswin5/vm/opcodes.c core/gswin5/vm/vm5.c core/gswin5/save/save5.c \
  -fno-objc-arc -framework UIKit -framework Foundation \
  -framework CoreGraphics -framework QuartzCore \
  -framework AudioToolbox -framework AVFoundation \
  platform/ios/main.m platform/ios/AppDelegate.m \
  platform/ios/GameViewController.m \
  -o "$APP/OpenGsWin"
cp platform/ios/Info.plist "$APP/Info.plist"
# 版本号注入 commit，真机可核对装的是哪一版
REV=$(git rev-parse --short HEAD 2>/dev/null || echo dev)
BUILD=$(git rev-list --count HEAD 2>/dev/null || echo 1)
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $BUILD" "$APP/Info.plist"
/usr/libexec/PlistBuddy -c "Add :OGSBuildHash string $REV" "$APP/Info.plist" 2>/dev/null || /usr/libexec/PlistBuddy -c "Set :OGSBuildHash $REV" "$APP/Info.plist"
/usr/libexec/PlistBuddy -c "Set :MinimumOSVersion $MIN" "$APP/Info.plist"
if [ -n "${BUNDLE_GAME_DIR:-}" ]; then
  mkdir -p "$APP/game"
  cp -R "$BUNDLE_GAME_DIR"/. "$APP/game/"
  echo "bundled game data from $BUNDLE_GAME_DIR (local build only)"
fi
codesign -f -s - "$APP"
(cd build/ios && zip -qr ../OpenGsWin.ipa Payload)
echo "build/OpenGsWin.ipa"
