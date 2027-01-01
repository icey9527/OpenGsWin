#!/usr/bin/env python3
"""程序绘制 PortMaster 封面/截图占位图（640x480，无任何游戏素材）。

用法: python3 make_cover.py [输出目录]   # 默认脚本所在目录
生成 screenshot.png 与 cover.png。真实游戏画面不进仓库；
上游投稿前应换成实机/实跑截图（仍须 640x480）。
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

W, H = 640, 480
FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
]
FONT_REGULAR = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
]


def font(size, bold=True):
    for path in FONT_CANDIDATES if bold else FONT_REGULAR:
        if os.path.exists(path):
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


def base():
    img = Image.new("RGB", (W, H))
    px = img.load()
    for y in range(H):  # 深蓝纵向渐变
        t = y / H
        for x in range(W):
            px[x, y] = (int(16 + 22 * t), int(24 + 30 * t), int(52 + 58 * t))
    d = ImageDraw.Draw(img, "RGBA")
    # 抽象“打开的书/窗口”几何图形：两页 + 书脊
    d.rounded_rectangle([150, 92, 490, 292], 14, fill=(240, 244, 252, 255))
    d.line([(320, 104), (320, 280)], fill=(120, 140, 180, 255), width=4)
    for i, yy in enumerate(range(138, 262, 26)):  # 页上文字行（抽象横线）
        for x0, x1 in ((176, 296), (344, 464)):
            shrink = 34 if i % 3 == 2 else 0
            d.rounded_rectangle([x0, yy, x1 - shrink, yy + 9], 4,
                                fill=(150, 168, 200, 255))
    d.rounded_rectangle([150, 92, 490, 292], 14, outline=(255, 176, 66, 255), width=5)
    return img, d


def centered(d, y, text, fnt, fill):
    box = d.textbbox((0, 0), text, font=fnt)
    d.text(((W - (box[2] - box[0])) / 2 - box[0], y), text, font=fnt, fill=fill)


def make(path, subtitle, footer):
    img, d = base()
    centered(d, 312, "OpenGsWin", font(64), (255, 255, 255, 255))
    centered(d, 392, subtitle, font(24, bold=False), (190, 208, 240, 255))
    centered(d, 434, footer, font(17, bold=False), (140, 160, 200, 255))
    img.save(path, optimize=True)
    print(f"{path}: {img.size[0]}x{img.size[1]}")


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))
    os.makedirs(out, exist_ok=True)
    make(os.path.join(out, "screenshot.png"),
         "GsWin visual novel engine", "Bring your own game data")
    make(os.path.join(out, "cover.png"),
         "Open-source GsWin2 / GsWin5 reimplementation",
         "No game data included")
