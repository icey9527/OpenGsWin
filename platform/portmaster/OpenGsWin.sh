#!/bin/bash
# OpenGsWin PortMaster 启动脚本。游戏直接读 SDL 手柄，
# gptokeyb 只提供 Select+Start 退出热键。

XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}
SCRIPTDIR=$(cd "$(dirname "$0")" 2>/dev/null && pwd)

if [ -d "/opt/system/Tools/PortMaster/" ]; then
  controlfolder="/opt/system/Tools/PortMaster"
elif [ -d "/opt/tools/PortMaster/" ]; then
  controlfolder="/opt/tools/PortMaster"
elif [ -d "$XDG_DATA_HOME/PortMaster/" ]; then
  controlfolder="$XDG_DATA_HOME/PortMaster"
else
  controlfolder="/roms/ports/PortMaster"
fi

if [ -f "$controlfolder/control.txt" ]; then
  # shellcheck disable=SC1091
  source "$controlfolder/control.txt"
  [ -n "${CFW_NAME:-}" ] && [ -f "${controlfolder}/mod_${CFW_NAME}.txt" ] && \
    source "${controlfolder}/mod_${CFW_NAME}.txt"
  command -v get_controls >/dev/null 2>&1 && get_controls
fi

# GAMEDIR：优先 PortMaster 的 $directory，缺失时退回脚本同目录
if [ -n "${directory:-}" ] && [ -d "/$directory/ports/opengswin" ]; then
  GAMEDIR="/$directory/ports/opengswin"
elif [ -n "$SCRIPTDIR" ] && [ -d "$SCRIPTDIR/opengswin" ]; then
  GAMEDIR="$SCRIPTDIR/opengswin"
elif [ -n "${directory:-}" ]; then
  GAMEDIR="/$directory/ports/opengswin"
else
  GAMEDIR="/roms/ports/opengswin"
fi
mkdir -p "$GAMEDIR/game" "$GAMEDIR/conf" 2>/dev/null
cd "$GAMEDIR" || exit 1

# 日志：先写头再 tee，失败（如只读）也不挡启动
{
  echo "OpenGsWin $(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null)"
  echo "GAMEDIR=$GAMEDIR uname=$(uname -m 2>/dev/null) DEVICE_ARCH=${DEVICE_ARCH:-}"
} > "$GAMEDIR/log.txt" 2>/dev/null
exec > >(tee -a "$GAMEDIR/log.txt" 2>/dev/null) 2>&1

# 架构探测：DEVICE_ARCH 缺失/非法时按 uname 回退
case "${DEVICE_ARCH:-}" in
  aarch64|armhf) ;;
  *)
    case "$(uname -m 2>/dev/null)" in
      aarch64|arm64) DEVICE_ARCH=aarch64 ;;
      armv7*|armv6*|armhf|arm) DEVICE_ARCH=armhf ;;
      *) DEVICE_ARCH=aarch64 ;;
    esac
    echo "DEVICE_ARCH fallback: $DEVICE_ARCH"
    ;;
esac

BIN="$GAMEDIR/opengswin.${DEVICE_ARCH}"
if [ ! -f "$BIN" ]; then
  echo "ERROR: binary not found: $BIN"
  ls -la "$GAMEDIR" 2>/dev/null
  command -v pm_finish >/dev/null 2>&1 && pm_finish
  exit 1
fi
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null

export XDG_DATA_HOME="$GAMEDIR/conf"
[ -n "${sdl_controllerconfig:-}" ] && \
  export SDL_GAMECONTROLLERCONFIG="$sdl_controllerconfig"

if [ -n "${GPTOKEYB:-}" ]; then
  $GPTOKEYB "opengswin.${DEVICE_ARCH}" &
fi

command -v pm_platform_helper >/dev/null 2>&1 && pm_platform_helper "$BIN"

"$BIN" "$@"
status=$?
echo "opengswin exited: $status"

command -v pm_finish >/dev/null 2>&1 && pm_finish
exit $status
