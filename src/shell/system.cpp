#include <keep.hpp>
#include <power.hpp>
#include <stick.hpp>
#include <touch.hpp>
#include <gpu.hpp>
#include <desktop.hpp>
#include <install.hpp>
#include <erase.hpp>
#include <io.hpp>
#include <clock.hpp>
#include <cpu.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <kernel.hpp>
#include <memory.hpp>
#include <nettools.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <spoof.hpp>
#include <bluetooth.hpp>
#include <chime.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <usb.hpp>
#include <users.hpp>
#include <vga.hpp>
#include <wireless.hpp>

// The `sys` and `wifi` tools, and switching off.

Wireless g_wireless;
extern Vga* g_screen;           // kernel.cpp

// ---------------------------------------------------------------------------
// sys
// ---------------------------------------------------------------------------
static void showMemory(bool brief) {
    HeapStats h = heapStats();
    char used[16], total[16], installed[16], files[16];
    humanSize(used, sizeof(used), h.used);
    humanSize(total, sizeof(total), h.total);
    humanSize(installed, sizeof(installed), static_cast<uint64_t>(g_ramKiB) << 10);
    humanSize(files, sizeof(files), FileSystem::usage(g_fs.root()));
    outLabel("Memory");
    if (brief) { out("%s used of %s\n", used, installed); return; }
    char peak[16], left[16];
    humanSize(peak, sizeof(peak), h.peak);
    humanSize(left, sizeof(left), h.total - h.used);
    out("%s installed, %s usable\n", installed, total);
    outLabel("Used"); out("%s now, %s at most since the start\n", used, peak);
    outLabel("Free"); out("%s, also for files\n", left);
    outLabel("Files"); out("%s%s\n", files, FileSystem::usage(g_fs.root()) < 1024 ? " bytes" : "");
}
static int sysMemory(int, char**) { showMemory(false); return 0; }

static void showName() {
    outLabel("System"); out("MrHakOS %s, %s, by Mohamed Hakkou\n", MRHAKOS_VERSION, sizeof(void*) == 8 ? "64-bit" : "32-bit");
    outLabel("Name"); out("%s\n", shellGet("HOSTNAME"));
}
static void showSpeed() { uint32_t mhz = cpuSpeedMhz(); outLabel("Speed"); out("%u.%02u GHz now\n", mhz / 1000, mhz % 1000 / 10); }
static int sysProcessor(int, char**) {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    outLabel("Processor"); out("%s\n", cpuName());
    showSpeed();
    outLabel("Speed control"); out("%s\n", cpuSpeedControl());
    outLabel("Threads"); out("%u; this system runs on one of them, in %s mode\n", cpuThreads(), sizeof(void*) == 8 ? "64-bit" : "32-bit");
    outLabel("Can do"); out("%s%s%s%s\n", c & (1u << 25) ? "AES, " : "", c & (1u << 30) ? "hardware random numbers, " : "", c & (1u << 31) ? "virtual machine, " : "", d & (1u << 25) ? "SSE" : "basic instructions");
    outLabel("Timer"); out("%s\n", timerInterruptsLive() ? "interrupts" : "polling");
    return 0;
}
static int sysDevices(int, char**) {
    static const struct { uint8_t c, s; const char* name; } CLASSES[] = {{1, 1, "IDE storage"}, {1, 6, "SATA storage"}, {1, 8, "NVMe storage"}, {2, 0, "Ethernet"}, {2, 128, "Wireless or other network"},
        {3, 0, "Graphics"}, {3, 2, "Graphics"}, {4, 1, "Audio"}, {4, 3, "Audio"}, {6, 0, "Host bridge"}, {6, 1, "ISA bridge"}, {6, 4, "PCI bridge"}, {6, 128, "Bridge"}, {12, 3, "USB controller"}, {12, 5, "SMBus"}};
    out("\033[1mBuilt in\033[0m\n");
    for (uint32_t bus = 0; bus < 256 && !interruptRequested(); bus++) for (uint32_t dev = 0; dev < 32; dev++) {
        uint8_t functions = 1;
        for (uint8_t f = 0; f < functions; f++) {
            uint8_t b = static_cast<uint8_t>(bus), d = static_cast<uint8_t>(dev);
            uint16_t vendor = Pci::readConfig16(b, d, f, 0);
            if (vendor == 0xFFFF) continue;
            if (f == 0 && (Pci::readConfig8(b, d, 0, 0x0E) & 0x80)) functions = 8;
            uint8_t cls = Pci::readConfig8(b, d, f, 11), sub = Pci::readConfig8(b, d, f, 10);
            const char* name = "Device";
            for (auto& k : CLASSES) if (k.c == cls && k.s == sub) name = k.name;
            out("  %02x:%02x.%u  %04x:%04x  %s\n", bus, dev, f, vendor, Pci::readConfig16(b, d, f, 2), name);
        }
    }
    out("\033[1mUSB\033[0m\n");
    int status = usbList();
    out("\033[1mTouchpad\033[0m\n  %s\n", g_touchName ? g_touchName : "none that tells where the fingers are");
    out("\033[1mKeyboard\033[0m\n  %u key events by interrupt, %u by polling or USB\n", keyboardIrqScancodes(), keyboardPolledScancodes());
    return status;
}
static int sysGraphics(int, char**) {
    const GpuCard* c;
    const int n = gpuCards(&c);
    for (int i = 0; i < n; i++) out("  %02x:%02x.%u  %s %04x:%04x%s\n", c[i].bus, c[i].slot, c[i].function, gpuMaker(c[i].vendor), c[i].vendor, c[i].device, c[i].shows ? "  shows the screen" : "");
    if (!n) out("  No graphics card found.\n");
    out("  Drawing: %s\n", gpuState());
    uint32_t us[3];
    if (!deskMeasure(us)) return 0;
    out("  A whole picture to the screen: processor %u.%u ms", us[0] / 1000, us[0] / 100 % 10);
    if (gpuWorks()) out(", card %u.%u ms, of which the processor is busy %u.%u ms", us[1] / 1000, us[1] / 100 % 10, us[2] / 1000, us[2] / 100 % 10);
    out("\n");
    return 0;
}
static int sysIdentity(int argc, char** argv) {
    // sys identity [temp|perm|clear]
    if (argc > 1) {
        if (strcmp(argv[1], "temp") == 0 || strcmp(argv[1], "perm") == 0 || strcmp(argv[1], "clear") == 0) {
            static const SubCommand MODES[] = {
                {"temp", [](int, char**) { spoofSetTemporary(); out("Identity: a new one at every start.\n"); return 0; }, true},
                {"perm", [](int, char**) {
                    if (spoofSetPermanent()) out("Identity is permanent: stored on the disk and reused on every boot.\n");
                    else { err("sys identity: not possible here; this needs MrHakOS on its own disk image\n"); return 1; }
                    return 0; }, true},
                {"clear", [](int, char**) {
                    if (spoofClearPermanent()) out("Stored identity erased. Next boot generates a fresh one.\n");
                    else { err("sys identity: could not erase the disk sector\n"); return 1; }
                    return 0; }, true},
                {nullptr, nullptr, false}};
            return runSubCommand(MODES, argc, argv);
        }
        out("usage: sys identity [temp|perm|clear]\n");
        out("  temp   fresh random identity on every boot (default)\n");
        out("  perm   store this identity on the disk and reuse it every boot\n");
        out("  clear  erase the stored identity: a new one at every start\n");
        return 2;
    }
    const SystemSpoofProfile& p = getSpoofProfile();
    char mac[18];
    spoofFormatMac(p.mac, mac, sizeof(mac));
    out(getSpoofMode() == SPOOF_MODE_PERMANENT
            ? "Stored on disk, so this exact identity comes back on every boot.\n"
            : "Made up by itself at every start. MrHakOS and what runs in it show this one; the parts of the PC stay as they are.\n");
    outLabel("Lifetime"); out("%s\n", getSpoofMode() == SPOOF_MODE_PERMANENT ? "permanent (stored on the disk)" : "new at every start");
    char now[18];
    spoofFormatMac(g_net->getInfo().mac, now, sizeof(now)); // what is really on the wire or in the air
    outLabel("Network card"); if (!g_net->getInfo().rtl8139Present || !strcmp(now, mac)) out("%s (what the network sees)\n", mac); else out("%s is what the network sees now, not %s\n", now, mac);
    outLabel("Computer"); out("%s %s, serial %s\n", p.manufacturer, p.product, p.serial);
    outLabel("UUID"); out("%s\n", p.uuid);
    outLabel("Firmware"); out("%s %s (%s)\n", p.biosVendor, p.biosVersion, p.biosDate);
    outLabel("Processor"); out("%s, %u cores\n", p.cpuBrand, p.cpuCores);
    outLabel("Memory"); out("%s %s, serial %s\n", p.memoryManufacturer, p.memoryPartNumber, p.memorySerial);
    outLabel("Disk"); out("%s, serial %s\n", p.diskModel, p.diskSerial);
    outLabel("Board"); out("serial %s, chassis %s\n", p.boardSerial, p.chassisSerial);
    return 0;
}
static int sysSecurity(int, char**) {
    const KernelMemoryStatus& m = getKernelMemoryStatus();
    outLabel("Kernel code"); out("%s\n", verifyKernelWx() ? "cannot be changed, and data cannot run (W^X enforced, checked now)" : "W^X NOT enforced");
    outLabel("Interrupts"); out("tables are %s\n", m.idtSealed ? "sealed" : "writable");
    outLabel("Processor"); out("write protection %s, no-execute %s, SMEP %s, SMAP %s, UMIP %s\n", m.writeProtectEnabled ? "on" : "off", m.nxEnabled ? "on" : "off", m.smepEnabled ? "on" : "off", m.smapEnabled ? "on" : "off", m.umipEnabled ? "on" : "off");
    outLabel("Secure Boot"); out("%s\n", g_secureBoot ? "on: the firmware has checked this system before it started" : g_bootedUefi ? "off" : "not with this way of starting");
    outLabel("Spoof"); out(getSpoofMode() == SPOOF_MODE_PERMANENT
            ? "identity is permanent, stored on disk sector %u\n" : "identity is new at every start\n", SPOOF_SECTOR);
    return 0;
}
static int sysLog(int, char**) {
    const char *a, *b;
    uint32_t na, nb;
    Serial::readLog(&a, &na, &b, &nb);
    Buffer copy; // printing must not chase its own log
    copy.append(a, na);
    copy.append(b, nb);
    outBytes(copy.text(), copy.len);
    copy.release();
    return 0;
}
static int sysName(int argc, char** argv) {
    if (argc == 1) { out("%s\n", shellGet("HOSTNAME")); return 0; }
    if (argc > 2) return usageError("sys");
    if (needRoot("sys")) return 1;
    for (const char* p = argv[1]; *p; p++) if (!((lowerChar(*p) >= 'a' && lowerChar(*p) <= 'z') || (*p >= '0' && *p <= '9') || *p == '-') || p - argv[1] > 62) { err("sys: a name has only letters, digits and -\n"); return 1; }
    shellSet("HOSTNAME", argv[1]);
    Buffer b;
    appendFormat(b, "%s\n", argv[1]);
    g_fs.write("/etc/hostname", b.data, b.len);
    b.release();
    return 0;
}
static int sysBusy(int, char**) { // for finding what makes the system stutter
    TaskHold h[16];
    memcpy(h, taskHolds(), sizeof(h));
    int shown = 0;
    out("The longest times in which one task let no other run:\n");
    for (;; shown++) {
        TaskHold* best = nullptr;
        for (TaskHold& k : h) if (k.ms && (!best || k.ms > best->ms)) best = &k;
        if (!best) break;
        out("%7u ms  %-12s %6u s after the start, at %llx\n", best->ms, best->name, best->since / 1000, static_cast<unsigned long long>(best->at));
        best->ms = 0;
    }
    if (!shown) out("none longer than 40 ms\n");
    return 0;
}
static int cmdSys(int argc, char** argv) {
    static const SubCommand LIST[] = {{"memory", sysMemory, false}, {"processor", sysProcessor, false}, {"devices", sysDevices, false}, {"graphics", sysGraphics, false}, {"identity", sysIdentity, false}, {"security", sysSecurity, false},
        {"certificates", sysCertificates, false}, {"log", sysLog, false}, {"busy", sysBusy, false}, {"name", sysName, false}, {nullptr, nullptr, false}};
    if (argc > 1) return runSubCommand(LIST, argc, argv);
    uint32_t m = timerMillis() / 60000;
    const NetworkInfo& i = g_net->getInfo();
    showName();
    outLabel("Running for"); if (m >= 60) out("%u h %u min\n", m / 60, m % 60); else out("%u min\n", m);
    outLabel("Processor"); out("%s\n", cpuName());
    showMemory(true);
    outLabel("Screen");
    if (g_screen->graphical()) out("%u × %u, %d × %d letters\n", g_screen->pixelWidth(), g_screen->pixelHeight(), g_termCols, g_termRows); else out("text mode, %d × %d letters\n", g_termCols, g_termRows);
    outLabel("Network"); out("%s\n", i.ipAddress ? ipText(i.ipAddress) : i.rtl8139Present ? "not connected" : "no supported card");
    outLabel("Wireless");
    if (!g_wireless.detected()) out("none\n");
    else out("%s%s\n", g_wireless.device(0)->name, g_wireless.isConnected() ? ", connected" : g_wireless.device(0)->hasDriver ? ", ready" : ", no driver");
    outLabel("Tor"); out("%s\n", torModeActive() ? torModeReady() ? "on" : "starting" : "off");
    return 0;
}

// The short welcome above the first prompt.
void termGreeting() {
    char memory[16];
    humanSize(memory, sizeof(memory), static_cast<uint64_t>(g_ramKiB) << 10);
    const NetworkInfo& i = g_net->getInfo();
    out("\033[1;97mMrHakOS %s\033[0m  \033[90m%s, %s memory", MRHAKOS_VERSION, sizeof(void*) == 8 ? "64-bit" : "32-bit", memory);
    if (g_screen->graphical()) out(", %u × %u", g_screen->pixelWidth(), g_screen->pixelHeight());
    out("\033[0m\n");
    if (i.ipAddress) out("Network connected (%s).", ipText(i.ipAddress));
    else if (i.rtl8139Present) out("Network is starting.");
    else out("No network yet: see `net`.");
    out(" `help` shows what you can do, `tor on` hides your address.\n");
    Buffer b;
    g_fs.read("/etc/motd", b);
    outBytes(b.text(), b.len);
    b.release();
    out("\n");
}

// ---------------------------------------------------------------------------
// wifi
// ---------------------------------------------------------------------------
static Mutex g_wifiBusy; // one task at a time drives the card
static bool wifiWorks() {
    if (!g_wireless.detected()) { err("wifi: this computer has no wireless card. A phone with USB tethering also gives a connection.\n"); return false; }
    for (uint8_t i = 0; i < g_wireless.count(); i++) if (g_wireless.device(i)->hasDriver) return true;
    const WirelessDevice* d = g_wireless.device(0);
    err("wifi: %s: %s.\nTo get online anyway: connect a phone by cable and switch on USB tethering.\n", d->name, d->problem ? d->problem : "no driver");
    return false;
}
static void wifiNetworks() {
    static const char* const SECURITY[] = {"open", "WEP", "WPA", "WPA2", "WPA3"};
    for (uint8_t i = 0; i < g_wireless.apCount(); i++) {
        const AccessPoint* a = g_wireless.ap(i);
        int bars = a->rssi >= -55 ? 4 : a->rssi >= -67 ? 3 : a->rssi >= -78 ? 2 : 1;
        out("  %s%.*s\033[0m%.*s  %-32s  %-5s %s%s\n", bars > 2 ? "\033[92m" : bars == 2 ? "\033[93m" : "\033[91m", bars * 3, "▂▄▆█", 4 - bars, "    ",
            a->ssid[0] ? a->ssid : "(hidden)", SECURITY[a->security], a->channel > 14 ? "5 GHz" : "2.4 GHz", a->connected && g_wireless.isConnected() ? "  \033[1mconnected\033[0m" : a->refuse ? "  cannot be joined" : "");
    }
    if (!g_wireless.apCount()) out("  no networks in range\n");
}
static int wifiStatus(int, char**) {
    if (!g_wireless.detected()) return wifiWorks() ? 0 : 1;
    for (uint8_t i = 0; i < g_wireless.count(); i++) {
        const WirelessDevice* d = g_wireless.device(i);
        outLabel("Card"); out("%s (%04x:%04x)\n", d->name, d->vendorId, d->deviceId);
        outLabel("State"); out("%s\n", !d->hasDriver ? d->problem : g_wireless.isConnected() ? "connected" : "ready; `wifi scan` looks for networks");
    }
    if (g_wireless.apCount()) wifiNetworks();
    return 0;
}
static bool wifiSearch() {
    err("Looking for networks...\n");
    const char* why = g_wireless.scan();
    if (why) err("wifi: %s\n", why);
    return !why && !interruptRequested();
}
static int wifiScan(int, char**) {
    if (!wifiWorks()) return 1;
    Locked lock(g_wifiBusy);
    if (!lock.ok || !wifiSearch()) return 1;
    wifiNetworks();
    return g_wireless.apCount() ? 0 : 1;
}
static int wifiConnect(int argc, char** argv) {
    if (argc < 2 || argc > 3) return usageError("wifi");
    if (!wifiWorks() || torBlocks("wifi")) return 1;
    Locked lock(g_wifiBusy);
    if (!lock.ok) return 1;
    if (!g_wireless.find(argv[1]) && !wifiSearch()) return 1;
    const AccessPoint* ap = g_wireless.find(argv[1]);
    if (!ap) { err("wifi: no network called %s in range\n", argv[1]); return 1; }
    char word[65] = {};
    if (argc > 2) formatText(word, sizeof(word), "%s", argv[2]);
    else if (wifiKnown(argv[1], word, sizeof(word))) {}
    else if (ap->security != SEC_OPEN && !ap->refuse && !askPassword("Passphrase: ", word, sizeof(word))) return 130;
    err("Joining %s...\n", argv[1]);
    const char* why = g_wireless.connect(argv[1], word);
    if (!why) wifiRemember(argv[1], word);
    memset(word, 0, sizeof(word));
    if (why) { err("wifi: %s\n", why); return 1; }
    const NetworkInfo& i = g_net->getInfo(); // DHCP has started by itself
    for (uint32_t t = timerMillis(); !i.ipAddress && timerMillis() - t < 10000 && !interruptRequested();) { netTick(); cpuRelax(); }
    if (i.ipAddress) out("Joined %s, address %s\n", argv[1], ipText(i.ipAddress));
    else out("Joined %s, but no address yet. Try `sudo net up`.\n", argv[1]);
    return i.ipAddress ? 0 : 1;
}
static int wifiDisconnect(int, char**) {
    if (torBlocks("wifi")) return 1;
    Locked lock(g_wifiBusy);
    if (!lock.ok) return 1;
    g_wireless.disconnect();
    return 0;
}
// For the desktop, from a task of its own.
const char* wifiProblem() {
    if (!g_wireless.detected()) return "This computer has no Wi-Fi card. A phone with USB tethering also works.";
    for (uint8_t i = 0; i < g_wireless.count(); i++) if (g_wireless.device(i)->hasDriver) return nullptr;
    const char* why = g_wireless.device(0)->problem;
    return why ? why : "There is no driver for this Wi-Fi card";
}
const char* wifiDo(int job, const char* name, const char* word) {
    if (const char* why = wifiProblem()) return why;
    if (job != WIFI_SCAN && torModeOn()) return "Tor is on. Type `tor off` in a terminal first.";
    Locked lock(g_wifiBusy);
    if (!lock.ok) return "Something else is using the Wi-Fi card";
    if (job == WIFI_SCAN) return g_wireless.scan();
    if (job == WIFI_LEAVE) { g_wireless.disconnect(); return nullptr; }
    char known[65] = "";
    if (!*word && wifiKnown(name, known, sizeof(known))) word = known;
    const char* why = g_wireless.connect(name, word);
    if (!why) wifiRemember(name, word);
    memset(known, 0, sizeof(known));
    if (why) return why;
    const NetworkInfo& i = g_net->getInfo();
    for (uint32_t t = timerMillis(); !i.ipAddress && timerMillis() - t < 12000;) cpuRelax();
    return i.ipAddress ? nullptr : "Joined, but the network gives no address";
}
static int cmdWifi(int argc, char** argv) {
    static const SubCommand LIST[] = {{"scan", wifiScan, false}, {"connect", wifiConnect, true}, {"disconnect", wifiDisconnect, true}, {nullptr, nullptr, false}};
    return argc == 1 ? wifiStatus(argc, argv) : runSubCommand(LIST, argc, argv);
}

// ---------------------------------------------------------------------------
// Off and on again
// ---------------------------------------------------------------------------
static void showNow() { g_screen->flush(); }
void systemOff() {
    stickSaveAll();
    chimeBye("Switching off");
    eraseMemory(true);
}
void restartNow() { stickSaveAll(); chimeBye("Restarting"); eraseMemory(false); }
static bool leaving(const char* command, int argc, char** argv) { // saves what is to be kept
    if (argc == 2 && !strcmp(argv[1], "--anyway")) return true;
    if (argc > 1) { usageError(command); return false; }
    if (g_keep != KEEP_OPEN) return true;
    out("Saving your files...\n"); showNow();
    const char* why = keepSave();
    if (why) err("%s: not everything is saved: %s\n`sudo %s --anyway` leaves all the same.\n", command, why, command);
    return !why;
}
static int cmdShutdown(int argc, char** argv) { if (!leaving("shutdown", argc, argv)) return 1; out("Switching off...\n"); showNow(); systemOff(); }
static int cmdReboot(int argc, char** argv) { if (!leaving("reboot", argc, argv)) return 1; out("Restarting...\n"); showNow(); restartNow(); }

static int cmdNotify(int argc, char** argv) {
    if (argc < 2) return usageError("notify");
    char text[160];
    size_t n = 0;
    for (int i = 1; i < argc; i++) for (const char* p = i > 1 ? " " : ""; ; p = argv[i]) { const char* q = p; while (*q && n + 1 < sizeof(text)) text[n++] = *q++; if (p == argv[i]) break; }
    text[n] = '\0';
    if (deskActive()) deskSay(text); else out("%s\n", text);
    return 0;
}
const Command SYSTEM_COMMANDS[] = {
    {"notify", cmdNotify, "notify TEXT", "show a notice on the desktop, for example when something long is done", G_SYSTEM},
    {"sys", cmdSys, "sys [memory|processor|devices|graphics|identity [temp|perm|clear]|security|certificates [update]|log|busy|name [NEW]]", "show or change facts about this system", G_SYSTEM},
    {"stick", cmdStick, "stick [eject NAME]", "USB sticks with files, and making them safe to pull out", G_SYSTEM},
    {"bluetooth", cmdBluetooth, "bluetooth [on|off|search|pair NUMBER|forget NUMBER]", "wireless keyboards and mice (Bluetooth Low Energy)", G_SYSTEM},
    {"power", cmdPower, "power [sleep|light PERCENT]", "battery, lid and brightness of a laptop, and sleeping", G_SYSTEM},
    {"tor", cmdTor, "tor [on|off|new|ip|status|rotate each|MINUTES|off]", "send everything through Tor (`tor help` lists more)", G_NET},
    {"wifi", cmdWifi, "wifi [scan|connect NAME [PASSPHRASE]|disconnect]", "show, find and join wireless networks", G_NET},
    {"pkg", cmdPkg, "pkg install NAME... | remove NAME... | search WORD | list | update", "get programs made for Linux: gcc, python3, rust and thousands more", G_SYSTEM},
    {"mrhak", cmdMrhak, "mrhak [install [DISK] | update [DISK] | disks]", "install MrHakOS on a hard disk, or bring it up to date", G_SYSTEM},
    {"keep", cmdKeep, "keep [on | open | save | off]", "keep files, settings and programs in an encrypted storage", G_SYSTEM},
    {"shutdown", cmdShutdown, "shutdown [--anyway]", "switch the computer off", G_SYSTEM},
    {"reboot", cmdReboot, "reboot [--anyway]", "restart the computer", G_SYSTEM},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};
