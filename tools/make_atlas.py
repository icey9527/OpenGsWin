#!/usr/bin/env python3
"""生成字形图集：make_atlas.py FONT.ttf chars.txt out.atlas [--encoding cp932|cp936|utf-8] [--size 24]
chars.txt 为 UTF-8 字符表（每行任意字符，取并集）。键规则与 core 一致：
utf-8 用码点，cp932/cp936 用编码字节打包。需要 Pillow。"""
import argparse, struct, sys
from PIL import Image, ImageDraw, ImageFont

def key_of(ch, enc):
    if enc == 'utf-8':
        return ord(ch)
    b = ch.encode(enc, errors='ignore')
    if len(b) == 1:
        return b[0]
    if len(b) == 2:
        return (b[0] << 8) | b[1]
    return None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('font'); ap.add_argument('chars'); ap.add_argument('out')
    ap.add_argument('--encoding', default='cp932',
                    choices=['cp932', 'cp936', 'utf-8'])
    ap.add_argument('--size', type=int, default=24)
    a = ap.parse_args()
    chars = sorted(set(open(a.chars, encoding='utf-8').read()) - set('\n\r\t'))
    font = ImageFont.truetype(a.font, a.size)
    w = h = a.size
    entries = []
    for ch in chars:
        k = key_of(ch, a.encoding)
        if k is None:
            continue
        img = Image.new('L', (w, h), 0)
        ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=255,
                                  anchor="lt")  # 顶对齐，防 ascender 溢出裁底
        entries.append((k, img.tobytes()))
    entries.sort(key=lambda e: e[0])
    with open(a.out, 'wb') as f:
        f.write(b'OGS2ATLAS1\0\0' + struct.pack('<III', w, h, len(entries))
                + b'\0' * 8)
        off = 0
        for k, px in entries:
            f.write(struct.pack('<II', k, off)); off += len(px)
        for _, px in entries:
            f.write(px)
    print(f'{a.out}: {len(entries)} glyphs {w}x{h} enc={a.encoding}')

if __name__ == '__main__':
    main()
