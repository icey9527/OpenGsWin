#!/bin/sh
# 用法：package.sh <aarch64二进制> <armhf二进制> <输出zip>
# 组 PortMaster 格式：OpenGsWin.sh + opengswin/（二进制、port.json、game/）
set -eu
AARCH64_BIN=$1
ARMHF_BIN=$2
OUT=$3
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/opengswin/game"
cp "$ROOT/platform/portmaster/OpenGsWin.sh" "$STAGE/"
cp "$ROOT/platform/portmaster/port.json" "$STAGE/opengswin/"
cp "$ROOT/platform/portmaster/README.md" "$STAGE/opengswin/"
cp "$AARCH64_BIN" "$STAGE/opengswin/opengswin.aarch64"
cp "$ARMHF_BIN" "$STAGE/opengswin/opengswin.armhf"
chmod +x "$STAGE/opengswin/opengswin.aarch64" "$STAGE/opengswin/opengswin.armhf"
cat > "$STAGE/opengswin/game/README.txt" <<'EOF'
Put the original game pak files here (SCR / GRP / BGM / SE / VOICE,
chs.pak optional). No game data is included.
把原版游戏 pak 放到这里（SCR/GRP/BGM/SE/VOICE，chs.pak 可选）。
EOF
mkdir -p "$(dirname "$OUT")"
(cd "$STAGE" && zip -qr "$OUT" OpenGsWin.sh opengswin)
echo "packaged: $OUT"
unzip -l "$OUT"
