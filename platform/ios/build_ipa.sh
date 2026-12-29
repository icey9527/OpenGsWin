#!/bin/sh
# macOS 上构建 arm64 未签名 IPA（TrollStore 可装）。
# 单游戏版：BUNDLE_GAME_DIR=/path/to/game ./build_ipa.sh 把资源打进 bundle game/（仅本地包）。
set -eu
cd "$(dirname "$0")/../.."
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
# arm64 最低 iOS 7.0（现代 Xcode 已无 armv7）；iOS 6 需旧工具链单独编 armv7
MIN=${MIN_IOS:-7.0}
APP=build/ios/Payload/OpenGsWin2.app
rm -rf build/ios
mkdir -p "$APP"
# 音频核心在 core/src/audio/（主线新增，含混音器与解码器），通配纳入；
# 目录尚不存在时展开为空，不把字面 glob 传给 clang
AUDIO_SRC=""
for f in core/src/audio/*.c; do
  if [ -e "$f" ]; then AUDIO_SRC="$AUDIO_SRC $f"; fi
done
${CC:-clang} -arch arm64 -isysroot "$SDK" -miphoneos-version-min="$MIN" \
  -O2 -std=c99 -Wall -Wextra -Icore/include \
  core/src/version.c core/src/pak/lzss.c core/src/pak/pak.c \
  core/src/scw/scw.c core/src/render/render.c core/src/vm/vm.c \
  core/src/text/text.c core/src/engine/engine.c $AUDIO_SRC \
  -fno-objc-arc -framework UIKit -framework Foundation \
  -framework CoreGraphics -framework QuartzCore \
  -framework AudioToolbox \
  platform/ios/main.m platform/ios/AppDelegate.m \
  platform/ios/GameViewController.m \
  -o "$APP/OpenGsWin2"
cp platform/ios/Info.plist "$APP/Info.plist"
if [ -n "${BUNDLE_GAME_DIR:-}" ]; then
  mkdir -p "$APP/game"
  cp -R "$BUNDLE_GAME_DIR"/. "$APP/game/"
  echo "bundled game data from $BUNDLE_GAME_DIR (local build only)"
fi
codesign -f -s - "$APP" || true
(cd build/ios && zip -qr ../OpenGsWin2.ipa Payload)
echo "build/OpenGsWin2.ipa"
