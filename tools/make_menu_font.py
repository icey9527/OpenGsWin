#!/usr/bin/env python3
"""生成 Linux/PortMaster 系统菜单 CJK 子集位图字形头文件。

菜单字符串来自 core/include/ogs_shell_cfg.h（zh/ja 两套），
另加 Linux 壳本地值字符串（编码后缀/滚轮/右键，见 EXTRA，
须与 platform/linux/main.c 与 tests/shell_cfg_test.c 同步）。
用系统 Noto Sans CJK（OFL）渲染 20x20 1bpp 字形：
仅日文出现的字用 JP 字形，其余用 SC 字形。
用法: python3 tools/make_menu_font.py [字体.ttc] [输出.h]
"""
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
FONT = sys.argv[1] if len(sys.argv) > 1 else \
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
OUT = Path(sys.argv[2]) if len(sys.argv) > 2 else \
    ROOT / "platform/linux/font_menu_cjk.h"
CELL = 20
JP_INDEX, SC_INDEX = 0, 2  # NotoSansCJK-Regular.ttc 内顺序

# Linux 壳本地菜单值（zh, ja）；改这里须同步 main.c 与测试
EXTRA = [
    ("（中文）", "（中国語）"),    # 编码 CP936 后缀
    ("（日文）", "（日本語）"),    # 编码 CP932 后缀
    ("滚轮上", "ホイール上"),      # 回想值
    ("右键", "右クリック"),        # 隐藏窗口值
]


def cfg_strings():
    """从 ogs_shell_cfg.h 提取 zh/ja 字符串集合。"""
    text = (ROOT / "core/include/ogs_shell_cfg.h").read_text("utf-8")
    zh, ja = set(), set()
    # ogs_menu_strings 三段以 /* zh */ /* ja */ /* en */ 分隔
    block = re.search(r"ogs_menu_strings\[3\]\[OGS_MI_COUNT\] = \{(.*?)\n\};",
                      text, re.S).group(1)
    parts = re.split(r"/\* (zh|ja|en) \*/", block)
    # parts: ['', 'zh', zh段, 'ja', ja段, 'en', en段]
    for lang, seg in zip(parts[1::2], parts[2::2]):
        strs = re.findall(r'"([^"]*)"', seg)
        if lang == "zh":
            zh.update(strs)
        elif lang == "ja":
            ja.update(strs)
    # 其余 [3] 数组顺序恒为 zh, ja, en
    for name in ("ogs_menu_title", "ogs_menu_lang_name", "ogs_menu_on",
                 "ogs_menu_off", "ogs_menu_fit", "ogs_menu_integer",
                 "ogs_menu_footer"):
        seg = re.search(name + r"\[3\] = \{(.*?)\};", text, re.S).group(1)
        strs = re.findall(r'"([^"]*)"', seg)
        assert len(strs) == 3, (name, strs)
        zh.add(strs[0])
        ja.add(strs[1])
    return zh, ja


def main():
    zh, ja = cfg_strings()
    for z, j in EXTRA:
        zh.add(z)
        ja.add(j)
    zh_chars = {c for s in zh for c in s if ord(c) > 127}
    ja_chars = {c for s in ja for c in s if ord(c) > 127}
    chars = sorted(zh_chars | ja_chars)
    fonts = {JP_INDEX: ImageFont.truetype(FONT, CELL, index=JP_INDEX),
             SC_INDEX: ImageFont.truetype(FONT, CELL, index=SC_INDEX)}
    rows = []
    for ch in chars:
        # 仅日文出现的字（假名/日式汉字）用 JP，其余 SC
        font = fonts[JP_INDEX if ch in ja_chars - zh_chars else SC_INDEX]
        img = Image.new("L", (CELL * 2, CELL * 2), 0)
        ImageDraw.Draw(img).text((CELL // 2, CELL // 2), ch,
                                 font=font, fill=255, anchor="mm")
        bbox = img.getbbox()
        cell = Image.new("L", (CELL, CELL), 0)
        if bbox:
            glyph = img.crop(bbox)
            if glyph.width > CELL or glyph.height > CELL:
                glyph.thumbnail((CELL, CELL))
            cell.paste(glyph, ((CELL - glyph.width) // 2,
                               (CELL - glyph.height) // 2))
        px = cell.load()
        bits = []
        for y in range(CELL):
            row = [0, 0, 0]
            for x in range(CELL):
                if px[x, y] > 128:
                    row[x // 8] |= 0x80 >> (x % 8)
            bits.append(row)
        assert any(any(r) for r in bits), f"空字形 U+{ord(ch):04X} {ch}"
        rows.append((ord(ch), ch, bits))

    out = []
    out.append("/* 系统菜单 CJK 子集字形：tools/make_menu_font.py 从")
    out.append("   Noto Sans CJK（OFL）生成，20x20 1bpp，仅菜单字符串")
    out.append("   zh/ja 所需字。勿手改，改字符串后重跑生成工具。 */")
    out.append("#ifndef OGS_FONT_MENU_CJK_H")
    out.append("#define OGS_FONT_MENU_CJK_H")
    out.append("#include <stddef.h>")
    out.append("#include <stdint.h>")
    out.append(f"#define OGS_MENU_GLYPH_W {CELL}")
    out.append(f"#define OGS_MENU_GLYPH_H {CELL}")
    out.append(f"#define OGS_MENU_GLYPH_COUNT {len(rows)}")
    out.append("static const uint32_t ogs_menu_glyph_cp["
               "OGS_MENU_GLYPH_COUNT] = {")
    for i in range(0, len(rows), 6):
        out.append("    " + " ".join(f"0x{cp:04X}," for cp, _, _ in
                                     rows[i:i + 6]))
    out.append("};")
    out.append("/* 每字 20 行 x 3 字节，行内高位在左 */")
    out.append("static const uint8_t ogs_menu_glyph_bits["
               "OGS_MENU_GLYPH_COUNT][OGS_MENU_GLYPH_H][3] = {")
    for cp, ch, bits in rows:
        body = ",".join("{" + ",".join(f"0x{b:02X}" for b in r) + "}"
                        for r in bits)
        out.append(f"    {{{body}}}, /* U+{cp:04X} {ch} */")
    out.append("};")
    out.append("static const uint8_t (*ogs_menu_glyph(uint32_t cp))[3]")
    out.append("{")
    out.append("    int lo = 0, hi = OGS_MENU_GLYPH_COUNT - 1;")
    out.append("    while (lo <= hi) {")
    out.append("        int mid = (lo + hi) / 2;")
    out.append("        if (ogs_menu_glyph_cp[mid] == cp)")
    out.append("            return ogs_menu_glyph_bits[mid];")
    out.append("        if (ogs_menu_glyph_cp[mid] < cp) lo = mid + 1;")
    out.append("        else hi = mid - 1;")
    out.append("    }")
    out.append("    return NULL;")
    out.append("}")
    out.append("#endif")
    OUT.write_text("\n".join(out) + "\n", "utf-8")
    print(f"{OUT}: {len(rows)} glyphs "
          f"(zh {len(zh_chars)}, ja {len(ja_chars)})")


if __name__ == "__main__":
    main()
