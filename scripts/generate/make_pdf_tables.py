#!/usr/bin/env python3
"""Tables that every PDF reader needs, as src/media/pdf_tables.inc.

Glyph names and their letters, the encodings of the PDF specification (appendix D),
the standard strings of CFF fonts (Adobe technical note 5176, appendix A) and how wide
the letters of the standard fonts are. Read from an installed Ghostscript and from fonts
with the same measures.

usage: make_pdf_tables.py GHOSTSCRIPT_INIT_DIR FONT_DIR > src/media/pdf_tables.inc
"""
import re
import struct
import sys

init, fonts = sys.argv[1:3]
read = lambda f: re.sub(r"%.*", "", open(f"{init}/{f}", encoding="latin-1").read())
agl = {n: int(c, 16) for n, c in re.findall(r"/([A-Za-z0-9_.]+)\s+16#([0-9A-F]{4})\b", read("gs_agl.ps"))}


def names(file, start=0, count=256):
    body = read(file)
    body = body[body.index("/.notdef"):] if start == 0 and "/.notdef" in body else body
    return re.findall(r"/([A-Za-z0-9.]+)", body)


STANDARD = """space exclam quotedbl numbersign dollar percent ampersand quoteright parenleft parenright asterisk plus comma hyphen period
slash zero one two three four five six seven eight nine colon semicolon less equal greater question at A B C D E F G H I J K L M N O P Q R S T
U V W X Y Z bracketleft backslash bracketright asciicircum underscore quoteleft a b c d e f g h i j k l m n o p q r s t u v w x y z braceleft
bar braceright asciitilde exclamdown cent sterling fraction yen florin section currency quotesingle quotedblleft guillemotleft guilsinglleft
guilsinglright fi fl endash dagger daggerdbl periodcentered paragraph bullet quotesinglbase quotedblbase quotedblright guillemotright ellipsis
perthousand questiondown grave acute circumflex tilde macron breve dotaccent dieresis ring cedilla hungarumlaut ogonek caron emdash AE
ordfeminine Lslash Oslash OE ordmasculine ae dotlessi lslash oslash oe germandbls onesuperior logicalnot mu trademark Eth onehalf plusminus
Thorn onequarter divide brokenbar degree thorn threequarters twosuperior registered minus eth multiply threesuperior copyright Aacute
Acircumflex Adieresis Agrave Aring Atilde Ccedilla Eacute Ecircumflex Edieresis Egrave Iacute Icircumflex Idieresis Igrave Ntilde Oacute
Ocircumflex Odieresis Ograve Otilde Scaron Uacute Ucircumflex Udieresis Ugrave Yacute Ydieresis Zcaron aacute acircumflex adieresis agrave
aring atilde ccedilla eacute ecircumflex edieresis egrave iacute icircumflex idieresis igrave ntilde oacute ocircumflex odieresis ograve otilde
scaron uacute ucircumflex udieresis ugrave yacute ydieresis zcaron""".split()
assert len(STANDARD) == 228
code = {}
# where the first 149 stand in StandardEncoding
at = list(range(0x20, 0x7F)) + list(range(0xA1, 0xB0)) + [0xB1, 0xB2, 0xB3, 0xB4, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBF, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6,
    0xC7, 0xC8, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF, 0xD0, 0xE1, 0xE3, 0xE8, 0xE9, 0xEA, 0xEB, 0xF1, 0xF5, 0xF8, 0xF9, 0xFA, 0xFB]
assert len(at) == 149
std = [0] * 256
for n, c in zip(STANDARD, at):
    std[c] = agl[n]
win = [0] * 256
mac = [0] * 256
for c in range(32, 256):
    for table, name in ((win, "cp1252"), (mac, "mac_roman")):
        try:
            table[c] = ord(bytes([c]).decode(name))
        except UnicodeDecodeError:
            table[c] = 0x2022
win[0x7F] = 0x2022
mac[0x7F] = 0
mac[0xDB] = 0xA4
sym = [0] * 256
found = re.findall(r"/([A-Za-z0-9.]+)", read("gs_sym_e.ps").split("StandardEncoding", 1)[-1])
SYMBOL_LOW = """space exclam universal numbersign existential percent ampersand suchthat parenleft parenright asteriskmath plus comma minus period
slash zero one two three four five six seven eight nine colon semicolon less equal greater question congruent Alpha Beta Chi Delta Epsilon Phi
Gamma Eta Iota theta1 Kappa Lambda Mu Nu Omicron Pi Theta Rho Sigma Tau Upsilon sigma1 Omega Xi Psi Zeta bracketleft therefore bracketright
perpendicular underscore radicalex alpha beta chi delta epsilon phi gamma eta iota phi1 kappa lambda mu nu omicron pi theta rho sigma tau upsilon
omega1 omega xi psi zeta braceleft bar braceright similar""".split()
SYMBOL_HIGH = """Euro Upsilon1 minute lessequal fraction infinity florin club diamond heart spade arrowboth arrowleft arrowup arrowright arrowdown
degree plusminus second greaterequal multiply proportional partialdiff bullet divide notequal equivalence approxequal ellipsis arrowvertex
arrowhorizex carriagereturn aleph Ifraktur Rfraktur weierstrass circlemultiply circleplus emptyset intersection union propersuperset
reflexsuperset notsubset propersubset reflexsubset element notelement angle gradient registerserif copyrightserif trademarkserif product
radical dotmath logicalnot logicaland logicalor arrowdblboth arrowdblleft arrowdblup arrowdblright arrowdbldown lozenge angleleft registersans
copyrightsans trademarksans summation parenlefttp parenleftex parenleftbt bracketlefttp bracketleftex bracketleftbt bracelefttp braceleftmid
braceleftbt braceex""".split()
agl.setdefault("angleleft", 0x2329)
for i, n in enumerate(SYMBOL_LOW):
    sym[32 + i] = agl[n]
for i, n in enumerate(SYMBOL_HIGH):
    sym[160 + i] = agl[n]
for i, n in enumerate("angleright integral integraltp integralex integralbt parenrighttp parenrightex parenrightbt bracketrighttp bracketrightex bracketrightbt bracerighttp bracerightmid bracerightbt".split()):
    sym[0xF1 + i] = agl[n]
sans = {"registersans": 0xAE, "registerserif": 0xAE, "copyrightsans": 0xA9, "copyrightserif": 0xA9, "trademarksans": 0x2122, "trademarkserif": 0x2122}
agl.update(sans)
sym[0xD2], sym[0xD3], sym[0xD4], sym[0xE2], sym[0xE3], sym[0xE4] = 0xAE, 0xA9, 0x2122, 0xAE, 0xA9, 0x2122
for lo in (std, win, mac, sym):
    assert len(lo) == 256

skip = re.compile(r"arabic|hebrew|hiragana|katakana|bopomofo|korean|gurmukhi|deva$|deva|bengali|gujarati|thai|armenian|monospace|parenthesized|square$|circle$|ideograph|halfwidth|fullwidth|"
                  r"small$|vertical|control|SF\d|afii57|afii60|afii61[0-57]|afii6[2-9]|H\d{4,}|H1|H2|above|below|period$|breve(acute|grave|hook|tilde|cyr)|circumflex(acute|grave|hook|tilde)|kra|horn|"
                  r"tilde(acute|dieresis)|retroflex|palatal|hook$|stroke$|combining|cmb$|ltone|modifier|superior$|inferior$|sheva|dagesh|holam|patah|qamats|tsere|hiriq|segol|geresh|yod|vav|macron(acute|grave)|"
                  r"cyrillic$|ellipsis.+|dot(accent)?(macron|below)|inverted|double(grave)|curl|tail|turned|reversed|clickl|glottal|zero(sup|thai)|roman$|pound$|units|tone")
keep = set("onesuperior twosuperior threesuperior foursuperior commaaccent periodcentered exclamsmall ff ffi ffl fi fl dotlessj question period".split())
more = sorted(n for n in agl if n not in STANDARD and (n in keep or not skip.search(n)) and len(n) > 1 and not 0xF600 <= agl[n] <= 0xF8FF)
for n, u in {"nbspace": 0xA0, "Delta": 0x394, "Omega": 0x3A9, "ff": 0xFB00, "ffi": 0xFB03, "ffl": 0xFB04, "dotlessj": 0x237, "visiblespace": 0x2423, "angbracketleft": 0x27E8, "angbracketright": 0x27E9}.items():
    agl[n] = u
    if n not in more:
        more.append(n)
more.sort()

out = ["// Made by scripts/generate/make_pdf_tables.py. Do not edit."]
text = "".join(n + "\\0" for n in STANDARD + more)
out.append(f"static const int CFF_NAMES = {len(STANDARD)}, NAMES = {len(STANDARD) + len(more)};")
out.append("// The first are the standard strings 1 to 228 of CFF.")
out.append("static const char NAME_TEXT[] =")
line = ""
for n in STANDARD + more:
    piece = n + '\\0" "' if False else n + "\\0"
    if len(line) + len(piece) > 150:
        out.append(f'    "{line}"')
        line = ""
    line += piece
out.append(f'    "{line}";')


def table(kind, name, v, per=24):
    out.append(f"static const {kind} {name}[{len(v)}] = {{")
    for i in range(0, len(v), per):
        out.append("    " + ", ".join(str(x) for x in v[i:i + per]) + ",")
    out.append("};")


table("uint16_t", "NAME_LETTER", [agl[n] for n in STANDARD + more])
for n, t in (("STANDARD_CODE", std), ("WIN_CODE", win), ("MAC_CODE", mac), ("SYMBOL_CODE", sym)):
    table("uint16_t", n, t)


def widths(path):
    d = open(path, "rb").read()
    n = struct.unpack(">H", d[4:6])[0]
    tab = {d[12 + 16 * i:16 + 16 * i].decode(): struct.unpack(">II", d[20 + 16 * i:28 + 16 * i]) for i in range(n)}
    metrics = struct.unpack(">H", d[tab["hhea"][0] + 34:tab["hhea"][0] + 36])[0]
    upem = struct.unpack(">H", d[tab["head"][0] + 18:tab["head"][0] + 20])[0]
    c = tab["cmap"][0]
    res = {}
    for i in range(struct.unpack(">H", d[c + 2:c + 4])[0]):
        pid, eid, off = struct.unpack(">HHI", d[c + 4 + 8 * i:c + 12 + 8 * i])
        s = c + off
        if struct.unpack(">H", d[s:s + 2])[0] != 4 or pid != 3:
            continue
        k = struct.unpack(">H", d[s + 6:s + 8])[0] // 2
        word = lambda p: struct.unpack(">H", d[p:p + 2])[0]
        for j in range(k):
            end, start, delta, ro = word(s + 14 + 2 * j), word(s + 16 + 2 * k + 2 * j), word(s + 16 + 4 * k + 2 * j), word(s + 16 + 6 * k + 2 * j)
            for ch in range(start, min(end, 0x7E) + 1):
                g = (ch + delta) & 0xFFFF if not ro else word(s + 16 + 6 * k + 2 * j + ro + 2 * (ch - start))
                if ro and g:
                    g = (g + delta) & 0xFFFF
                h = tab["hmtx"][0] + 4 * min(g, metrics - 1)
                res[ch] = word(h) * 1000 // upem
    return [res[c] for c in range(0x20, 0x7F)]


out.append("// How wide the letters 32 to 126 are, in thousandths: Helvetica, bold; Times, bold, italic, bold italic.")
out.append("static const uint16_t STANDARD_WIDTH[6][95] = {")
for f in ("NimbusSans-Regular", "NimbusSans-Bold", "NimbusRoman-Regular", "NimbusRoman-Bold", "NimbusRoman-Italic", "NimbusRoman-BoldItalic"):
    out.append("    {" + ", ".join(str(w) for w in widths(f"{fonts}/{f}.otf")) + "},")
out.append("};")
print("\n".join(out))
