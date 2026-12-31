#!/bin/sh
# Windows 交叉编译（mingw-w64 + SDL2 mingw 开发包，静态链接 SDL2）。
# 用法：SDL2_MINGW=/path/to/SDL2-2.x.x ./platform/windows/build.sh [x86_64|i686]
# 产物：build/windows/OpenGsWin.exe（单文件，无 SDL2.dll 依赖）
set -eu
cd "$(dirname "$0")/../.."
ARCH="${1:-x86_64}"
CC="${ARCH}-w64-mingw32-gcc"
: "${SDL2_MINGW:?set SDL2_MINGW to extracted SDL2-devel-*-mingw dir}"
SDL_PREFIX="$SDL2_MINGW/${ARCH}-w64-mingw32"
CORE="core/src/version.c core/src/pak/lzss.c core/src/pak/pak.c core/src/pak/inflate.c \
core/src/scw/scw.c core/src/render/render.c core/src/vm/vm.c \
core/src/text/text.c core/src/audio/audio.c core/src/engine/engine.c \
core/common/backend.c core/common/launcher.c core/gswin2/backend.c \
core/gswin5/backend.c core/gswin5/pak5.c core/gswin5/scw5.c \
core/gswin5/img5.c core/gswin5/opcodes.c core/gswin5/vm5.c core/gswin5/save5.c"
mkdir -p build/windows
# shellcheck disable=SC2086
$CC -O2 -std=c99 -Wall -Wextra -Icore/include -I"$SDL_PREFIX/include/SDL2" \
    -Dmain=SDL_main $CORE platform/linux/main.c \
    -L"$SDL_PREFIX/lib" -lmingw32 -lSDL2main -Wl,-Bstatic -lSDL2 \
    -Wl,-Bdynamic -mwindows \
    -lsetupapi -limm32 -lversion -lole32 -loleaut32 -luuid -lwinmm \
    -lgdi32 -luser32 -lshell32 -ladvapi32 -lcfgmgr32 -lm \
    -static-libgcc -o build/windows/OpenGsWin.exe
"${ARCH}-w64-mingw32-strip" build/windows/OpenGsWin.exe 2>/dev/null || true
file build/windows/OpenGsWin.exe
