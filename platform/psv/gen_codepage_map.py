#!/usr/bin/env python3
"""生成 codepage_map.h：CP936/CP932 双字节键 -> Unicode 码点。
PSV TTF 叠字用（核心字形键是编码字节打包，FreeType 要码点）。
条目打包 uint32 = key<<16 | unicode，按 key 升序二分查找。"""
import sys

def entries(codec):
    m = {}
    for lead in range(0x81, 0xFF):
        for trail in range(0x40, 0xFF):
            if trail == 0x7F:
                continue
            try:
                s = bytes([lead, trail]).decode(codec)
            except UnicodeDecodeError:
                continue
            if len(s) == 1 and ord(s) <= 0xFFFF:
                m[(lead << 8) | trail] = ord(s)
    return sorted(m.items())

out = ["/* 自动生成：platform/psv/gen_codepage_map.py，勿手改。 */",
       "#ifndef OGS_PSV_CODEPAGE_MAP_H", "#define OGS_PSV_CODEPAGE_MAP_H",
       "#include <stdint.h>"]
for name, codec in [("cp936", "gbk"), ("cp932", "cp932")]:
    e = entries(codec)
    out.append(f"static const uint32_t ogs_psv_{name}_map[] = {{")
    for i in range(0, len(e), 8):
        out.append("    " + "".join(
            f"0x{k:04X}{v:04X}u," for k, v in e[i:i+8]))
    out.append("};")
    out.append(f"#define OGS_PSV_{name.upper()}_MAP_COUNT "
               f"(sizeof(ogs_psv_{name}_map)/sizeof(uint32_t))")
out.append("#endif")
open(sys.argv[1], "w").write("\n".join(out) + "\n")
