#!/usr/bin/env python3
"""The number tables of the MP3 standard (ISO 11172-3, annex B; ISO 13818-3), as src/media/mp3_tables.inc.

They are read from installed libraries, because the standard is only sold on paper: the
Huffman codes and the bands from LAME, the synthesis window from FFmpeg. Only the numbers
that the standard fixes are taken, and each code is checked to be complete.

usage: make_mp3_tables.py libmp3lame.so libavcodec.so > src/media/mp3_tables.inc
"""
import struct
import sys

lame, av = (open(f, "rb").read() for f in sys.argv[1:3])
u16 = lambda o: struct.unpack_from("<H", lame, o)[0]
u32 = lambda o: struct.unpack_from("<I", lame, o)[0]
u64 = lambda o: struct.unpack_from("<Q", lame, o)[0]

# where things in memory are in the file
heads = [struct.unpack_from("<IIQQQQQQ", lame, u64(32) + i * u16(54)) for i in range(u16(56))]
place = lambda v: next(v - h[3] + h[2] for h in heads if h[0] == 1 and h[3] <= v < h[3] + h[5])


def tree(codes):  # value: (length, code) -> nodes from the top: 1 and the value, or 0 and both sides
    assert sum(1 << (24 - n) for n, _ in codes.values()) == 1 << 24, "not a complete code"
    at = {c: v for v, c in codes.items()}
    assert len(at) == len(codes)

    def walk(n, c):
        if (n, c) in at:
            return "1" + f"{at[n, c]:08b}"
        assert n < 24
        return "0" + walk(n + 1, c * 2) + walk(n + 1, c * 2 + 1)
    return walk(0, 0)


# the list of tables: how many bits more for large values, where codes and lengths are
SIDE = [0, 2, 3, 3, 0, 4, 4, 6, 6, 6, 8, 8, 8, 16, 0, 16]
ro = next(h for h in heads if h[0] == 1 and h[1] & 2)  # the list is among what the loader fills in; its pointers are in place already
first = next(a for a in range(ro[2], ro[2] + ro[5] - 96, 8) if [u32(a + 24 * i) for i in range(5)] == [2, 3, 3, 0, 4] and [u32(a + 24 * i + 4) for i in range(5)] == [0] * 5 and u64(a + 8))
row = lambda t: first + 24 * (t - 1)
bits = ""
for t in list(range(1, 14)) + [15, 16, 24]:
    if t == 4:
        continue
    n = SIDE[t] if t < 16 else 16
    codes, lengths = place(u64(row(t) + 8)), place(u64(row(t) + 16))
    bits += tree({x << 4 | y: (lame[lengths + x * n + y] - (x > 0) - (y > 0), u16(codes + 2 * (x * n + y))) for x in range(n) for y in range(n)})  # LAME counts the signs in the lengths
quad_c, quad_l = place(u64(row(32) + 8)), place(u64(row(32) + 16))
quads = {}
for v in range(16):
    signs = bin(v).count("1")
    quads[v] = (lame[quad_l + v] - signs, u16(quad_c + 2 * v) >> signs)
bits += tree(quads)
bits += "0" * (-len(bits) % 8)
data = [int(bits[i:i + 8], 2) for i in range(0, len(bits), 8)]

key = struct.pack("<10i", 0, 4, 8, 12, 16, 20, 24, 30, 36, 44)
start = lame.index(key) - 3 * 204
bands = [struct.unpack_from("<37i", lame, start + 204 * i) for i in range(9)]
bands = [bands[i] for i in (3, 4, 5, 0, 1, 2, 6, 7, 8)]  # 44100, 48000, 32000 and the halves and quarters
for b in bands:
    assert b[0] == b[23] == 0 and b[22] == 576 and b[36] == 192 and list(b[:23]) == sorted(b[:23]) and list(b[23:]) == sorted(b[23:])

w = av.index(struct.pack("<16i", 0, -1, -1, -1, -1, -1, -1, -2, -2, -2, -2, -3, -3, -4, -4, -5))
window = struct.unpack_from("<257i", av, w)
assert window[256] == 75038 and window[64] == 213


def show(kind, name, v, per):
    print(f"static const {kind} {name} = {{")
    for i in range(0, len(v), per):
        print("    " + ", ".join(map(str, v[i:i + per])) + ",")
    print("};")


print("// Made by scripts/generate/make_mp3_tables.py. Do not edit.")
print("// The Huffman tables 1 to 3, 5 to 13, 15, 16, 24 and A as trees: a bit 0 and both sides, or a bit 1 and the value.")
show("uint8_t", f"TREES[{len(data)}]", data, 32)
print("// Where the bands begin: 23 for long blocks, 14 for short ones; at 44100, 48000, 32000 moments a second, their halves and their quarters.")
show("uint16_t", "BANDS[9][37]", ["{" + ", ".join(map(str, b)) + "}" for b in bands], 1)
print("// The first half of the synthesis window, in 1/65536.")
show("int32_t", "WINDOW[257]", window, 24)
