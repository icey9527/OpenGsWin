#!/bin/sh
# 用法：package.sh <aarch64二进制> <armhf二进制> <输出zip>
# 组 PortMaster 格式：OpenGsWin.sh + opengswin/（双架构二进制、port.json、
# gameinfo.xml、screenshot.png、cover.png、README、game/）
set -eu
if [ $# -ne 3 ]; then
  echo "usage: $0 <aarch64-bin> <armhf-bin> <out.zip>" >&2
  exit 2
fi
AARCH64_BIN=$1
ARMHF_BIN=$2
OUT=$3
for f in "$AARCH64_BIN" "$ARMHF_BIN"; do
  if [ ! -s "$f" ]; then
    echo "error: binary missing or empty: $f" >&2
    exit 1
  fi
done
case "$OUT" in
  /*) ;;
  *) OUT="$PWD/$OUT" ;;
esac
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PM="$ROOT/platform/portmaster"
for f in OpenGsWin.sh port.json gameinfo.xml screenshot.png cover.png README.md; do
  if [ ! -s "$PM/$f" ]; then
    echo "error: missing $PM/$f (cover: python3 $PM/make_cover.py)" >&2
    exit 1
  fi
done
# port.json 必须是合法 JSON（有 python3 时校验，CI 上有）
if command -v python3 >/dev/null 2>&1; then
  python3 -m json.tool "$PM/port.json" >/dev/null
fi
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/opengswin/game"
cp "$PM/OpenGsWin.sh" "$STAGE/"
cp "$PM/port.json" "$PM/gameinfo.xml" "$PM/screenshot.png" \
   "$PM/cover.png" "$PM/README.md" "$STAGE/opengswin/"
cp "$AARCH64_BIN" "$STAGE/opengswin/opengswin.aarch64"
cp "$ARMHF_BIN" "$STAGE/opengswin/opengswin.armhf"
chmod +x "$STAGE/OpenGsWin.sh" \
         "$STAGE/opengswin/opengswin.aarch64" \
         "$STAGE/opengswin/opengswin.armhf"
cat > "$STAGE/opengswin/game/README.txt" <<'EOF'
Put the original game pak files here (SCR / GRP / BGM / SE / VOICE,
chs.pak optional), one subfolder per game or flat in this folder.
No game data is included.
把原版游戏 pak 放到这里（SCR/GRP/BGM/SE/VOICE，chs.pak 可选），
每游戏一个子文件夹，或直接平铺在本文件夹。不含游戏数据，自备。
EOF
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
(cd "$STAGE" && zip -qr "$OUT" OpenGsWin.sh opengswin)
echo "packaged: $OUT"
unzip -l "$OUT"
