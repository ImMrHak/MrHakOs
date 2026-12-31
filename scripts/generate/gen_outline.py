#!/usr/bin/env python3
"""Make src/fonts/font_web.inc: letter outlines for the browser, for any size.

    gen_outline.py SANS_VARIABLE.ttf MONO.ttf > src/fonts/font_web.inc
    gen_outline.py --more SANS_VARIABLE.ttf ARABIC.ttf HEBREW.ttf TIFINAGH.ttf > src/fonts/font_more.inc

Needs only libfreetype. The square of a letter is 512 units high. Per glyph:
number of contours; per contour the number of points; per point two numbers,
the distance to the previous one in x (times 2, plus 1 if the point lies on the
curve) and in y. Points off the curve control quadratic curves. Numbers are
zigzag coded, seven bits per byte, the low ones first.
"""
import ctypes as C
import ctypes.util
import sys

FT = C.CDLL(ctypes.util.find_library("freetype"))


class Outline(C.Structure):
    _fields_ = [("contours", C.c_ushort), ("points", C.c_ushort), ("point", C.POINTER(C.c_long * 2)),
                ("tag", C.POINTER(C.c_ubyte)), ("end", C.POINTER(C.c_ushort)), ("flags", C.c_int)]


class Bitmap(C.Structure):
    _fields_ = [("rows", C.c_uint), ("width", C.c_uint), ("pitch", C.c_int), ("buffer", C.c_void_p),
                ("grays", C.c_ushort), ("mode", C.c_ubyte), ("palette", C.c_ubyte), ("pal", C.c_void_p)]


class Slot(C.Structure):  # FT_GlyphSlotRec up to outline
    _fields_ = [("library", C.c_void_p), ("face", C.c_void_p), ("next", C.c_void_p), ("index", C.c_uint),
                ("generic", C.c_void_p * 2), ("metrics", C.c_long * 8), ("hadv", C.c_long), ("vadv", C.c_long),
                ("advance", C.c_long * 2), ("format", C.c_int), ("bitmap", Bitmap),
                ("left", C.c_int), ("top", C.c_int), ("outline", Outline)]


BASIC = [*range(0x20, 0x7F), *range(0xA1, 0xAD), *range(0xAE, 0x100)]
SIGNS = [ord(c) for c in "‐‑‒–—―‘’‚“”„†‡•…‰′″‹›⁄€₽₹№™←↑→↓↔⇒−√∞≈≠≤≥■□▪▲▶►▼◀◄●○◆★☆✓✔✕✗❤λπ"]
MORE = [*range(0x100, 0x180), 0x192, 0x218, 0x219, 0x21A, 0x21B, 0x2C6, 0x2DC, *range(0x386, 0x3CF),
        *range(0x400, 0x460), 0x490, 0x491]


def face(path, weight):
    lib, f = C.c_void_p(), C.c_void_p()
    if FT.FT_Init_FreeType(C.byref(lib)) or FT.FT_New_Face(lib, path.encode(), 0, C.byref(f)):
        sys.exit("cannot open " + path)
    if weight:
        # Adwaita Sans has the axes optical size (14-32) and weight (100-900).
        axes = (C.c_long * 2)(14 << 16, weight << 16)
        if FT.FT_Set_Var_Design_Coordinates(f, 2, axes):
            sys.exit("no weights in " + path)
    return f


def number(out, v):
    v = v * 2 if v >= 0 else -v * 2 - 1
    while v > 127:
        out.append(v & 127 | 128)
        v >>= 7
    out.append(v)


def emit(name, *sources):
    out, table = bytearray(), []
    for path, weight, codes in sources:
        add(out, table, face(path, weight), codes)
    table.sort()
    print("static const OutlineGlyph %s_G[] = {%s};" % (name, ",".join("{%d,%d,%d}" % t for t in table)))
    print("static const uint8_t %s[] = {" % name)
    for i in range(0, len(out), 40):
        print("".join("%d," % b for b in out[i:i + 40]))
    print("};")
    print(name, len(table), "glyphs", len(out), "bytes", file=sys.stderr)


def add(out, table, f, codes):
    units = C.cast(f.value + 136, C.POINTER(C.c_ushort))[0]
    for code in sorted(set(codes)):
        if not FT.FT_Get_Char_Index(f, C.c_ulong(code)):
            continue
        if FT.FT_Load_Char(f, C.c_ulong(code), 1):  # in font units
            sys.exit("cannot load %x" % code)
        g = C.cast(C.cast(f.value + 152, C.POINTER(C.c_void_p))[0], C.POINTER(Slot))[0]
        o = g.outline
        table.append((code, len(out), round(g.metrics[4] * 512 * 8 / units)))
        out.append(o.contours)
        first, x, y = 0, 0, 0
        for c in range(o.contours):
            last = o.end[c]
            out.append(last - first + 1)
            if last - first > 254 or o.contours > 255:
                sys.exit("%x is too complicated" % code)
            for i in range(first, last + 1):
                if o.tag[i] & 2:
                    sys.exit("cubic curves are not supported")
                px, py = round(o.point[i][0] * 512 / units), round(o.point[i][1] * 512 / units)
                dx = px - x
                number(out, dx * 2 + (o.tag[i] & 1))
                number(out, py - y)
                x, y = px, py
            first = last + 1


# Arabic as ready joined forms: the text picks one by its neighbours.
ARABIC = [*range(0xFE80, 0xFEFD), 0x640, 0x60C, 0x61B, 0x61F, *range(0x66A, 0x66E), *range(0x660, 0x66A), *range(0x6F0, 0x6FA), 0x6D4]
for first, count in ((0xFB50, 2), (0xFB56, 4), (0xFB66, 4), (0xFB6A, 4), (0xFB7A, 4), (0xFB88, 2), (0xFB8A, 2), (0xFB8C, 2), (0xFB8E, 4),
                     (0xFB92, 4), (0xFB9E, 2), (0xFBA6, 4), (0xFBAA, 4), (0xFBAE, 2), (0xFBD3, 4), (0xFBFC, 4)):
    ARABIC += range(first, first + count)
# Vietnamese (with 1EA0 to 1EF9), West Africa, Pinyin, and Arabic and Indian words in Latin letters. All of MORE may have 64 KiB.
LATIN = "ƠơƯưƁɓƊƉƐƎƏƘƙƝƆƲƳƴǍǎǏǐǑǒǓǔǕǖǗǘǙǚǛǜǦǧǪǫǴǵǸǹḌḍḎḏḤḥḪḫḲḳḶḷṀṁṂṃṄṅṆṇṚṛṢṣṬṭṮṯẒẓẞ"
if sys.argv[1] == "--more":
    print("// Generated by scripts/generate/gen_outline.py --more; do not edit.\n"
          "// Outlines of Adwaita Sans and of Noto Sans Arabic, Hebrew and Tifinagh (SIL Open Font License 1.1).")
    emit("MORE", (sys.argv[2], 400, [*map(ord, LATIN), *range(0x250, 0x2AF), 0x2B0, 0x2B2, 0x2B7, 0x2BB, 0x2BC, 0x2BE, 0x2BF, 0x2C8, 0x2CC, 0x2D0, *range(0x1EA0, 0x1EFA)]),
         (sys.argv[3], 0, ARABIC), (sys.argv[4], 0, range(0x5D0, 0x5EB)), (sys.argv[5], 0, [*range(0x2D30, 0x2D68), 0x2D6F]))
    emit("MORE_BOLD", (sys.argv[2], 700, [*map(ord, LATIN), *range(0x1EA0, 0x1EFA)]))
    sys.exit()
print("// Generated by scripts/generate/gen_outline.py; do not edit.\n"
      "// Outlines of Adwaita Sans (SIL Open Font License 1.1) and DejaVu Sans Mono\n"
      "// (Bitstream Vera and public domain, free to embed).")
emit("SANS", (sys.argv[1], 400, BASIC + SIGNS + MORE))
emit("SANS_BOLD", (sys.argv[1], 700, BASIC + SIGNS + MORE))
emit("MONO", (sys.argv[2], 0, BASIC + SIGNS))
