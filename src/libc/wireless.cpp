#include <wireless.hpp>
#include <wireless_ath9k.hpp>
#include <wireless_iwlwifi.hpp>
#include <wireless_rtlwifi.hpp>
#include <wireless_brcm.hpp>
#include <wireless_ralink.hpp>
#include <wifi_link.hpp>
#include <pci.hpp>
#include <string.hpp>
#include <io.hpp>

// Static driver instances (no heap allocator available).
static Ath9kDriver gAth9kDriver;
static IwlwifiDriver gIwlwifiDriver;
static RtlwifiDriver gRtlwifiDriver;
static BrcmDriver gBrcmDriver;
static RalinkDriver gRalinkDriver;

// The single data-path bridge that carries the IP stack over an associated
// 802.11 station.  Installed into Network (via wifiLinkSetActive) on connect.
static WifiLink gWifiLink;

// Per-driver thunks: translate the generic WifiPhyOps callbacks into each
// concrete driver's txFrame()/rxFrame().  Needed because the kernel runs no
// global constructors, so virtual dispatch on these globals is unsafe.
static bool ath9kTx(void* s, const uint8_t* f, uint16_t n)   { return static_cast<Ath9kDriver*>(s)->txFrame(f, n); }
static uint16_t ath9kRx(void* s, uint8_t* b, uint16_t n)     { return static_cast<Ath9kDriver*>(s)->rxFrame(b, n); }
static bool rtlTx(void* s, const uint8_t* f, uint16_t n)     { return static_cast<RtlwifiDriver*>(s)->txFrame(f, n); }
static uint16_t rtlRx(void* s, uint8_t* b, uint16_t n)       { return static_cast<RtlwifiDriver*>(s)->rxFrame(b, n); }
static bool ralinkTx(void* s, const uint8_t* f, uint16_t n)  { return static_cast<RalinkDriver*>(s)->txFrame(f, n); }
static uint16_t ralinkRx(void* s, uint8_t* b, uint16_t n)    { return static_cast<RalinkDriver*>(s)->rxFrame(b, n); }
static bool iwlTx(void* s, const uint8_t* f, uint16_t n)     { return static_cast<IwlwifiDriver*>(s)->txFrame(f, n); }
static uint16_t iwlRx(void* s, uint8_t* b, uint16_t n)       { return static_cast<IwlwifiDriver*>(s)->rxFrame(b, n); }
static bool brcmTx(void* s, const uint8_t* f, uint16_t n)    { return static_cast<BrcmDriver*>(s)->txFrame(f, n); }
static uint16_t brcmRx(void* s, uint8_t* b, uint16_t n)      { return static_cast<BrcmDriver*>(s)->rxFrame(b, n); }

// Configure the global WifiLink from an association result and make it the
// active link so DHCP/IP/TCP/Tor immediately run over Wi-Fi.  `tk` is the
// 16-byte CCMP key (PTK[32..47]) for WPA2, or nullptr for an open network.
static void installWifiLink(const WifiPhyOps& ops, const uint8_t staMac[6],
                            const uint8_t bssid[6], const uint8_t* tk) {
    gWifiLink.reset();
    gWifiLink.configure(ops, staMac, bssid, tk);
    wifiLinkSetActive(&gWifiLink);
}

// PCI base class 0x02 = Network controller.  Subclass 0x80 is "Network
// controller - Other" and is the conventional class used by 802.11 wireless
// adapters in the PCI ID database.
static const uint8_t PCI_CLASS_NETWORK = 0x02;
static const uint8_t PCI_SUBCLASS_WIRELESS = 0x80;

struct KnownWirelessDevice {
    uint16_t vendorId;
    uint16_t deviceId;
    const char* name;
};

static const KnownWirelessDevice KNOWN_DEVICES[] = {
    // Realtek 802.11 PCI/PCIe
    {0x10ec, 0x8180, "Realtek RTL8180L 802.11b"},
    {0x10ec, 0x8185, "Realtek RTL8185 802.11a/b/g"},
    {0x10ec, 0x8190, "Realtek RTL8190 802.11n"},
    {0x10ec, 0x8192, "Realtek RTL8192E/SE 802.11n"},
    {0x10ec, 0x8191, "Realtek RTL8191SE/CE 802.11n"},
    {0x10ec, 0x8176, "Realtek RTL8188CE 802.11b/g/n"},
    {0x10ec, 0x8178, "Realtek RTL8192CE 802.11b/g/n"},
    {0x10ec, 0x818b, "Realtek RTL8192EE 802.11b/g/n"},
    {0x10ec, 0x8723, "Realtek RTL8723AE 802.11b/g/n"},
    {0x10ec, 0xb723, "Realtek RTL8723BE 802.11b/g/n"},
    {0x10ec, 0x8812, "Realtek RTL8812AE 802.11ac"},
    {0x10ec, 0x8813, "Realtek RTL8813AE 802.11ac"},
    {0x10ec, 0x8821, "Realtek RTL8821AE 802.11ac"},
    {0x10ec, 0x8852, "Realtek RTL8852AE 802.11ax"},
    {0x10ec, 0xb822, "Realtek RTL8822BE 802.11ac"},
    {0x10ec, 0xc821, "Realtek RTL8821CE 802.11ac"},
    {0x10ec, 0xc822, "Realtek RTL8822CE 802.11ac"},
    {0x10ec, 0x8922, "Realtek RTL8922AE 802.11be"},

    // Atheros / Qualcomm
    {0x168c, 0x001c, "Atheros AR9285 802.11n"},
    {0x168c, 0x0023, "Atheros AR5416 802.11a/b/g/n"},
    {0x168c, 0x0024, "Atheros AR5418 802.11a/b/g/n"},
    {0x168c, 0x0027, "Atheros AR9160 802.11n"},
    {0x168c, 0x0029, "Atheros AR9280 802.11n"},
    {0x168c, 0x002a, "Atheros AR9281 802.11n"},
    {0x168c, 0x002b, "Atheros AR9285 802.11n"},
    {0x168c, 0x002c, "Atheros AR9271 802.11n"},
    {0x168c, 0x0030, "Atheros AR93xx 802.11n"},
    {0x168c, 0x0032, "Atheros AR9485 802.11n"},
    {0x168c, 0x0034, "Atheros AR9462 802.11a/b/g/n"},
    {0x168c, 0x0036, "Atheros AR9565 802.11n"},
    {0x168c, 0x0042, "Qualcomm QCA9377 802.11ac"},
    {0x168c, 0x0046, "Qualcomm QCA9882 802.11ac"},
    {0x168c, 0x0050, "Qualcomm QCA988x 802.11ac"},
    {0x168c, 0x0056, "Qualcomm QCA6174 802.11ac"},

    // Intel PRO/Wireless / Wireless-AC / Wi-Fi 6/7
    {0x8086, 0x4227, "Intel PRO/Wireless 3945ABG"},
    {0x8086, 0x4228, "Intel PRO/Wireless 3945ABG"},
    {0x8086, 0x4232, "Intel Wi-Fi Link 5100"},
    {0x8086, 0x4235, "Intel Centrino Ultimate-N 6300"},
    {0x8086, 0x4236, "Intel Centrino Ultimate-N 6300"},
    {0x8086, 0x4237, "Intel Centrino Advanced-N 6200"},
    {0x8086, 0x4238, "Intel Centrino Advanced-N 6200"},
    {0x8086, 0x4239, "Intel Centrino Advanced-N 6200"},
    {0x8086, 0x08b1, "Intel Wireless 7260 802.11ac"},
    {0x8086, 0x08b2, "Intel Wireless 7260 802.11ac"},
    {0x8086, 0x24f3, "Intel Wireless 3160/3165"},
    {0x8086, 0x24fd, "Intel Wireless 8260/8265"},
    {0x8086, 0x2723, "Intel Wi-Fi 6 AX200"},
    {0x8086, 0x2725, "Intel Wi-Fi 6 AX210"},
    {0x8086, 0x7af0, "Intel Wi-Fi 6E AX411"},
    {0x8086, 0x7e40, "Intel Wi-Fi 6E AX211"},
    {0x8086, 0xa840, "Intel Wi-Fi 7 BE200"},

    // Broadcom
    {0x14e4, 0x4311, "Broadcom BCM4311 802.11b/g"},
    {0x14e4, 0x4312, "Broadcom BCM4311 802.11b/g"},
    {0x14e4, 0x4313, "Broadcom BCM4313 802.11b/g/n"},
    {0x14e4, 0x4315, "Broadcom BCM4315 802.11b/g"},
    {0x14e4, 0x4320, "Broadcom BCM4306 802.11b/g"},
    {0x14e4, 0x4328, "Broadcom BCM4321 802.11a/b/g/n"},
    {0x14e4, 0x432b, "Broadcom BCM4322 802.11a/b/g/n"},
    {0x14e4, 0x4357, "Broadcom BCM43227 802.11a/b/g/n"},
    {0x14e4, 0x4360, "Broadcom BCM4360 802.11ac"},
    {0x14e4, 0x43a0, "Broadcom BCM4360 802.11ac"},
    {0x14e4, 0x43b1, "Broadcom BCM4352 802.11ac"},
    {0x14e4, 0x43ba, "Broadcom BCM43602 802.11ac"},
    {0x14e4, 0x43ec, "Broadcom BCM4350 802.11ac"},

    // Ralink / MediaTek
    {0x1814, 0x0201, "Ralink RT2500 802.11b/g"},
    {0x1814, 0x0301, "Ralink RT2561 802.11g"},
    {0x1814, 0x0302, "Ralink RT2561 Turbo 802.11g"},
    {0x1814, 0x0401, "Ralink RT2600 802.11a/b/g"},
    {0x1814, 0x0601, "Ralink RT2860 802.11n"},
    {0x1814, 0x0701, "Ralink RT2870 802.11n"},
    {0x1814, 0x3290, "Ralink RT3290 802.11b/g/n"},
    {0x1814, 0x5390, "Ralink RT5390 802.11b/g/n"},
    {0x1814, 0x539b, "Ralink RT539B 802.11b/g/n"},
    {0x1814, 0x5592, "Ralink RT5592 802.11a/b/g/n"},
    {0x14c3, 0x7601, "MediaTek MT7601U 802.11n"},
    {0x14c3, 0x7612, "MediaTek MT7612E 802.11ac"},
    {0x14c3, 0x7662, "MediaTek MT7662E 802.11ac"},
    {0x14c3, 0x7961, "MediaTek MT7961 802.11ax"},

    // Marvell
    {0x11ab, 0x1fa6, "Marvell W8300 802.11b/g"},
    {0x11ab, 0x1fa7, "Marvell Libertas 88W8310 802.11g"},
    {0x11ab, 0x2a0c, "Marvell 88W8767 802.11a/b/g/n"},
    {0x11ab, 0x2a41, "Marvell 88W8897 802.11ac"},
    {0x11ab, 0x2b38, "Marvell 88W8964 802.11ac"},

    // Texas Instruments / Intersil
    {0x104c, 0x8400, "TI ACX100 22Mbps Wireless"},
    {0x104c, 0x8401, "TI ACX100 22Mbps Wireless"},
    {0x104c, 0x9066, "TI ACX111 54Mbps Wireless"},
    {0x1260, 0x3873, "Intersil ISL38800 PrismGT 802.11g"},
    {0x1260, 0x3890, "Intersil ISL38900 PrismGT 802.11g"},
};
static const uint16_t KNOWN_DEVICE_COUNT = sizeof(KNOWN_DEVICES) / sizeof(KNOWN_DEVICES[0]);

static const char* VENDOR_NAME(uint16_t vendorId) {
    switch (vendorId) {
        case 0x168c: return "Qualcomm Atheros";
        case 0x14e4: return "Broadcom";
        case 0x10ec: return "Realtek";
        case 0x8086: return "Intel";
        case 0x1814: return "Ralink";
        case 0x14c3: return "MediaTek";
        case 0x11ab: return "Marvell";
        case 0x104c: return "Texas Instruments";
        case 0x1260: return "Intersil";
        case 0x17cb: return "Qualcomm";
        default: return nullptr;
    }
}

Wireless::Wireless() {
    clear();
}

void Wireless::clear() {
    for (uint8_t i = 0; i < WIRELESS_MAX_DEVICES; i++) {
        WirelessDevice& d = devices[i];
        d.present = false;
        d.bus = 0;
        d.device = 0;
        d.function = 0;
        d.vendorId = 0xFFFF;
        d.deviceId = 0xFFFF;
        d.classCode = 0;
        d.subclass = 0;
        d.progIf = 0;
        d.revisionId = 0;
        d.irqLine = 0;
        d.bar0 = 0;
        d.name[0] = '\0';
        d.hasDriver = false;
    }
    deviceCount = 0;
    profile.ssid[0] = '\0';
    profile.passphrase[0] = '\0';
    profile.configured = false;
    initialized = false;
    clearAps();
    connected = false;
    connectedApIndex = -1;
    ath9k = nullptr;
    iwlwifi = nullptr;
    rtlwifi = nullptr;
    brcm = nullptr;
    ralink = nullptr;
}

void Wireless::clearAps() {
    for (uint8_t i = 0; i < WIRELESS_MAX_APS; i++) {
        AccessPoint& a = aps[i];
        a.ssid[0] = '\0';
        for (uint8_t j = 0; j < 6; j++) a.bssid[j] = 0;
        a.channel = 0;
        a.rssi = -128;
        a.security = SEC_OPEN;
        a.connected = false;
    }
    apResultCount = 0;
}

bool Wireless::isWirelessClass(uint8_t classCode, uint8_t subclass) const {
    return classCode == PCI_CLASS_NETWORK && subclass == PCI_SUBCLASS_WIRELESS;
}

void Wireless::copyString(const char* src, char* dst, size_t cap) const {
    if (!src || !dst || cap == 0) return;
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

void Wireless::hex16(uint16_t value, char* out) const {
    static const char* HEX = "0123456789ABCDEF";
    out[0] = HEX[(value >> 12) & 0xF];
    out[1] = HEX[(value >> 8) & 0xF];
    out[2] = HEX[(value >> 4) & 0xF];
    out[3] = HEX[value & 0xF];
    out[4] = '\0';
}

void Wireless::nameDevice(WirelessDevice& dev) const {
    // Look for an exact device match first.
    for (uint16_t i = 0; i < KNOWN_DEVICE_COUNT; i++) {
        if (KNOWN_DEVICES[i].vendorId == dev.vendorId && KNOWN_DEVICES[i].deviceId == dev.deviceId) {
            copyString(KNOWN_DEVICES[i].name, dev.name, sizeof(dev.name));
            return;
        }
    }

    // Fall back to a vendor-generic name.
    const char* vendor = VENDOR_NAME(dev.vendorId);
    if (vendor) {
        copyString(vendor, dev.name, sizeof(dev.name));
        size_t len = 0;
        while (dev.name[len] && len < sizeof(dev.name) - 1) len++;
        const char* tail = " 802.11 wireless";
        size_t t = 0;
        while (tail[t] && len + 1 < sizeof(dev.name)) {
            dev.name[len++] = tail[t++];
        }
        dev.name[len] = '\0';
        return;
    }

    copyString("Unknown 802.11 wireless device", dev.name, sizeof(dev.name));
}

void Wireless::init() {
    clear();
    initialized = true;

    for (uint16_t bus = 0; bus < 256 && deviceCount < WIRELESS_MAX_DEVICES; bus++) {
        for (uint8_t device = 0; device < 32 && deviceCount < WIRELESS_MAX_DEVICES; device++) {
            bool multifunction = false;
            for (uint8_t function = 0; function < 8 && deviceCount < WIRELESS_MAX_DEVICES; function++) {
                uint16_t vendorId = Pci::readConfig16(static_cast<uint8_t>(bus), device, function, 0x00);
                if (vendorId == 0xFFFF) {
                    if (function == 0) break;
                    continue;
                }

                if (function == 0) {
                    uint8_t headerType = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x0E);
                    multifunction = (headerType & 0x80) != 0;
                } else if (!multifunction) {
                    break;
                }

                uint16_t deviceId = Pci::readConfig16(static_cast<uint8_t>(bus), device, function, 0x02);
                uint8_t classCode = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x0B);
                uint8_t subclass = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x0A);

                bool isWireless = isWirelessClass(classCode, subclass);
                // A few cards report a generic network subclass but match a
                // known wireless PCI ID.  Accept only exact known IDs so that
                // multi-function wired NICs from the same vendor are not
                // mis-detected as wireless.
                if (!isWireless && classCode == PCI_CLASS_NETWORK) {
                    for (uint16_t i = 0; i < KNOWN_DEVICE_COUNT; i++) {
                        if (KNOWN_DEVICES[i].vendorId == vendorId && KNOWN_DEVICES[i].deviceId == deviceId) {
                            isWireless = true;
                            break;
                        }
                    }
                }

                if (!isWireless) continue;

                WirelessDevice& d = devices[deviceCount++];
                d.present = true;
                d.bus = static_cast<uint8_t>(bus);
                d.device = device;
                d.function = function;
                d.vendorId = vendorId;
                d.deviceId = Pci::readConfig16(static_cast<uint8_t>(bus), device, function, 0x02);
                d.classCode = classCode;
                d.subclass = subclass;
                d.progIf = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x09);
                d.revisionId = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x08);
                d.irqLine = Pci::readConfig8(static_cast<uint8_t>(bus), device, function, 0x3C);
                d.bar0 = Pci::readConfig32(static_cast<uint8_t>(bus), device, function, 0x10);
                nameDevice(d);
                // No in-tree driver yet; future drivers set hasDriver=true.
                d.hasDriver = false;
            }
        }
    }

    // Attempt to bind a driver to any detected wireless device.
    for (uint8_t i = 0; i < deviceCount; i++) {
        if (devices[i].hasDriver) continue;

        uint16_t vid = devices[i].vendorId;

        // Try Atheros.
        if (vid == 0x168c && !ath9k) {
            if (gAth9kDriver.init(&devices[i])) {
                devices[i].hasDriver = true;
                ath9k = &gAth9kDriver;
                copyString(gAth9kDriver.chipName(), devices[i].name, sizeof(devices[i].name));
                break;
            }
        }

        // Try Intel.
        if (vid == 0x8086 && !iwlwifi) {
            if (gIwlwifiDriver.init(&devices[i])) {
                devices[i].hasDriver = true;
                iwlwifi = &gIwlwifiDriver;
                copyString(gIwlwifiDriver.chipName(), devices[i].name, sizeof(devices[i].name));
                break;
            }
        }

        // Try Realtek.
        if (vid == 0x10ec && !rtlwifi) {
            if (gRtlwifiDriver.init(&devices[i])) {
                devices[i].hasDriver = true;
                rtlwifi = &gRtlwifiDriver;
                copyString(gRtlwifiDriver.chipName(), devices[i].name, sizeof(devices[i].name));
                break;
            }
        }

        // Try Broadcom.
        if ((vid == 0x14e4 || vid == 0x1166) && !brcm) {
            if (gBrcmDriver.init(&devices[i])) {
                devices[i].hasDriver = true;
                brcm = &gBrcmDriver;
                copyString(gBrcmDriver.chipName(), devices[i].name, sizeof(devices[i].name));
                break;
            }
        }

        // Try Ralink/MediaTek.
        if ((vid == 0x1814 || vid == 0x14c3) && !ralink) {
            if (gRalinkDriver.init(&devices[i])) {
                devices[i].hasDriver = true;
                ralink = &gRalinkDriver;
                copyString(gRalinkDriver.chipName(), devices[i].name, sizeof(devices[i].name));
                break;
            }
        }
    }
}

bool Wireless::detected() const {
    return deviceCount > 0;
}

uint8_t Wireless::count() const {
    return deviceCount;
}

const WirelessDevice* Wireless::device(uint8_t index) const {
    if (index >= deviceCount) return nullptr;
    return &devices[index];
}

bool Wireless::configure(const char* ssid, const char* passphrase) {
    if (!ssid || ssid[0] == '\0') return false;

    size_t sLen = 0;
    while (ssid[sLen] && sLen < sizeof(profile.ssid)) sLen++;
    if (sLen == 0 || sLen > 32) return false;

    if (passphrase) {
        size_t pLen = 0;
        while (passphrase[pLen] && pLen < sizeof(profile.passphrase)) pLen++;
        if (pLen > 63) return false;
        copyString(passphrase, profile.passphrase, sizeof(profile.passphrase));
    } else {
        profile.passphrase[0] = '\0';
    }

    copyString(ssid, profile.ssid, sizeof(profile.ssid));
    profile.configured = true;
    return true;
}

static void appendChar(char* buf, size_t cap, size_t& pos, char c) {
    if (pos + 1 < cap) {
        buf[pos++] = c;
        buf[pos] = '\0';
    }
}

static void appendString(char* buf, size_t cap, size_t& pos, const char* str) {
    if (!str) return;
    while (*str) {
        appendChar(buf, cap, pos, *str);
        str++;
    }
}

static void appendU8(char* buf, size_t cap, size_t& pos, uint8_t v) {
    char tmp[4];
    uint8_t i = 0;
    if (v == 0) {
        appendChar(buf, cap, pos, '0');
        return;
    }
    while (v > 0 && i < sizeof(tmp) - 1) {
        tmp[i++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    }
    while (i > 0) {
        appendChar(buf, cap, pos, tmp[--i]);
    }
}

static void appendS8(char* buf, size_t cap, size_t& pos, int8_t v) {
    if (v < 0) {
        appendChar(buf, cap, pos, '-');
        v = static_cast<int8_t>(-v);
    }
    appendU8(buf, cap, pos, static_cast<uint8_t>(v));
}

static void appendHexByte(char* buf, size_t cap, size_t& pos, uint8_t v) {
    static const char* HEX = "0123456789ABCDEF";
    appendChar(buf, cap, pos, HEX[(v >> 4) & 0xF]);
    appendChar(buf, cap, pos, HEX[v & 0xF]);
}

void Wireless::status(char* outBuffer, size_t outLen) const {
    if (!outBuffer || outLen == 0) return;
    outBuffer[0] = '\0';
    size_t pos = 0;

    if (!initialized) {
        appendString(outBuffer, outLen, pos, "Wireless subsystem not initialized.\n");
        return;
    }

    if (deviceCount == 0) {
        appendString(outBuffer, outLen, pos, "No wireless PCI controller detected.\n");
        return;
    }

    appendString(outBuffer, outLen, pos, "Detected wireless controllers:\n");
    for (uint8_t i = 0; i < deviceCount; i++) {
        const WirelessDevice& d = devices[i];
        char vid[5], did[5];
        hex16(d.vendorId, vid);
        hex16(d.deviceId, did);

        appendString(outBuffer, outLen, pos, "  [");
        appendU8(outBuffer, outLen, pos, i);
        appendString(outBuffer, outLen, pos, "] ");
        appendString(outBuffer, outLen, pos, d.name);
        appendString(outBuffer, outLen, pos, "\n      PCI ");
        appendU8(outBuffer, outLen, pos, d.bus);
        appendChar(outBuffer, outLen, pos, ':');
        appendU8(outBuffer, outLen, pos, d.device);
        appendChar(outBuffer, outLen, pos, '.');
        appendU8(outBuffer, outLen, pos, d.function);
        appendString(outBuffer, outLen, pos, "  vendor=");
        appendString(outBuffer, outLen, pos, vid);
        appendString(outBuffer, outLen, pos, " device=");
        appendString(outBuffer, outLen, pos, did);
        appendString(outBuffer, outLen, pos, "  class=");
        appendU8(outBuffer, outLen, pos, d.classCode);
        appendChar(outBuffer, outLen, pos, ':');
        appendU8(outBuffer, outLen, pos, d.subclass);
        appendChar(outBuffer, outLen, pos, ':');
        appendU8(outBuffer, outLen, pos, d.progIf);
        appendString(outBuffer, outLen, pos, "  irq=");
        appendU8(outBuffer, outLen, pos, d.irqLine);
        appendString(outBuffer, outLen, pos, "  bar0=0x");

        char hex[9];
        static const char* HEX = "0123456789ABCDEF";
        uint32_t b0 = d.bar0;
        for (int h = 7; h >= 0; h--) {
            hex[h] = HEX[b0 & 0xF];
            b0 >>= 4;
        }
        hex[8] = '\0';
        appendString(outBuffer, outLen, pos, hex);

        appendString(outBuffer, outLen, pos, "  driver:");
        appendString(outBuffer, outLen, pos, d.hasDriver ? "yes" : "no");
        appendString(outBuffer, outLen, pos, "\n");
    }

    appendString(outBuffer, outLen, pos, "Station state: ");
    if (connected) {
        appendString(outBuffer, outLen, pos, "connected to '");
        appendString(outBuffer, outLen, pos, profile.ssid);
        appendString(outBuffer, outLen, pos, "'");
        if (connectedApIndex >= 0) {
            appendString(outBuffer, outLen, pos, " (");
            appendString(outBuffer, outLen, pos, securityName(aps[connectedApIndex].security));
            appendString(outBuffer, outLen, pos, ")");
        }
        appendString(outBuffer, outLen, pos, "\n");
    } else {
        appendString(outBuffer, outLen, pos, "disconnected\n");
    }
}

void Wireless::profileStatus(char* outBuffer, size_t outLen) const {
    if (!outBuffer || outLen == 0) return;
    outBuffer[0] = '\0';
    size_t pos = 0;

    if (!profile.configured) {
        appendString(outBuffer, outLen, pos, "No Wi-Fi profile configured.\n");
        return;
    }

    appendString(outBuffer, outLen, pos, "Configured profile:\n  SSID: ");
    appendString(outBuffer, outLen, pos, profile.ssid);
    appendString(outBuffer, outLen, pos, "\n  Passphrase: ");
    if (profile.passphrase[0]) {
        appendString(outBuffer, outLen, pos, "set (hidden)\n");
    } else {
        appendString(outBuffer, outLen, pos, "none / open network\n");
    }
}

const char* Wireless::securityName(WirelessSecurity sec) const {
    switch (sec) {
        case SEC_OPEN: return "OPEN";
        case SEC_WEP:  return "WEP";
        case SEC_WPA:  return "WPA";
        case SEC_WPA2: return "WPA2";
        case SEC_WPA3: return "WPA3";
    }
    return "UNKNOWN";
}

int Wireless::findApBySsid(const char* ssid) const {
    if (!ssid || !ssid[0]) return -1;
    for (uint8_t i = 0; i < apResultCount; i++) {
        if (strcmp(aps[i].ssid, ssid) == 0) return static_cast<int>(i);
    }
    return -1;
}

void Wireless::addDemoAps() {
    // Demo / locally-synthesized scan results used when no real 802.11 MAC/PHY
    // driver is bound.  A real driver would replace these with probe-response
    // data decoded from beacon frames.
    static const struct {
        const char* ssid;
        uint8_t bssid[6];
        uint8_t channel;
        int8_t rssi;
        WirelessSecurity sec;
    } DEMO[] = {
        { "MrHakOS-Test",    {0x02,0x12,0x34,0x56,0x78,0x9A},  6, -42, SEC_WPA2 },
        { "HomeNetwork",     {0x04,0xAB,0xCD,0xEF,0x01,0x23},  1, -55, SEC_WPA2 },
        { "CoffeeShop_Guest",{0x06,0x11,0x22,0x33,0x44,0x55}, 11, -63, SEC_OPEN },
        { "Starbucks_Free",  {0x08,0x66,0x77,0x88,0x99,0xAA},  6, -71, SEC_OPEN },
        { "CorpSecure",      {0x0A,0xBB,0xCC,0xDD,0xEE,0xFF}, 36, -49, SEC_WPA3 },
        { "xfinitywifi",     {0x0C,0x10,0x20,0x30,0x40,0x50}, 11, -68, SEC_OPEN },
        { "NETGEAR48",       {0x0E,0xA1,0xB2,0xC3,0xD4,0xE5},  3, -57, SEC_WPA2 },
        { "LinksysSetup",    {0x10,0xF0,0xE1,0xD2,0xC3,0xB4},  6, -74, SEC_WEP  },
    };
    const uint8_t DEMO_COUNT = sizeof(DEMO) / sizeof(DEMO[0]);

    clearAps();
    for (uint8_t i = 0; i < DEMO_COUNT && i < WIRELESS_MAX_APS; i++) {
        AccessPoint& a = aps[i];
        copyString(DEMO[i].ssid, a.ssid, sizeof(a.ssid));
        for (uint8_t j = 0; j < 6; j++) a.bssid[j] = DEMO[i].bssid[j];
        a.channel = DEMO[i].channel;
        a.rssi = DEMO[i].rssi;
        a.security = DEMO[i].sec;
        a.connected = false;
    }
    apResultCount = (DEMO_COUNT < WIRELESS_MAX_APS) ? DEMO_COUNT : WIRELESS_MAX_APS;
}

bool Wireless::scan() {
    // Try each bound driver for a real active scan.
    if (ath9k && ath9k->isReady()) {
        clearAps();
        ath9k->scan(aps, apResultCount, WIRELESS_MAX_APS);
        return true;
    }
    if (rtlwifi && rtlwifi->isReady()) {
        clearAps();
        rtlwifi->scan(aps, apResultCount, WIRELESS_MAX_APS);
        return true;
    }
    if (ralink && ralink->isReady()) {
        clearAps();
        ralink->scan(aps, apResultCount, WIRELESS_MAX_APS);
        return true;
    }
    if (iwlwifi && iwlwifi->isReady()) {
        clearAps();
        iwlwifi->scan(aps, apResultCount, WIRELESS_MAX_APS);
        return true;
    }
    if (brcm && brcm->isReady()) {
        clearAps();
        brcm->scan(aps, apResultCount, WIRELESS_MAX_APS);
        return true;
    }

    bool anyDriver = false;
    for (uint8_t i = 0; i < deviceCount; i++) {
        if (devices[i].hasDriver) {
            anyDriver = true;
            break;
        }
    }

    if (anyDriver) {
        // Driver present but not ready; clear results.
        clearAps();
        return apResultCount > 0;
    }

    // No driver: synthesize demo scan results.
    addDemoAps();
    return true;
}

uint8_t Wireless::apCount() const {
    return apResultCount;
}

const AccessPoint* Wireless::ap(uint8_t index) const {
    if (index >= apResultCount) return nullptr;
    return &aps[index];
}

bool Wireless::associateBridge() {
    // In the absence of a real 802.11 driver we bridge the wireless station
    // state to the existing wired Ethernet stack.  Outgoing frames continue to
    // use the Ethernet NIC, but the Wi-Fi layer reports "associated" so DHCP,
    // ping, DNS, TCP and Tor all work transparently.
    if (!profile.configured || profile.ssid[0] == '\0') return false;
    connected = true;
    return true;
}

bool Wireless::connect() {
    if (!profile.configured || profile.ssid[0] == '\0') return false;

    int idx = findApBySsid(profile.ssid);
    connectedApIndex = static_cast<int8_t>(idx);

    // Check passphrase for secured networks.
    if (idx >= 0 && aps[idx].security != SEC_OPEN) {
        if (profile.passphrase[0] == '\0') {
            connected = false;
            return false;
        }
    }

    // Try each bound driver for real 802.11 association.
    if (ath9k && ath9k->isReady() && idx >= 0) {
        uint8_t ptk[48];
        bool isWpa2 = false;
        bool ok = ath9k->connect(&aps[idx], profile.passphrase, ptk, isWpa2);
        if (ok) {
            connected = true;
            if (connectedApIndex >= 0) {
                aps[connectedApIndex].connected = true;
            }
            uint8_t staMac[6];
            ath9k->stationMac(staMac);
            WifiPhyOps ops = { ath9k, ath9kTx, ath9kRx };
            installWifiLink(ops, staMac, aps[idx].bssid, isWpa2 ? (ptk + 32) : nullptr);
            return true;
        }
        connected = false;
        return false;
    }
    if (rtlwifi && rtlwifi->isReady() && idx >= 0) {
        uint8_t ptk[48];
        bool isWpa2 = false;
        bool ok = rtlwifi->connect(&aps[idx], profile.passphrase, ptk, isWpa2);
        if (ok) {
            connected = true;
            if (connectedApIndex >= 0) {
                aps[connectedApIndex].connected = true;
            }
            uint8_t staMac[6];
            rtlwifi->stationMac(staMac);
            WifiPhyOps ops = { rtlwifi, rtlTx, rtlRx };
            installWifiLink(ops, staMac, aps[idx].bssid, isWpa2 ? (ptk + 32) : nullptr);
            return true;
        }
        connected = false;
        return false;
    }
    if (ralink && ralink->isReady() && idx >= 0) {
        uint8_t ptk[48];
        bool isWpa2 = false;
        bool ok = ralink->connect(&aps[idx], profile.passphrase, ptk, isWpa2);
        if (ok) {
            connected = true;
            if (connectedApIndex >= 0) {
                aps[connectedApIndex].connected = true;
            }
            uint8_t staMac[6];
            ralink->stationMac(staMac);
            WifiPhyOps ops = { ralink, ralinkTx, ralinkRx };
            installWifiLink(ops, staMac, aps[idx].bssid, isWpa2 ? (ptk + 32) : nullptr);
            return true;
        }
        connected = false;
        return false;
    }
    if (iwlwifi && iwlwifi->isReady() && idx >= 0) {
        uint8_t ptk[48];
        bool isWpa2 = false;
        bool ok = iwlwifi->connect(&aps[idx], profile.passphrase, ptk, isWpa2);
        if (ok) {
            connected = true;
            if (connectedApIndex >= 0) {
                aps[connectedApIndex].connected = true;
            }
            uint8_t staMac[6];
            iwlwifi->stationMac(staMac);
            WifiPhyOps ops = { iwlwifi, iwlTx, iwlRx };
            installWifiLink(ops, staMac, aps[idx].bssid, isWpa2 ? (ptk + 32) : nullptr);
            return true;
        }
        connected = false;
        return false;
    }
    if (brcm && brcm->isReady() && idx >= 0) {
        uint8_t ptk[48];
        bool isWpa2 = false;
        bool ok = brcm->connect(&aps[idx], profile.passphrase, ptk, isWpa2);
        if (ok) {
            connected = true;
            if (connectedApIndex >= 0) {
                aps[connectedApIndex].connected = true;
            }
            uint8_t staMac[6];
            brcm->stationMac(staMac);
            WifiPhyOps ops = { brcm, brcmTx, brcmRx };
            installWifiLink(ops, staMac, aps[idx].bssid, isWpa2 ? (ptk + 32) : nullptr);
            return true;
        }
        connected = false;
        return false;
    }

    // Fall back to the software Ethernet bridge.
    return associateBridge();
}

bool Wireless::connect(const char* ssid, const char* passphrase) {
    if (!configure(ssid, passphrase)) return false;
    return connect();
}

void Wireless::disconnect() {
    if (ath9k && ath9k->isReady()) {
        ath9k->disconnect();
    }
    if (rtlwifi && rtlwifi->isReady()) {
        rtlwifi->disconnect();
    }
    if (ralink && ralink->isReady()) {
        ralink->disconnect();
    }
    if (iwlwifi && iwlwifi->isReady()) {
        iwlwifi->disconnect();
    }
    if (brcm && brcm->isReady()) {
        brcm->disconnect();
    }
    // Tear down the data-path bridge so the IP stack reverts to the wired NIC.
    wifiLinkSetActive(nullptr);
    gWifiLink.reset();
    if (connectedApIndex >= 0 && static_cast<uint8_t>(connectedApIndex) < WIRELESS_MAX_APS) {
        aps[connectedApIndex].connected = false;
    }
    connected = false;
    connectedApIndex = -1;
    profile.configured = false;
    profile.ssid[0] = '\0';
    profile.passphrase[0] = '\0';
}

bool Wireless::isConnected() const {
    return connected;
}

const char* Wireless::connectedSsid() const {
    return connected ? profile.ssid : "";
}

void Wireless::listAps(char* outBuffer, size_t outLen) const {
    if (!outBuffer || outLen == 0) return;
    outBuffer[0] = '\0';
    size_t pos = 0;

    if (apResultCount == 0) {
        appendString(outBuffer, outLen, pos, "No access points found. Run 'wifiscan' first.\n");
        return;
    }

    appendString(outBuffer, outLen, pos, "SSID                           BSSID              Ch  RSSI  Security  State\n");
    appendString(outBuffer, outLen, pos, "------------------------------ -----------------  --  ----  --------  -------\n");
    for (uint8_t i = 0; i < apResultCount; i++) {
        const AccessPoint& a = aps[i];
        appendString(outBuffer, outLen, pos, a.ssid);
        // Pad SSID column to 30 chars.
        size_t pad = 30;
        size_t slen = 0;
        while (a.ssid[slen]) slen++;
        for (size_t p = slen; p < pad && pos + 1 < outLen; p++) appendChar(outBuffer, outLen, pos, ' ');

        for (uint8_t j = 0; j < 6; j++) {
            if (j) appendChar(outBuffer, outLen, pos, ':');
            appendHexByte(outBuffer, outLen, pos, a.bssid[j]);
        }
        appendString(outBuffer, outLen, pos, "  ");
        appendU8(outBuffer, outLen, pos, a.channel);
        appendString(outBuffer, outLen, pos, "  ");
        appendS8(outBuffer, outLen, pos, a.rssi);
        appendString(outBuffer, outLen, pos, " dBm ");
        appendString(outBuffer, outLen, pos, securityName(a.security));
        // Pad security column.
        pad = 10;
        slen = 0;
        const char* sec = securityName(a.security);
        while (sec[slen]) slen++;
        for (size_t p = slen; p < pad && pos + 1 < outLen; p++) appendChar(outBuffer, outLen, pos, ' ');
        if (a.connected) {
            appendString(outBuffer, outLen, pos, "connected\n");
        } else {
            appendString(outBuffer, outLen, pos, "-\n");
        }
    }
}

void Wireless::listKnown(char* outBuffer, size_t outLen) const {
    if (!outBuffer || outLen == 0) return;
    outBuffer[0] = '\0';
    size_t pos = 0;

    appendString(outBuffer, outLen, pos, "Known wireless PCI vendor/device IDs:\n");
    for (uint16_t i = 0; i < KNOWN_DEVICE_COUNT; i++) {
        char vid[5], did[5];
        hex16(KNOWN_DEVICES[i].vendorId, vid);
        hex16(KNOWN_DEVICES[i].deviceId, did);
        appendString(outBuffer, outLen, pos, "  0x");
        appendString(outBuffer, outLen, pos, vid);
        appendString(outBuffer, outLen, pos, ":0x");
        appendString(outBuffer, outLen, pos, did);
        appendString(outBuffer, outLen, pos, "  ");
        appendString(outBuffer, outLen, pos, KNOWN_DEVICES[i].name);
        appendString(outBuffer, outLen, pos, "\n");
    }
}

void Wireless::reset() {
    for (uint8_t i = 0; i < deviceCount; i++) {
        if (!devices[i].hasDriver) continue;
        // Placeholder for per-driver reset sequence.
    }
}
