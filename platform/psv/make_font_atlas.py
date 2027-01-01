#!/usr/bin/env python3
"""PSV 内置正文字形图集：make_font_atlas.py FONT out.atlas

PSV 无系统字体叠加，正文靠图集（键=编码字节打包，同 core）。
内置一份 CP936 子集（GB2312 全部 + ASCII + 假名 + 全角符号）
打进 vpk 作 app0:font.atlas 兜底；游戏目录放自己的 font.atlas
（如 CP932 日文原版用 tools/make_atlas.py --encoding cp932 生成）
优先于内置。需要 Pillow。"""
import struct
import sys

from PIL import Image, ImageDraw, ImageFont


def charset():
    chars = set()
    for b1 in range(0xA1, 0xF8):
        for b2 in range(0xA1, 0xFF):
            try:
                chars.add(bytes([b1, b2]).decode("gb2312"))
            except UnicodeDecodeError:
                pass
    for cp in range(0x20, 0x7F):          # ASCII
        chars.add(chr(cp))
    for cp in range(0x3000, 0x3100):      # CJK 符号 + 平假名 + 片假名
        chars.add(chr(cp))
    for cp in range(0xFF01, 0xFF61):      # 全角
        chars.add(chr(cp))
    chars.update("♪∮♥☆★○●△▲▽▼◇◆□■→←↑↓…‥—～·")
    return sorted(chars)


def main():
    font_path, out = sys.argv[1], sys.argv[2]
    size = 24
    font = ImageFont.truetype(font_path, size)
    entries = []
    seen = set()
    for ch in charset():
        try:
            b = ch.encode("cp936")
        except UnicodeEncodeError:
            continue
        if len(b) == 1:
            key = b[0]
        elif len(b) == 2:
            key = (b[0] << 8) | b[1]
        else:
            continue
        if key in seen:
            continue
        seen.add(key)
        img = Image.new("L", (size, size), 0)
        ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=255)
        entries.append((key, img.tobytes()))
    entries.sort(key=lambda e: e[0])
    with open(out, "wb") as f:
        f.write(b"OGS2ATLAS1\0\0" + struct.pack("<III", size, size,
                                                len(entries)) + b"\0" * 8)
        off = 0
        for k, px in entries:
            f.write(struct.pack("<II", k, off))
            off += len(px)
        for _, px in entries:
            f.write(px)
    print(f"{out}: {len(entries)} glyphs {size}x{size} enc=cp936")


if __name__ == "__main__":
    main()
