#include <touch.hpp>
#include <aml.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>

// Where the touchpad of an AMD laptop is. Its I2C controllers are no PCI devices, so only the
// firmware's programs know their place in memory; they also switch them on. Written from the
// ACPI Specification 6.5 (chapters 6.4, 7 and 9.1.1, resources, power and _DSM) and "HID over
// I2C protocol specification" 1.0, chapter 5. Runs in the task "power", as all these programs do.

PadPlace g_padPlace[4];
volatile int g_padPlaces = -1;
static int g_found = 0;

static void say(const char* text, AmlName* n) {
    char t[160], path[96];
    amlPath(n, path, sizeof(path));
    formatText(t, sizeof(t), "[touch] %s: %s\n", path, text);
    Serial::writeString(t);
}
static uint64_t number(const uint8_t* p, int bytes) { uint64_t v = 0; for (int i = 0; i < bytes; i++) v |= static_cast<uint64_t>(p[i]) << (8 * i); return v; }

// Shows the large entries of a list of resources: their kind, and the bytes behind the length.
template <class F> static void entries(const AmlRef& r, F look) {
    if (!r || r->type != A_BUF) return;
    for (uint32_t i = 0; i < r->len;) {
        const uint8_t t = r->data[i];
        if ((t & 0xF8) == 0x78) return;             // the end
        if (!(t & 0x80)) { i += 1u + (t & 7); continue; }
        if (r->len - i < 3) return;
        const uint32_t n = r->data[i + 1] | static_cast<uint32_t>(r->data[i + 2]) << 8;
        if (n > r->len - i - 3) return;
        if (look(t, r->data + i + 3, n)) return;
        i += 3 + n;
    }
}
static uint64_t placeOf(AmlName* controller) {
    uint64_t at = 0;
    const AmlRef r = amlAsk(controller, "_CRS");
    entries(r, [&](uint8_t kind, const uint8_t* d, uint32_t n) {
        if (kind == 0x86 && n >= 9) at = number(d + 1, 4);                      // fixed
        else if (kind == 0x85 && n >= 17) at = number(d + 1, 4);                // 32 bits, a range
        else if (kind == 0x87 && n >= 23 && !d[0]) at = number(d + 7, 4);       // an address space of 32 bits
        else if (kind == 0x8A && n >= 43 && !d[0]) at = number(d + 11, 8);      // and of 64
        return at != 0;
    });
    return at & 0xFFF ? 0 : at;
}
static void powerUp(AmlName* n) {
    const AmlRef needs = amlAsk(n, "_PR0");
    if (needs && needs->type == A_PKG) for (uint32_t i = 0; i < needs->len; i++) {
        const AmlRef& e = needs->item[i];
        if (e && e->type == A_PATH) amlAsk(amlFind(amlRoot(), reinterpret_cast<const char*>(e->data)), "_ON");
    }
    amlAsk(n, "_PS0");
}
static bool ofAmd(AmlName* n) { return amlHasId(n, "AMDI0010") || amlHasId(n, "AMD0010") || amlHasId(n, "HYGO0010"); }

static void lookAt(AmlName* n, void*) {
    AmlObj* o = amlHeld(n);
    if (g_found >= 4 || !o || o->type != A_DEVICE || n->same || !(amlHasId(n, "PNP0C50") || amlHasId(n, "ACPI0C50")) || !(amlStatus(n) & 1)) return;
    PadPlace p = {0, 0, 0};
    AmlName* bus = nullptr;
    const AmlRef r = amlAsk(n, "_CRS");
    entries(r, [&](uint8_t kind, const uint8_t* d, uint32_t size) {
        if (kind != 0x8E || size < 15 || d[2] != 1) return false;               // not a place on an I2C bus
        const uint32_t own = static_cast<uint32_t>(number(d + 7, 2)), name = 9 + own;
        const uint32_t a = static_cast<uint32_t>(number(d + 13, 2));
        if (own < 6 || name >= size || d[size - 1] || a < 8 || a > 0x77) return false;
        p.address = static_cast<uint8_t>(a);
        bus = amlFind(amlRoot(), reinterpret_cast<const char*>(d + name));
        return true;
    });
    if (!p.address) { say("a HID device without an address", n); return; }
    if (!bus) { say("its I2C controller is not in the tables", n); return; }
    if (amlHasId(bus, "AMDI0019")) { say("its I2C controller is shared with the security processor; there is no driver for that", n); return; }
    if (!ofAmd(bus)) return;                        // those of Intel are found on the PCI bus
    if (!(amlStatus(bus) & 1)) { say("its I2C controller is switched off", n); return; }
    p.bus = placeOf(bus);
    if (!p.bus) { say("its I2C controller has no place in memory", n); return; }
    powerUp(bus);
    powerUp(n);
    static const uint8_t HID_I2C[16] = {0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42, 0x55, 0x45, 0xAD, 0x05, 0xB3, 0x0A, 0x3D, 0x89, 0x38, 0xDE};
    AmlRef args[4] = {amlBytes(HID_I2C, 16), amlInt(1), amlInt(1), amlPack(0)};
    const uint64_t where = amlNumber(amlAsk(n, "_DSM", args, 4), 0x10000);
    p.where = where <= 0xFFFF ? static_cast<int>(where) : -1;
    char t[96];
    formatText(t, sizeof(t), "address %02x, description at %d, controller at %08x", p.address, p.where, static_cast<uint32_t>(p.bus));
    say(t, n);
    g_padPlace[g_found++] = p;
}
void touchAskFirmware(bool works) {
    if (works) amlEach(amlRoot(), lookAt, nullptr);
    g_padPlaces = g_found;              // now the driver may look
}
