#!/bin/sh
# Windows 交叉编译（原生 Win32+GDI+waveOut，无 SDL，单 exe 几百 K）。
# 用法：./platform/windows/build.sh [x86_64|i686]
# 编译器：$CC 优先，其次 PATH 里的 <arch>-w64-mingw32-gcc，
# 再其次 ~/workspace/tools/llvm-mingw/bin（本地工具链）。
# 产物：build/windows/OpenGsWin.exe（只依赖系统 DLL）
set -eu
cd "$(dirname "$0")/../.."
ARCH="${1:-x86_64}"
if [ -n "${CC:-}" ]; then
    :
elif command -v "${ARCH}-w64-mingw32-gcc" >/dev/null 2>&1; then
    CC="${ARCH}-w64-mingw32-gcc"
elif [ -x "$HOME/workspace/tools/llvm-mingw/bin/${ARCH}-w64-mingw32-gcc" ]; then
    CC="$HOME/workspace/tools/llvm-mingw/bin/${ARCH}-w64-mingw32-gcc"
else
    echo "no ${ARCH}-w64-mingw32-gcc found (set CC)" >&2
    exit 1
fi
CORE="core/common/version.c core/common/pak/lzss.c core/gswin2/pak/pak.c core/common/pak/inflate.c \
core/gswin2/scw/scw.c core/common/render/render.c core/gswin2/vm/vm.c \
core/common/text/text.c core/common/audio/audio.c core/gswin2/engine/engine.c \
core/common/backend/backend.c core/common/launcher/launcher.c core/gswin2/backend/backend.c \
core/gswin5/backend/backend.c core/gswin5/pak/pak5.c core/gswin5/scw/scw5.c \
core/gswin5/render/img5.c core/gswin5/vm/opcodes.c core/gswin5/vm/vm5.c core/gswin5/save/save5.c"
mkdir -p build/windows
# manifest 资源（现代标题栏视觉样式）：windres 与编译器同前缀
WINDRES="${WINDRES:-${CC%gcc}windres}"
"$WINDRES" -I platform/windows platform/windows/app.rc -O coff -o build/windows/app_res.o
# shellcheck disable=SC2086
$CC -Os -std=c99 -Wall -Wextra -Icore/include \
    -ffunction-sections -fdata-sections \
    $CORE platform/windows/main.c build/windows/app_res.o \
    -Wl,--gc-sections -s -mwindows \
    -lgdi32 -luser32 -lwinmm -lshell32 -lm \
    -o build/windows/OpenGsWin.exe
ls -l build/windows/OpenGsWin.exe
file build/windows/OpenGsWin.exe
