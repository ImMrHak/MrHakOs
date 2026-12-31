// MrHakOS UEFI loader: \EFI\BOOT\GRUBX64.EFI, the name that shim (BOOTX64.EFI) starts. Shim is
// signed by Microsoft and checks our signature on this file (docs/DEVELOPMENT.md, Secure Boot).
// Without a key to sign with, this file is BOOTX64.EFI itself.
//
// Starts the 64-bit kernel without a menu, in the screen's own resolution. The
// kernel and the Wi-Fi firmware are inside this file. It hands over the same
// information as GRUB does (Multiboot2), so the kernel has one way in.
// If anything is unusual, or Esc is held, it starts GRUB beside it instead. GRUB would load any
// kernel, so with Secure Boot it stays off, and Esc means the safe start.
//
// Reference: UEFI specification 2.10, chapters 4, 7, 9 and 12.
#include <stdint.h>

#define EFI __attribute__((ms_abi))
typedef uint64_t Status;
typedef void* Handle;
struct Guid { uint32_t a; uint16_t b, c; uint8_t d[8]; };
static const Guid GOP = {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
static const Guid EDID_ACTIVE = {0xbd8c1056, 0x9f36, 0x44ec, {0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86}};
static const Guid EDID_FOUND = {0x1c0c34f6, 0xd380, 0x41fa, {0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa}};
static const Guid LOADED_IMAGE = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const Guid DEVICE_PATH = {0x09576e91, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const Guid FILE_SYSTEM = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const Guid GLOBAL = {0x8be4df61, 0x93ca, 0x11d2, {0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c}};
static const Guid ACPI_2 = {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
static const Guid ACPI_1 = {0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

struct Header { uint64_t signature; uint32_t revision, size, crc, reserved; };
struct MemoryRange { uint32_t type, pad; uint64_t start, virt, pages, attributes; };
struct Key { uint16_t scan, character; };
struct Input { EFI Status (*reset)(Input*, uint8_t); EFI Status (*read)(Input*, Key*); void* event; };
struct BootServices {
    Header header;
    void* tpl[2];
    EFI Status (*allocatePages)(int how, int type, uint64_t pages, uint64_t* at);
    EFI Status (*freePages)(uint64_t at, uint64_t pages);
    EFI Status (*getMemoryMap)(uint64_t* size, void* map, uint64_t* key, uint64_t* each, uint32_t* version);
    void *pool[2], *events[6], *protocols1[3];
    EFI Status (*handleProtocol)(Handle, const Guid*, void**);
    void *reserved, *protocols2;
    void* locateHandle;
    void* locateDevicePath;
    void* installConfiguration;
    EFI Status (*loadImage)(uint8_t policy, Handle parent, void* path, void* source, uint64_t size, Handle* image);
    EFI Status (*startImage)(Handle, uint64_t*, uint16_t**);
    void *exit, *unload;
    EFI Status (*exitBootServices)(Handle, uint64_t key);
    void* monotonic;
    EFI Status (*stall)(uint64_t microseconds);
    EFI Status (*setWatchdog)(uint64_t seconds, uint64_t code, uint64_t size, uint16_t* data);
    void *connect[2], *open[3], *perHandle;
    EFI Status (*locateHandleBuffer)(int how, const Guid*, void* key, uint64_t* count, Handle** list);
};
static_assert(__builtin_offsetof(BootServices, handleProtocol) == 152 && __builtin_offsetof(BootServices, loadImage) == 200 &&
              __builtin_offsetof(BootServices, exitBootServices) == 232 && __builtin_offsetof(BootServices, setWatchdog) == 256 &&
              __builtin_offsetof(BootServices, locateHandleBuffer) == 312, "UEFI layout");
struct Output { void* reset; EFI Status (*write)(Output*, const char16_t*); };
struct Runtime { Header header; void* other[6]; EFI Status (*getVariable)(const char16_t*, const Guid*, uint32_t*, uint64_t*, void*); };
struct File {
    uint64_t revision;
    EFI Status (*open)(File*, File**, const char16_t* name, uint64_t mode, uint64_t attributes);
    EFI Status (*close)(File*);
    void* erase;
    EFI Status (*read)(File*, uint64_t* size, void* to);
};
struct FileSystem { uint64_t revision; EFI Status (*openVolume)(FileSystem*, File**); };
struct SystemTable {
    Header header;
    uint16_t* vendor; uint32_t revision, pad;
    Handle inHandle; Input* in; Handle outHandle; Output* out; Handle errHandle; void* err;
    Runtime* runtime; BootServices* boot;
    uint64_t tables; struct { Guid id; void* table; }* table;
};
struct ModeInfo { uint32_t version, width, height, format, red, green, blue, other, perLine; };
struct Mode { uint32_t count, current; ModeInfo* info; uint64_t infoSize, base, size; };
struct Graphics {
    EFI Status (*query)(Graphics*, uint32_t mode, uint64_t* size, ModeInfo** info);
    EFI Status (*set)(Graphics*, uint32_t mode);
    void* blt;
    Mode* mode;
};
struct Edid { uint32_t size; uint8_t* data; };
struct LoadedImage { uint32_t revision; Handle parent; void* system; Handle device; void *path, *reserved; uint32_t optionSize; void* options; uint64_t base, size; };

// The files inside this one.
asm(".section .rdata,\"dr\"\n.balign 16\nkernel_start: .incbin \"" KERNEL64_BIN "\"\nkernel_end:\n"
    ".balign 16\nwifi_start: .incbin \"" WIFI_PACK "\"\nwifi_end:\n.text\n"
    // The last step runs from low memory: this file may lie above what the new
    // page tables cover. RDI, RSI: for the kernel; R8: tables; R9: segments; RAX: stack.
    "switch_start: mov %rax, %rsp\n mov %cr4, %rax\n and $~0x820080, %rax\n mov %rax, %cr4\n" // global pages, process tags, shadow stacks off
    "mov %r8, %cr3\n lgdt (%r9)\n pushq $0x08\n lea 1f(%rip), %rax\n pushq %rax\n lretq\n"
    "1: mov $0x10, %eax\n mov %eax, %ds\n mov %eax, %es\n mov %eax, %ss\n mov %eax, %fs\n mov %eax, %gs\n"
    "mov $0x100010, %eax\n jmp *%rax\nswitch_end:\n");
extern "C" const uint8_t kernel_start[], kernel_end[], wifi_start[], wifi_end[], switch_start[], switch_end[];

static const uint64_t KERNEL_AT = 0x100000, INFO = 0x500000, INFO_LIMIT = 0x510000;
static const uint32_t PAGE = 4096;

extern "C" void* memcpy(void* to, const void* from, unsigned long long n) {
    void* r = to;
    asm volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(n) :: "memory");
    return r;
}
extern "C" void* memset(void* to, int v, unsigned long long n) {
    void* r = to;
    asm volatile("rep stosb" : "+D"(to), "+c"(n) : "a"(v) : "memory");
    return r;
}
static bool same(const Guid& a, const Guid& b) {
    const uint64_t *x = reinterpret_cast<const uint64_t*>(&a), *y = reinterpret_cast<const uint64_t*>(&b);
    return x[0] == y[0] && x[1] == y[1];
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
// The panel's own size, from the first "detailed timing" of its description.
// Very large or fast panels keep it in a DisplayID block that follows.
// described: there is a description, even if the size is not in it.
static bool panelSize(BootServices* b, Handle h, uint32_t* w, uint32_t* height, bool* described) {
    static const Guid* const IDS[] = {&EDID_ACTIVE, &EDID_FOUND};
    for (const Guid* id : IDS) {
        Edid* e = nullptr;
        if (b->handleProtocol(h, id, reinterpret_cast<void**>(&e)) || !e || e->size < 128 || !e->data) continue;
        *described = true;
        const uint8_t* t = e->data + 54;
        if (t[0] || t[1]) {
            *w = t[2] | (t[4] & 0xF0u) << 4;
            *height = t[5] | (t[7] & 0xF0u) << 4;
            if (*w >= 640 && *height >= 400) return true;
        }
        for (uint32_t x = 128; x + 128 <= e->size; x += 128) {
            const uint8_t* d = e->data + x;
            if (d[0] != 0x70) continue;
            for (uint32_t i = 5; i + 3 + 20 <= 127; i += 3 + d[i + 2]) {
                if (!d[i] && !d[i + 2]) break;
                if ((d[i] != 0x03 && d[i] != 0x22) || d[i + 2] < 20) continue;
                *w = (d[i + 7] | static_cast<uint32_t>(d[i + 8]) << 8) + 1;
                *height = (d[i + 15] | static_cast<uint32_t>(d[i + 16]) << 8) + 1;
                if (*w >= 640 && *height >= 400) return true;
            }
        }
        *w = *height = 0;
    }
    return false;
}
static bool usable(const ModeInfo* m) { return m->format <= 2 && m->width >= 640 && m->height >= 400; }
static Graphics* chooseScreen(BootServices* b, SystemTable* st) {
    uint64_t n = 0;
    Handle* list = nullptr;
    if (b->locateHandleBuffer(2, &GOP, nullptr, &n, &list)) return nullptr;
    Graphics* best = nullptr;
    uint32_t w = 0, h = 0;
    bool described = false;
    for (uint64_t i = 0; i < n; i++) { // a screen that describes itself is a real one
        Graphics* g = nullptr;
        if (b->handleProtocol(list[i], &GOP, reinterpret_cast<void**>(&g)) || !g || !g->mode) continue;
        if (panelSize(b, list[i], &w, &h, &described)) { best = g; break; }
        if (!best || list[i] == st->outHandle) best = g;
    }
    if (!best) return nullptr;
    uint32_t choice = best->mode->current;
    // A screen that does not say its size: the firmware's own choice is right
    // unless it is one of the small or squarish sizes of firmware menus. With a
    // description but no size in it, the largest is the best guess.
    const ModeInfo* now = best->mode->info;
    if (!w && !described && usable(now) && now->width >= 1280 && now->width * 10 >= now->height * 14) return best->mode->base ? best : nullptr;
    uint64_t area = 0;
    bool exact = false;
    for (uint32_t i = 0; i < best->mode->count && !exact; i++) {
        ModeInfo* m = nullptr;
        uint64_t size = 0;
        if (best->query(best, i, &size, &m) || !m || !usable(m)) continue;
        if (w && m->width == w && m->height == h) { choice = i; exact = true; }
        // Without a match: the largest that is not larger than the panel.
        else if ((!w || (m->width <= w && m->height <= h)) && static_cast<uint64_t>(m->width) * m->height > area) { area = static_cast<uint64_t>(m->width) * m->height; choice = i; }
    }
    if (choice != best->mode->current) best->set(best, choice);
    return best->mode->base && usable(best->mode->info) ? best : nullptr;
}

// ---------------------------------------------------------------------------
// GRUB, for everything unusual
// ---------------------------------------------------------------------------
static bool g_secure;
static Status startGrub(Handle self, SystemTable* st, char why) {
    BootServices* b = st->boot;
    // Shown on a serial cable, if there is one.
    asm volatile("outb %0, %1" :: "a"(why), "Nd"(static_cast<uint16_t>(0x3F8)));
    if (g_secure) {
        static char16_t text[] = u"\r\nMrHakOS cannot start on this PC with Secure Boot on (?). Switch it off in the firmware setup.\r\n";
        for (char16_t& c : text) if (c == '?') c = static_cast<char16_t>(why);
        if (st->out) st->out->write(st->out, text);
        b->stall(10000000);
        return 1;
    }
    LoadedImage* me = nullptr;
    uint8_t* path = nullptr;
    if (b->handleProtocol(self, &LOADED_IMAGE, reinterpret_cast<void**>(&me)) || b->handleProtocol(me->device, &DEVICE_PATH, reinterpret_cast<void**>(&path))) return 1;
    static const char16_t FILE[] = u"\\EFI\\BOOT\\GRUBFULL.EFI";
    static uint8_t full[1024];
    uint32_t n = 0;
    while (path[n] != 0x7F && n < 900) n += path[n + 2] | path[n + 3] << 8;
    if (n >= 900) return 1;
    memcpy(full, path, n);
    full[n] = 4; full[n + 1] = 4; // "file path"
    full[n + 2] = static_cast<uint8_t>(sizeof(FILE) + 4); full[n + 3] = 0;
    memcpy(full + n + 4, FILE, sizeof(FILE));
    n += static_cast<uint32_t>(sizeof(FILE)) + 4;
    full[n] = 0x7F; full[n + 1] = 0xFF; full[n + 2] = 4; full[n + 3] = 0;
    Handle grub = nullptr;
    Status s = b->loadImage(0, self, full, nullptr, 0, &grub);
    return s ? s : b->startImage(grub, nullptr, nullptr);
}

// ---------------------------------------------------------------------------
// What revocation lists know this file by (shim, SBAT.md): the number goes up when older versions must not start any more.
extern "C" { __attribute__((used, section(".sbat"))) extern const char sbat[] =
    "sbat,1,SBAT Version,sbat,1,https://github.com/rhboot/shim/blob/main/SBAT.md\n"
    "mrhakos,1,MrHakOS,mrhakos,1,https://github.com/ImMrHak/MrHakOs\n"; }

// Whether this lies on a stick or on a hard disk: the installer writes it into a small file
// (markPlace in install.cpp), as this one is signed. The file is not, so it can only choose
// between the two words that are here.
static const char SAFE[] = " mrhakos.nousb mrhakos.nonet mrhakos.nogpu mrhakos.nopad mrhakos.nokeep mrhakos.noacpi";
static char g_words[256];
static uint32_t g_wordsSize;            // with the zero at the end
static void addWord(const char* w) { while (*w) g_words[g_wordsSize++] = *w++; }
static bool onDisk(BootServices* b, Handle device) {
    FileSystem* fs = nullptr;
    File *root = nullptr, *f = nullptr;
    char text[18] = {}; // "mrhakos.from=disk "
    uint64_t n = sizeof(text);
    if (b->handleProtocol(device, &FILE_SYSTEM, reinterpret_cast<void**>(&fs)) || !fs || fs->openVolume(fs, &root) || !root) return false;
    const bool ok = !root->open(root, &f, u"\\boot\\place.txt", 1, 0) && f && !f->read(f, &n, text) && n == sizeof(text);
    if (f) f->close(f);
    root->close(root);
    return ok && text[12] == '=' && text[13] == 'd' && text[14] == 'i' && text[15] == 's' && text[16] == 'k';
}
static bool secureBoot(SystemTable* st) {
    uint8_t on = 0;
    uint64_t size = 1;
    return !st->runtime->getVariable(u"SecureBoot", &GLOBAL, nullptr, &size, &on) && on == 1;
}
static uint8_t g_map[65536] __attribute__((aligned(16)));
static uint32_t* g_out;
static void tag(uint32_t type, uint32_t size) { g_out[0] = type; g_out[1] = size; }
static void endTag() { g_out += ((g_out[1] + 7) & ~7u) / 4; }
static uint32_t kindOf(uint32_t type) {
    // 1 loader code, 2 loader data: this file and the page tables, still needed.
    return type == 3 || type == 4 || type == 7 ? 1 : type == 9 ? 3 : type == 10 ? 4 : 2;
}

extern "C" EFI Status efi_main(Handle self, SystemTable* st) {
    BootServices* b = st->boot;
    b->setWatchdog(0, 0, 0, nullptr);
    g_secure = secureBoot(st);
    bool safe = false;
    Key key = {};
    for (int i = 0; i < 12 && st->in; i++) { // a quarter of a second to press Esc
        while (!st->in->read(st->in, &key)) if (key.scan == 0x17) { if (!g_secure) return startGrub(self, st, 'a'); safe = true; }
        b->stall(20000);
    }

    uint64_t cr4, stack;
    asm volatile("mov %%cr4, %0; mov %%rsp, %1" : "=r"(cr4), "=r"(stack));
    LoadedImage* me = nullptr;
    // What must survive until the kernel runs may not lie where it goes.
    if (cr4 & 1u << 12 || b->handleProtocol(self, &LOADED_IMAGE, reinterpret_cast<void**>(&me)) || me->base < INFO_LIMIT || stack < INFO_LIMIT) return startGrub(self, st, 'b');
    addWord("mrhakos.uefi mrhakos.from=");
    addWord(onDisk(b, me->device) ? "disk" : "stick");
    if (g_secure) addWord(" mrhakos.secure");
    if (safe) addWord(SAFE);
    g_wordsSize++;
    // Page tables (18), a table of segments and the Wi-Fi firmware.
    uint64_t wifi = static_cast<uint64_t>(wifi_end - wifi_start), pages = 19 + (wifi + PAGE - 1) / PAGE, room = 0xFFFFFFFF;
    if (b->allocatePages(1, 1, pages, &room)) return startGrub(self, st, 'c');
    if (room < INFO_LIMIT) { b->freePages(room, pages); return startGrub(self, st, 'd'); }
    Graphics* g = chooseScreen(b, st);
    if (!g) { b->freePages(room, pages); return startGrub(self, st, 'e'); }

    uint64_t* tables = reinterpret_cast<uint64_t*>(room); // the first 16 GiB, one to one
    memset(tables, 0, 19 * PAGE);
    tables[0] = (room + PAGE) | 3;
    for (uint64_t i = 0; i < 16; i++) tables[512 + i] = (room + (2 + i) * PAGE) | 3;
    for (uint64_t i = 0; i < 16 * 512; i++) tables[1024 + i] = i << 21 | 0x83;
    uint64_t* gdt = tables + 18 * 512;
    gdt[1] = 0x00af9a000000ffff;
    gdt[2] = 0x00af92000000ffff;
    memcpy(tables + 19 * 512, wifi_start, wifi);
    uint8_t* gdtr = reinterpret_cast<uint8_t*>(gdt + 4);
    uint64_t gdtAt = room + 18 * PAGE;
    gdtr[0] = 23; gdtr[1] = 0;
    memcpy(gdtr + 2, &gdtAt, 8);
    uint8_t* code = reinterpret_cast<uint8_t*>(gdt) + 64;
    memcpy(code, switch_start, static_cast<uint64_t>(switch_end - switch_start));

    const void* rsdp = nullptr;
    uint32_t rsdpSize = 0;
    for (uint64_t i = 0; i < st->tables; i++) {
        if (same(st->table[i].id, ACPI_2)) { rsdp = st->table[i].table; rsdpSize = 36; }
        else if (same(st->table[i].id, ACPI_1) && !rsdp) { rsdp = st->table[i].table; rsdpSize = 20; }
    }

    // Asking for the map can change it, so ask until leaving works.
    uint64_t size = 0, mapKey = 0, each = 0;
    uint32_t version = 0;
    bool checked = false, left = false;
    for (int i = 0; i < 8 && !left; i++) {
        size = sizeof(g_map);
        if (b->getMemoryMap(&size, g_map, &mapKey, &each, &version)) break;
        if (!checked) { // the kernel's place must be ordinary memory
            for (uint64_t at = 0; at < size; at += each) {
                const MemoryRange* r = reinterpret_cast<const MemoryRange*>(g_map + at);
                uint64_t end = r->start + r->pages * PAGE;
                if (r->start < INFO_LIMIT && end > KERNEL_AT && kindOf(r->type) != 1) { b->freePages(room, pages); return startGrub(self, st, 'f'); }
            }
            checked = true;
        }
        left = !b->exitBootServices(self, mapKey);
    }
    if (!left) return 1;
    asm volatile("cli");

    // ---- No firmware from here on ----
    memcpy(reinterpret_cast<void*>(KERNEL_AT), kernel_start, static_cast<uint64_t>(kernel_end - kernel_start));
    uint32_t* info = reinterpret_cast<uint32_t*>(INFO);
    info[-4] = 0x4B505746; // "FWPK": where the Wi-Fi firmware is (firmware.cpp)
    info[-3] = static_cast<uint32_t>(room + 19 * PAGE);
    info[-2] = 0; // the memory map says that this is in use
    g_out = info + 2;
    tag(1, 8 + g_wordsSize); memcpy(g_out + 2, g_words, g_wordsSize); endTag();
    const ModeInfo* m = g->mode->info;
    tag(8, 38);
    memcpy(g_out + 2, &g->mode->base, 8);
    g_out[4] = m->perLine * 4; g_out[5] = m->width; g_out[6] = m->height; g_out[7] = 32 | 1 << 8;
    auto position = [](uint32_t mask) { uint32_t n = 0; while (mask && !(mask & 1)) { mask >>= 1; n++; } return n; };
    uint32_t red = m->format == 0 ? 0 : m->format == 1 ? 16 : position(m->red), green = m->format == 2 ? position(m->green) : 8, blue = m->format == 0 ? 16 : m->format == 1 ? 0 : position(m->blue);
    g_out[8] = red | 8 << 8 | green << 16 | 8u << 24;
    g_out[9] = blue | 8 << 8;
    endTag();
    if (rsdp) { tag(rsdpSize == 36 ? 15 : 14, 8 + rsdpSize); memcpy(g_out + 2, rsdp, rsdpSize); endTag(); }
    uint32_t* mapTag = g_out;
    uint64_t* entry = reinterpret_cast<uint64_t*>(g_out + 4);
    uint64_t* last = nullptr;
    for (uint64_t at = 0; at < size; at += each) {
        const MemoryRange* r = reinterpret_cast<const MemoryRange*>(g_map + at);
        uint64_t kind = kindOf(r->type), length = r->pages * PAGE;
        if (last && last[2] == kind && last[0] + last[1] == r->start) { last[1] += length; continue; }
        if (reinterpret_cast<uint64_t>(entry) + 64 > INFO_LIMIT) break;
        entry[0] = r->start; entry[1] = length; entry[2] = kind;
        last = entry;
        entry += 3;
    }
    tag(6, static_cast<uint32_t>(reinterpret_cast<uint8_t*>(entry) - reinterpret_cast<uint8_t*>(mapTag)));
    g_out[2] = 24; g_out[3] = 0;
    endTag();
    tag(0, 8); endTag();
    info[0] = static_cast<uint32_t>(reinterpret_cast<uint8_t*>(g_out) - reinterpret_cast<uint8_t*>(info));
    info[1] = 0;

    register uint64_t r8 asm("r8") = room;
    register uint8_t* r9 asm("r9") = gdtr;
    asm volatile("jmp *%[go]" :: [go] "r"(code), "a"(room + 19 * PAGE), "D"(0x36D76289ull), "S"(INFO), "r"(r8), "r"(r9) : "memory");
    __builtin_unreachable();
}
