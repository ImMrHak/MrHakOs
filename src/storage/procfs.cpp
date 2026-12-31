#include <cores.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <spoof.hpp>
#include <task.hpp>
#include <text.hpp>

// The standard directory layout and the files the kernel generates on reading.

static void procUptime(Buffer& b) { uint32_t ms = timerMillis(); appendFormat(b, "%u.%02u 0.00\n", ms / 1000, ms / 10 % 100); }
static void procVersion(Buffer& b) { appendFormat(b, "MrHakOS version %s (%s) %s\n", MRHAKOS_VERSION, __VERSION__, __DATE__); }
static void procMeminfo(Buffer& b) {
    HeapStats h = heapStats();
    appendFormat(b, "InstalledRam:   %8u kB\nMemTotal:       %8u kB\nMemFree:        %8u kB\nMemPeak:        %8u kB\nMemAvailable:   %8u kB\nBuffers:               0 kB\nCached:                0 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n", g_ramKiB,
        static_cast<uint32_t>(h.total >> 10), static_cast<uint32_t>((h.total - h.used) >> 10), static_cast<uint32_t>(h.peak >> 10), static_cast<uint32_t>((h.total - h.used) >> 10));
}
static void procCpuinfo(Buffer& b) {
    const SystemSpoofProfile& p = getSpoofProfile();
    for (int i = 0; i <= coresReady(); i++) appendFormat(b, "processor\t: %d\nvendor_id\t: %s\nmodel name\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nstepping\t: %u\ncpu MHz\t\t: %u\nnote\t\t: identity randomized at boot\n\n", i, p.cpuVendor, p.cpuBrand, p.cpuFamily, p.cpuModel, p.cpuStepping, p.cpuFreqMHz);
}
static void procNetDev(Buffer& b) {
    const NetworkInfo& i = g_net->getInfo();
    b.append("Inter-|   Receive          |  Transmit\n face |bytes    packets    |bytes    packets\n");
    if (i.rtl8139Present) appendFormat(b, " %5s: %8llu %7u    %8llu %7u\n", i.name(), static_cast<unsigned long long>(i.rxBytes), i.rxPackets, static_cast<unsigned long long>(i.txBytes), i.txPackets);
}
static void procMounts(Buffer& b) { b.append("tmpfs / tmpfs rw 0 0\nproc /proc proc ro 0 0\n"); }
static void devZero(Buffer& b) { static const char zero[4096] = {}; for (int i = 0; i < 16; i++) b.append(zero, sizeof(zero)); }
static void devRandom(Buffer& b) { // finite: a read returns 64 KiB
    uint8_t r[256];
    for (int i = 0; i < 256; i++) { rng_bytes(r, sizeof(r)); b.append(reinterpret_cast<const char*>(r), sizeof(r)); }
}

static void devSerial(const char* d, size_t len) { Serial::rawWrite(d, static_cast<uint32_t>(len)); }
static void devLog(const char* d, size_t len) {
    for (size_t i = 0; i < len; i++) Serial::writeChar(d[i]);
    if (d[len - 1] != '\n') Serial::writeChar('\n');
}
static void devLogRead(Buffer& b) {
    const char *a, *c;
    uint32_t aLen, cLen;
    Serial::readLog(&a, &aLen, &c, &cLen);
    b.append(a, aLen);
    b.append(c, cLen);
}

static void procStat(Buffer& b) { // in hundredths of a second
    uint32_t all = timerMillis() / 10, busy = 0;
    for (Task* t = taskFirst(); t; t = t->next) if (t->user) busy += taskMillis(t) / 10;
    const uint32_t n = static_cast<uint32_t>(coresReady()) + 1;
    if (busy > all * n) busy = all * n;
    appendFormat(b, "cpu  %u 0 0 %u 0 0 0 0 0 0\n", busy, all * n - busy);
    for (uint32_t i = 0; i < n; i++) appendFormat(b, "cpu%u %u 0 0 %u 0 0 0 0 0 0\n", i, busy / n, all - busy / n);
    appendFormat(b, "btime %u\nprocesses 1\nprocs_running 1\nprocs_blocked 0\n", static_cast<uint32_t>(clockUnixTime()) - timerMillis() / 1000);
}
static void procLoad(Buffer& b) { b.append("0.00 0.00 0.00 1/1 1\n"); }

void systemFiles() {
    static const char* const DIRS[] = {"/bin", "/dev", "/etc/ssl/certs", "/home", "/proc/net", "/root", "/tmp", "/usr/bin", "/var/log"};
    for (const char* d : DIRS) g_fs.mkdir(d, true);
    static const struct { const char* path; void (*read)(Buffer&); uint16_t mode; void (*sink)(const char*, size_t); } FILES[] = {
        {"/proc/uptime", procUptime, 0444, nullptr}, {"/proc/version", procVersion, 0444, nullptr}, {"/proc/meminfo", procMeminfo, 0444, nullptr}, {"/proc/cpuinfo", procCpuinfo, 0444, nullptr},
        {"/proc/stat", procStat, 0444, nullptr}, {"/proc/loadavg", procLoad, 0444, nullptr}, {"/proc/mounts", procMounts, 0444, nullptr}, {"/proc/net/dev", procNetDev, 0444, nullptr},
        {"/dev/ttyS0", nullptr, 0666, devSerial}, {"/dev/kmsg", devLogRead, 0644, devLog},
        {"/dev/null", nullptr, 0666, nullptr}, {"/dev/zero", devZero, 0666, nullptr}, {"/dev/urandom", devRandom, 0666, nullptr}, {"/dev/random", devRandom, 0666, nullptr}};
    for (auto& f : FILES) g_fs.addSpecial(f.path, f.read, f.mode, f.sink);
    static const char* const FIXED[] = {"/proc", "/proc/net"};
    for (const char* d : FIXED) { g_fs.find(d)->mode = 0555; g_fs.find(d)->special = true; }
    g_fs.find("/root")->mode = 0700;
    g_fs.find("/tmp")->mode = 01777;
    static const char* const TEXTS[][2] = {
        {"/etc/hostname", "mrhakos\n"},
        {"/etc/hosts", "127.0.0.1\tlocalhost mrhakos\n"},
        {"/etc/passwd", "root:x:0:0:root:/root:/bin/sh\nuser:x:1000:1000:Default user:/home/user:/bin/sh\n"},
        // The default user has no password and root is locked, as on a live system.
        {"/etc/shadow", "root:!\nuser:\n"},
        {"/etc/group", "root:x:0:\nsudo:x:27:user\nuser:x:1000:\n"},
        {"/etc/shells", "/bin/sh\n"},
        {"/etc/os-release", "NAME=\"MrHakOS\"\nVERSION=\"" MRHAKOS_VERSION "\"\nID=mrhakos\nPRETTY_NAME=\"MrHakOS " MRHAKOS_VERSION "\"\n"},
        {"/etc/motd", "Type help for the commands.\n"},
    };
    for (auto& t : TEXTS) g_fs.writeText(t[0], t[1]);
    g_fs.find("/etc/shadow")->mode = 0600;
    g_fs.mkdir("/home/user");
    g_fs.chown("/home/user", 1000, 1000);
    g_fs.find("/home/user")->mode = 0750;
    g_fs.allMade();
}
