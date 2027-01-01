#!/bin/sh
# OpenGsWin 安卓手工打包（无 Gradle）：NDK 双 ABI + javac/d8/aapt2。
# 需 ANDROID_HOME（或 ANDROID_SDK_ROOT）含 platforms;android-34、
# build-tools、ndk。CI 见 .github/workflows/android.yml。
set -eu
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
[ -n "$SDK" ] || { echo "ANDROID_HOME not set" >&2; exit 1; }
# 新 NDK 已删 API19 目标：挑含 armv7a-linux-androideabi19-clang 的
NDK=""
for d in $(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V); do
    if ls "$d"/toolchains/llvm/prebuilt/*/bin/armv7a-linux-androideabi19-clang >/dev/null 2>&1; then
        NDK=$d; break
    fi
done
BT=$(ls -d "$SDK"/build-tools/* 2>/dev/null | sort -V | tail -1)
PLATFORM=$(ls -d "$SDK"/platforms/android-* 2>/dev/null | sort -V | tail -1)
[ -n "$NDK" ] && [ -n "$BT" ] && [ -n "$PLATFORM" ] || {
    echo "missing ndk/build-tools/platform under $SDK" >&2; exit 1; }
echo "NDK=$NDK BT=$BT PLATFORM=$PLATFORM"
HOST_TAG=$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)
CLANG_DIR="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin"
OUT=build/android
rm -rf "$OUT"
mkdir -p "$OUT/apk/lib/armeabi-v7a" "$OUT/apk/lib/arm64-v8a" "$OUT/classes"

CORE_SRCS="core/common/version.c core/common/pak/lzss.c \
core/gswin2/pak/pak.c core/common/pak/inflate.c core/gswin2/scw/scw.c \
core/common/render/render.c core/gswin2/vm/vm.c core/common/text/text.c \
core/common/audio/audio.c core/gswin2/engine/engine.c \
core/common/backend/backend.c core/common/launcher/launcher.c \
core/gswin2/backend/backend.c core/gswin5/backend/backend.c \
core/gswin5/pak/pak5.c core/gswin5/scw/scw5.c core/gswin5/render/img5.c \
core/gswin5/vm/opcodes.c core/gswin5/vm/vm5.c core/gswin5/save/save5.c \
platform/android/jni/android.c"

for abi in armeabi-v7a arm64-v8a; do
    case $abi in
        armeabi-v7a) target=armv7a-linux-androideabi19 ;;
        arm64-v8a)   target=aarch64-linux-android21 ;;
    esac
    echo "== $abi ($target)"
    "$CLANG_DIR/$target-clang" -O2 -std=c99 -Wall -Wextra \
        -Icore/include -fPIC -shared \
        $CORE_SRCS -o "$OUT/apk/lib/$abi/libopengswin.so" -lm -llog
    "$CLANG_DIR/llvm-strip" "$OUT/apk/lib/$abi/libopengswin.so"
done

javac -source 8 -target 8 -bootclasspath "$PLATFORM/android.jar" \
    -d "$OUT/classes" \
    platform/android/java/com/icey9527/opengswin/MainActivity.java
"$BT/d8" --lib "$PLATFORM/android.jar" --min-api 19 \
    --output "$OUT/apk" "$OUT"/classes/com/icey9527/opengswin/*.class

"$BT/aapt2" link -o "$OUT/base.apk" \
    --manifest platform/android/AndroidManifest.xml \
    -I "$PLATFORM/android.jar" \
    --min-sdk-version 19 --target-sdk-version 28
cd "$OUT/apk" && zip -q -r ../base.apk classes.dex lib && cd "$ROOT"
"$BT/zipalign" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"

# 调试签名（自用侧载；正式发布换正式 keystore）
if [ ! -f "$OUT/debug.keystore" ]; then
    keytool -genkeypair -keystore "$OUT/debug.keystore" \
        -storepass android -keypass android -alias androiddebugkey \
        -dname "CN=OpenGsWin Debug" -keyalg RSA -keysize 2048 \
        -validity 10000 >/dev/null 2>&1
fi
"$BT/apksigner" sign --ks "$OUT/debug.keystore" \
    --ks-pass pass:android --key-pass pass:android \
    --out "$OUT/OpenGsWin.apk" "$OUT/aligned.apk"
"$BT/apksigner" verify --verbose "$OUT/OpenGsWin.apk" | head -3
"$BT/aapt2" dump badging "$OUT/OpenGsWin.apk" | head -5
unzip -l "$OUT/OpenGsWin.apk"
ls -l "$OUT/OpenGsWin.apk"
