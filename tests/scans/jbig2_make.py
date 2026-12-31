"""Makes JBIG2 pages to test the reader with: jbig2_make.py DIR. Writes NAME.jb2 (a whole file, for
other programs), NAME.shared and NAME.page (as they lie in a PDF document) and NAME.pbm (what has
to come out). The encoder follows ITU-T T.88 and is only as clever as a test needs."""
import os, random, struct, sys

QE = [tuple(map(int, k.split())) for k in """22017 1 1 1;13313 2 6 0;6145 3 9 0;2753 4 12 0;1313 5 29 0;545 38 33 0;22017 7 6 1;21505 8 14 0;18433 9 14 0;14337 10 14 0;12289 11 17 0;9217 12 18 0;7169 13 20 0;5633 29 21 0;22017 15 14 1;21505 16 14 0;20737 17 15 0;18433 18 16 0;14337 19 17 0;13313 20 18 0;12289 21 19 0;10241 22 19 0;9217 23 20 0;8705 24 21 0;7169 25 22 0;6145 26 23 0;5633 27 24 0;5121 28 25 0;4609 29 26 0;4353 30 27 0;2753 31 28 0;2497 32 29 0;2209 33 30 0;1313 34 31 0;1089 35 32 0;673 36 33 0;545 37 34 0;321 38 35 0;273 39 36 0;133 40 37 0;73 41 38 0;37 42 39 0;21 43 40 0;9 44 41 0;5 45 42 0;1 45 43 0;22017 46 46 0""".split(";")]


class Encoder:
    def __init__(self):
        self.a, self.c, self.ct, self.out, self.states = 0x8000, 0, 12, bytearray([0]), {}

    def byte(self):
        if self.out[-1] == 0xFF:
            self.out.append(self.c >> 20 & 0xFF); self.c &= 0xFFFFF; self.ct = 7
        elif self.c < 0x8000000:
            self.out.append(self.c >> 19 & 0xFF); self.c &= 0x7FFFF; self.ct = 8
        else:
            self.out[-1] += 1
            if self.out[-1] == 0xFF:
                self.c &= 0x7FFFFFF; self.out.append(self.c >> 20 & 0xFF); self.c &= 0xFFFFF; self.ct = 7
            else:
                self.out.append(self.c >> 19 & 0xFF); self.c &= 0x7FFFF; self.ct = 8

    def renorm(self):
        while True:
            self.a = self.a << 1 & 0xFFFF; self.c <<= 1; self.ct -= 1
            if not self.ct:
                self.byte()
            if self.a & 0x8000:
                return

    def bit(self, context, d):
        i, mps = self.states.get(context, (0, 0))
        q, more, less, turn = QE[i]
        self.a -= q
        if d == mps:
            if self.a & 0x8000:
                self.c += q
                return
            if self.a < q: self.a = q
            else: self.c += q
            self.states[context] = (more, mps)
        else:
            if self.a < q: self.c += q
            else: self.a = q
            self.states[context] = (less, mps ^ turn)
        self.renorm()

    def end(self):
        t = self.c + self.a
        self.c |= 0xFFFF
        if self.c >= t: self.c -= 0x8000
        self.c <<= self.ct; self.byte(); self.c <<= self.ct; self.byte()
        if self.out[-1] != 0xFF: self.out.append(0xFF)
        self.out.append(0xAC)
        return bytes(self.out[1:])

    def number(self, kind, v):  # None: out of band
        before = 1

        def put(b):
            nonlocal before
            self.bit((kind, before), b)
            before = before << 1 | b if before < 256 else (before << 1 | b) & 511 | 256
        minus, size = (1, 0) if v is None else (int(v < 0), abs(v))
        put(minus)
        steps = [(2, 0), (4, 4), (6, 20), (8, 84), (12, 340), (32, 4436)]
        k = max(i for i, s in enumerate(steps) if size >= s[1])
        for _ in range(k): put(1)
        if k < 5: put(0)
        for i in reversed(range(steps[k][0])): put(size - steps[k][1] >> i & 1)

    def symbol(self, bits, v):
        before = 1
        for i in reversed(range(bits)):
            b = v >> i & 1
            self.bit(("id", before), b); before = before << 1 | b


def dot(p, x, y):
    return p[y][x] if 0 <= y < len(p) and 0 <= x < len(p[0]) else 0


USUAL = {0: [(3, -1), (-3, -1), (2, -2), (-2, -2)], 1: [(3, -1)], 2: [(2, -1)], 3: [(2, -1)]}
AROUND = {0: "-1,0 -2,0 -3,0 -4,0 A0 2,-1 1,-1 0,-1 -1,-1 -2,-1 A1 A2 1,-2 0,-2 -1,-2 A3", 1: "-1,0 -2,0 -3,0 A0 2,-1 1,-1 0,-1 -1,-1 -2,-1 2,-2 1,-2 0,-2 -1,-2",
          2: "-1,0 -2,0 A0 1,-1 0,-1 -1,-1 -2,-1 1,-2 0,-2 -1,-2", 3: "-1,0 -2,0 -3,0 -4,0 A0 1,-1 0,-1 -1,-1 -2,-1 -3,-1"}


def generic(e, p, how, repeat, at):
    near = [at[int(k[1])] if k[0] == "A" else tuple(map(int, k.split(","))) for k in AROUND[how].split()]
    last = 0
    for y, row in enumerate(p):
        if repeat:
            same = int(row == (p[y - 1] if y else [0] * len(row)))
            e.bit(("g", {0: 0x9B25, 1: 0x795, 2: 0xE5, 3: 0x195}[how]), same ^ last); last = same
            if same: continue
        for x, v in enumerate(row):
            e.bit(("g", sum(dot(p, x + dx, y + dy) << i for i, (dx, dy) in enumerate(near))), v)


def refine(e, p, r, dx, dy, how, repeat=False):
    last = 0
    for y, row in enumerate(p):
        def ref(x, i, j): return dot(r, x - dx + i, y - dy + j)
        flat = [all(ref(x, i, j) == ref(x, 0, 0) for i in (-1, 0, 1) for j in (-1, 0, 1)) for x in range(len(row))]
        same = 0
        if repeat:
            same = int(all(not f or ref(x, 0, 0) == row[x] for x, f in enumerate(flat)))
            e.bit(("r", 0x80 if how else 0x100), same ^ last); last = same
        for x, v in enumerate(row):
            if same and flat[x]: continue
            n = [dot(p, x - 1, y), dot(p, x + 1, y - 1), dot(p, x, y - 1)]
            if how: n += [dot(p, x - 1, y - 1), ref(x, 1, 1), ref(x, 0, 1), ref(x, 1, 0), ref(x, 0, 0), ref(x, -1, 0), ref(x, 0, -1)]
            else: n += [dot(p, x - 1, y - 1), ref(x, 1, 1), ref(x, 0, 1), ref(x, -1, 1), ref(x, 1, 0), ref(x, 0, 0), ref(x, -1, 0), ref(x, 1, -1), ref(x, 0, -1), ref(x, -1, -1)]
            e.bit(("r", sum(b << i for i, b in enumerate(n))), v)


def part(number, kind, page, data, refs=()):
    return struct.pack(">IB", number, kind) + bytes([len(refs) << 5]) + bytes(refs) + bytes([page]) + struct.pack(">I", len(data)) + data


def spots(at): return b"".join(struct.pack("bb", *k) for k in at)
def region(w, h, x, y, how=0): return struct.pack(">IIiiB", w, h, x, y, how)
def blank(w, h): return [[0] * w for _ in range(h)]


def put(to, p, x, y, how=0):
    for j, row in enumerate(p):
        for i, v in enumerate(row):
            if 0 <= y + j < len(to) and 0 <= x + i < len(to[0]):
                o = to[y + j][x + i]
                to[y + j][x + i] = [o | v, o & v, o ^ v, 1 - (o ^ v), v][how]


def scene(w, h, rng):
    p = blank(w, h)
    for _ in range(12):
        cx, cy, r = rng.randrange(w), rng.randrange(h), rng.randrange(3, 30)
        for y in range(max(0, cy - r), min(h, cy + r)):
            for x in range(max(0, cx - r), min(w, cx + r)):
                if (x - cx) ** 2 + (y - cy) ** 2 < r * r: p[y][x] ^= 1
    for _ in range(w * h // 200): p[rng.randrange(h)][rng.randrange(w)] ^= 1
    return p


def letters(rng, n):
    out = []
    for _ in range(n):
        w, h = rng.randrange(3, 14), rng.randrange(5, 16)
        out.append([[int(rng.random() < .45 or x in (0, w - 1)) for x in range(w)] for _ in range(h)])
    return sorted(out, key=len)


def symbols(e, all_, how, at):
    high, k = 0, 0
    while k < len(all_):
        e.number("dh", len(all_[k]) - high); high = len(all_[k]); wide = 0
        while k < len(all_) and len(all_[k]) == high:
            e.number("dw", len(all_[k][0]) - wide); wide = len(all_[k][0])
            generic(e, all_[k], how, False, at); k += 1
        e.number("dw", None)


def place(e, page, chosen, all_, bits, strips, corner, turned, offset, fine, how, rng):
    """chosen: (strip, along, inside the strip, symbol), sorted"""
    e.number("dt", 0)
    strip = first = 0
    rows = sorted({c[0] for c in chosen})
    for s in rows:
        e.number("dt", s - strip); strip = s; along = None
        for _, x, t, n in [c for c in chosen if c[0] == s]:
            if along is None: e.number("fs", x - first); first = along = x
            else: e.number("ds", x - along - offset); along = x
            if strips > 1: e.number("it", t)
            e.symbol(bits, n)
            p, dx, dy = all_[n], 0, 0
            if fine is not None:
                if rng.random() < .5: e.number("ri", 0)
                else:
                    e.number("ri", 1)
                    dw, dh, dx, dy = rng.randrange(-1, 3), rng.randrange(-1, 3), rng.randrange(-1, 2), rng.randrange(-1, 2)
                    q = [[dot(p, i, j) ^ int(rng.random() < .05) for i in range(len(p[0]) + dw)] for j in range(len(p) + dh)]
                    for k, v in (("rdw", dw), ("rdh", dh), ("rdx", dx), ("rdy", dy)): e.number(k, v)
                    refine(e, q, p, (dw >> 1) + dx, (dh >> 1) + dy, fine); p = q
            w, h, at = len(p[0]), len(p), s * strips + t
            size = h if turned else w
            if (not corner & 1) if turned else corner >= 2: along += size - 1; after = 0
            else: after = size - 1
            px, py = (at, along) if turned else (along, at)
            put(page, p, px - w + 1 if corner >= 2 else px, py if corner & 1 else py - h + 1, how)
            along += after
        e.number("ds", None)


def write(folder, name, w, h, shared, parts, page, default=0):
    info = part(90, 48, 1, struct.pack(">IIIIBH", w, h, 0, 0, default << 2, 0))
    parts = info + parts
    open(f"{folder}/{name}.jb2", "wb").write(b"\x97JB2\r\n\x1a\n\x01" + struct.pack(">I", 1) + shared + parts + part(98, 49, 1, b"") + part(99, 51, 0, b""))
    open(f"{folder}/{name}.shared", "wb").write(shared)
    open(f"{folder}/{name}.page", "wb").write(parts)
    rows = b"".join(int("".join(map(str, r + [0] * (-w % 8))), 2).to_bytes((w + 7) // 8, "big") for r in page)
    open(f"{folder}/{name}.pbm", "wb").write(f"P4\n{w} {h}\n".encode() + rows)


def main(folder):
    os.makedirs(folder, exist_ok=True)
    rng = random.Random(5)
    for how in range(4):
        for repeat in (0, 1):
            for odd in (0, 1):
                w, h = 97 + how, 60
                p = scene(w, h, rng)
                if repeat: p[20:30] = [list(p[20]) for _ in range(10)]
                at = [(-5, -2), (4, -3), (-7, 0), (2, -5)][:len(USUAL[how])] if odd else USUAL[how]
                e = Encoder(); generic(e, p, how, repeat, at)
                page = blank(w + 20, h + 9); put(page, p, 11, 5)
                write(folder, f"dots{how}{repeat}{odd}", w + 20, h + 9, b"", part(1, 38, 1, region(w, h, 11, 5) + bytes([how << 1 | repeat << 3]) + spots(at) + e.end()), page)
    for k in range(16):
        corner, turned, fine, strips = k & 3, k >> 2 & 1, [None, 0, 1][k % 3], 1 << (k >> 1 & 3)
        how, offset = k & 3, [0, 3, -2][k % 3]
        all_ = letters(rng, 9 + k)
        e = Encoder(); symbols(e, all_, how, USUAL[how])
        e.number("ex", 0); e.number("ex", len(all_))
        shared = part(0, 0, 0, struct.pack(">H", how << 10) + spots(USUAL[how]) + struct.pack(">II", len(all_), len(all_)) + e.end())
        w, h = 160, 140
        body = blank(w, h)
        chosen = sorted((rng.randrange(1, 130) // strips, rng.randrange(5, 120), rng.randrange(strips), rng.randrange(len(all_))) for _ in range(30))
        e = Encoder()
        bits = 0
        while 1 << bits < len(all_): bits += 1
        combine = 2 if k == 5 else 0
        place(e, body, chosen, all_, bits, strips, corner, turned, offset, fine, combine, rng)
        flags = (fine is not None) << 1 | (k >> 1 & 3) << 2 | corner << 4 | turned << 6 | combine << 7 | (offset & 31) << 10 | (fine or 0) << 15
        data = region(w, h, 3, 2) + struct.pack(">H", flags) + (spots([(-1, -1), (-1, -1)]) if fine == 0 else b"") + struct.pack(">I", len(chosen)) + e.end()
        page = blank(170, 150); put(page, body, 3, 2)
        write(folder, f"text{k:02}", 170, 150, shared, part(2, 6, 1, data, [0]), page)
    for how in (0, 1):  # a picture, and what corrects it
        w, h = 90, 70
        first = scene(w, h, rng)
        second = [[v ^ int(rng.random() < .03) for v in r] for r in first]
        e = Encoder(); generic(e, first, 0, False, USUAL[0])
        parts = part(1, 36, 1, region(w, h, 0, 0) + b"\0" + spots(USUAL[0]) + e.end())
        e = Encoder(); refine(e, second, first, 0, 0, how, True)
        parts += part(2, 42, 1, region(w, h, 0, 0) + bytes([how | 2]) + (b"" if how else spots([(-1, -1), (-1, -1)])) + e.end(), [1])
        write(folder, f"fine{how}", w, h, b"", parts, second)
    size, n = 4, 17  # shades of grey
    shades = [[[int((x * 7 + y * 5 + x * y) % 16 < k) for x in range(size)] for y in range(size)] for k in range(n)]
    joined = [[v for s in shades for v in s[y]] for y in range(size)]
    for how in (0, 2):
        e = Encoder(); generic(e, joined, how, False, [(-size, 0), (-3, -1), (2, -2), (-2, -2)][:len(USUAL[how])])
        shared = part(0, 16, 1, bytes([how << 1, size, size]) + struct.pack(">I", n - 1) + e.end())
        gw, gh = 24, 18
        value = [[(x + y * 2) % n for x in range(gw)] for y in range(gh)]
        e = Encoder()
        for i in reversed(range(5)):
            generic(e, [[(v ^ v >> 1) >> i & 1 for v in r] for r in value], how, False, [(3 if how < 2 else 2, -1), (-3, -1), (2, -2), (-2, -2)][:len(USUAL[how])])
        page = blank(110, 80)
        rx, ry = size * 256, 60
        for y in range(gh):
            for x in range(gw): put(page, shades[value[y][x]], 512 + y * ry + x * rx >> 8, 300 + y * rx - x * ry >> 8)
        data = region(110, 80, 0, 0) + bytes([how << 1]) + struct.pack(">IIiiHH", gw, gh, 512, 300, rx, ry) + e.end()
        write(folder, f"grey{how}", 110, 80, shared, part(2, 22, 1, data, [0]), page)


main(sys.argv[1])
