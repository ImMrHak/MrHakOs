// Drawings: SVG, in a page or as a file of its own, to pixels.
#include <heap.hpp>
#include <page.hpp>
#include <shapes.hpp>
#include <interrupts.hpp>
#include <task.hpp>
#include <text.hpp>
#include <string.hpp>

// ---------------------------------------------------------------------------
// Reading attributes
// ---------------------------------------------------------------------------
static const char* attr(const Elem* n, const char* name) {
    for (const Attr* a = n->attrs; a; a = a->next) if (sameNoCase(a->name, name)) return a->value;
    return nullptr;
}
static bool isA(const Elem* n, const char* name) { return n->name && sameNoCase(n->name, name); }
static F lengthOf(const char* t, F whole, F other) {
    F v;
    if (!t || !number(t, &v)) return other;
    if (*t == '%') return v * whole / 100;
    if (t[0] == 'e' && t[1] == 'm') return v * 16;
    if (t[0] == 'p' && t[1] == 't') return v * 4 / 3;
    if (t[0] == 'm' && t[1] == 'm') return v * 3.7795f;
    if (t[0] == 'c' && t[1] == 'm') return v * 37.795f;
    if (t[0] == 'i' && t[1] == 'n') return v * 96;
    return v;
}
static Mat transformOf(const char* t) {
    Mat m = SAME;
    while (t && *t) {
        while (blank(*t) || *t == ',') t++;
        const char* name = t;
        while (*t && *t != '(') t++;
        if (!*t++) break;
        F v[6] = {};
        int n = 0;
        while (n < 6 && number(t, &v[n])) { n++; while (*t == 'd' || *t == 'e' || *t == 'g' || *t == 'p' || *t == 'x') t++; }
        while (*t && *t != ')') t++;
        if (*t) t++;
        if (startsWith(name, "matrix") && n == 6) m = times(m, {v[0], v[1], v[2], v[3], v[4], v[5]});
        else if (startsWith(name, "translate")) m = times(m, {1, 0, 0, 1, v[0], v[1]});
        else if (startsWith(name, "scale")) m = times(m, {v[0], 0, 0, n > 1 ? v[1] : v[0], 0, 0});
        else if (startsWith(name, "rotate")) {
            F r = v[0] * PI / 180, s = sine(r), c = cosine(r);
            m = times(m, times({c, s, -s, c, v[1], v[2]}, {1, 0, 0, 1, -v[1], -v[2]}));
        } else if (startsWith(name, "skewX")) { F r = v[0] * PI / 180; m = times(m, {1, 0, sine(r) / cosine(r), 1, 0, 0}); }
        else if (startsWith(name, "skewY")) { F r = v[0] * PI / 180; m = times(m, {1, sine(r) / cosine(r), 0, 1, 0, 0}); }
    }
    return m;
}

// ---------------------------------------------------------------------------
// Colours
// ---------------------------------------------------------------------------
struct Paint { // one colour, or a gradient
    uint32_t color;             // 0xAARRGGBB
    bool blend, radial;
    uint8_t spread;             // 0 pad, 1 reflect, 2 repeat
    Mat back;                   // from pixels to the gradient's own place
    F x1, y1, x2, y2, r, fx, fy;
    uint32_t steps[256];
};
static uint32_t between(uint32_t a, uint32_t b, F t) {
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) { F x = static_cast<F>(a >> s & 255), y = static_cast<F>(b >> s & 255); r |= static_cast<uint32_t>(static_cast<int>(x + (y - x) * t + 0.5f)) << s; }
    return r;
}
static uint32_t colorAt(const Paint& p, int x, int y) {
    if (!p.blend) return p.color;
    Pt q = on(p.back, {static_cast<F>(x) + 0.5f, static_cast<F>(y) + 0.5f});
    F t;
    if (!p.radial) { F dx = p.x2 - p.x1, dy = p.y2 - p.y1, n = dx * dx + dy * dy; t = n > 0 ? ((q.x - p.x1) * dx + (q.y - p.y1) * dy) / n : 1; }
    else if (p.r <= 0) t = 1;
    else {
        F dx = q.x - p.fx, dy = q.y - p.fy, cx = p.x1 - p.fx, cy = p.y1 - p.fy; // where the ray from the focus meets the circle
        F a = p.r * p.r - cx * cx - cy * cy, b = dx * cx + dy * cy, c = dx * dx + dy * dy;
        t = a > 1e-9f ? (root(b * b + a * c) - b) / a : root(c) / p.r;
    }
    if (t != t) t = 0;
    if (p.spread == 1) { t = absOf(t); int k = whole(t); t -= static_cast<F>(k); if (k & 1) t = 1 - t; }
    else if (p.spread == 2) t -= static_cast<F>(whole(t));
    int i = t <= 0 ? 0 : t >= 1 ? 255 : static_cast<int>(t * 255 + 0.5f);
    return p.steps[i < 0 ? 0 : i > 255 ? 255 : i];
}

// ---------------------------------------------------------------------------
// The elements
// ---------------------------------------------------------------------------
struct State {
    Mat m;
    F alpha;
    uint32_t color;             // currentColor
    Pen pen;
    int fontSize;
    uint8_t face;
    const uint8_t* clip;        // coverage, or null
};
struct Drawing {
    Page& p;
    Elem* top;                  // where addresses like #id are looked up
    int w, h;                   // of the picture
    uint32_t* px;               // colours times their alpha
    F viewW = 0, viewH = 0;
    int depth = 0;
    int64_t work = 0;
    int nodes = 0;

    bool tired() {
        if ((++nodes & 63) == 0 && interruptRequested()) work = 1ll << 60;
        return work > 400000000 || nodes > 200000 || depth > 24 || taskStackLeft() < 30000;
    }
    Elem* find(const char* t) { // url(#id), #id
        if (!t) return nullptr;
        const char* at = findText(t, "#");
        if (!at) return nullptr;
        char id[128];
        size_t n = 0;
        for (at++; *at && *at != ')' && *at != '"' && *at != '\'' && n + 1 < sizeof(id); at++) id[n++] = *at;
        id[n] = '\0';
        for (Elem* e = p.html; e && n; e = nextNode(e, p.html)) if (e->id && strcmp(e->id, id) == 0) return e;
        return nullptr;
    }
    static void merge(State& s, const Elem* n) {
        const Style* y = n->style;
        if (!y) return;
        const Pen* q = y->pen;
        if (!q) return;
        Pen& d = s.pen;
        if (q->has & PEN_COLOR) s.color = y->color;
        if (q->has & PEN_FILL) { d.fill = q->fill; d.fillHow = q->fillHow; d.fillUrl = q->fillUrl; }
        if (q->has & PEN_STROKE) { d.stroke = q->stroke; d.strokeHow = q->strokeHow; d.strokeUrl = q->strokeUrl; }
        if (q->has & PEN_WIDTH) { d.width = q->width; d.widthPart = q->widthPart; }
        if (q->has & PEN_FILLPART) d.fillPart = q->fillPart;
        if (q->has & PEN_STROKEPART) d.strokePart = q->strokePart;
        if (q->has & PEN_RULE) d.odd = q->odd;
        if (q->has & PEN_CLIPRULE) d.clipOdd = q->clipOdd;
        if (q->has & PEN_CAP) d.cap = q->cap;
        if (q->has & PEN_JOIN) d.join = q->join;
        if (q->has & PEN_MITER) d.miter = q->miter;
        if (q->has & PEN_DASH) d.dash = q->dash;
        if (q->has & PEN_DASHAT) d.dashAt = q->dashAt;
        if (q->has & PEN_ANCHOR) d.anchor = q->anchor;
        if (q->has & PEN_FONT) { s.fontSize = y->fontSize; s.face = y->face; }
    }
    void put(const uint8_t* cover, const Clip& c, const Paint& paint, F alpha, const uint8_t* clip) {
        uint32_t part = static_cast<uint32_t>(alpha * 256 + 0.5f);
        if (part > 256) part = 256;
        work += static_cast<int64_t>(c.x1 - c.x0) * (c.y1 - c.y0) * (paint.blend ? 6 : 1);
        for (int y = c.y0; y < c.y1; y++) {
            size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = c.x0; x < c.x1; x++) {
                uint32_t a = cover[row + static_cast<size_t>(x)];
                if (!a) continue;
                if (clip) { a = div255(a * clip[row + static_cast<size_t>(x)]); if (!a) continue; }
                uint32_t color = colorAt(paint, x, y);
                a = div255(a * (color >> 24)) * part >> 8;
                if (!a) continue;
                uint32_t& to = px[row + static_cast<size_t>(x)];
                if (a == 255) { to = 0xFF000000 | (color & 0xFFFFFF); continue; }
                uint32_t rest = 255 - a, out = 0;
                for (int s = 0; s < 24; s += 8) out |= (div255((color >> s & 255) * a) + div255((to >> s & 255) * rest)) << s;
                to = out | (a + div255((to >> 24) * rest)) << 24;
            }
        }
    }
    // Which paint, for a shape with these bounds in its own coordinates.
    bool paintOf(uint8_t how, uint32_t color, const char* url, const State& s, const Shape& shape, Paint* out) {
        out->blend = false;
        if (how == PEN_NONE) return false;
        if (how == PEN_CURRENT) { out->color = s.color; return true; }
        out->color = color;
        if (how != PEN_URL) return color >> 24 != 0;
        Elem* g = find(url);
        if (!g) return color >> 24 != 0;
        bool radial = isA(g, "radialGradient");
        if (!radial && !isA(g, "linearGradient")) return false;
        const Elem* chain[4] = {g};
        int links = 1;
        while (links < 4) {
            const char* href = attr(chain[links - 1], "href");
            if (!href) href = attr(chain[links - 1], "xlink:href");
            Elem* e = find(href);
            if (!e) break;
            chain[links++] = e;
        }
        auto get = [&](const char* name) -> const char* { for (int i = 0; i < links; i++) if (const char* v = attr(chain[i], name)) return v; return nullptr; };
        const Elem* with = nullptr;
        for (int i = 0; i < links && !with; i++) for (const Elem* k = chain[i]->first; k; k = k->next) if (isA(k, "stop")) { with = chain[i]; break; }
        if (!with) return false;
        F last = 0;
        int filled = 0;
        uint32_t before = 0;
        bool any = false;
        for (const Elem* k = with->first; k; k = k->next) if (isA(k, "stop")) {
            const char* o = attr(k, "offset");
            F at = o ? lengthOf(o, 1, 0) : 0;
            at = at < last ? last : at > 1 ? 1 : at;
            uint32_t c = 0xFF000000;
            if (const Pen* q = k->style ? k->style->pen : nullptr) {
                if (q->has & PEN_STOP) c = q->stopCurrent ? s.color : q->stop;
                if (q->has & PEN_STOPPART) c = (c & 0xFFFFFF) | div255((c >> 24) * static_cast<uint32_t>(q->stopPart * 255 / 1000)) << 24;
            }
            int to = static_cast<int>(at * 255 + 0.5f);
            if (!any) before = c;
            for (; filled <= to; filled++) paintStep(out, filled, before, c, last, at);
            before = c; last = at; any = true;
        }
        for (; filled < 256; filled++) out->steps[filled] = before;
        out->blend = true;
        out->radial = radial;
        const char* spread = get("spreadMethod");
        out->spread = spread && sameNoCase(spread, "reflect") ? 1 : spread && sameNoCase(spread, "repeat") ? 2 : 0;
        const char* units = get("gradientUnits");
        bool user = units && sameNoCase(units, "userSpaceOnUse");
        Mat own = transformOf(get("gradientTransform")), place = SAME;
        F gw = user ? viewW : 1, gh = user ? viewH : 1;
        if (!user) {
            F x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (int i = 0; i < shape.pts.n; i++) { Pt q = shape.pts.at[i]; if (q.x < x0) x0 = q.x; if (q.x > x1) x1 = q.x; if (q.y < y0) y0 = q.y; if (q.y > y1) y1 = q.y; }
            place = {x1 - x0, 0, 0, y1 - y0, x0, y0};
        }
        if (!turned(times(s.m, times(place, own)), &out->back)) { out->blend = false; out->color = before; return true; }
        if (radial) {
            out->x1 = lengthOf(get("cx"), gw, gw / 2); out->y1 = lengthOf(get("cy"), gh, gh / 2);
            out->r = lengthOf(get("r"), (gw + gh) / 2, (gw + gh) / 4);
            out->fx = lengthOf(get("fx"), gw, out->x1); out->fy = lengthOf(get("fy"), gh, out->y1);
        } else { out->x1 = lengthOf(get("x1"), gw, 0); out->y1 = lengthOf(get("y1"), gh, 0); out->x2 = lengthOf(get("x2"), gw, gw); out->y2 = lengthOf(get("y2"), gh, 0); }
        return true;
    }
    static void paintStep(Paint* out, int i, uint32_t a, uint32_t b, F from, F to) {
        F t = to > from ? (static_cast<F>(i) / 255 - from) / (to - from) : 1;
        out->steps[i] = between(a, b, t < 0 ? 0 : t > 1 ? 1 : t);
    }
    void shape(const Shape& sh, const State& s) {
        if (!sh.pts.n) return;
        size_t size = static_cast<size_t>(w) * static_cast<size_t>(h);
        uint8_t* cover = nullptr;
        Paint* paint = static_cast<Paint*>(kmallocAny(sizeof(Paint)));
        Filler f = {w, h, {}};
        for (int turn = 0; turn < 2 && paint; turn++) {
            bool line = turn == 1;
            const Pen& q = s.pen;
            Line l = {static_cast<F>(q.width) / 1000 + static_cast<F>(q.widthPart) / 1000 * (viewW + viewH) / 200, q.cap, q.join, static_cast<F>(q.miter) / 1000, {}, 0, static_cast<F>(q.dashAt) / 1000};
            if (line && l.width <= 0) break;
            if (!paintOf(line ? q.strokeHow : q.fillHow, line ? q.stroke : q.fill, line ? q.strokeUrl : q.fillUrl, s, sh, paint)) continue;
            f.edges.n = 0;
            if (line) {
                if (const char* t = q.dash) while (l.dashes < 8 && number(t, &l.dash[l.dashes])) { if (*t == '%') l.dash[l.dashes] *= (viewW + viewH) / 200; while (*t == 'p' || *t == 'x' || *t == '%') t++; if (l.dash[l.dashes] < 0) { l.dashes = 0; break; } l.dashes++; }
                if (l.dashes & 1) { for (int i = 0; i < l.dashes; i++) l.dash[l.dashes + i] = l.dash[i]; l.dashes *= 2; }
                F thin = l.width * scaleOf(s.m); // a line stays visible
                if (thin < 0.6f && thin > 0) l.width *= 0.6f / thin;
                stroked(f, sh, l, s.m);
            } else for (int i = 0; i < sh.parts.n; i++) f.polygon(sh.pts.at + sh.parts.at[i].from, sh.parts.at[i].to - sh.parts.at[i].from, s.m);
            work += f.edges.n * 8;
            if (!cover) cover = static_cast<uint8_t*>(kmallocAny(size));
            if (!cover) break;
            memset(cover, 0, size);
            work += static_cast<int64_t>(size >> 4);
            Clip c;
            if (f.fill(cover, !line && q.odd, &c)) put(cover, c, *paint, s.alpha * static_cast<F>(line ? q.strokePart : q.fillPart) / 1000, s.clip);
        }
        f.edges.release();
        kfree(paint);
        kfree(cover);
    }
    // Its outline in its own coordinates. False: this is no shape.
    bool outline(const Elem* n, const State& s, Shape& out) {
        F size = scaleOf(s.m);
        out.fine = size > 0 ? 0.12f / size : 1;
        auto x = [&](const char* a, F other = 0) { return lengthOf(attr(n, a), viewW, other); };
        auto y = [&](const char* a, F other = 0) { return lengthOf(attr(n, a), viewH, other); };
        if (isA(n, "path")) { if (const char* d = attr(n, "d")) out.path(d); }
        else if (isA(n, "rect")) {
            F rx = x("rx", -1), ry = y("ry", -1);
            if (rx < 0) rx = ry;
            if (ry < 0) ry = rx;
            const Style* c = n->style; // the size may come from a rule
            F bw = x("width"), bh = y("height");
            if (!attr(n, "width") && c && c->width.set) bw = static_cast<F>(c->width.px) + static_cast<F>(c->width.part) * viewW / 10000;
            if (!attr(n, "height") && c && c->height.set) bh = static_cast<F>(c->height.px) + static_cast<F>(c->height.part) * viewH / 10000;
            out.box(x("x"), y("y"), bw, bh, rx < 0 ? 0 : rx, ry < 0 ? 0 : ry);
        } else if (isA(n, "circle")) { F r = lengthOf(attr(n, "r"), (viewW + viewH) / 2, 0); out.ellipse(x("cx"), y("cy"), r, r); }
        else if (isA(n, "ellipse")) { F rx = x("rx", -1), ry = y("ry", -1); out.ellipse(x("cx"), y("cy"), rx < 0 ? ry : rx, ry < 0 ? rx : ry); }
        else if (isA(n, "line")) { out.move({x("x1"), y("y1")}); out.put({x("x2"), y("y2")}); }
        else if (isA(n, "polyline") || isA(n, "polygon")) {
            const char* t = attr(n, "points");
            Pt q;
            bool first = true;
            while (t && number(t, &q.x) && number(t, &q.y)) { if (first) out.move(q); else out.put(q); first = false; }
            if (lowerChar(n->name[5]) == 'o') out.close(); // polygOn
        } else return false;
        return true;
    }
    void letters(const Elem* n, const State& s) { // <text>
        Buffer b;
        for (const Elem* k = n->first; k; k = nextNode(k, n)) if (!k->tag) for (uint32_t i = 0; i < k->len; i++) { char c = blank(k->text[i]) ? ' ' : k->text[i]; if (c != ' ' || (b.len && b.data[b.len - 1] != ' ')) b.append(&c, 1); }
        while (b.len && b.data[b.len - 1] == ' ') b.data[--b.len] = '\0';
        const Elem* at = n;
        if (!attr(n, "x") && n->first) for (const Elem* k = n->first; k; k = k->next) if (isA(k, "tspan") && attr(k, "x")) { at = k; break; }
        F x = lengthOf(attr(at, "x"), viewW, 0) + lengthOf(attr(at, "dx"), viewW, 0), y = lengthOf(attr(at, "y"), viewH, 0);
        const char* dy = attr(at, "dy");
        F size = static_cast<F>(s.fontSize);
        if (dy) { const char* t = dy; F v; if (number(t, &v)) y += *t == 'e' ? v * size : v; }
        static const int MOST = 256;
        GlyphPoint* g = static_cast<GlyphPoint*>(kmallocAny(sizeof(GlyphPoint) * MOST));
        F wide = 0;
        int step;
        const char *t = b.text(), *end = t + b.len;
        if (g) { for (const char* q = t; q < end;) { glyphPath(nextChar(q, end), s.face, g, 0, &step); wide += static_cast<F>(step) * size / 4096; } }
        if (s.pen.anchor == 1) x -= wide / 2; else if (s.pen.anchor == 2) x -= wide;
        Shape sh;
        F big = scaleOf(s.m);
        sh.fine = big > 0 ? 0.12f / big : 1;
        while (g && t < end) {
            int count = glyphPath(nextChar(t, end), s.face, g, MOST, &step);
            auto pt = [&](const GlyphPoint& q) { return Pt{x + (static_cast<F>(q.x) + (s.face & F_ITALIC ? static_cast<F>(q.y) / 5 : 0)) * size / 512, y - static_cast<F>(q.y) * size / 512}; };
            for (int i = 0; i < count;) {
                int e = i;
                while (e < count && !g[e].last) e++;
                int m = e - i + 1;
                Pt first = g[i].on ? pt(g[i]) : g[e].on ? pt(g[e]) : Pt{(pt(g[i]).x + pt(g[e]).x) / 2, (pt(g[i]).y + pt(g[e]).y) / 2}, bend = {};
                bool bent = false;
                sh.move(first);
                for (int k = g[i].on ? 1 : 0; k < m && e < count; k++) {
                    Pt q = pt(g[i + k]);
                    if (g[i + k].on) { if (bent) sh.quad(bend, q); else sh.put(q); bent = false; continue; }
                    if (bent) sh.quad(bend, {(bend.x + q.x) / 2, (bend.y + q.y) / 2});
                    bend = q; bent = true;
                }
                if (bent) sh.quad(bend, first);
                sh.close();
                i = e + 1;
            }
            x += static_cast<F>(step) * size / 4096;
        }
        shape(sh, s);
        sh.release();
        kfree(g);
        b.release();
    }
    static bool isHolder(const Elem* n) { // draws only when asked for
        static const char* const NAMES[] = {"defs", "symbol", "clipPath", "mask", "linearGradient", "radialGradient", "pattern", "marker", "filter", "title", "desc", "metadata", "style", "script", "foreignObject", "animate", "stop"};
        for (const char* k : NAMES) if (isA(n, k)) return true;
        return false;
    }
    Mat fitted(const Elem* n, F bw, F bh, F* vw, F* vh) { // the viewBox into a box of this size
        *vw = bw; *vh = bh;
        const char* v = attr(n, "viewBox");
        F q[4];
        if (!v || !number(v, &q[0]) || !number(v, &q[1]) || !number(v, &q[2]) || !number(v, &q[3]) || q[2] <= 0 || q[3] <= 0) return SAME;
        *vw = q[2]; *vh = q[3];
        F sx = bw / q[2], sy = bh / q[3];
        const char* how = attr(n, "preserveAspectRatio");
        if (how && findText(how, "none")) return {sx, 0, 0, sy, -q[0] * sx, -q[1] * sy};
        F s = how && findText(how, "slice") ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy), ox = (bw - q[2] * s) / 2, oy = (bh - q[3] * s) / 2;
        if (how) { if (findText(how, "xMin")) ox = 0; else if (findText(how, "xMax")) ox *= 2; if (findText(how, "YMin")) oy = 0; else if (findText(how, "YMax")) oy *= 2; }
        return {s, 0, 0, s, ox - q[0] * s, oy - q[1] * s};
    }
    void children(const Elem* n, const State& s) { for (const Elem* k = n->first; k; k = k->next) if (k->tag && k->name && !tired()) { depth++; draw(k, s); depth--; } }
    // The coverage of what is in a <clipPath>, or the brightness of a <mask>.
    uint8_t* stencil(const Elem* n, const State& at, bool mask) {
        size_t size = static_cast<size_t>(w) * static_cast<size_t>(h);
        uint8_t* out = static_cast<uint8_t*>(kmallocAny(size));
        uint32_t* own = static_cast<uint32_t*>(kmallocAny(size * 4));
        if (!out || !own) { kfree(out); kfree(own); return nullptr; }
        memset(own, 0, size * 4);
        uint32_t* was = px;
        px = own;
        State s = at;
        s.clip = nullptr;
        s.alpha = 1;
        s.pen = plain();
        if (!mask) s.color = 0xFFFFFFFF;
        merge(s, n);
        s.m = times(s.m, transformOf(attr(n, "transform")));
        inClip += !mask;
        children(n, s);
        inClip -= !mask;
        px = was;
        for (size_t i = 0; i < size; i++) {
            uint32_t v = own[i], a = mask ? ((v >> 16 & 255) * 54 + (v >> 8 & 255) * 183 + (v & 255) * 19) >> 8 : v >> 24;
            out[i] = static_cast<uint8_t>(at.clip ? div255(a * at.clip[i]) : a);
        }
        work += static_cast<int64_t>(size) * 2;
        kfree(own);
        return out;
    }
    int inClip = 0;
    static Pen plain() { Pen q; memset(&q, 0, sizeof(q)); q.fill = 0xFF000000; q.strokeHow = PEN_NONE; q.width = 1000; q.miter = 4000; q.fillPart = q.strokePart = 1000; return q; }
    void draw(const Elem* n, State s) {
        if (n->style && n->style->display == D_NONE && !isA(n, "symbol")) return;
        if (isHolder(n) && !asked) return;
        asked = false;
        merge(s, n);
        if (n->style && n->style->hidden && n->style->pen && n->style->pen->has & PEN_HIDDEN) return;
        s.m = times(s.m, transformOf(attr(n, "transform")));
        const Pen* own = n->style ? n->style->pen : nullptr;
        uint8_t* stencils[2] = {nullptr, nullptr};
        if (own && depth < 12) for (int i = 0; i < 2; i++) if (const char* url = i ? own->mask : own->clip) if (Elem* k = find(url)) if (isA(k, i ? "mask" : "clipPath")) {
            State at = s;
            const char* units = attr(k, i ? "maskContentUnits" : "clipPathUnits");
            if (units && sameNoCase(units, "objectBoundingBox")) { // of simple shapes only
                Shape sh;
                if (outline(n, s, sh) && sh.pts.n) {
                    F x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                    for (int j = 0; j < sh.pts.n; j++) { Pt q = sh.pts.at[j]; if (q.x < x0) x0 = q.x; if (q.x > x1) x1 = q.x; if (q.y < y0) y0 = q.y; if (q.y > y1) y1 = q.y; }
                    at.m = times(at.m, {x1 - x0, 0, 0, y1 - y0, x0, y0});
                }
                sh.release();
            }
            depth++;
            stencils[i] = stencil(k, at, i);
            depth--;
            if (stencils[i]) s.clip = stencils[i];
        }
        F part = n->style ? static_cast<F>(n->style->opacity) / 256 : 1;
        bool group = part < 0.995f && n->first && (isA(n, "g") || isA(n, "svg") || isA(n, "use")) && !tired();
        uint32_t *was = px, *layer = nullptr;
        size_t size = static_cast<size_t>(w) * static_cast<size_t>(h);
        if (group && (layer = static_cast<uint32_t*>(kmallocAny(size * 4)))) { memset(layer, 0, size * 4); px = layer; } else s.alpha *= part;
        if (inClip) { s.pen.fill = 0xFFFFFFFF; s.pen.fillHow = PEN_SOLID; s.pen.strokeHow = PEN_NONE; s.pen.fillPart = 1000; s.pen.odd = s.pen.clipOdd; }
        if (s.alpha > 0.002f) {
            Shape sh;
            if (outline(n, s, sh)) shape(sh, s);
            else if (isA(n, "text")) letters(n, s);
            else if (isA(n, "use")) {
                const char* href = attr(n, "href");
                if (!href) href = attr(n, "xlink:href");
                Elem* k = href && *href == '#' ? find(href) : nullptr;
                if (k && depth < 12) {
                    s.m = times(s.m, {1, 0, 0, 1, lengthOf(attr(n, "x"), viewW, 0), lengthOf(attr(n, "y"), viewH, 0)});
                    if (isA(k, "symbol") || isA(k, "svg")) {
                        const Style* c = n->style;
                        F bw = lengthOf(attr(n, "width"), viewW, viewW), bh = lengthOf(attr(n, "height"), viewH, viewH);
                        if (c && !attr(n, "width") && c->width.set && !c->width.part) bw = static_cast<F>(c->width.px);
                        if (c && !attr(n, "height") && c->height.set && !c->height.part) bh = static_cast<F>(c->height.px);
                        inside(k, s, bw, bh);
                    } else { depth++; asked = true; draw(k, s); asked = false; depth--; }
                }
            } else if (isA(n, "svg")) {
                s.m = times(s.m, {1, 0, 0, 1, lengthOf(attr(n, "x"), viewW, 0), lengthOf(attr(n, "y"), viewH, 0)});
                inside(n, s, lengthOf(attr(n, "width"), viewW, viewW), lengthOf(attr(n, "height"), viewH, viewH));
            } else if (isA(n, "switch")) { for (const Elem* k = n->first; k; k = k->next) if (k->tag && !isHolder(k)) { depth++; draw(k, s); depth--; break; } }
            else children(n, s);
            sh.release();
        }
        if (layer) {
            px = was;
            uint32_t k = static_cast<uint32_t>(part * 256);
            for (size_t i = 0; i < size; i++) if (uint32_t v = layer[i]) {
                uint32_t a = (v >> 24) * k >> 8, rest = 255 - a, out = 0;
                for (int c = 0; c < 32; c += 8) { uint32_t sum = ((v >> c & 255) * k >> 8) + div255((px[i] >> c & 255) * rest); out |= (sum > 255 ? 255 : sum) << c; }
                px[i] = out;
            }
            work += static_cast<int64_t>(size) * 2;
            kfree(layer);
        }
        kfree(stencils[0]);
        kfree(stencils[1]);
    }
    bool asked = false;         // the next one is drawn even if it is only a definition
    void inside(const Elem* n, State s, F bw, F bh) {
        F oldW = viewW, oldH = viewH;
        s.m = times(s.m, fitted(n, bw, bh, &viewW, &viewH));
        merge(s, n);
        children(n, s);
        viewW = oldW; viewH = oldH;
    }
};

static Picture32* drawn(Page& p, Elem* svg, int w, int h, uint32_t color, int fontSize, int face, uint32_t* onto = nullptr) { // onto: a picture that is there already
    if (w <= 0 || h <= 0 || static_cast<int64_t>(w) * h > 16000000) return nullptr;
    size_t size = static_cast<size_t>(w) * static_cast<size_t>(h);
    Picture32* out = onto ? nullptr : static_cast<Picture32*>(kmallocAny(sizeof(Picture32)));
    uint32_t* px = onto ? onto : static_cast<uint32_t*>(kmallocAny(size * 4));
    if (!onto) { if (!out || !px) { kfree(out); kfree(px); return nullptr; } memset(px, 0, size * 4); }
    Drawing d = {p, svg, w, h, px};
    State s;
    memset(&s, 0, sizeof(s));
    s.m = SAME; s.alpha = 1; s.color = color; s.pen = Drawing::plain(); s.fontSize = fontSize; s.face = static_cast<uint8_t>(face);
    const Elem* up[64]; // what the page says about it, from the outside in
    int n = 0;
    for (const Elem* k = svg->parent; k && n < 64; k = k->parent) up[n++] = k;
    while (n) Drawing::merge(s, up[--n]);
    Drawing::merge(s, svg);
    s.color = color;
    d.inside(svg, s, static_cast<F>(w), static_cast<F>(h));
    if (onto) return nullptr;
    bool clear = false;
    for (size_t i = 0; i < size; i++) { // back to plain colours
        uint32_t v = px[i], a = v >> 24;
        if (a != 255) clear = true;
        if (!a || a == 255) continue;
        uint32_t r = a << 24;
        for (int c = 0; c < 24; c += 8) { uint32_t k = ((v >> c & 255) * 255 + a / 2) / a; r |= (k > 255 ? 255 : k) << c; }
        px[i] = r;
    }
    *out = Picture32();
    out->px = px; out->w = out->ownW = w; out->h = out->ownH = h; out->clear = clear;
    return out;
}
Picture32* svgDraw(Page& p, Elem* svg, int w, int h) { return svg->style ? drawn(p, svg, w, h, svg->style->color, svg->style->fontSize, svg->style->face) : nullptr; }

// How wide and high it would like to be. Zero: it does not say.
static bool boxOf(const Elem* svg, F q[4]) { const char* v = attr(svg, "viewBox"); return v && number(v, &q[0]) && number(v, &q[1]) && number(v, &q[2]) && number(v, &q[3]) && q[2] > 0 && q[3] > 0; }
void svgSize(const Elem* svg, int* w, int* h) {
    F q[4] = {}, bw = 0, bh = 0;
    const bool box = boxOf(svg, q);
    const char *x = attr(svg, "width"), *y = attr(svg, "height");
    if (x && !findText(x, "%")) bw = lengthOf(x, 0, 0);
    if (y && !findText(y, "%")) bh = lengthOf(y, 0, 0);
    if (box) { if (bw > 0 && bh <= 0) bh = bw * q[3] / q[2]; else if (bh > 0 && bw <= 0) bw = bh * q[2] / q[3]; else if (bw <= 0) { bw = q[2]; bh = q[3]; F least = bw < bh ? bw : bh; if (least < 1) { bw *= 100 / least; bh *= 100 / least; } } }
    if (bw > 10000) { bh = bh * 10000 / bw; bw = 10000; }
    if (bh > 10000) { bw = bw * 10000 / bh; bh = 10000; }
    *w = static_cast<int>(bw + 0.5f); *h = static_cast<int>(bh + 0.5f);
}
uint32_t svgStamp(const Elem* svg) { // changes when the drawing does
    uint32_t x = 2166136261u;
    auto mix = [&](uint64_t v) { x = (x ^ static_cast<uint32_t>(v ^ v >> 32)) * 16777619u; x ^= x >> 13; };
    int count = 0;
    for (const Elem* n = svg; n && count < 20000; n = nextNode(n, svg), count++) {
        mix(reinterpret_cast<uintptr_t>(n));
        for (const Attr* a = n->attrs; a; a = a->next) mix(reinterpret_cast<uintptr_t>(a->value));
        if (const Style* s = n->style) {
            mix(s->color ^ static_cast<uint32_t>(s->display) << 25 ^ s->opacity);
            if (const Pen* p = s->pen) { mix(p->has); mix(p->fill); mix(p->stroke); mix(static_cast<uint32_t>(p->width)); mix(static_cast<uint32_t>(p->fillHow | p->strokeHow << 8 | p->fillPart << 16)); mix(static_cast<uint32_t>(p->dashAt)); }
        }
    }
    for (const Elem* n = svg->parent; n; n = n->parent) if (n->style && n->style->pen) { mix(n->style->pen->fill); mix(n->style->pen->stroke); }
    return x;
}

// A file: read as a page that has nothing but the drawing.
bool isSvg(const uint8_t* d, size_t n) {
    size_t i = n > 3 && d[0] == 0xEF ? 3 : 0;
    while (i < n && blank(static_cast<char>(d[i]))) i++;
    if (i >= n || d[i] != '<') return false;
    for (size_t end = i + 4096 < n ? i + 4096 : n; i + 4 < end; i++) if (d[i] == '<' && lowerChar(static_cast<char>(d[i + 1])) == 's' && lowerChar(static_cast<char>(d[i + 2])) == 'v' && lowerChar(static_cast<char>(d[i + 3])) == 'g') return true;
    return false;
}
Picture32* svgFile(const uint8_t* d, size_t n, int w, int h, uint32_t* onto) { // w, h 0: as large as it likes
    Page* p = static_cast<Page*>(kmallocAny(sizeof(Page)));
    if (!p) return nullptr;
    Page fresh;
    memcpy(static_cast<void*>(p), static_cast<const void*>(&fresh), sizeof(Page));
    htmlParse(*p, reinterpret_cast<const char*>(d), n);
    Picture32* out = nullptr;
    Elem* svg = nullptr;
    for (Elem* k = p->html; k && !svg; k = nextNode(k, p->html)) if (k->tag == T_SVG) svg = k;
    if (svg) {
        p->width = 1000;
        for (Elem* k = svg; k; k = nextNode(k, svg)) if (k->tag == T_STYLE || (k->name && sameNoCase(k->name, "style"))) {
            Buffer b;
            for (Elem* t = k->first; t; t = t->next) if (!t->tag) b.append(t->text, t->len);
            char* c = p->look.copy(b.text(), b.len);
            if (c) { if (const char* at = findText(c, "<![CDATA[")) memset(const_cast<char*>(at), ' ', 9); if (const char* at = findText(c, "]]>")) memset(const_cast<char*>(at), ' ', 3); cssAdd(*p, c, b.len); }
            b.release();
        }
        cssApply(*p);
        int ownW, ownH;
        svgSize(svg, &ownW, &ownH);
        if (ownW <= 0) ownW = 300;
        if (ownH <= 0) ownH = 150;
        const bool shaped = [&] { F q[4]; return boxOf(svg, q); }();
        if (!shaped) { // none, or one that makes no sense: so that it can be made in any size
            char box[48];
            formatText(box, sizeof(box), "0 0 %d %d", ownW, ownH);
            Attr* held = svg->attrs;
            while (held && !sameNoCase(held->name, "viewBox")) held = held->next;
            if (const char* good = held ? p->look.copy(box, strlen(box)) : nullptr) held->value = good; else putAttr(*p, svg, "viewBox", box);
        }
        if (!w || !h) { w = ownW; h = ownH; while (static_cast<int64_t>(w) * h > 4000000) { w /= 2; h /= 2; } }
        out = drawn(*p, svg, w > 0 ? w : 1, h > 0 ? h : 1, svg->style ? svg->style->color : 0xFF000000, 16, 0, onto);
        if (out) {
            const char *x = attr(svg, "width"), *y = attr(svg, "height");
            out->ownW = ownW; out->ownH = ownH;
            out->loose = (!x || findText(x, "%")) && (!y || findText(y, "%")) && shaped;
        }
    }
    p->release();
    kfree(p);
    return out;
}
