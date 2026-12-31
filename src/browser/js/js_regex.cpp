// Regular expressions: compiled to a small program that tries one way after another.
// The ways still to try lie on a list of their own, so the machine's stack stays small.
#include <js.hpp>
#include "js_text.hpp"
#include <string.hpp>

// ---------------------------------------------------------------------------
// Letters
// ---------------------------------------------------------------------------
uint32_t jsLower(uint32_t c) {
    if (c < 128) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c < 0x100) return c >= 0xC0 && c <= 0xDE && c != 0xD7 ? c + 32 : c;
    if (c < 0x180) { if (c == 0x130) return 'i'; if (c == 0x178) return 0xFF; if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c; return c == 0x138 || c == 0x149 || c == 0x17F || c & 1 ? c : c + 1; }
    if (c >= 0x1CD && c <= 0x1DC) return c & 1 ? c + 1 : c;
    if ((c >= 0x1DE && c <= 0x1EF) || (c >= 0x1F8 && c <= 0x21F) || (c >= 0x222 && c <= 0x233) || (c >= 0x3D8 && c <= 0x3EF) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F) || (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF)) return c | 1;
    if (c >= 0x4C1 && c <= 0x4CE) return c & 1 ? c + 1 : c;
    if (c == 0x1E9E) return 0xDF;
    if (c == 0x386) return 0x3AC;
    if (c >= 0x388 && c <= 0x38A) return c + 37;
    if (c == 0x38C) return 0x3CC;
    if (c == 0x38E || c == 0x38F) return c + 63;
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x531 && c <= 0x556) return c + 48;
    if (c == 0x2126) return 0x3C9;
    if (c == 0x212A) return 'k';
    if (c == 0x212B) return 0xE5;
    if (c >= 0x2160 && c <= 0x216F) return c + 16;
    if (c >= 0x24B6 && c <= 0x24CF) return c + 26;
    if (c >= 0xFF21 && c <= 0xFF3A) return c + 32;
    if (c >= 0x10400 && c <= 0x10427) return c + 40;
    return c;
}
uint32_t jsUpper(uint32_t c) {
    if (c < 128) return c >= 'a' && c <= 'z' ? c - 32 : c;
    if (c < 0x100) return c == 0xB5 ? 0x39C : c == 0xFF ? 0x178 : c >= 0xE0 && c != 0xF7 ? c - 32 : c;
    if (c == 0x131) return 'I';
    if (c == 0x17F) return 'S';
    if (c == 0x3C2) return 0x3A3;
    if (c < 0x250 || (c >= 0x3D8 && c <= 0x3EF) || (c >= 0x460 && c <= 0x52F) || (c >= 0x1E00 && c <= 0x1EFF)) return jsLower(c - 1) == c && c > 0x100 ? c - 1 : c;
    static const struct { uint16_t from, to; int16_t by; } R[] = {{0x3AC, 0x3AC, -38}, {0x3AD, 0x3AF, -37}, {0x3B1, 0x3CB, -32}, {0x3CC, 0x3CC, -64}, {0x3CD, 0x3CE, -63}, {0x430, 0x44F, -32}, {0x450, 0x45F, -80}, {0x561, 0x586, -48}, {0x2170, 0x217F, -16}, {0x24D0, 0x24E9, -26}, {0xFF41, 0xFF5A, -32}};
    for (auto& r : R) if (c >= r.from && c <= r.to) return static_cast<uint32_t>(static_cast<int32_t>(c) + r.by);
    if (c >= 0x10428 && c <= 0x1044F) return c - 40;
    return c;
}
bool jsBlank(uint32_t c) { return c == ' ' || (c >= 9 && c <= 13) || (c >= 0xA0 && (c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF)); }

struct Range { uint32_t from, to; };
static const Range LETTERS[] = {{'A', 'Z'}, {'a', 'z'}, {0xAA, 0xAA}, {0xB5, 0xB5}, {0xBA, 0xBA}, {0xC0, 0xD6}, {0xD8, 0xF6}, {0xF8, 0x2C1}, {0x370, 0x373}, {0x376, 0x377}, {0x37B, 0x37D}, {0x386, 0x386}, {0x388, 0x3FF}, {0x400, 0x481}, {0x48A, 0x556}, {0x561, 0x587}, {0x5D0, 0x5EA}, {0x620, 0x64A}, {0x671, 0x6D3}, {0x6FA, 0x6FC}, {0x904, 0x939}, {0x958, 0x961}, {0x985, 0x9B9}, {0xA05, 0xA39}, {0xA85, 0xAB9}, {0xB85, 0xBB9}, {0xC05, 0xC39}, {0xC85, 0xCB9}, {0xD05, 0xD3A}, {0xE01, 0xE30}, {0xE40, 0xE46}, {0x10A0, 0x10FF}, {0x1100, 0x11FF}, {0x1E00, 0x1FFF}, {0x2C00, 0x2DFF}, {0x3005, 0x3006}, {0x3041, 0x3096}, {0x30A1, 0x30FA}, {0x3105, 0x312F}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xA000, 0xA48C}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF}, {0xFB00, 0xFB06}, {0xFF21, 0xFF3A}, {0xFF41, 0xFF5A}, {0xFF66, 0xFFDC}, {0x10000, 0x103FF}, {0x20000, 0x3FFFF}};
static const Range DIGITS[] = {{'0', '9'}, {0x660, 0x669}, {0x6F0, 0x6F9}, {0x966, 0x96F}, {0x9E6, 0x9EF}, {0xE50, 0xE59}, {0xFF10, 0xFF19}};
static const Range PUNCT[] = {{'!', '#'}, {'%', '*'}, {',', '/'}, {':', ';'}, {'?', '@'}, {'[', ']'}, {'_', '_'}, {'{', '{'}, {'}', '}'}, {0xA1, 0xA1}, {0xA7, 0xA7}, {0xAB, 0xAB}, {0xB6, 0xB7}, {0xBB, 0xBB}, {0xBF, 0xBF}, {0x2010, 0x2027}, {0x2030, 0x205E}, {0x3001, 0x3003}, {0x3008, 0x3011}, {0x3014, 0x301F}, {0xFF01, 0xFF0F}};
static const Range SIGNS[] = {{'$', '$'}, {'+', '+'}, {'<', '>'}, {'^', '^'}, {'`', '`'}, {'|', '|'}, {'~', '~'}, {0xA2, 0xA6}, {0xA8, 0xA9}, {0xAC, 0xAC}, {0xAE, 0xB1}, {0xB4, 0xB4}, {0xB8, 0xB8}, {0xD7, 0xD7}, {0xF7, 0xF7}, {0x2044, 0x2044}, {0x20A0, 0x20C0}, {0x2100, 0x214F}, {0x2190, 0x23FF}, {0x2500, 0x27BF}, {0x2900, 0x2BFF}, {0x1F000, 0x1FAFF}};
static const Range MARKS[] = {{0x300, 0x36F}, {0x483, 0x489}, {0x591, 0x5C7}, {0x610, 0x61A}, {0x64B, 0x65F}, {0x93A, 0x94F}, {0xE31, 0xE3A}, {0xE47, 0xE4E}, {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x20D0, 0x20FF}, {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}};
static const Range PICTURES[] = {{0xA9, 0xA9}, {0xAE, 0xAE}, {0x203C, 0x203C}, {0x2049, 0x2049}, {0x2122, 0x2122}, {0x2139, 0x2139}, {0x2194, 0x21AA}, {0x231A, 0x23FF}, {0x25AA, 0x25FE}, {0x2600, 0x27BF}, {0x2934, 0x2935}, {0x2B05, 0x2B55}, {0x1F000, 0x1FAFF}};
static const struct { const char* name; Range r[3]; } SCRIPTS[] = {{"Latin", {{'A', 'Z'}, {'a', 'z'}, {0xC0, 0x24F}}}, {"Greek", {{0x370, 0x3FF}, {0x1F00, 0x1FFF}, {1, 0}}}, {"Cyrillic", {{0x400, 0x52F}, {0x1C80, 0x1C8F}, {0x2DE0, 0x2DFF}}}, {"Han", {{0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0x20000, 0x3FFFF}}},
    {"Hiragana", {{0x3041, 0x309F}, {1, 0}, {1, 0}}}, {"Katakana", {{0x30A0, 0x30FF}, {0xFF66, 0xFF9F}, {1, 0}}}, {"Hangul", {{0x1100, 0x11FF}, {0x3130, 0x318F}, {0xAC00, 0xD7A3}}}, {"Arabic", {{0x600, 0x6FF}, {0x750, 0x77F}, {0xFB50, 0xFDFF}}}, {"Hebrew", {{0x590, 0x5FF}, {1, 0}, {1, 0}}}, {"Thai", {{0xE00, 0xE7F}, {1, 0}, {1, 0}}}, {"Devanagari", {{0x900, 0x97F}, {1, 0}, {1, 0}}}};

// ---------------------------------------------------------------------------
// Compiling
// ---------------------------------------------------------------------------
enum : uint8_t { R_CHAR, R_ANY, R_ALL, R_SET, R_SPLIT, R_SPLITL, R_JMP, R_SAVE, R_CLEAR, R_START, R_END, R_WORD, R_NOTWORD, R_BACK, R_LOOK, R_MATCH, R_LOOP, R_COUNT, R_NEXT, R_MARK, R_MOVED };
// R_SPLIT: go on, later try x. R_SPLITL: go to x, later go on. R_LOOP: one simple thing x to y times. R_COUNT, R_NEXT: counted groups.
struct Step { uint8_t op, back, greedy, neg; uint32_t x, y, z; }; // back: reads towards the start
struct Set { uint32_t low[8]; Range* r; uint32_t n; bool inverted; };
struct Group { Str* unused; uint16_t* name; uint32_t len; int number; };
struct Regex {
    int refs;
    uint16_t *text; uint32_t textN; uint8_t flags;
    Step* steps; uint32_t stepN, stepCap;
    Set* sets; uint32_t setN, setCap;
    Group* names; uint32_t nameN;
    int groups, slots;          // slots: 2 per group, then counters and marks
};
static void freeRegex(Regex* r) {
    if (!r || --r->refs > 0) return;
    for (uint32_t i = 0; i < r->setN; i++) kfree(r->sets[i].r);
    for (uint32_t i = 0; i < r->nameN; i++) kfree(r->names[i].name);
    kfree(r->text); kfree(r->steps); kfree(r->sets); kfree(r->names); kfree(r);
}
struct Maker {
    Regex& re; const uint16_t* t; uint32_t n, at = 0; bool u, icase; const char* problem = nullptr; int total = 0; bool named = false;
    bool more() const { return at < n; }
    uint16_t now() const { return at < n ? t[at] : 0; }
    bool take(char c) { if (at < n && t[at] == static_cast<uint8_t>(c)) { at++; return true; } return false; }
    void bad(const char* w) { if (!problem) problem = w; at = n; }
    uint32_t add(uint8_t op, uint32_t x = 0, uint32_t y = 0, bool back = false) {
        if (re.stepN == re.stepCap) { uint32_t cap = re.stepCap ? re.stepCap * 2 : 32; Step* s = cap > 200000 ? nullptr : static_cast<Step*>(krealloc(re.steps, cap * sizeof(Step))); if (!s) { bad("too large"); return 0; } re.steps = s; re.stepCap = cap; }
        re.steps[re.stepN] = {op, back, 1, 0, x, y, 0};
        return re.stepN++;
    }
    uint32_t newSet() {
        if (re.setN == re.setCap) { uint32_t cap = re.setCap ? re.setCap * 2 : 8; Set* s = static_cast<Set*>(krealloc(re.sets, cap * sizeof(Set))); if (!s) { bad("too large"); return 0; } re.sets = s; re.setCap = cap; }
        memset(&re.sets[re.setN], 0, sizeof(Set));
        return re.setN++;
    }
    void put(Set& s, uint32_t from, uint32_t to) {
        if (from > to) return;
        for (uint32_t c = from; c <= to && c < 256; c++) s.low[c / 32] |= 1u << (c % 32);
        if (to < 256) return;
        if (from < 256) from = 256;
        if (!(s.n & 7)) { Range* r = static_cast<Range*>(krealloc(s.r, (s.n + 8) * sizeof(Range))); if (!r) { bad("too large"); return; } s.r = r; }
        s.r[s.n++] = {from, to};
    }
    template <int N> void putAll(Set& s, const Range (&r)[N], bool not_) { if (!not_) { for (const Range& k : r) put(s, k.from, k.to); return; } uint32_t from = 0; for (const Range& k : r) { if (k.from > k.to) continue; if (k.from > from) put(s, from, k.from - 1); from = k.to + 1; } put(s, from, 0x10FFFF); }
    void kind(Set& s, uint16_t c) { // \d \D \w \W \s \S
        static const Range D[] = {{'0', '9'}}, W[] = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}}, S[] = {{9, 13}, {' ', ' '}, {0xA0, 0xA0}, {0x1680, 0x1680}, {0x2000, 0x200A}, {0x2028, 0x2029}, {0x202F, 0x202F}, {0x205F, 0x205F}, {0x3000, 0x3000}, {0xFEFF, 0xFEFF}};
        bool not_ = c < 'a';
        if ((c | 32) == 'd') putAll(s, D, not_); else if ((c | 32) == 'w') putAll(s, W, not_); else putAll(s, S, not_);
    }
    void property(Set& s, bool not_) { // \p{...}
        char name[40];
        uint32_t k = 0;
        if (!take('{')) { bad("invalid property"); return; }
        while (more() && now() != '}') { if (k < 39) name[k++] = static_cast<char>(now()); at++; }
        name[k] = '\0';
        if (!take('}')) { bad("invalid property"); return; }
        const char* v = name;
        for (const char* q = name; *q; q++) if (*q == '=') v = q + 1;
        auto is = [&](const char* a, const char* b) { return strcmp(v, a) == 0 || strcmp(v, b) == 0; };
        if (is("L", "Letter") || is("Alphabetic", "Alpha") || is("ID_Start", "XID_Start") || is("Lo", "Other_Letter") || is("Lm", "Modifier_Letter") || is("LC", "Cased_Letter") || is("Cased", "Lt")) { putAll(s, LETTERS, not_); return; }
        if (is("N", "Number") || is("Nd", "Decimal_Number") || is("Nl", "Letter_Number") || is("No", "Other_Number")) { putAll(s, DIGITS, not_); return; }
        if (is("P", "Punctuation") || is("Po", "Other_Punctuation") || is("Pd", "Dash_Punctuation") || is("Ps", "Open_Punctuation") || is("Pe", "Close_Punctuation") || is("Pi", "Pf") || is("Pc", "Connector_Punctuation")) { putAll(s, PUNCT, not_); return; }
        if (is("S", "Symbol") || is("So", "Sc") || is("Sm", "Sk")) { putAll(s, SIGNS, not_); return; }
        if (is("M", "Mark") || is("Mn", "Nonspacing_Mark") || is("Mc", "Spacing_Mark") || is("Me", "Enclosing_Mark")) { putAll(s, MARKS, not_); return; }
        if (is("Extended_Pictographic", "Emoji_Presentation") || is("Emoji", "RGI_Emoji") || is("ExtPict", "EPres") || is("Emoji_Modifier_Base", "EBase")) { putAll(s, PICTURES, not_); return; }
        if (is("Z", "Separator") || is("Zs", "White_Space")) { kind(s, not_ ? 'S' : 's'); return; }
        if (is("Any", "Any")) { if (!not_) put(s, 0, 0x10FFFF); return; }
        if (is("ASCII", "ASCII")) { if (not_) put(s, 128, 0x10FFFF); else put(s, 0, 127); return; }
        if (is("Lu", "Uppercase_Letter") || is("Ll", "Lowercase_Letter") || is("Uppercase", "Lowercase")) {
            bool up = v[1] == 'u' || v[0] == 'U';
            uint32_t from = 0;
            for (uint32_t c = 0; c <= 0x10450; c++) { bool in = up ? jsLower(c) != c : jsUpper(c) != c || c == 0xDF; if (in != not_) continue; if (c > from) put(s, from, c - 1); from = c + 1; }
            if (not_) put(s, 0x10451, 0x10FFFF);
            return;
        }
        if (is("ID_Continue", "XID_Continue")) { if (!not_) { putAll(s, LETTERS, false); putAll(s, DIGITS, false); putAll(s, MARKS, false); put(s, '_', '_'); } return; }
        if (is("Cc", "Control")) { static const Range C[] = {{0, 31}, {127, 159}}; putAll(s, C, not_); return; }
        if (is("Default_Ignorable_Code_Point", "DI") || is("Cf", "Format")) { static const Range C[] = {{0xAD, 0xAD}, {0x34F, 0x34F}, {0x61C, 0x61C}, {0x115F, 0x1160}, {0x17B4, 0x17B5}, {0x180B, 0x180F}, {0x200B, 0x200F}, {0x202A, 0x202E}, {0x2060, 0x206F}, {0x3164, 0x3164}, {0xFE00, 0xFE0F}, {0xFEFF, 0xFEFF}, {0xFFA0, 0xFFA0}, {0xFFF0, 0xFFF8}, {0x1BCA0, 0x1BCA3}, {0x1D173, 0x1D17A}, {0xE0000, 0xE0FFF}}; putAll(s, C, not_); return; }
        if (is("Regional_Indicator", "RI")) { static const Range C[] = {{0x1F1E6, 0x1F1FF}}; putAll(s, C, not_); return; }
        if (is("Emoji_Modifier", "EMod")) { static const Range C[] = {{0x1F3FB, 0x1F3FF}}; putAll(s, C, not_); return; }
        if (is("Emoji_Component", "EComp")) { static const Range C[] = {{'#', '#'}, {'*', '*'}, {'0', '9'}, {0x200D, 0x200D}, {0x20E3, 0x20E3}, {0xFE0F, 0xFE0F}, {0x1F1E6, 0x1F1FF}, {0x1F3FB, 0x1F3FF}, {0xE0020, 0xE007F}}; putAll(s, C, not_); return; }
        if (is("Hex_Digit", "ASCII_Hex_Digit") || is("AHex", "Hex")) { static const Range C[] = {{'0', '9'}, {'A', 'F'}, {'a', 'f'}}; putAll(s, C, not_); return; }
        if (is("Pattern_Syntax", "Pat_Syn")) { static const Range C[] = {{0x21, 0x2F}, {0x3A, 0x40}, {0x5B, 0x5E}, {0x60, 0x60}, {0x7B, 0x7E}, {0xA1, 0xA7}, {0xA9, 0xA9}, {0xAB, 0xAC}, {0xAE, 0xAE}, {0xB0, 0xB1}, {0xB6, 0xB6}, {0xBB, 0xBB}, {0xBF, 0xBF}, {0xD7, 0xD7}, {0xF7, 0xF7}, {0x2010, 0x2027}, {0x2030, 0x203E}, {0x2041, 0x2053}, {0x2055, 0x205E}, {0x2190, 0x245F}, {0x2500, 0x2775}, {0x2794, 0x2BFF}, {0x2E00, 0x2E7F}, {0x3001, 0x3003}, {0x3008, 0x3020}, {0x3030, 0x3030}, {0xFD3E, 0xFD3F}, {0xFE45, 0xFE46}}; putAll(s, C, not_); return; } // message formats are read with this
        if (is("Pattern_White_Space", "Pat_WS")) { static const Range C[] = {{9, 13}, {' ', ' '}, {0x85, 0x85}, {0x200E, 0x200F}, {0x2028, 0x2029}}; putAll(s, C, not_); return; }
        for (auto& q : SCRIPTS) if (strcmp(v, q.name) == 0) { putAll(s, q.r, not_); return; }
        // Not known in detail: matches nothing, which serves pages better than an error.
        if (v != name) return;
        if (k > 1 && name[0] >= 'A' && name[0] <= 'Z' && (v != name || k == 2 || (name[0] == 'E' && name[1] == 'm') || name[0] == 'R' || is("Math", "Dash") || is("Diacritic", "Ideographic") || is("Pattern_Syntax", "Pattern_White_Space") || is("Case_Ignorable", "Grapheme_Extend") || is("Grapheme_Base", "Variation_Selector") || is("Quotation_Mark", "Sentence_Terminal") || is("Changes_When_Lowercased", "Changes_When_Uppercased") || is("Unified_Ideograph", "Join_Control") || is("Assigned", "Co"))) { if (not_) put(s, 0, 0x10FFFF); return; }
        bad("unknown property");
    }
    int hex(int digits) { int v = 0; for (int i = 0; i < digits; i++) { uint32_t p = at + static_cast<uint32_t>(i); uint16_t c = p < n ? t[p] : 0; int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; if (d < 0) return -1; v = v * 16 + d; } at += static_cast<uint32_t>(digits); return v; }
    uint32_t escape(bool inSet) { // after the backslash; a single character
        uint16_t c = now();
        at++;
        switch (c) {
            case 'n': return '\n'; case 't': return '\t'; case 'r': return '\r'; case 'v': return '\v'; case 'f': return '\f';
            case 'b': if (inSet) return '\b'; break;
            case 'c': { uint16_t k = now(); if ((k | 32) >= 'a' && (k | 32) <= 'z') { at++; return k & 31; } if (u) bad("invalid escape"); at--; return '\\'; }
            case 'x': { int v = hex(2); if (v >= 0) return static_cast<uint32_t>(v); if (u) bad("invalid escape"); return 'x'; }
            case 'u': {
                if (u && now() == '{') { at++; uint32_t v = 0; int k = 0; while (more() && now() != '}' && k++ < 8) { int d = hex(1); if (d < 0) { bad("invalid escape"); return 0; } v = v * 16 + static_cast<uint32_t>(d); } if (!take('}') || v > 0x10FFFF) bad("invalid escape"); return v; }
                int v = hex(4);
                if (v < 0) { if (u) bad("invalid escape"); return 'u'; }
                if (u && v >= 0xD800 && v < 0xDC00 && now() == '\\' && at + 1 < n && t[at + 1] == 'u') { uint32_t was = at; at += 2; int w = hex(4); if (w >= 0xDC00 && w < 0xE000) return 0x10000 + ((static_cast<uint32_t>(v) - 0xD800) << 10) + (static_cast<uint32_t>(w) - 0xDC00); at = was; }
                return static_cast<uint32_t>(v);
            }
            default: break;
        }
        if (c >= '0' && c <= '7') { if (c == '0' && !(now() >= '0' && now() <= '9')) return 0; if (u) { bad("invalid escape"); return 0; } uint32_t v = static_cast<uint32_t>(c - '0'); for (int i = 0; i < 2 && now() >= '0' && now() <= '7' && v < 32; i++) v = v * 8 + static_cast<uint32_t>(t[at++] - '0'); return v; }
        if (u && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) bad("invalid escape");
        return c;
    }
    uint32_t point() { uint32_t c = t[at++]; if (u && c >= 0xD800 && c < 0xDC00 && at < n && t[at] >= 0xDC00 && t[at] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (t[at++] - 0xDC00); return c; }
    bool setItem(Set& s, uint32_t* c) { // true: a single character
        if (now() != '\\') { *c = point(); return true; }
        at++;
        uint16_t k = now();
        if (k == 'd' || k == 'D' || k == 'w' || k == 'W' || k == 's' || k == 'S') { at++; kind(s, k); return false; }
        if (u && (k == 'p' || k == 'P')) { at++; property(s, k == 'P'); return false; }
        if (k == '-' ) { at++; *c = '-'; return true; }
        *c = escape(true);
        return true;
    }
    uint32_t set() { // after [
        uint32_t i = newSet();
        bool inverted = take('^');
        while (more() && now() != ']') {
            uint32_t a, b;
            bool one = setItem(re.sets[i], &a);
            if (now() == '-' && at + 1 < n && t[at + 1] != ']') {
                at++;
                bool two = setItem(re.sets[i], &b);
                if (one && two) { if (a > b) bad("range out of order"); put(re.sets[i], a, b); continue; }
                put(re.sets[i], '-', '-');
                if (two) put(re.sets[i], b, b);
            }
            if (one) put(re.sets[i], a, a);
        }
        if (!take(']')) bad("] is missing");
        re.sets[i].inverted = inverted;
        return i;
    }
    void readName(uint16_t** name, uint32_t* len) { // after <
        uint32_t from = at;
        while (more() && now() != '>') at++;
        *len = at - from;
        *name = static_cast<uint16_t*>(kmallocAny(*len * 2 + 2));
        if (*name) memcpy(*name, t + from, *len * 2);
        if (!*len || !take('>')) bad("invalid group name");
    }
    void alternatives(bool back) {
        uint32_t start = re.stepN;
        uint32_t ends = 0; // linked through x
        for (;;) {
            terms(back);
            if (!take('|')) break;
            uint32_t len = re.stepN - start;
            add(R_JMP, 0);
            add(R_SPLIT, 0); // room for one: everything moves by one
            if (problem) return;
            for (uint32_t i = start + len + 1; i > start; i--) re.steps[i] = re.steps[i - 1];
            fix(start + 1, start + len + 1, start, 1);
            re.steps[start] = {R_SPLIT, 0, 1, 0, re.stepN, 0, 0};
            re.steps[re.stepN - 1] = {R_JMP, 0, 1, 0, 0, ends, 0};
            ends = re.stepN; // position + 1
            start = re.stepN;
        }
        while (ends && !problem) { Step& s = re.steps[ends - 1]; ends = s.y; s.x = re.stepN; s.y = 0; }
    }
    void fix(uint32_t from, uint32_t to, uint32_t at_, uint32_t by) { // steps moved: so do the places they name
        for (uint32_t i = from; i < to; i++) { Step& s = re.steps[i]; if ((s.op == R_SPLIT || s.op == R_SPLITL || s.op == R_JMP || s.op == R_LOOK || s.op == R_NEXT) && s.x >= at_) s.x += by; }
    }
    void terms(bool back) {
        uint32_t start = re.stepN;
        while (more() && now() != '|' && now() != ')' && !problem) {
            uint32_t from = re.stepN;
            term(back);
            if (back && from > start && !problem) { // read from the end: the newest goes first
                uint32_t len = re.stepN - from, old = from - start;
                Step* copy = static_cast<Step*>(kmallocAny(len * sizeof(Step)));
                if (!copy) { bad("too large"); return; }
                memcpy(copy, re.steps + from, len * sizeof(Step));
                for (uint32_t i = 0; i < len; i++) { Step& s = copy[i]; if (jumps(s)) s.x -= old; }
                for (uint32_t i = old; i-- > 0;) { re.steps[start + len + i] = re.steps[start + i]; Step& s = re.steps[start + len + i]; if (jumps(s)) s.x += len; }
                memcpy(re.steps + start, copy, len * sizeof(Step));
                kfree(copy);
            }
        }
    }
    static bool jumps(const Step& s) { return s.op == R_SPLIT || s.op == R_SPLITL || s.op == R_JMP || s.op == R_LOOK || s.op == R_NEXT; }
    int countGroups() { if (total) return total - 1; total = 1; bool in = false; for (uint32_t i = 0; i < n; i++) { if (t[i] == '\\') { i++; continue; } if (t[i] == '[') in = true; else if (t[i] == ']') in = false; else if (t[i] == '(' && !in) { if (i + 1 >= n || t[i + 1] != '?') total++; else if (i + 3 < n && t[i + 2] == '<' && t[i + 3] != '=' && t[i + 3] != '!') { total++; named = true; } } } return total - 1; }
    void term(bool back) {
        uint32_t from = re.stepN;
        int first = re.groups;
        uint16_t c = now();
        bool simple = false;
        if (c == '^') { at++; add(R_START); return; }
        if (c == '$') { at++; add(R_END); return; }
        if (c == '(') {
            if (jsLowStack()) { bad("nested too deeply"); return; }
            at++;
            if (take('?')) {
                bool behind = false;
                if (take(':')) { alternatives(back); if (!take(')')) bad(") is missing"); }
                else if (now() == '=' || now() == '!' || (now() == '<' && at + 1 < n && (t[at + 1] == '=' || t[at + 1] == '!'))) {
                    behind = take('<');
                    bool neg = now() == '!';
                    at++;
                    uint32_t k = add(R_LOOK);
                    if (!problem) re.steps[k].neg = neg;
                    int g = re.groups;
                    alternatives(behind);
                    add(R_MATCH);
                    if (problem) return;
                    re.steps[k].x = re.stepN;
                    re.steps[k].y = static_cast<uint32_t>(g); re.steps[k].z = static_cast<uint32_t>(re.groups);
                    if (!take(')')) bad(") is missing");
                    if (behind) return;
                } else if (take('<')) {
                    Group g = {nullptr, nullptr, 0, re.groups};
                    readName(&g.name, &g.len);
                    Group* l = static_cast<Group*>(krealloc(re.names, (re.nameN + 1) * sizeof(Group)));
                    if (!l || !g.name) { kfree(g.name); bad("too large"); return; }
                    re.names = l;
                    l[re.nameN++] = g;
                    capture(back);
                } else {
                    bool i = false, on = true; // (?i:...)
                    while (now() == 'i' || now() == 'm' || now() == 's' || now() == '-') { if (now() == '-') on = false; else if (now() == 'i') i = on; at++; }
                    if (!take(':')) { bad("invalid group"); return; }
                    bool was = icase;
                    if (i) icase = true;
                    alternatives(back);
                    icase = was;
                    if (!take(')')) bad(") is missing");
                }
            } else capture(back);
        } else if (c == '\\') {
            at++;
            c = now();
            if (!more()) { bad("a backslash at the end"); return; }
            if (c == 'b' || c == 'B') { at++; add(c == 'b' ? R_WORD : R_NOTWORD); return; }
            if (c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S' || (u && (c == 'p' || c == 'P'))) { at++; uint32_t s = newSet(); if (problem) return; if ((c | 32) == 'p') property(re.sets[s], c == 'P'); else kind(re.sets[s], c); add(R_SET, s, icase, back); simple = true; }
            else if (c >= '1' && c <= '9') {
                uint32_t was = at;
                int v = 0;
                while (now() >= '0' && now() <= '9' && v < 10000) v = v * 10 + (t[at++] - '0');
                if (v <= countGroups()) add(R_BACK, static_cast<uint32_t>(v), icase, back);
                else if (u) { bad("a group that does not exist"); return; }
                else { at = was; uint32_t k = c >= '8' ? t[at++] : escape(false); add(R_CHAR, icase ? jsLower(k) : k, icase, back); simple = true; }
            } else if (c == 'k' && (u || (countGroups(), named))) {
                at++;
                if (!take('<')) { bad("invalid group name"); return; }
                uint16_t* name; uint32_t len;
                readName(&name, &len);
                // The group may come later: found by reading ahead.
                int number = 0, k = 0;
                bool in = false;
                for (uint32_t i = 0; i < n && name && !number; i++) {
                    if (t[i] == '\\') { i++; continue; }
                    if (t[i] == '[') in = true; else if (t[i] == ']') in = false;
                    if (t[i] != '(' || in) continue;
                    if (i + 1 >= n || t[i + 1] != '?') { k++; continue; }
                    if (i + 3 < n && t[i + 2] == '<' && t[i + 3] != '=' && t[i + 3] != '!') { k++; if (i + 3 + len < n && t[i + 3 + len] == '>' && memcmp(t + i + 3, name, len * 2) == 0) number = k; }
                }
                kfree(name);
                if (!number) { bad("a group that does not exist"); return; }
                add(R_BACK, static_cast<uint32_t>(number), icase, back);
            } else { uint32_t k = escape(false); add(R_CHAR, icase ? jsLower(k) : k, icase, back); simple = true; }
        } else if (c == '[') { at++; uint32_t s = set(); add(R_SET, s, icase, back); simple = true; }
        else if (c == '.') { at++; add(re.flags & RF_ALL ? R_ALL : R_ANY, 0, 0, back); simple = true; }
        else if (c == '*' || c == '+' || c == '?') { bad("nothing to repeat"); return; }
        else if (u && (c == '{' || c == '}' || c == ']')) { bad("unexpected bracket"); return; }
        else { uint32_t k = point(); add(R_CHAR, icase ? jsLower(k) : k, icase, back); simple = true; }
        if (problem) return;
        // How often?
        uint32_t least = 1, most = 1;
        c = now();
        if (c == '*') { least = 0; most = ENDLESS; at++; }
        else if (c == '+') { most = ENDLESS; at++; }
        else if (c == '?') { least = 0; at++; }
        else if (c == '{') {
            uint32_t was = at++;
            auto num = [&](uint32_t* v) { if (!(now() >= '0' && now() <= '9')) return false; uint64_t k = 0; while (now() >= '0' && now() <= '9') { k = k * 10 + static_cast<uint32_t>(t[at++] - '0'); if (k > ENDLESS) k = ENDLESS; } *v = static_cast<uint32_t>(k); return true; };
            bool ok = num(&least);
            most = least;
            if (ok && take(',')) if (!num(&most)) most = ENDLESS;
            if (!ok || !take('}')) { if (u) { bad("invalid repeat"); return; } at = was; if (at == n) return; least = most = 1; if (now() == '{') { /* a plain { follows */ } return; }
            if (least > most) { bad("numbers out of order"); return; }
        } else return;
        bool greedy = !take('?');
        uint32_t len = re.stepN - from;
        if (!len) return;
        if (simple && len == 1) { // no list of ways for each round
            Step s = re.steps[from];
            re.steps[from] = {R_LOOP, back, greedy, 0, least, most, 0};
            re.stepN = from + 1;
            uint32_t k = add(s.op);
            if (!problem) re.steps[k] = s;
            return;
        }
        // [COUNT slot=0] top: SPLIT end | MARK CLEAR body MOVED | NEXT top
        bool counted = !(least == 0 && (most == ENDLESS || most == 1)) && !(least == 1 && most == ENDLESS && false);
        uint32_t room = counted ? 5 : 4;
        for (uint32_t i = 0; i < room + 2; i++) add(R_JMP);
        if (problem) return;
        re.stepN -= 2;
        uint32_t before = counted ? 4 : 3;
        for (uint32_t i = from + len; i-- > from;) { re.steps[i + before] = re.steps[i]; if (jumps(re.steps[i + before])) re.steps[i + before].x += before; }
        uint32_t k = from, end = from + len + before + 1;
        uint32_t mark = static_cast<uint32_t>(re.slots++);
        if (counted) {
            uint32_t slot = static_cast<uint32_t>(re.slots++);
            re.steps[k++] = {R_COUNT, 0, 1, 0, slot, 0, 0};
            // NEXT decides: x = where to leave to; y = index of the limits in the step behind it
            re.steps[k] = {R_NEXT, 0, greedy, 0, end, slot, 0};
            k++;
            re.steps[k++] = {R_MARK, 0, 1, 0, mark, least, most};
            re.steps[k++] = {R_CLEAR, 0, 1, 0, static_cast<uint32_t>(first), static_cast<uint32_t>(re.groups), 0};
            re.steps[end - 1] = {R_MOVED, 0, 1, 1, mark, from + 1, slot};
        } else {
            re.steps[k++] = {static_cast<uint8_t>(greedy ? R_SPLIT : R_SPLITL), 0, 1, 0, end, 0, 0};
            re.steps[k++] = {R_MARK, 0, 1, 0, mark, 0, 0};
            re.steps[k++] = {R_CLEAR, 0, 1, 0, static_cast<uint32_t>(first), static_cast<uint32_t>(re.groups), 0};
            re.steps[end - 1] = {R_MOVED, 0, 1, 0, mark, most == 1 ? end : from, most == 1};
        }
        re.stepN = end;
    }
    static const uint32_t ENDLESS = 0x7FFFFFFF;
    void capture(bool back) {
        uint32_t g = static_cast<uint32_t>(re.groups++);
        add(R_SAVE, g * 2 + (back ? 1 : 0));
        alternatives(back);
        add(R_SAVE, g * 2 + (back ? 0 : 1));
        if (!take(')')) bad(") is missing");
    }
};
// R_MOVED jumps to an absolute step in y: jumps() does not know it, so it is relative to nothing that moves...
// ...which is why terms() and alternatives() are followed by this pass: y is set from the matching loop head.
static void settle(Regex& re) {
    // Each loop ends with R_MOVED; its head is the step whose x names the step behind it.
    for (uint32_t i = 0; i < re.stepN; i++) {
        Step& s = re.steps[i];
        if ((s.op == R_SPLIT || s.op == R_SPLITL || s.op == R_NEXT) && s.x > i && s.x <= re.stepN && re.steps[s.x - 1].op == R_MOVED && i + 1 < re.stepN && re.steps[i + 1].op == R_MARK && re.steps[i + 1].x == re.steps[s.x - 1].x) {
            Step& m = re.steps[s.x - 1];
            m.y = s.op != R_NEXT && m.z == 1 ? s.x : i; // z: at most once, so on it goes behind the loop
        }
    }
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
struct Way { uint32_t step, pos; int32_t low; };  // step & RESTORE: slot `step` gets `pos` back; low >= 0: give one back until there
static const uint32_t RESTORE = 0x80000000, STEPBACK = 0x40000000;
struct Runner {
    Vm& vm; const Regex& re; const Str* s; int32_t* slot; Way* ways; uint32_t wayN, wayCap; uint32_t work; bool failed;
    bool u;
    bool push(uint32_t step, uint32_t pos, int32_t low = -1) {
        if (wayN == wayCap) { uint32_t cap = wayCap ? wayCap * 2 : 256; Way* w = cap > 8u << 20 ? nullptr : static_cast<Way*>(krealloc(ways, cap * sizeof(Way))); if (!w) { failed = true; jsThrow(vm, E_RANGE, "the regular expression needs too much memory"); return false; } ways = w; wayCap = cap; }
        ways[wayN++] = {step, pos, low};
        return true;
    }
    bool set(uint32_t i, int32_t v) { if (slot[i] == v) return true; if (!push(RESTORE | i, static_cast<uint32_t>(slot[i]))) return false; slot[i] = v; return true; }
    static bool word(uint32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
    static bool isLine(uint32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }
    static bool inSet(const Set& k, uint32_t c) { if (c < 256) return k.low[c / 32] >> (c % 32) & 1; for (uint32_t i = 0; i < k.n; i++) if (c >= k.r[i].from && c <= k.r[i].to) return true; return false; }
    bool one(const Step& k, uint32_t& pos) { // one character; moves on if it fits
        uint32_t c, by = 1;
        if (k.back) {
            if (!pos) return false;
            c = s->at(pos - 1);
            if (u && c >= 0xDC00 && c < 0xE000 && pos > 1 && s->at(pos - 2) >= 0xD800 && s->at(pos - 2) < 0xDC00) { c = 0x10000 + ((s->at(pos - 2) - 0xD800u) << 10) + (c - 0xDC00); by = 2; }
        } else {
            if (pos >= s->n) return false;
            c = s->at(pos);
            if (u && c >= 0xD800 && c < 0xDC00 && pos + 1 < s->n && s->at(pos + 1) >= 0xDC00 && s->at(pos + 1) < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (s->at(pos + 1) - 0xDC00u); by = 2; }
        }
        bool ok;
        switch (k.op) {
            case R_CHAR: ok = c == k.x || (k.y && jsLower(c) == k.x); break;
            case R_ANY: ok = !isLine(c); break;
            case R_ALL: ok = true; break;
            default: { const Set& q = re.sets[k.x]; ok = (inSet(q, c) || (k.y && (inSet(q, jsLower(c)) || inSet(q, jsUpper(c))))) != q.inverted; }
        }
        if (ok) pos = k.back ? pos - by : pos + by;
        return ok;
    }
    bool run(uint32_t at, uint32_t pos, uint32_t* end) {
        uint32_t base = wayN;
        for (;;) {
            const Step& k = re.steps[at];
            bool ok = true;
            switch (k.op) {
                case R_CHAR: case R_ANY: case R_ALL: case R_SET: ok = one(k, pos); at++; break;
                case R_SPLIT: if (!push(k.x, pos)) return false; at++; break;
                case R_SPLITL: if (!push(at + 1, pos)) return false; at = k.x; break;
                case R_JMP: at = k.x; break;
                case R_SAVE: if (!set(k.x, static_cast<int32_t>(pos))) return false; at++; break;
                case R_CLEAR: for (uint32_t i = k.x * 2; i < k.y * 2; i++) if (!set(i, -1)) return false; at++; break;
                case R_START: ok = !pos || (re.flags & RF_LINES && isLine(s->at(pos - 1))); at++; break;
                case R_END: ok = pos == s->n || (re.flags & RF_LINES && isLine(s->at(pos))); at++; break;
                case R_WORD: case R_NOTWORD: ok = ((pos && word(s->at(pos - 1))) != (pos < s->n && word(s->at(pos)))) == (k.op == R_WORD); at++; break;
                case R_BACK: {
                    int32_t a = slot[k.x * 2], b = slot[k.x * 2 + 1];
                    at++;
                    if (a < 0 || b < 0) break;
                    uint32_t len = static_cast<uint32_t>(b - a);
                    if (k.back ? pos < len : s->n - pos < len) { ok = false; break; }
                    uint32_t from = k.back ? pos - len : pos;
                    for (uint32_t i = 0; i < len && ok; i++) { uint32_t x = s->at(static_cast<uint32_t>(a) + i), y = s->at(from + i); ok = x == y || (k.y && jsLower(x) == jsLower(y)); }
                    if (ok) pos = k.back ? pos - len : pos + len;
                    break;
                }
                case R_LOOK: {
                    if (jsLowStack()) { failed = true; jsThrow(vm, E_RANGE, "too much recursion"); return false; }
                    uint32_t mark = wayN, e;
                    bool hit = run(at + 1, pos, &e);
                    if (failed) return false;
                    if (k.neg) { while (wayN > mark) { Way w = ways[--wayN]; if (w.step & RESTORE) slot[w.step & ~RESTORE] = static_cast<int32_t>(w.pos); } }
                    ok = hit != (k.neg != 0);
                    at = k.x;
                    break;
                }
                case R_MATCH: { // other ways inside do not count any more, but what they would restore does
                    uint32_t to = base;
                    for (uint32_t i = base; i < wayN; i++) if (ways[i].step & RESTORE) ways[to++] = ways[i];
                    wayN = to;
                    *end = pos;
                    return true;
                }
                case R_LOOP: {
                    const Step& what = re.steps[at + 1];
                    uint32_t n = 0;
                    while (n < k.x) { if (!one(what, pos)) { ok = false; break; } n++; }
                    if (!ok) break;
                    if (!k.greedy) { if (n < k.y && !push(at | STEPBACK, pos, static_cast<int32_t>(n))) return false; at += 2; break; } // later: one more
                    uint32_t low = pos;
                    if (what.op == R_ALL && !u && !what.back && k.y == 0x7FFFFFFF) pos = s->n;
                    else while (n < k.y && one(what, pos)) n++;
                    if (pos != low && !push(at | STEPBACK, pos, static_cast<int32_t>(low))) return false;
                    at += 2;
                    break;
                }
                case R_COUNT: if (!set(k.x, 0)) return false; at++; break;
                case R_NEXT: {
                    const Step& m = re.steps[at + 1]; // limits
                    uint32_t n = static_cast<uint32_t>(slot[k.y]);
                    if (n < m.y) { at++; break; }
                    if (n >= m.z) { at = k.x; break; }
                    if (k.greedy) { if (!push(k.x, pos)) return false; at++; } else { if (!push(at + 1, pos)) return false; at = k.x; }
                    break;
                }
                case R_MARK: if (!set(k.x, static_cast<int32_t>(pos))) return false; at++; break;
                case R_MOVED: {
                    bool same = slot[k.x] == static_cast<int32_t>(pos);
                    if (k.neg) { int32_t n = slot[k.z] + 1; if (!set(k.z, n)) return false; if (same && static_cast<uint32_t>(n) >= re.steps[k.y + 1].y) { ok = false; break; } }
                    else if (same) { ok = false; break; } // a round without progress leads nowhere new
                    at = k.y;
                    break;
                }
                default: ok = false;
            }
            if (ok) continue;
            // Back to the last other way
            for (;;) {
                if (wayN == base) return false;
                Way& w = ways[wayN - 1];
                if (w.step & RESTORE) { slot[w.step & ~RESTORE] = static_cast<int32_t>(w.pos); wayN--; continue; }
                if (++work > 200000) { work = 0; if (vm.tick && vm.tick(vm)) { vm.killed = vm.thrown = true; failed = true; return false; } }
                if (w.step & STEPBACK) {
                    uint32_t head = w.step & ~STEPBACK;
                    const Step &l = re.steps[head], &what = re.steps[head + 1];
                    pos = w.pos;
                    at = head + 2;
                    if (l.greedy) {
                        if (what.back) { pos++; if (u && pos < s->n && s->at(pos) >= 0xDC00 && s->at(pos) < 0xE000 && s->at(pos - 1) >= 0xD800 && s->at(pos - 1) < 0xDC00) pos++; }
                        else { pos--; if (u && pos > static_cast<uint32_t>(w.low) && s->at(pos) >= 0xDC00 && s->at(pos) < 0xE000 && s->at(pos - 1) >= 0xD800 && s->at(pos - 1) < 0xDC00) pos--; }
                        if (pos == static_cast<uint32_t>(w.low)) wayN--; else w.pos = pos;
                    } else {
                        if (!one(what, pos)) { wayN--; continue; }
                        if (static_cast<uint32_t>(++w.low) >= l.y) wayN--; else w.pos = pos;
                    }
                    break;
                }
                at = w.step; pos = w.pos;
                wayN--;
                break;
            }
        }
    }
};

// ---------------------------------------------------------------------------
// For the rest of the engine
// ---------------------------------------------------------------------------
static Regex* g_known[64]; // compiled ones, whoever made them
static Regex* compile(Vm& vm, const Str* text, uint8_t flags) {
    uint32_t h = flags;
    for (uint32_t i = 0; i < text->n; i++) h = h * 31 + text->at(i);
    Regex*& known = g_known[h % 64];
    if (known && known->flags == flags && known->textN == text->n) { bool same = true; for (uint32_t i = 0; i < text->n && same; i++) same = known->text[i] == text->at(i); if (same) { known->refs++; return known; } }
    Regex* r = static_cast<Regex*>(kmallocAny(sizeof(Regex)));
    if (!r) { jsThrow(vm, E_RANGE, "out of memory"); return nullptr; }
    memset(r, 0, sizeof(*r));
    r->refs = 1;
    r->flags = flags;
    r->text = static_cast<uint16_t*>(kmallocAny(text->n * 2u + 2));
    if (!r->text) { freeRegex(r); jsThrow(vm, E_RANGE, "out of memory"); return nullptr; }
    r->textN = text->n;
    for (uint32_t i = 0; i < text->n; i++) r->text[i] = text->at(i);
    r->groups = 1;
    r->slots = 0;
    Maker m = {*r, r->text, r->textN, 0, (flags & RF_UNICODE) != 0, (flags & RF_ICASE) != 0};
    r->slots = 2 * (m.countGroups() + 1);
    m.alternatives(false);
    if (!m.problem && m.at < m.n) m.problem = "unexpected )";
    m.add(R_MATCH);
    if (m.problem) { Buffer b; jsAddText(text, b); jsThrow(vm, E_SYNTAX, "invalid regular expression /%s/: %s", b.text(), m.problem); b.release(); freeRegex(r); return nullptr; }
    settle(*r);
    freeRegex(known);
    known = r;
    r->refs++;
    return r;
}
JsV jsRegex(Vm& vm, Str* text, Str* flags) {
    uint8_t fl = 0;
    jsFlat(vm, flags); jsFlat(vm, text);
    for (uint32_t i = 0; i < flags->n; i++) {
        uint16_t c = flags->at(i);
        uint8_t f = c == 'g' ? RF_GLOBAL : c == 'i' ? RF_ICASE : c == 'm' ? RF_LINES : c == 's' ? RF_ALL : c == 'u' || c == 'v' ? RF_UNICODE : c == 'y' ? RF_STICKY : c == 'd' ? RF_INDICES : 0;
        if (!f || fl & f) return jsThrow(vm, E_SYNTAX, "invalid flags of a regular expression");
        fl |= f;
    }
    Regex* r = compile(vm, text, fl);
    if (!r) return UNDEF;
    Obj* o = jsObject(vm, vm.protos[PR_REGEXP], O_REGEXP);
    if (vm.thrown) { freeRegex(r); return UNDEF; }
    o->host.p = r; o->host.v = of(text); o->host.w = of(flags);
    jsDefine(vm, o, of(vm.at.lastIndex_), ofInt(0), P_WRITE);
    return of(o);
}
uint8_t jsRegexFlags(Obj* o) { return static_cast<Regex*>(o->host.p)->flags; }
void jsMarkRegex(Vm& vm, Obj* o) { jsMark(vm, o->host.v); jsMark(vm, o->host.w); }
void jsDropRegex(Obj* o) { freeRegex(static_cast<Regex*>(o->host.p)); }
int jsRegexGroups(Obj* o) { return static_cast<Regex*>(o->host.p)->groups; }
bool jsRegexFind(Vm& vm, Obj* o, const Str* s, uint32_t from, bool sticky, int32_t* found) { // found: 2 per group, -1 = not there
    Regex* re = static_cast<Regex*>(o->host.p);
    if (from > s->n) return false;
    int32_t small[64];
    int32_t* slot = re->slots <= 64 ? small : static_cast<int32_t*>(kmallocAny(static_cast<size_t>(re->slots) * 4));
    if (!slot) { jsThrow(vm, E_RANGE, "out of memory"); return false; }
    Runner r = {vm, *re, s, slot, nullptr, 0, 0, 0, false, (re->flags & RF_UNICODE) != 0};
    re->refs++;
    const Step& first = re->steps[0];
    bool hit = false;
    for (uint32_t at = from; at <= s->n && !r.failed; at++) {
        if (first.op == R_CHAR && !first.y && !sticky) { // straight to the next place it can begin
            if (first.x > 0xFFFF) { while (at < s->n && s->at(at) != 0xD800 + ((first.x - 0x10000) >> 10)) at++; }
            else if (!(s->a & S_WIDE)) { if (first.x > 255) break; while (at < s->n && s->narrow()[at] != first.x) at++; }
            else while (at < s->n && s->wide()[at] != first.x) at++;
            if (at >= s->n) break;
        }
        for (int i = 0; i < re->slots; i++) slot[i] = -1;
        r.wayN = 0;
        uint32_t end;
        if (r.run(0, at, &end)) { slot[0] = static_cast<int32_t>(at); slot[1] = static_cast<int32_t>(end); hit = true; break; }
        if (sticky || (first.op == R_START && !(re->flags & RF_LINES))) break;
        if (++r.work > 100000) { r.work = 0; if (vm.tick && vm.tick(vm)) { vm.killed = vm.thrown = true; break; } }
    }
    if (hit) for (int i = 0; i < re->groups * 2; i++) found[i] = slot[i | 1] < 0 ? -1 : slot[i];
    kfree(r.ways);
    if (slot != small) kfree(slot);
    freeRegex(re);
    return hit && !r.failed;
}
JsV jsRegexNames(Vm& vm, Obj* o, JsV* values) { // {name: value}
    Regex* re = static_cast<Regex*>(o->host.p);
    if (!re->nameN) return UNDEF;
    Obj* g = jsObject(vm, nullptr);
    for (uint32_t i = 0; i < re->nameN; i++) { JsV key = keyOf(jsAtom(vm, jsWide(vm, re->names[i].name, re->names[i].len))); JsV v = values[re->names[i].number]; if (v == UNDEF) { Desc d; if (jsOwn(vm, g, key, &d)) continue; } jsDefine(vm, g, key, v); }
    return of(g);
}
