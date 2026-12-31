#include <wireless.hpp>
#include <wireless_ath9k.hpp>
#include <wireless_rtlwifi.hpp>
#include <wireless_ralink.hpp>
#include <wifi_link.hpp>
#include <pci.hpp>
#include <string.hpp>
#include <io.hpp>
#include <memory.hpp>
#include <mt7922.hpp>
#include <iwlwifi.hpp>
#include <network.hpp>
#include <serial.hpp>

bool g_wifiReal = false;
// Static driver instances (no heap allocator available).
static Ath9kDriver gAth9kDriver;
static RtlwifiDriver gRtlwifiDriver;
static RalinkDriver gRalinkDriver;

// The single data-path bridge that carries the IP stack over an associated
// 802.11 station.  Installed into Network (via wifiLinkSetActive) on connect.
static WifiLink gWifiLink;

// Plain functions around each driver's methods: the kernel runs no global
// constructors, so virtual functions on these globals would not work.
template <typename D> static StaOps opsOf(D* driver) {
    return StaOps{driver,
        [](void* d, const uint8_t* f, uint16_t n) { return static_cast<D*>(d)->txFrame(f, n); },
        [](void* d, uint8_t* b, uint16_t n) { return static_cast<D*>(d)->rxFrame(b, n); },
        [](void* d, const AccessPoint& ap, bool join) { return static_cast<D*>(d)->tune(ap, join); }, nullptr};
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
    {0x8086, 0x272b, "Intel Wi-Fi 7 BE200"},
    {0x8086, 0x7e40, "Intel Wi-Fi 7 or 6E"},
    {0x8086, 0xa840, "Intel Wi-Fi 7 BE201"}, // the others: iwlwifi.cpp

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
    {0x14c3, 0x7961, "MediaTek MT7921 802.11ax"},
    {0x14c3, 0x0608, "MediaTek MT7921 802.11ax"},
    {0x14c3, 0x7922, "MediaTek MT7922 802.11ax"},
    {0x14c3, 0x0616, "MediaTek MT7922 802.11ax"},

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
        d.problem = nullptr;
    }
    deviceCount = 0;
    cardReady = joined = false;
    mediatek = 0;
    initialized = false;
    clearAps();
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

    // Give the first card that works to its driver.
    for (uint8_t i = 0; i < deviceCount && !cardReady; i++) {
        WirelessDevice& d = devices[i];
        const char* chip = nullptr;
        const char* isIntel = intelMatch(d.vendorId, d.deviceId);
        if (isIntel || mt7922Match(d.vendorId, d.deviceId)) {
            // Loading its firmware takes a while, so that waits for the first scan.
            uint8_t bus = d.bus, dev = d.device, fn = d.function;
            uint64_t bar = Pci::readConfig32(bus, dev, fn, 0x10);
            if ((bar & 6) == 4) bar |= static_cast<uint64_t>(Pci::readConfig32(bus, dev, fn, 0x14)) << 32;
            bar &= ~15ull;
            window = bar ? mapDevice(bar, isIntel ? 0x4000 : 0x100000) : 0;
            if (!window) { d.problem = bar ? "its registers are out of reach; use the 64-bit system" : "the firmware gave it no memory"; continue; }
            // Memory access and transfers on, interrupts off, no link power saving.
            uint32_t command = Pci::readConfig32(bus, dev, fn, 4) & 0xFFFF;
            Pci::writeConfig32(bus, dev, fn, 4, command | 1u << 10 | 6);
            uint8_t at = static_cast<uint8_t>(Pci::readConfig32(bus, dev, fn, 0x34) & 0xFC);
            for (int k = 0; at && k < 48; k++) {
                uint32_t cap = Pci::readConfig32(bus, dev, fn, at);
                if ((cap & 0xFF) == 0x10) Pci::writeConfig32(bus, dev, fn, static_cast<uint8_t>(at + 16), Pci::readConfig32(bus, dev, fn, static_cast<uint8_t>(at + 16)) & 0xFFFC);
                at = static_cast<uint8_t>(cap >> 8 & 0xFC);
            }
            if (isIntel) { intel = d.deviceId; intelOps(card); chip = isIntel; }
            else { mediatek = d.deviceId; mt7922Ops(card); chip = d.name; }
        } else if (d.vendorId == 0x168c) {
            if (gAth9kDriver.init(&d)) { card = opsOf(&gAth9kDriver); gAth9kDriver.stationMac(mac); chip = gAth9kDriver.chipName(); }
        } else if (d.vendorId == 0x10ec) {
            if (gRtlwifiDriver.init(&d)) { card = opsOf(&gRtlwifiDriver); gRtlwifiDriver.stationMac(mac); chip = gRtlwifiDriver.chipName(); }
        } else if (d.vendorId == 0x1814 || d.vendorId == 0x14c3) {
            if (gRalinkDriver.init(&d)) { card = opsOf(&gRalinkDriver); gRalinkDriver.stationMac(mac); chip = gRalinkDriver.chipName(); }
        } else if (d.vendorId == 0x8086 || d.vendorId == 0x14e4 || d.vendorId == 0x1166) {
            // These start the chip, but scanning and joining go through
            // firmware commands that are not written.
            d.problem = "scanning and joining are not written for this maker";
        }
        if (!chip) { if (!d.problem) d.problem = "there is no driver for it, or the chip did not start"; continue; }
        d.hasDriver = cardReady = true;
        if (chip != d.name) copyString(chip, d.name, sizeof(d.name));
    }
}

bool Wireless::detected() { // looks only when somebody asks
    if (!initialized) init();
    return deviceCount > 0;
}

uint8_t Wireless::count() const {
    return deviceCount;
}

const WirelessDevice* Wireless::device(uint8_t index) const {
    if (index >= deviceCount) return nullptr;
    return &devices[index];
}


const char* Wireless::start() {
    if (!cardReady) return "no wireless card that works";
    if (!mediatek && !intel) return nullptr;
    const char* why = intel ? intelStart(window, intel) : mt7922Start(window, mediatek);
    if (intel) intelMac(mac); else mt7922Mac(mac);
    return why;
}

const char* Wireless::scan() {
    clearAps();
    bool again = false;
    gWifiLink.pause(true); // the card leaves the channel meanwhile
    const char* why = start();
    if (!why) {
        if (intel) why = intelScan(aps, apResultCount, WIRELESS_MAX_APS);
        else if (mediatek) why = mt7922Scan(aps, apResultCount, WIRELESS_MAX_APS);
        else { staScan(card, mac, aps, apResultCount, WIRELESS_MAX_APS); again = joined; }
    }
    if (again) card.tune(card.self, current, true);
    gWifiLink.pause(false);
    for (uint8_t i = 0; i < apResultCount; i++) aps[i].connected = joined && !memcmp(aps[i].bssid, current.bssid, 6);
    return why;
}

uint8_t Wireless::apCount() const {
    return apResultCount;
}

const AccessPoint* Wireless::ap(uint8_t index) const {
    if (index >= apResultCount) return nullptr;
    return &aps[index];
}

const char* Wireless::connect(const char* ssid, const char* passphrase) {
    const AccessPoint* found = find(ssid);
    if (!found) return "no such network in the last scan";
    AccessPoint ap = *found;
    disconnect();
    const char* why = start();
    if (why) return why;
    static StaKeys keys;
    why = staJoin(card, mac, ap, passphrase ? passphrase : "", keys);
    if (!why) {
        current = ap;
        joined = true;
        gWifiLink.reset();
        gWifiLink.configure(WifiPhyOps{card.self, card.tx, card.rx}, mac, ap.bssid, keys);
        wifiLinkSetActive(&gWifiLink);
        g_net->useWifi(&gWifiLink);
        for (uint8_t i = 0; i < apResultCount; i++) aps[i].connected = !memcmp(aps[i].bssid, ap.bssid, 6);
    } else if (intel) intelLeave();
    else if (mediatek) mt7922Leave();
    memset(&keys, 0, sizeof(keys));
    return why;
}

void Wireless::disconnect() {
    if (!joined) return;
    joined = false;
    if (!gWifiLink.wasLost()) staLeave(card, mac, current.bssid);
    if (intel) intelLeave();
    if (mediatek) mt7922Leave();
    // The network goes back to the cable.
    wifiLinkSetActive(nullptr);
    gWifiLink.reset();
    g_net->useWifi(nullptr);
    for (uint8_t i = 0; i < apResultCount; i++) aps[i].connected = false;
}

bool Wireless::isConnected() const { return joined && !gWifiLink.wasLost(); }

// Several access points can share a name: the strongest that can be joined.
const AccessPoint* Wireless::find(const char* ssid) const {
    const AccessPoint* best = nullptr;
    for (uint8_t i = 0; i < apResultCount; i++) {
        const AccessPoint& a = aps[i];
        if (strcmp(a.ssid, ssid) != 0) continue;
        if (!best || (!a.refuse && best->refuse) || (!a.refuse == !best->refuse && a.rssi > best->rssi)) best = &a;
    }
    return best;
}
