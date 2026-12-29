#ifndef SHAPES_HPP
#define SHAPES_HPP

#include <page.hpp>
#include <heap.hpp>
#include <string.hpp>
#include <text.hpp>

// Curves and lines to coverage, for drawings (svg.cpp) and PDF pages (pdf.cpp). Uses
// floating point: only files in DRAWS of the Makefile may include it.

typedef float F;
struct Pt { F x, y; };
struct Mat { F a, b, c, d, e, f; };                         // x' = a x + c y + e, y' = b x + d y + f
static const Mat SAME = {1, 0, 0, 1, 0, 0};
inline Mat times(const Mat& m, const Mat& n) { // n first, then m
    return {m.a * n.a + m.c * n.b, m.b * n.a + m.d * n.b, m.a * n.c + m.c * n.d, m.b * n.c + m.d * n.d, m.a * n.e + m.c * n.f + m.e, m.b * n.e + m.d * n.f + m.f};
}
inline Pt on(const Mat& m, Pt p) { return {m.a * p.x + m.c * p.y + m.e, m.b * p.x + m.d * p.y + m.f}; }
inline F absOf(F v) { return v < 0 ? -v : v; }
inline F root(F v) { return v <= 0 ? 0 : __builtin_sqrtf(v); }
inline F sine(F v) { long double r; asm volatile("fsin" : "=t"(r) : "0"(static_cast<long double>(v))); return static_cast<F>(r); }
inline F cosine(F v) { long double r; asm volatile("fcos" : "=t"(r) : "0"(static_cast<long double>(v))); return static_cast<F>(r); }
inline F angle(F y, F x) { long double r; asm volatile("fpatan" : "=t"(r) : "0"(static_cast<long double>(x)), "u"(static_cast<long double>(y)) : "st(1)"); return static_cast<F>(r); }
static const F PI = 3.14159265f;
inline F scaleOf(const Mat& m) { return root(absOf(m.a * m.d - m.b * m.c)); }
inline bool turned(const Mat& m, Mat* out) {
    F det = m.a * m.d - m.b * m.c;
    if (absOf(det) < 1e-12f) return false;
    *out = {m.d / det, -m.b / det, -m.c / det, m.a / det, (m.c * m.f - m.d * m.e) / det, (m.b * m.e - m.a * m.f) / det};
    return true;
}
inline int whole(F v) { return v > 1e8f ? 100000000 : v < -1e8f ? -100000000 : static_cast<int>(v < 0 ? v - 0.9999f : v); } // down
inline bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

inline bool number(const char*& t, F* out) {
    while (blank(*t) || *t == ',') t++;
    const char* p = t;
    bool minus = *p == '-', any = false;
    if (*p == '-' || *p == '+') p++;
    double v = 0, unit = 1;
    for (; *p >= '0' && *p <= '9'; p++, any = true) v = v * 10 + (*p - '0');
    if (*p == '.') for (p++; *p >= '0' && *p <= '9'; p++, any = true) { unit /= 10; v += (*p - '0') * unit; }
    if (!any) return false;
    if ((*p == 'e' || *p == 'E') && ((p[1] >= '0' && p[1] <= '9') || ((p[1] == '-' || p[1] == '+') && p[2] >= '0' && p[2] <= '9'))) {
        bool down = p[1] == '-';
        p += p[1] == '-' || p[1] == '+' ? 2 : 1;
        int e = 0;
        for (; *p >= '0' && *p <= '9'; p++) if (e < 40) e = e * 10 + (*p - '0');
        for (; e > 0; e--) v = down ? v / 10 : v * 10;
    }
    if (v > 1e9) v = 1e9;
    *out = static_cast<F>(minus ? -v : v);
    t = p;
    return true;
}

// ---------------------------------------------------------------------------
// Shapes: as polygons, fine enough for the size they are drawn in
// ---------------------------------------------------------------------------
struct Shape {
    List<Pt> pts;
    struct Part { int from, to; bool closed; };
    List<Part> parts;
    F fine = 0.1f;              // how far a side may be away from the curve
    bool open = false;
    Pt pen = {0, 0}, start = {0, 0};
    void put(Pt p) {
        if (!open) { if (Part* q = parts.add()) { q->from = q->to = pts.n; open = true; } else return; put2(start); }
        put2(p);
        pen = p;
    }
    void put2(Pt p) { if (pts.n > 600000) return; if (Pt* q = pts.add()) { *q = p; parts.at[parts.n - 1].to = pts.n; } }
    void move(Pt p) { open = false; pen = start = p; }
    void close() { if (open) parts.at[parts.n - 1].closed = true; open = false; pen = start; }
    void curve(Pt a, Pt b, Pt c) {
        Pt p = pen;
        F ux = p.x - 2 * a.x + b.x, uy = p.y - 2 * a.y + b.y, vx = a.x - 2 * b.x + c.x, vy = a.y - 2 * b.y + c.y;
        F bend = root((ux * ux + uy * uy > vx * vx + vy * vy ? ux * ux + uy * uy : vx * vx + vy * vy));
        int n = whole(root(bend * 0.75f / fine)) + 1;
        if (n > 100) n = 100;
        for (int i = 1; i <= n; i++) {
            F t = static_cast<F>(i) / static_cast<F>(n), s = 1 - t, k0 = s * s * s, k1 = 3 * s * s * t, k2 = 3 * s * t * t, k3 = t * t * t;
            put({k0 * p.x + k1 * a.x + k2 * b.x + k3 * c.x, k0 * p.y + k1 * a.y + k2 * b.y + k3 * c.y});
        }
        pen = c;
    }
    void quad(Pt a, Pt c) { Pt p = pen; curve({p.x + (a.x - p.x) * 2 / 3, p.y + (a.y - p.y) * 2 / 3}, {c.x + (a.x - c.x) * 2 / 3, c.y + (a.y - c.y) * 2 / 3}, c); }
    void arc(F rx, F ry, F turn, bool large, bool sweep, Pt to) {
        Pt p = pen;
        rx = absOf(rx); ry = absOf(ry);
        if (rx < 1e-6f || ry < 1e-6f || (p.x == to.x && p.y == to.y)) { put(to); return; }
        F phi = turn * PI / 180, s = sine(phi), c = cosine(phi), dx = (p.x - to.x) / 2, dy = (p.y - to.y) / 2;
        F x = c * dx + s * dy, y = -s * dx + c * dy, more = x * x / (rx * rx) + y * y / (ry * ry);
        if (more > 1) { rx *= root(more); ry *= root(more); }
        F q = (rx * rx * ry * ry - rx * rx * y * y - ry * ry * x * x) / (rx * rx * y * y + ry * ry * x * x);
        q = root(q) * (large == sweep ? -1.0f : 1.0f);
        F cx = q * rx * y / ry, cy = -q * ry * x / rx, mx = c * cx - s * cy + (p.x + to.x) / 2, my = s * cx + c * cy + (p.y + to.y) / 2;
        F a0 = angle((y - cy) / ry, (x - cx) / rx), a1 = angle((-y - cy) / ry, (-x - cx) / rx), d = a1 - a0;
        if (sweep && d < 0) d += 2 * PI;
        if (!sweep && d > 0) d -= 2 * PI;
        F r = rx > ry ? rx : ry;
        int n = whole(absOf(d) * root(r / fine) / 2.8f) + 2;
        if (n > 200) n = 200;
        for (int i = 1; i < n; i++) {
            F t = a0 + d * static_cast<F>(i) / static_cast<F>(n), ex = rx * cosine(t), ey = ry * sine(t);
            put({c * ex - s * ey + mx, s * ex + c * ey + my});
        }
        put(to);
    }
    void ellipse(F cx, F cy, F rx, F ry) { if (rx <= 0 || ry <= 0) return; move({cx + rx, cy}); arc(rx, ry, 0, false, true, {cx - rx, cy}); arc(rx, ry, 0, false, true, {cx + rx, cy}); close(); }
    void box(F x, F y, F w, F h, F rx, F ry) {
        if (w <= 0 || h <= 0) return;
        if (rx > w / 2) rx = w / 2;
        if (ry > h / 2) ry = h / 2;
        move({x + rx, y}); put({x + w - rx, y});
        if (rx > 0) arc(rx, ry, 0, false, true, {x + w, y + ry});
        put({x + w, y + h - ry});
        if (rx > 0) arc(rx, ry, 0, false, true, {x + w - rx, y + h});
        put({x + rx, y + h});
        if (rx > 0) arc(rx, ry, 0, false, true, {x, y + h - ry});
        put({x, y + ry});
        if (rx > 0) arc(rx, ry, 0, false, true, {x + rx, y});
        close();
    }
    void path(const char* t) {
        char op = 0;
        Pt hint = {0, 0}; // the last control point, for smooth curves
        char last = 0;
        while (*t) {
            while (blank(*t) || *t == ',') t++;
            char c = *t;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) { op = c; t++; } else if (!c || !op) return;
            char k = lowerChar(op);
            bool rel = op == k;
            F v[7];
            int want = k == 'm' || k == 'l' || k == 't' ? 2 : k == 'h' || k == 'v' ? 1 : k == 'c' ? 6 : k == 's' || k == 'q' ? 4 : k == 'a' ? 7 : 0;
            if (k == 'z') { close(); last = k; op = 0; continue; }
            if (!want) return;
            for (int i = 0; i < want; i++) {
                if (k == 'a' && (i == 3 || i == 4)) { while (blank(*t) || *t == ',') t++; if (*t != '0' && *t != '1') return; v[i] = *t++ == '1' ? 1 : 0; continue; } // flags may stick together
                if (!number(t, &v[i])) return;
            }
            F ox = rel ? pen.x : 0, oy = rel ? pen.y : 0;
            Pt back = {2 * pen.x - hint.x, 2 * pen.y - hint.y};
            switch (k) {
                case 'm': move({ox + v[0], oy + v[1]}); op = rel ? 'l' : 'L'; break;
                case 'l': put({ox + v[0], oy + v[1]}); break;
                case 'h': put({ox + v[0], pen.y}); break;
                case 'v': put({pen.x, oy + v[0]}); break;
                case 'c': hint = {ox + v[2], oy + v[3]}; curve({ox + v[0], oy + v[1]}, hint, {ox + v[4], oy + v[5]}); break;
                case 's': { Pt a = last == 'c' || last == 's' ? back : pen; hint = {ox + v[0], oy + v[1]}; curve(a, hint, {ox + v[2], oy + v[3]}); break; }
                case 'q': hint = {ox + v[0], oy + v[1]}; quad(hint, {ox + v[2], oy + v[3]}); break;
                case 't': { Pt a = last == 'q' || last == 't' ? back : pen; hint = a; quad(a, {ox + v[0], oy + v[1]}); break; }
                default: arc(v[0], v[1], v[2], v[3] != 0, v[4] != 0, {ox + v[5], oy + v[6]});
            }
            last = k;
        }
    }
    void release() { pts.release(); parts.release(); }
};

// ---------------------------------------------------------------------------
// Polygons to coverage
// ---------------------------------------------------------------------------
struct Edge { F x0, y0, x1, y1; int8_t way; };
struct Cross { F x; int8_t way; };
struct Filler {
    int w, h;
    List<Edge> edges;
    void side(Pt a, Pt b) {
        if (a.y == b.y || edges.n > 900000) return;
        if (Edge* e = edges.add()) { if (a.y < b.y) *e = {a.x, a.y, b.x, b.y, 1}; else *e = {b.x, b.y, a.x, a.y, -1}; }
    }
    void polygon(const Pt* p, int n, const Mat& m) {
        if (n < 2) return;
        Pt first = on(m, p[0]), a = first;
        for (int i = 1; i < n; i++) { Pt b = on(m, p[i]); side(a, b); a = b; }
        side(a, first);
    }
    void piece(const Pt* p, int n, const Mat& m) { // always the same way round, so that overlapping ones add up
        F area = 0;
        for (int i = 0; i < n; i++) { Pt a = on(m, p[i]), b = on(m, p[(i + 1) % n]); area += a.x * b.y - b.x * a.y; }
        if (area >= 0) { polygon(p, n, m); return; }
        Pt back[24];
        for (int i = 0; i < n; i++) back[i] = p[n - 1 - i];
        polygon(back, n, m);
    }
    // To cover: w * h bytes. Where: the lines and columns that were touched.
    bool fill(uint8_t* cover, bool odd, Clip* where) {
        *where = {w, h, 0, 0};
        if (!edges.n) return true;
        F top = 1e9f, low = -1e9f;
        for (int i = 0; i < edges.n; i++) { if (edges.at[i].y0 < top) top = edges.at[i].y0; if (edges.at[i].y1 > low) low = edges.at[i].y1; }
        int y0 = whole(top) < 0 ? 0 : whole(top), y1 = whole(low) + 1 > h ? h : whole(low) + 1;
        if (y0 >= y1) return true;
        const int SUB = y1 - y0 > 700 ? 4 : y1 - y0 > 64 ? 8 : 16;
        int rows = (y1 - y0) * SUB;
        uint32_t* at = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(rows + 2) * 4));
        F* sums = static_cast<F*>(kmallocAny(static_cast<size_t>(w + 3) * sizeof(F)));
        Cross* cross = nullptr;
        bool ok = at && sums;
        if (ok) memset(at, 0, static_cast<size_t>(rows + 2) * 4);
        const F base = static_cast<F>(y0), sub = static_cast<F>(SUB);
        for (int turn = 0; ok && turn < 2; turn++) { // count, then place
            for (int i = 0; i < edges.n; i++) {
                const Edge& e = edges.at[i];
                int from = whole((e.y0 - base) * sub + 0.5f), to = whole((e.y1 - base) * sub + 0.5f); // lines are looked at in their middle
                if (from < 0) from = 0;
                if (to > rows) to = rows;
                if (from >= to) continue;
                F step = (e.x1 - e.x0) / (e.y1 - e.y0), x = e.x0 + ((static_cast<F>(from) + 0.5f) / sub + base - e.y0) * step;
                step /= sub;
                for (int r = from; r < to; r++, x += step) if (turn) cross[at[r]++] = {x, e.way}; else at[r + 1]++;
            }
            if (!turn) {
                for (int r = 0; r <= rows; r++) at[r + 1] += at[r];
                if (at[rows] > 20000000) { ok = false; break; }
                cross = static_cast<Cross*>(kmallocAny((static_cast<size_t>(at[rows]) + 1) * sizeof(Cross)));
                if (!cross) ok = false;
            }
        }
        if (ok) for (int y = y0; y < y1; y++) {
            for (int i = 0; i < w + 3; i++) sums[i] = 0;
            int left = w, right = -1;
            for (int s = 0; s < SUB; s++) {
                int r = (y - y0) * SUB + s;
                uint32_t from = r ? at[r - 1] : 0, to = at[r];
                for (uint32_t i = from + 1; i < to; i++) { Cross c = cross[i]; uint32_t j = i; for (; j > from && cross[j - 1].x > c.x; j--) cross[j] = cross[j - 1]; cross[j] = c; }
                int wind = 0;
                for (uint32_t i = from; i + 1 < to; i++) {
                    wind += cross[i].way;
                    if (odd ? !((i - from + 1) & 1) : !wind) continue;
                    F a = cross[i].x, b = cross[i + 1].x;
                    if (a < 0) a = 0;
                    if (b > static_cast<F>(w)) b = static_cast<F>(w);
                    if (b <= a) continue;
                    int ia = static_cast<int>(a), ib = static_cast<int>(b);
                    F fa = a - static_cast<F>(ia), fb = b - static_cast<F>(ib);
                    sums[ia] += 1 - fa; sums[ia + 1] += fa;
                    sums[ib] -= 1 - fb; sums[ib + 1] -= fb;
                    if (ia < left) left = ia;
                    if (ib > right) right = ib;
                }
            }
            if (right < 0) continue;
            if (right > w - 1) right = w - 1;
            F sum = 0;
            uint8_t* row = cover + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = left; x <= right; x++) { sum += sums[x]; int v = static_cast<int>(sum * 255 / sub + 0.5f); row[x] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
            if (left < where->x0) where->x0 = left;
            if (right + 1 > where->x1) where->x1 = right + 1;
            if (y < where->y0) where->y0 = y;
            where->y1 = y + 1;
        }
        kfree(cross); kfree(sums); kfree(at);
        return ok;
    }
};

struct Line { F width; uint8_t cap, join; F miter; F dash[16]; int dashes; F dashAt; };
inline void stroked(Filler& f, const Shape& s, const Line& l, const Mat& m) {
    const F r = l.width / 2;
    int round = whole(root(r / s.fine) * 2.2f) + 4;
    if (round > 24) round = 24;
    auto disc = [&](Pt c) { Pt q[24]; for (int i = 0; i < round; i++) { F t = 2 * PI * static_cast<F>(i) / static_cast<F>(round); q[i] = {c.x + r * cosine(t), c.y + r * sine(t)}; } f.piece(q, round, m); };
    auto bar = [&](Pt a, Pt b, F before, F after) { // a side with its thickness, longer by so much at the ends
        F dx = b.x - a.x, dy = b.y - a.y, n = root(dx * dx + dy * dy);
        if (n < 1e-9f) return;
        dx *= r / n; dy *= r / n;
        a = {a.x - dx * before, a.y - dy * before}; b = {b.x + dx * after, b.y + dy * after};
        Pt q[4] = {{a.x - dy, a.y + dx}, {b.x - dy, b.y + dx}, {b.x + dy, b.y - dx}, {a.x + dy, a.y - dx}};
        f.piece(q, 4, m);
    };
    auto joint = [&](Pt a, Pt b, Pt c) {
        F ux = b.x - a.x, uy = b.y - a.y, vx = c.x - b.x, vy = c.y - b.y, nu = root(ux * ux + uy * uy), nv = root(vx * vx + vy * vy);
        if (nu < 1e-9f || nv < 1e-9f) return;
        ux /= nu; uy /= nu; vx /= nv; vy /= nv;
        F side = ux * vy - uy * vx, along = ux * vx + uy * vy;
        if (absOf(side) < 0.001f && along > 0) return;
        if (l.join == 1) { disc(b); return; }
        F k = side > 0 ? -r : r; // the outer side
        Pt p = {b.x - uy * k, b.y + ux * k}, q = {b.x - vy * k, b.y + vx * k};
        F half = (1 + along) / 2; // the square of the cosine of half the turn
        if (l.join == 0 && half > 1e-6f && 1 / half <= l.miter * l.miter) {
            F mx = (p.x + q.x) / 2 - b.x, my = (p.y + q.y) / 2 - b.y;
            Pt t[4] = {b, p, {b.x + mx / half, b.y + my / half}, q};
            f.piece(t, 4, m);
        } else { Pt t[3] = {b, p, q}; f.piece(t, 3, m); }
    };
    auto run = [&](const Pt* p, int n, bool closed) {
        while (closed && n > 1 && absOf(p[0].x - p[n - 1].x) + absOf(p[0].y - p[n - 1].y) < 1e-6f) n--;
        if (n == 1 || (n == 2 && absOf(p[0].x - p[1].x) + absOf(p[0].y - p[1].y) < 1e-9f)) {
            if (l.cap == 1) disc(p[0]);
            else if (l.cap == 2) { Pt q[4] = {{p[0].x - r, p[0].y - r}, {p[0].x + r, p[0].y - r}, {p[0].x + r, p[0].y + r}, {p[0].x - r, p[0].y + r}}; f.piece(q, 4, m); }
            return;
        }
        int sides = closed ? n : n - 1;
        for (int i = 0; i < sides; i++) {
            bar(p[i], p[(i + 1) % n], !closed && i == 0 && l.cap == 2 ? 1.0f : 0.0f, !closed && i == sides - 1 && l.cap == 2 ? 1.0f : 0.0f);
            if (closed || i + 1 < sides) joint(p[i], p[(i + 1) % n], p[(i + 2) % n]);
        }
        if (!closed && l.cap == 1) { disc(p[0]); disc(p[n - 1]); }
    };
    F all = 0;
    for (int i = 0; i < l.dashes; i++) all += l.dash[i];
    List<Pt> piece;
    for (int i = 0; i < s.parts.n; i++) {
        const Shape::Part& part = s.parts.at[i];
        const Pt* p = s.pts.at + part.from;
        int n = part.to - part.from;
        if (n < 1) continue;
        if (all <= s.fine) { run(p, n, part.closed); continue; }
        F at = l.dashAt;
        for (int k = 0; at < 0 && k < 10000; k++) at += all;
        int k = 0, made = 0;
        for (int guard = 0; at >= l.dash[k] && guard < 100000; guard++) { at -= l.dash[k]; k = (k + 1) % l.dashes; }
        F left = l.dash[k] - at;
        piece.n = 0;
        if (!(k & 1)) if (Pt* q = piece.add()) *q = p[0];
        for (int j = 0; j < (part.closed ? n : n - 1) && made < 20000; j++) {
            Pt a = p[j], b = p[(j + 1) % n];
            F dx = b.x - a.x, dy = b.y - a.y, len = root(dx * dx + dy * dy), done = 0;
            while (len - done > left && made < 20000) {
                done += left;
                Pt c = {a.x + dx * done / len, a.y + dy * done / len};
                if (!(k & 1)) { if (Pt* q = piece.add()) *q = c; run(piece.at, piece.n, false); made++; piece.n = 0; }
                k = (k + 1) % l.dashes;
                left = l.dash[k];
                if (left < s.fine / 8) left = s.fine / 8;
                piece.n = 0;
                if (!(k & 1)) if (Pt* q = piece.add()) *q = c;
            }
            left -= len - done;
            if (!(k & 1)) if (Pt* q = piece.add()) *q = b;
        }
        if (!(k & 1) && piece.n > 1) run(piece.at, piece.n, false);
    }
    piece.release();
}

inline uint32_t div255(uint32_t v) { v += 128; return (v + (v >> 8)) >> 8; }

#endif
