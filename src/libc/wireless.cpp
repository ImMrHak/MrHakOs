#include <wireless.hpp>
#include <pci.hpp>
#include <string.hpp>
#include <io.hpp>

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
    {0x14e4, 0x4312, "Broadcom BCM4312 802.11b/g"},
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

bool Wireless::scan() {
    // A real scan would build probe-request frames and wait for responses from
    // access points.  MrHakOS has no wireless MAC/PHY driver yet, so this is a
    // placeholder that returns success only once a driver is bound.
    for (uint8_t i = 0; i < deviceCount; i++) {
        if (devices[i].hasDriver) return false; // driver would run scan
    }
    return false;
}

bool Wireless::connect() {
    // A real connection would perform 802.11 authentication, association, and
    // 4-way WPA2 handshake (or open-network join).  Until a driver is bound,
    // this returns false so the UI can explain the limitation.
    for (uint8_t i = 0; i < deviceCount; i++) {
        if (devices[i].hasDriver) return false; // driver would run connect
    }
    return false;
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
