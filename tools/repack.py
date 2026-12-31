#!/usr/bin/env python3
"""可选重打包：原版 GswSys PACK 2.0 -> OGS2 PACK 1.0（逐条目 deflate）。

原版 pak 不动，输出新文件；引擎双格式兼容。策略：
- SCW/GRP 条目先解内层 XOR+LZSS、改写为未压缩载荷，再 deflate
  （内层 LZSS 数据再压收益小，解开后 deflate 收益大；引擎两种载荷都认）。
- OGG 条目原样 store（已压缩，再压无收益还费电）。
- 其余条目 deflate，压不动就 store。每条取最小者。
用法：repack.py 输入.pak 输出.pak
"""
import struct
import sys
import zlib
from pathlib import Path


def xor_bytes(d):
    return bytes(b ^ (i & 0xFF) for i, b in enumerate(d))


def lzss(data, expected):
    out = bytearray()
    win = bytearray(0x1000)
    wp = 0xFEE
    pos = 0
    flags = 0
    n = len(data)
    while pos < n and len(out) < expected:
        flags >>= 1
        if not (flags & 0x100):
            flags = 0xFF00 | data[pos]
            pos += 1
        if flags & 1:
            if pos >= n:
                break
            b = data[pos]
            pos += 1
            out.append(b)
            win[wp] = b
            wp = (wp + 1) & 0xFFF
        else:
            if pos + 1 >= n:
                break
            b1, b2 = data[pos], data[pos + 1]
            pos += 2
            off = b1 | ((b2 & 0xF0) << 4)
            ln = (b2 & 0x0F) + 3
            for k in range(ln):
                b = win[(off + k) & 0xFFF]
                out.append(b)
                win[wp] = b
                wp = (wp + 1) & 0xFFF
    return bytes(out[:expected])


def deflate_raw(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return c.compress(data) + c.flush()


def transcode_scw(blob):
    """SCW 压缩载荷 -> 未压缩载荷（头 0xC8，flag@0x14，comp/raw@0x18）。"""
    if blob[:14] != b"SCW for GswSys" or len(blob) < 0xC8:
        return None
    flag, = struct.unpack_from("<I", blob, 0x14)
    comp, raw = struct.unpack_from("<II", blob, 0x18)
    if flag != 0xFFFFFFFF or 0xC8 + comp > len(blob):
        return None
    payload = lzss(xor_bytes(blob[0xC8:0xC8 + comp]), raw)
    if len(payload) != raw:
        return None
    head = bytearray(blob[:0xC8])
    struct.pack_into("<I", head, 0x14, 0)
    struct.pack_into("<II", head, 0x18, raw, raw)
    return bytes(head) + payload


def transcode_grp(blob):
    """GRP 压缩载荷 -> 未压缩载荷（头 40，comp@0，raw@4，magic@8）。"""
    if len(blob) < 40:
        return None
    comp, raw = struct.unpack_from("<II", blob, 0)
    magic, ver = struct.unpack_from("<II", blob, 8)
    if magic != 0x0F53FFFF or ver != 1 or comp == 0 or 40 + comp > len(blob):
        return None
    payload = lzss(blob[40:40 + comp], raw)
    if len(payload) != raw:
        return None
    head = bytearray(blob[:40])
    struct.pack_into("<I", head, 0, 0)
    return bytes(head) + payload


def best_entry(blob):
    """返回 (method, data)：0=store 1=deflate，取最小。"""
    if blob[:4] == b"OggS":
        return 0, blob
    candidates = [blob]
    for fn in (transcode_scw, transcode_grp):
        t = fn(blob)
        if t is not None:
            candidates.append(t)
    best = (0, blob)
    for cand in candidates:
        packed = deflate_raw(cand)
        if len(packed) < len(best[1]):
            best = (1, packed)
            best_raw = cand
    if best[0] == 1:
        return 1, best[1], best_raw
    return 0, blob, blob


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    data = Path(sys.argv[1]).read_bytes()
    if len(data) < 0x1C or data[:15] != b"GswSys PACK 2.0":
        print("不是原版 GswSys PACK 2.0")
        return 1
    idx_sz, count, data_off = struct.unpack_from("<III", data, 0x10)
    idx = data[0x1C:0x1C + (idx_sz or count * 0x28)]
    if idx_sz:
        idx = lzss(xor_bytes(idx), count * 0x28)
    if len(idx) != count * 0x28:
        print("索引长度不符")
        return 1
    entries = []
    for i in range(count):
        e = idx[i * 0x28:(i + 1) * 0x28]
        name = e[:0x20]
        rel, size = struct.unpack_from("<Ii", e, 0x20)
        blob = data[data_off + rel:data_off + rel + size]
        method, packed, raw = best_entry(blob)
        entries.append((name, method, packed, len(raw)))
    header_size = 0x1C
    index_size = count * 0x30
    out_data_off = header_size + index_size
    out = bytearray()
    out += b"OGS2 PACK 1.0\0\0\0"
    out += struct.pack("<III", index_size, count, out_data_off)
    rel = 0
    body = bytearray()
    for name, method, packed, raw_size in entries:
        out += name
        out += struct.pack("<IIII", rel, len(packed), raw_size, method)
        body += packed
        rel += len(packed)
    out += body
    Path(sys.argv[2]).write_bytes(bytes(out))
    print(f"{sys.argv[1]}: {len(data)} -> {len(out)} "
          f"({len(out) * 100.0 / len(data):.1f}%), entries={count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
