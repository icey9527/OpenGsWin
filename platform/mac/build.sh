#!/bin/sh
# macOS 构建（原生 Cocoa + AudioQueue，无 SDL）。
# 用法：./platform/mac/build.sh
# 产物：build/mac/OpenGsWin.app（universal x86_64 + arm64，
#       lipo 合并；ARCHS 环境变量可覆盖，如 ARCHS=arm64）
# x86_64 切片部署目标 10.13，arm64 切片 11.0（arm64 下限）。
set -eu
cd "$(dirname "$0")/../.."
CC="${CC:-clang}"
ARCHS="${ARCHS:-x86_64 arm64}"
CORE="core/common/version.c core/common/pak/lzss.c core/gswin2/pak/pak.c core/common/pak/inflate.c \
core/gswin2/scw/scw.c core/common/render/render.c core/gswin2/vm/vm.c \
core/common/text/text.c core/common/audio/audio.c core/gswin2/engine/engine.c \
core/common/backend/backend.c core/common/launcher/launcher.c core/gswin2/backend/backend.c \
core/gswin5/backend/backend.c core/gswin5/pak/pak5.c core/gswin5/scw/scw5.c \
core/gswin5/render/img5.c core/gswin5/vm/opcodes.c core/gswin5/vm/vm5.c core/gswin5/save/save5.c"
mkdir -p build/mac
SLICES=""
for arch in $ARCHS; do
    case "$arch" in
        arm64) minver=11.0 ;;
        *) minver=10.13 ;;
    esac
    out="build/mac/OpenGsWin.$arch"
    echo "== $arch (macosx-version-min=$minver) =="
    # shellcheck disable=SC2086
    $CC -Os -Wall -Wextra -Icore/include \
        -arch "$arch" -mmacosx-version-min="$minver" \
        $CORE platform/mac/main.m \
        -framework Cocoa -framework AudioToolbox -lm \
        -o "$out"
    SLICES="$SLICES $out"
done
APP=build/mac/OpenGsWin.app
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
# shellcheck disable=SC2086
if [ "$(echo $ARCHS | wc -w)" -gt 1 ]; then
    lipo -create $SLICES -output "$APP/Contents/MacOS/OpenGsWin"
else
    # shellcheck disable=SC2086
    cp $SLICES "$APP/Contents/MacOS/OpenGsWin"
fi
chmod +x "$APP/Contents/MacOS/OpenGsWin"
strip "$APP/Contents/MacOS/OpenGsWin" || true
cp platform/mac/Info.plist "$APP/Contents/Info.plist"
printf 'APPL????' > "$APP/Contents/PkgInfo"
# ad-hoc 签名：arm64 切片无签名无法运行，lipo 后需重签
if command -v codesign >/dev/null 2>&1; then
    codesign --force --sign - "$APP" || \
        echo "warning: codesign failed (arm64 may not launch)" >&2
fi
ls -l "$APP/Contents/MacOS/OpenGsWin"
file "$APP/Contents/MacOS/OpenGsWin"
lipo -info "$APP/Contents/MacOS/OpenGsWin" || true
