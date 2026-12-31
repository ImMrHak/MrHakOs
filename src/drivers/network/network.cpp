#include <network.hpp>
#include <cards.hpp>
#include <heap.hpp>
#include <memory.hpp>
#include <rtl8125.hpp>
#include <crypto.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <task.hpp>
#include <wifi_link.hpp>
#include <text.hpp>

static const uint16_t RTL8139_VENDOR = 0x10EC;
static const uint16_t RTL8139_DEVICE = 0x8139;
static const uint16_t RTL8168_DEVICE = 0x8168;
static const uint16_t RTL8169_DEVICE = 0x8169;
static const uint16_t RTL8161_DEVICE = 0x8161;
static const uint16_t INTEL_VENDOR = 0x8086;
static const char* HEX = "0123456789ABCDEF";

static const uint32_t DEFAULT_IP      = 0u;
static const uint32_t DEFAULT_GATEWAY = 0u;
static const uint32_t DEFAULT_DNS     = 0u;
static const uint32_t DEFAULT_NETMASK = 0u;

static const uint16_t TCP_MAX_SEGMENT = 1024;
static const uint16_t ETH_ARP  = 0x0806;
static const uint16_t ETH_IPV4 = 0x0800;
static const uint8_t BROADCAST_MAC[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
static const uint32_t BROADCAST_IP = 0xffffffffu;
static const uint32_t ZERO_IP = 0u;

// 32 KiB ring: must hold a full TCP receive window arriving in one burst.
static const uint16_t RTL_RING = 32768;
static uint8_t* rtlRxBuffer = nullptr;   // only for a card that needs it
static const size_t RTL_RX_BYTES = 32768 + 16 + 1536;
static uint8_t txFrame[1536] __attribute__((aligned(4)));

static const uint8_t NIC_NONE = 0;
static const uint8_t NIC_RTL8139 = 1;
static const uint8_t NIC_RTL8169 = 2;
static const uint8_t NIC_E1000 = 3;
static const uint8_t NIC_CARD = 4;      // one with a file of its own: cards.hpp
static WiredCard* g_card = nullptr;
static const uint32_t RTL_DESC_OWN = 0x80000000u;
static const uint32_t RTL_DESC_EOR = 0x40000000u;
static const uint32_t RTL_DESC_FS  = 0x20000000u;
static const uint32_t RTL_DESC_LS  = 0x10000000u;
static const uint16_t RTL8169_RX_DESC_COUNT = 128; // a gigabit burst while the CPU is busy
static const uint16_t RTL8169_TX_DESC_COUNT = 16;
static const uint16_t RTL8169_RX_BUF_SIZE = 2048;

static bool rtl8169UseMmio = false;
static bool rtlIs8125 = false;
static uintptr_t rtl8169RegBase = 0;

static uint8_t rtl8169Read8(uint16_t off) {
    if (rtl8169UseMmio) return *reinterpret_cast<volatile uint8_t*>(rtl8169RegBase + off);
    return inb(static_cast<uint16_t>(rtl8169RegBase + off));
}

static uint16_t rtl8169Read16(uint16_t off) {
    if (rtl8169UseMmio) return *reinterpret_cast<volatile uint16_t*>(rtl8169RegBase + off);
    return inw(static_cast<uint16_t>(rtl8169RegBase + off));
}

static void rtl8169Write8(uint16_t off, uint8_t v) {
    if (rtl8169UseMmio) *reinterpret_cast<volatile uint8_t*>(rtl8169RegBase + off) = v;
    else outb(static_cast<uint16_t>(rtl8169RegBase + off), v);
}

static void rtl8169Write16(uint16_t off, uint16_t v) {
    if (rtl8169UseMmio) *reinterpret_cast<volatile uint16_t*>(rtl8169RegBase + off) = v;
    else outw(static_cast<uint16_t>(rtl8169RegBase + off), v);
}

static void rtl8169Write32(uint16_t off, uint32_t v) {
    if (rtl8169UseMmio) *reinterpret_cast<volatile uint32_t*>(rtl8169RegBase + off) = v;
    else outl(static_cast<uint16_t>(rtl8169RegBase + off), v);
}

struct Rtl8169Desc {
    volatile uint32_t command;
    volatile uint32_t vlan;
    volatile uint32_t lowBuf;
    volatile uint32_t highBuf;
} __attribute__((packed));

static Rtl8169Desc* rtl8169RxDesc = nullptr;     // rings and buffers come from the heap
static Rtl8169Desc* rtl8169TxDesc = nullptr;
static uint8_t (*rtl8169RxBuffers)[RTL8169_RX_BUF_SIZE] = nullptr;
static uint8_t (*rtl8169TxBuffers)[RTL8169_RX_BUF_SIZE] = nullptr;

static bool e1000UseIo = false;
static uintptr_t e1000RegBase = 0;
static const uint16_t E1000_RX_DESC_COUNT = 64;
static const uint16_t E1000_TX_DESC_COUNT = 16;
static const uint16_t E1000_RX_BUF_SIZE = 2048;

struct E1000RxDesc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint16_t checksum;
    volatile uint8_t status;
    volatile uint8_t errors;
    volatile uint16_t special;
} __attribute__((packed));

struct E1000TxDesc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint8_t cso;
    volatile uint8_t cmd;
    volatile uint8_t status;
    volatile uint8_t css;
    volatile uint16_t special;
} __attribute__((packed));

static E1000RxDesc e1000RxDesc[E1000_RX_DESC_COUNT] __attribute__((aligned(16)));
static E1000TxDesc e1000TxDesc[E1000_TX_DESC_COUNT] __attribute__((aligned(16)));
static uint8_t e1000RxBuffers[E1000_RX_DESC_COUNT][E1000_RX_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t e1000TxBuffers[E1000_TX_DESC_COUNT][1536] __attribute__((aligned(16)));

static uint32_t e1000Read32(uint32_t off) {
    if (e1000UseIo) {
        outl(static_cast<uint16_t>(e1000RegBase), off);
        return inl(static_cast<uint16_t>(e1000RegBase + 4));
    }
    return *reinterpret_cast<volatile uint32_t*>(e1000RegBase + off);
}

static void e1000Write32(uint32_t off, uint32_t value) {
    if (e1000UseIo) {
        outl(static_cast<uint16_t>(e1000RegBase), off);
        outl(static_cast<uint16_t>(e1000RegBase + 4), value);
        return;
    }
    *reinterpret_cast<volatile uint32_t*>(e1000RegBase + off) = value;
}

static void wr16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }

Network::Network() {
    clearInfo();
    pciDevice.present = false;
    rxOffset = 0;
    txIndex = 0;
    polling = false;
    connections = nullptr;
    udpSockets = nullptr;
    echoes = nullptr;
    nextEcho = 1;
    nextIpId = 1;
    changes = 0;
}

void Network::clearInfo() {
    memset(&info, 0, sizeof(info));
    memset(neighbors, 0, sizeof(neighbors));
    dhcpState = 0;
    dhcpOfferSeen = dhcpAckSeen = dhcpRenewing = false;
    router6Until = solicitMs = 0;
    solicits = 0;
    nicKind = NIC_NONE;
}

static bool findCard(PciDeviceInfo* out) { // of Intel, or that of a virtual machine
    for (int bus = 0; bus < 256; bus++) for (uint8_t dev = 0; dev < 32; dev++) for (uint8_t f = 0; f < 8; f++) {
        const uint8_t b = static_cast<uint8_t>(bus);
        const uint32_t id = Pci::readConfig32(b, dev, f, 0);
        if ((id & 0xFFFF) == 0xFFFF) { if (!f) break; continue; }
        const uint16_t vendor = static_cast<uint16_t>(id), device = static_cast<uint16_t>(id >> 16);
        if (Pci::readConfig16(b, dev, f, 0x0A) == 0x0200 && ((vendor == INTEL_VENDOR && intelKind(device)) || (vendor == 0x1AF4 && (device == 0x1000 || device == 0x1041)))) { Pci::fillDeviceInfo(b, dev, f, out); return true; }
        if (!f && !(Pci::readConfig8(b, dev, 0, 0x0E) & 0x80)) break;
    }
    return false;
}
void Network::init() {
    Serial::writeString("[net] init start\n");
    clearInfo();
    Serial::writeString("[net] after clearInfo\n");
    Serial::writeString("[net] scanning PCI bus\n");

    PciDeviceInfo device;
    if (Pci::findDevice(RTL8139_VENDOR, RTL8139_DEVICE, &device)) {
        info.pciPresent = true;
        pciDevice = device;
        initRtl8139(device);
        return;
    }
    if (Pci::findDevice(RTL8139_VENDOR, RTL8168_DEVICE, &device) ||
        Pci::findDevice(RTL8139_VENDOR, RTL8169_DEVICE, &device) ||
        Pci::findDevice(RTL8139_VENDOR, RTL8161_DEVICE, &device)) {
        info.pciPresent = true;
        pciDevice = device;
        initRtl8169(device);
        return;
    }
    if (Pci::findDevice(RTL8139_VENDOR, 0x8125, &device)) {
        info.pciPresent = true;
        pciDevice = device;
        initRtl8125(device);
        return;
    }
    if (findCard(&device)) {
        info.pciPresent = true;
        pciDevice = device;
        if (device.vendorId == INTEL_VENDOR && intelKind(device.deviceId) == 1) { initE1000(device); return; }
        g_card = device.vendorId == INTEL_VENDOR ? intelStart(device) : virtioStart(device);
        if (!g_card) return;
        nicKind = NIC_CARD;
        info.irqLine = device.irqLine;
        copyText(info.nicName, sizeof(info.nicName), g_card->port.name);
        memcpy(info.mac, g_card->port.mac, 6);
        info.rtl8139Present = info.rxEnabled = true;
        refreshLink();
        Serial::writeString("[net] "); Serial::writeString(info.nicName); Serial::writeString(" started\n");
        return;
    }

    if (Pci::findClass(0x02, 0x00, &device)) {
        info.pciPresent = true;
        pciDevice = device;
        info.ioBase = device.bar0;
        info.irqLine = device.irqLine;
        const char name[] = "Ethernet";
        int i = 0; for (; name[i] && i < 31; i++) info.nicName[i] = name[i]; info.nicName[i] = 0;
        Serial::writeString("[net] found unsupported ethernet PCI device vendor=0x");
        Serial::writeHex16(device.vendorId);
        Serial::writeString(" device=0x");
        Serial::writeHex16(device.deviceId);
        Serial::writeString("\n");
        return;
    }

    Serial::writeString("[net] no PCI ethernet NIC detected\n");
}

void Network::initRtl8139(const PciDeviceInfo& device) {
    nicKind = NIC_RTL8139;
    info.rtl8139Present = true;
    info.ioBase = device.bar0 & 0xFFFFFFFC;
    info.irqLine = device.irqLine;
    const char name[] = "RTL8139";
    int i = 0; for (; name[i] && i < 31; i++) info.nicName[i] = name[i]; info.nicName[i] = 0;

    // Enable PCI I/O space, memory space, and bus mastering.
    uint16_t cmd = Pci::readConfig16(device.bus, device.device, device.function, 0x04);
    cmd |= 0x0007;
    Pci::writeConfig16(device.bus, device.device, device.function, 0x04, cmd);

    if (info.ioBase != 0) {
        // Power on, reset, and set RX buffer.
        outb(static_cast<uint16_t>(info.ioBase + 0x52), 0x00);
        outb(static_cast<uint16_t>(info.ioBase + 0x37), 0x10);
        for (int spin = 0; spin < 100000; spin++) {
            if ((inb(static_cast<uint16_t>(info.ioBase + 0x37)) & 0x10) == 0) break;
        }

        if (!rtlRxBuffer) {
            const uintptr_t raw = reinterpret_cast<uintptr_t>(kmalloc(RTL_RX_BYTES + 16));
            if (!raw) return;
            rtlRxBuffer = reinterpret_cast<uint8_t*>((raw + 15) & ~static_cast<uintptr_t>(15));
        }
        uint32_t rxBufferPhys = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlRxBuffer));
        rxOffset = 0;
        txIndex = 0;
        memset(rtlRxBuffer, 0, RTL_RX_BYTES);
        outl(static_cast<uint16_t>(info.ioBase + 0x30), rxBufferPhys);

        // Accept broadcast, physical-match, and ARP/IP multicast-ish packets.
        outl(static_cast<uint16_t>(info.ioBase + 0x44), 0x00000F | (1 << 7) | (2 << 11)); // WRAP, 32 KiB ring
        outl(static_cast<uint16_t>(info.ioBase + 0x08), 0xFFFFFFFFu); // every multicast group: IPv6 needs several
        outl(static_cast<uint16_t>(info.ioBase + 0x0C), 0xFFFFFFFFu);
        outl(static_cast<uint16_t>(info.ioBase + 0x40), 0x03000700);
        outw(static_cast<uint16_t>(info.ioBase + 0x3C), 0x0000); // poll for now, no IRQs
        outw(static_cast<uint16_t>(info.ioBase + 0x3E), 0xFFFF); // clear pending status
        outb(static_cast<uint16_t>(info.ioBase + 0x37), 0x0C);   // RE | TE

        for (int m = 0; m < 6; m++) info.mac[m] = inb(static_cast<uint16_t>(info.ioBase + m));
        uint8_t mediaStatus = inb(static_cast<uint16_t>(info.ioBase + 0x58));
        info.linkUp = (mediaStatus & 0x04) == 0;
        info.rxEnabled = true;
    }

    Serial::writeString("[net] RTL8139 detected at PCI ");
    Serial::writeHex8(device.bus); Serial::writeChar(':'); Serial::writeHex8(device.device); Serial::writeChar('.'); Serial::writeHex8(device.function);
    Serial::writeString(" io=0x"); Serial::writeHex32(info.ioBase);
    Serial::writeString(" irq="); Serial::writeHex8(info.irqLine);
    Serial::writeString(" mac="); char macText[18]; formatMac(macText, sizeof(macText)); Serial::writeString(macText);
    Serial::writeString(" ip="); char ipText[16]; formatIp(info.ipAddress, ipText, sizeof(ipText)); Serial::writeString(ipText);
    Serial::writeString(" dns="); formatIp(info.dnsIp, ipText, sizeof(ipText)); Serial::writeString(ipText);
    Serial::writeString("\n");
}

void Network::realtekRings() {
    if (!rtl8169RxDesc) {
        size_t rings = 4096, size = rings + (RTL8169_RX_DESC_COUNT + RTL8169_TX_DESC_COUNT) * static_cast<size_t>(RTL8169_RX_BUF_SIZE);
        uintptr_t m = reinterpret_cast<uintptr_t>(kmalloc(size + 4096));
        if (!m) { Serial::writeString("[net] no memory for the Realtek rings\n"); return; }
        m = (m + 4095) & ~static_cast<uintptr_t>(4095);
        memset(reinterpret_cast<void*>(m), 0, size);
        rtl8169RxDesc = reinterpret_cast<Rtl8169Desc*>(m);
        rtl8169TxDesc = reinterpret_cast<Rtl8169Desc*>(m + 3072);
        rtl8169RxBuffers = reinterpret_cast<uint8_t (*)[RTL8169_RX_BUF_SIZE]>(m + rings);
        rtl8169TxBuffers = rtl8169RxBuffers + RTL8169_RX_DESC_COUNT;
    }
    txIndex = 0;
    rxOffset = 0;

    for (uint16_t r = 0; r < RTL8169_RX_DESC_COUNT; r++) {
        rtl8169RxDesc[r].command = RTL_DESC_OWN | (r == RTL8169_RX_DESC_COUNT - 1 ? RTL_DESC_EOR : 0) | RTL8169_RX_BUF_SIZE;
        rtl8169RxDesc[r].vlan = 0;
        rtl8169RxDesc[r].lowBuf = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169RxBuffers[r]));
        rtl8169RxDesc[r].highBuf = 0;
    }
    for (uint16_t t = 0; t < RTL8169_TX_DESC_COUNT; t++) {
        rtl8169TxDesc[t].command = (t == RTL8169_TX_DESC_COUNT - 1 ? RTL_DESC_EOR : 0);
        rtl8169TxDesc[t].vlan = 0;
        rtl8169TxDesc[t].lowBuf = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169TxBuffers[t]));
        rtl8169TxDesc[t].highBuf = 0;
    }
}

// The 2.5 Gbit/s chip. Its extra registers are only reachable through memory.
void Network::initRtl8125(const PciDeviceInfo& device) {
    nicKind = NIC_RTL8169;
    info.irqLine = device.irqLine;
    memcpy(info.nicName, "RTL8125 2.5G", 13);
    Pci::writeConfig16(device.bus, device.device, device.function, 0x04, Pci::readConfig16(device.bus, device.device, device.function, 0x04) | 7);
    rtl8169RegBase = mapDevice(static_cast<uint64_t>((device.bar2 & 6) == 4 ? device.bar3 : 0) << 32 | (device.bar2 & ~15u), 0x10000);
    rtl8169UseMmio = rtlIs8125 = true;
    if (!rtl8169RegBase) { Serial::writeString("[net] RTL8125: registers not reachable\n"); return; }
    realtekRings();
    if (!rtl8169RxDesc) return;
    for (int m = 0; m < 6; m++) info.mac[m] = rtl8169Read8(static_cast<uint16_t>(m));
    if (!rtl8125Start(rtl8169RegBase, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169TxDesc)), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169RxDesc)))) {
        Serial::writeString("[net] RTL8125: the chip did not start\n");
        return;
    }
    info.ioBase = static_cast<uint32_t>(rtl8169RegBase);
    info.rtl8139Present = info.rxEnabled = true;
    refreshLink();
    Serial::writeString("[net] RTL8125 started\n");
}

// Move the network to a Wi-Fi link, a USB device, or back to the cable. Addresses and
// connections belong to the old network, so they end here.
void Network::useWifi(WifiLink* link) { moveTo(link, link ? nullptr : port); }
void Network::offerPort(EthernetPort* p) {
    offered = p;
    if (!p && port) moveTo(nullptr, nullptr);
}
void Network::moveTo(WifiLink* link, EthernetPort* usb) {
    static struct { bool saved, present, rx, up; char name[32]; uint8_t mac[6]; } cable;
    port = link ? nullptr : usb;
    if ((link || usb) && !cable.saved) {
        cable.present = info.rtl8139Present; cable.rx = info.rxEnabled; cable.up = info.linkUp;
        memcpy(cable.name, info.nicName, sizeof(cable.name));
        memcpy(cable.mac, info.mac, 6);
        cable.saved = true;
    }
    for (TcpConn* c = connections; c; c = c->next) c->reset = true;
    memset(info.ip6, 0, sizeof(info.ip6));
    memset(&info.router6, 0, sizeof(info.router6));
    memset(info.dns6, 0, sizeof(info.dns6));
    info.wifi = link != nullptr;
    info.usb = port != nullptr;
    if (port) {
        info.rtl8139Present = info.rxEnabled = info.linkUp = true;
        copyText(info.nicName, sizeof(info.nicName), port->name);
        memcpy(info.mac, port->mac, 6);
    } else if (link) {
        info.rtl8139Present = info.rxEnabled = info.linkUp = true;
        memcpy(info.nicName, "Wi-Fi", 6);
        link->getStationMac(info.mac);
    } else if (cable.saved) {
        info.rtl8139Present = cable.present; info.rxEnabled = cable.rx; info.linkUp = cable.up;
        memcpy(info.nicName, cable.name, sizeof(cable.name));
        memcpy(info.mac, cable.mac, 6);
        cable.saved = false;
    }
    if (!startDhcp()) { info.ipAddress = info.gatewayIp = info.dnsIp = 0; info.dhcpConfigured = false; }
}

bool Network::refreshLink() {
    if (!info.rtl8139Present) return false;
    bool was = info.linkUp;
    if (WifiLink* link = wifiLinkActive()) info.linkUp = !link->wasLost();
    else if (port) info.linkUp = true;
    else if (nicKind == NIC_RTL8139) info.linkUp = (inb(static_cast<uint16_t>(info.ioBase + 0x58)) & 4) == 0;
    else if (nicKind == NIC_CARD) info.linkUp = g_card->linked();
    else if (nicKind == NIC_E1000) info.linkUp = (e1000Read32(8) & 2) != 0;
    else if (rtlIs8125) { uint32_t mbit; info.linkUp = rtl8125Link(rtl8169RegBase, &mbit); }
    else info.linkUp = (rtl8169Read8(0x6C) & 2) != 0;
    if (info.linkUp != was) Serial::writeString(info.wifi ? "[net] the access point ended the connection\n" : info.linkUp ? "[net] cable connected\n" : "[net] no cable, or it was unplugged\n");
    return info.linkUp;
}

void Network::initRtl8169(const PciDeviceInfo& device) {
    nicKind = NIC_RTL8169;
    info.rtl8139Present = true; // Existing higher network stack treats this as "supported Realtek NIC".
    info.ioBase = device.bar0 & 0xFFFFFFFC;
    info.irqLine = device.irqLine;
    const char name[] = "RTL8168/8169";
    int i = 0; for (; name[i] && i < 31; i++) info.nicName[i] = name[i]; info.nicName[i] = 0;

    rtl8169UseMmio = false;
    rtl8169RegBase = 0;
    uint32_t bars[6] = { device.bar0, device.bar1, device.bar2, device.bar3, device.bar4, device.bar5 };

    // Real RTL8111/8168 cards can expose their usable register window on
    // different BARs depending on BIOS/firmware. Prefer I/O space because this
    // kernel has no paging/MMIO mapping layer yet, then fall back to MMIO.
    for (int b = 0; b < 6 && rtl8169RegBase == 0; b++) {
        if (bars[b] != 0 && bars[b] != 0xffffffffu && (bars[b] & 0x1)) {
            rtl8169RegBase = static_cast<uintptr_t>(bars[b] & 0xFFFFFFFCu);
            rtl8169UseMmio = false;
        }
    }
    for (int b = 0; b < 6 && rtl8169RegBase == 0; b++) {
        if (bars[b] != 0 && bars[b] != 0xffffffffu && (bars[b] & 0x1) == 0) {
            rtl8169RegBase = static_cast<uintptr_t>(bars[b] & 0xFFFFFFF0u);
            rtl8169UseMmio = true;
        }
    }
    if (rtl8169RegBase == 0) {
        Serial::writeString("[net] RTL8168/8169 found but no usable I/O or MMIO BAR is enabled\n");
        return;
    }
    info.ioBase = static_cast<uint32_t>(rtl8169RegBase);

    uint16_t cmd = Pci::readConfig16(device.bus, device.device, device.function, 0x04);
    cmd |= 0x0007; // I/O space | memory space | bus mastering
    Pci::writeConfig16(device.bus, device.device, device.function, 0x04, cmd);

    // Wake the chip and unlock config registers. Some real RTL8168 revisions
    // stay in low-power mode after firmware unless Config1 PM bits are cleared.
    rtl8169Write8(0x50, 0xC0);
    rtl8169Write8(0x52, 0x00);
    rtl8169Write8(0x37, 0x10); // reset
    for (int spin = 0; spin < 1000000; spin++) {
        if ((rtl8169Read8(0x37) & 0x10) == 0) break;
    }

    for (int m = 0; m < 6; m++) info.mac[m] = rtl8169Read8(static_cast<uint16_t>(m));

    realtekRings();
    if (!rtl8169RxDesc) return;

    rtl8169Write8(0x50, 0xC0);        // unlock config regs
    rtl8169Write16(0x3C, 0x0000);     // poll for now, no IRQs/MSI
    rtl8169Write16(0x3E, 0xFFFF);     // clear pending status
    rtl8169Write32(0x08, 0xFFFFFFFFu); // every multicast group: IPv6 needs several
    rtl8169Write32(0x0C, 0xFFFFFFFFu);
    rtl8169Write32(0x44, 0x0000E70F); // accept broadcast/multicast/physical match, unlimited DMA/FIFO
    rtl8169Write32(0x40, 0x03000700); // normal IFG, unlimited DMA
    rtl8169Write16(0xDA, 0x1FFF);     // receive max size
    rtl8169Write8(0xEC, 0x3B);        // max transmit packet size
    rtl8169Write16(0xE0, static_cast<uint16_t>(rtl8169Read16(0xE0) & ~0x0010u)); // keep 32-bit descriptor mode
    rtl8169Write32(0x20, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169TxDesc)));
    rtl8169Write32(0x24, 0);
    rtl8169Write32(0xE4, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169RxDesc)));
    rtl8169Write32(0xE8, 0);
    rtl8169Write8(0x37, 0x0C);        // enable RX | TX after rings are installed
    rtl8169Write16(0x3E, 0xFFFF);     // clear pending status after enabling
    rtl8169Write8(0x50, 0x00);        // lock config regs

    uint8_t phyStatus = rtl8169Read8(0x6C);
    for (int spin = 0; spin < 2000000 && (phyStatus & 0x02) == 0; spin++) {
        phyStatus = rtl8169Read8(0x6C);
    }
    info.linkUp = (phyStatus & 0x02) != 0;
    info.rxEnabled = true;

    Serial::writeString("[net] RTL8168/8169 detected at PCI ");
    Serial::writeHex8(device.bus); Serial::writeChar(':'); Serial::writeHex8(device.device); Serial::writeChar('.'); Serial::writeHex8(device.function);
    Serial::writeString(rtl8169UseMmio ? " mmio=0x" : " io=0x"); Serial::writeHex32(info.ioBase);
    Serial::writeString(" bar2=0x"); Serial::writeHex32(device.bar2);
    Serial::writeString(" bar4=0x"); Serial::writeHex32(device.bar4);
    Serial::writeString(" irq="); Serial::writeHex8(info.irqLine);
    Serial::writeString(" cmd=0x"); Serial::writeHex8(rtl8169Read8(0x37));
    Serial::writeString(" isr=0x"); Serial::writeHex16(rtl8169Read16(0x3E));
    Serial::writeString(" phy=0x"); Serial::writeHex8(rtl8169Read8(0x6C));
    Serial::writeString(" mac="); char macText[18]; formatMac(macText, sizeof(macText)); Serial::writeString(macText);
    Serial::writeString(" ip="); char ipText[16]; formatIp(info.ipAddress, ipText, sizeof(ipText)); Serial::writeString(ipText);
    Serial::writeString("\n");
}

void Network::initE1000(const PciDeviceInfo& device) {
    nicKind = NIC_E1000;
    info.rtl8139Present = true; // Historical flag means "supported Ethernet NIC" to the stack/UI.
    info.irqLine = device.irqLine;
    const char name[] = "Intel E1000";
    int i = 0; for (; name[i] && i < 31; i++) info.nicName[i] = name[i]; info.nicName[i] = 0;

    uint32_t bars[6] = { device.bar0, device.bar1, device.bar2, device.bar3, device.bar4, device.bar5 };
    e1000UseIo = false;
    e1000RegBase = 0;
    for (int b = 0; b < 6 && e1000RegBase == 0; b++) {
        if (bars[b] != 0 && bars[b] != 0xffffffffu && (bars[b] & 0x1) == 0) {
            e1000RegBase = b ? static_cast<uintptr_t>(bars[b] & 0xFFFFFFF0u) : mapDevice(static_cast<uint64_t>((bars[0] & 6) == 4 ? bars[1] : 0) << 32 | (bars[0] & ~15u), 0x20000);
            e1000UseIo = false;
        }
    }
    for (int b = 0; b < 6 && e1000RegBase == 0; b++) {
        if (bars[b] != 0 && bars[b] != 0xffffffffu && (bars[b] & 0x1)) {
            e1000RegBase = static_cast<uintptr_t>(bars[b] & 0xFFFFFFFCu);
            e1000UseIo = true;
        }
    }
    if (e1000RegBase == 0) {
        Serial::writeString("[net] Intel E1000 found but no usable I/O or MMIO BAR is enabled\n");
        return;
    }
    info.ioBase = static_cast<uint32_t>(e1000RegBase);

    uint16_t cmd = Pci::readConfig16(device.bus, device.device, device.function, 0x04);
    cmd |= 0x0007; // I/O space | memory space | bus mastering
    Pci::writeConfig16(device.bus, device.device, device.function, 0x04, cmd);

    e1000Write32(0x00D8, 0xFFFFFFFFu); // IMC: poll for now, disable interrupts
    uint32_t ctrl = e1000Read32(0x0000);
    e1000Write32(0x0000, ctrl | 0x00000040u); // set link up on emulated/PHY-backed parts

    uint32_t ral = e1000Read32(0x5400);
    uint32_t rah = e1000Read32(0x5404);
    info.mac[0] = static_cast<uint8_t>(ral);
    info.mac[1] = static_cast<uint8_t>(ral >> 8);
    info.mac[2] = static_cast<uint8_t>(ral >> 16);
    info.mac[3] = static_cast<uint8_t>(ral >> 24);
    info.mac[4] = static_cast<uint8_t>(rah);
    info.mac[5] = static_cast<uint8_t>(rah >> 8);

    memset(e1000RxBuffers, 0, sizeof(e1000RxBuffers));
    memset(e1000TxBuffers, 0, sizeof(e1000TxBuffers));
    memset(e1000RxDesc, 0, sizeof(e1000RxDesc));
    memset(e1000TxDesc, 0, sizeof(e1000TxDesc));
    rxOffset = 0;
    txIndex = 0;

    for (uint16_t r = 0; r < E1000_RX_DESC_COUNT; r++) {
        e1000RxDesc[r].addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(e1000RxBuffers[r]));
        e1000RxDesc[r].status = 0;
    }
    for (uint16_t t = 0; t < E1000_TX_DESC_COUNT; t++) {
        e1000TxDesc[t].addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(e1000TxBuffers[t]));
        e1000TxDesc[t].status = 0x01; // DD: software may use it
    }

    uint32_t rxBase = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e1000RxDesc));
    e1000Write32(0x2800, rxBase);
    e1000Write32(0x2804, 0);
    e1000Write32(0x2808, E1000_RX_DESC_COUNT * sizeof(E1000RxDesc));
    e1000Write32(0x2810, 0);
    e1000Write32(0x2818, E1000_RX_DESC_COUNT - 1);

    uint32_t txBase = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e1000TxDesc));
    e1000Write32(0x3800, txBase);
    e1000Write32(0x3804, 0);
    e1000Write32(0x3808, E1000_TX_DESC_COUNT * sizeof(E1000TxDesc));
    e1000Write32(0x3810, 0);
    e1000Write32(0x3818, 0);
    e1000Write32(0x5008, e1000Read32(0x5008) & ~0x8000u); // RFCTL: the simple kind of receive entries
    e1000Write32(0x0410, 0x0060200Au); // TIPG: conservative inter-packet gap
    e1000Write32(0x0400, 0x010400FAu); // TCTL: enable TX, pad short packets, sane CT/COLD
    e1000Write32(0x0100, 0x04008012u); // RCTL: enable RX, accept broadcast and multicast, strip CRC, 2048-byte buffers

    info.linkUp = (e1000Read32(0x0008) & 0x00000002u) != 0;
    info.rxEnabled = true;

    Serial::writeString("[net] Intel E1000 detected at PCI ");
    Serial::writeHex8(device.bus); Serial::writeChar(':'); Serial::writeHex8(device.device); Serial::writeChar('.'); Serial::writeHex8(device.function);
    Serial::writeString(e1000UseIo ? " io=0x" : " mmio=0x"); Serial::writeHex32(info.ioBase);
    Serial::writeString(" irq="); Serial::writeHex8(info.irqLine);
    Serial::writeString(" status=0x"); Serial::writeHex32(e1000Read32(0x0008));
    Serial::writeString(" mac="); char macText[18]; formatMac(macText, sizeof(macText)); Serial::writeString(macText);
    Serial::writeString("\n");
}

void Network::formatMac(char* out, int outLen) const {
    if (!out || outLen <= 0) return;
    int p = 0;
    for (int i = 0; i < 6; i++) {
        if (p + 2 >= outLen) break;
        out[p++] = HEX[(info.mac[i] >> 4) & 0xF]; out[p++] = HEX[info.mac[i] & 0xF];
        if (i != 5 && p + 1 < outLen) out[p++] = ':';
    }
    if (p >= outLen) {
        p = outLen - 1;
    }
    out[p] = 0;
}

void Network::overrideMac(const uint8_t mac[6]) {
    if (!mac) return;
    for (int i = 0; i < 6; i++) info.mac[i] = mac[i];

    // Pack the address the way each NIC's MAC registers expect.
    uint32_t low  = static_cast<uint32_t>(mac[0]) | (static_cast<uint32_t>(mac[1]) << 8) |
                    (static_cast<uint32_t>(mac[2]) << 16) | (static_cast<uint32_t>(mac[3]) << 24);
    uint32_t high = static_cast<uint32_t>(mac[4]) | (static_cast<uint32_t>(mac[5]) << 8);

    // Reprogram the hardware so the card's own receive filter and TX source use
    // the spoofed address -- not just the frames we build in software. The
    // burned-in factory MAC is never put on the wire.
    bool hw = false;
    if (nicKind == NIC_RTL8139 && info.ioBase != 0) {
        uint16_t io = static_cast<uint16_t>(info.ioBase);
        outb(static_cast<uint16_t>(io + 0x50), 0xC0);   // 9346CR: config write enable
        outl(static_cast<uint16_t>(io + 0x00), low);    // IDR0-3
        outl(static_cast<uint16_t>(io + 0x04), high);   // IDR4-5
        outb(static_cast<uint16_t>(io + 0x50), 0x00);   // 9346CR: lock
        hw = true;
    } else if (nicKind == NIC_RTL8169 && rtl8169RegBase != 0) {
        rtl8169Write8(0x50, 0xC0);                       // unlock config registers
        rtl8169Write32(0x00, low);                       // IDR0-3
        rtl8169Write32(0x04, high);                      // IDR4-5
        rtl8169Write8(0x50, 0x00);                       // lock
        hw = true;
    } else if (nicKind == NIC_CARD) {
        g_card->use(mac);
        hw = true;
    } else if (nicKind == NIC_E1000 && e1000RegBase != 0) {
        e1000Write32(0x5400, low);                       // RAL0
        e1000Write32(0x5404, high | (1u << 31));         // RAH0 | Address Valid
        hw = true;
    }

    char macText[18];
    formatMac(macText, sizeof(macText));
    Serial::writeString(hw ? "[net] hardware MAC reprogrammed by spoofer -> "
                           : "[net] source MAC overridden (no NIC to reprogram) -> ");
    Serial::writeString(macText);
    Serial::writeString("\n");
}

void Network::formatIp(uint32_t ip, char* out, int outLen) const {
    if (!out || outLen <= 0) return;
    uint8_t b[4] = { static_cast<uint8_t>(ip >> 24), static_cast<uint8_t>(ip >> 16), static_cast<uint8_t>(ip >> 8), static_cast<uint8_t>(ip) };
    int p = 0;
    for (int i = 0; i < 4; i++) {
        if (b[i] >= 100 && p < outLen - 1) out[p++] = static_cast<char>('0' + b[i] / 100);
        if (b[i] >= 10 && p < outLen - 1) out[p++] = static_cast<char>('0' + (b[i] / 10) % 10);
        if (p < outLen - 1) out[p++] = static_cast<char>('0' + b[i] % 10);
        if (i != 3 && p < outLen - 1) out[p++] = '.';
    }
    out[p < outLen ? p : outLen - 1] = 0;
}

bool Network::parseIp(const char* text, uint32_t* outIp) const {
    if (!text || !outIp) return false;
    uint32_t parts[4] = {0,0,0,0}; int part = 0; bool haveDigit = false;
    for (int i = 0;; i++) {
        char c = text[i];
        if (c >= '0' && c <= '9') { haveDigit = true; parts[part] = parts[part] * 10 + static_cast<uint32_t>(c - '0'); if (parts[part] > 255) return false; }
        else if (c == '.' && haveDigit && part < 3) { part++; haveDigit = false; }
        else if ((c == 0 || c == ' ') && haveDigit && part == 3) { *outIp = (parts[0]<<24)|(parts[1]<<16)|(parts[2]<<8)|parts[3]; return true; }
        else return false;
    }
}

bool Network::sendFrame(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen) {
    info.txBytes += 14u + payloadLen;
    // When a Wi-Fi station is associated and registered as the active link, the
    // whole IP stack rides over 802.11 instead of the wired NIC: the WifiLink
    // wraps the Ethernet payload in an (optionally CCMP-encrypted) 802.11 data
    // frame and hands it to the bound wireless driver.
    WifiLink* link = wifiLinkActive();
    if (link && link->active()) {
        // Keep the IP stack's source hardware address equal to the 802.11
        // station MAC so DHCP/ARP advertise the address the AP actually sees.
        uint8_t lm[6];
        link->getStationMac(lm);
        for (int i = 0; i < 6; i++) info.mac[i] = lm[i];
        return link->sendEthernet(destMac, etherType, payload, payloadLen);
    }
    EthernetPort* const port = this->port ? this->port : nicKind == NIC_CARD ? &g_card->port : nullptr;
    if (port) {
        if (port != this->port) info.txPackets++;
        if (payloadLen + 14u > sizeof(txFrame)) return false;
        memcpy(txFrame, destMac, 6);
        memcpy(txFrame + 6, info.mac, 6);
        wr16(txFrame + 12, etherType);
        memcpy(txFrame + 14, payload, payloadLen);
        return port->send(port->self, txFrame, payloadLen + 14u);
    }
    if (nicKind == NIC_E1000) return sendFrameE1000(destMac, etherType, payload, payloadLen);
    if (nicKind == NIC_RTL8169) return sendFrameRtl8169(destMac, etherType, payload, payloadLen);
    return sendFrameRtl8139(destMac, etherType, payload, payloadLen);
}

bool Network::sendFrameRtl8139(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen) {
    if (!info.rtl8139Present || !info.rxEnabled || static_cast<uint32_t>(payloadLen) + 14u > sizeof(txFrame)) return false;
    memcpy(txFrame, destMac, 6);
    memcpy(txFrame + 6, info.mac, 6);
    wr16(txFrame + 12, etherType);
    memcpy(txFrame + 14, payload, payloadLen);
    uint16_t frameLen = payloadLen + 14;
    if (frameLen < 60) { memset(txFrame + frameLen, 0, 60 - frameLen); frameLen = 60; }

    uint16_t txBase = static_cast<uint16_t>(info.ioBase + 0x10 + txIndex * 4);
    uint16_t addrBase = static_cast<uint16_t>(info.ioBase + 0x20 + txIndex * 4);
    outl(addrBase, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(txFrame)));
    outl(txBase, frameLen);

    bool ok = false;
    for (int spin = 0; spin < 100000; spin++) {
        uint32_t status = inl(txBase);
        if (status & (1 << 15)) { ok = true; break; }
        if (status & (1 << 14)) { break; }
    }
    txIndex = static_cast<uint8_t>((txIndex + 1) & 3);
    info.txPackets++;
    (void)ok;
    return true;
}

bool Network::sendFrameRtl8169(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen) {
    if (!info.rtl8139Present || !info.rxEnabled || static_cast<uint32_t>(payloadLen) + 14u > 1536u) return false;

    Rtl8169Desc& desc = rtl8169TxDesc[txIndex];
    for (int spin = 0; spin < 300000; spin++) {
        if ((desc.command & RTL_DESC_OWN) == 0) break;
    }
    if (desc.command & RTL_DESC_OWN) return false;

    uint8_t* frame = rtl8169TxBuffers[txIndex];
    memcpy(frame, destMac, 6);
    memcpy(frame + 6, info.mac, 6);
    wr16(frame + 12, etherType);
    memcpy(frame + 14, payload, payloadLen);
    uint16_t frameLen = static_cast<uint16_t>(payloadLen + 14);
    if (frameLen < 60) { memset(frame + frameLen, 0, 60 - frameLen); frameLen = 60; }

    uint32_t eor = (txIndex == RTL8169_TX_DESC_COUNT - 1) ? RTL_DESC_EOR : 0;
    desc.vlan = 0;
    desc.lowBuf = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(frame));
    desc.highBuf = 0;
    desc.command = RTL_DESC_OWN | RTL_DESC_FS | RTL_DESC_LS | eor | frameLen;
    if (rtlIs8125) rtl8125Kick(rtl8169RegBase);
    else rtl8169Write8(0x38, 0x40); // normal-priority TX poll

    // The card goes on by itself; the next frame has a place of its own.
    txIndex = static_cast<uint8_t>((txIndex + 1) % RTL8169_TX_DESC_COUNT);
    info.txPackets++;
    return true;
}

bool Network::sendFrameE1000(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen) {
    if (!info.rtl8139Present || !info.rxEnabled || static_cast<uint32_t>(payloadLen) + 14u > 1536u) return false;

    E1000TxDesc& desc = e1000TxDesc[txIndex];
    for (int spin = 0; spin < 300000; spin++) {
        if (desc.status & 0x01) break; // DD
    }
    if ((desc.status & 0x01) == 0) return false;

    uint8_t* frame = e1000TxBuffers[txIndex];
    memcpy(frame, destMac, 6);
    memcpy(frame + 6, info.mac, 6);
    wr16(frame + 12, etherType);
    memcpy(frame + 14, payload, payloadLen);
    uint16_t frameLen = static_cast<uint16_t>(payloadLen + 14);
    if (frameLen < 60) { memset(frame + frameLen, 0, 60 - frameLen); frameLen = 60; }

    desc.addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(frame));
    desc.length = frameLen;
    desc.cso = 0;
    desc.cmd = 0x0B; // EOP | IFCS | RS
    desc.status = 0;
    desc.css = 0;
    desc.special = 0;
    e1000Write32(0x3818, static_cast<uint32_t>((txIndex + 1) % E1000_TX_DESC_COUNT));

    // The card goes on by itself; the next frame has a place of its own.
    txIndex = static_cast<uint8_t>((txIndex + 1) % E1000_TX_DESC_COUNT);
    info.txPackets++;
    return true;
}

void Network::poll() {
    // If a Wi-Fi station link is active, pull received 802.11 data frames,
    // decode them back to Ethernet, and feed them into the normal frame path so
    // ARP/IP/UDP/TCP all see traffic identically to the wired case.
    if (polling) return; // sending from the receive path may come back here
    polling = true;
    g_noSwitch++;
    receive();
    g_noSwitch--;
    polling = false;
}
void Network::receive() {
    WifiLink* link = wifiLinkActive();
    if (link && link->active()) {
        uint8_t lm[6];
        link->getStationMac(lm);
        for (int i = 0; i < 6; i++) info.mac[i] = lm[i];
        uint8_t ethFrame[1600];
        for (int i = 0; i < 16; i++) {
            uint16_t n = link->pollEthernet(ethFrame, sizeof(ethFrame));
            if (n == 0) break;
            info.rxPackets++;
            handleFrame(ethFrame, n);
        }
        return;
    }
    EthernetPort* const port = this->port ? this->port : nicKind == NIC_CARD ? &g_card->port : nullptr;
    if (port) {
        static uint8_t frame[1600];
        for (int i = 0; i < 32; i++) {
            uint32_t n = port->receive(port->self, frame, sizeof(frame));
            if (!n) break;
            info.rxPackets++;
            handleFrame(frame, static_cast<uint16_t>(n));
        }
        return;
    }
    if (nicKind == NIC_E1000) { pollE1000(); return; }
    if (nicKind == NIC_RTL8169) { pollRtl8169(); return; }
    pollRtl8139();
}

void Network::pollRtl8139() {
    if (!info.rtl8139Present || !info.rxEnabled) return;
    uint16_t base = static_cast<uint16_t>(info.ioBase);
    for (int packets = 0; packets < 16; packets++) {
        uint8_t cr = inb(base + 0x37);
        if (cr & 0x01) break; // RX buffer empty

        uint16_t status = *reinterpret_cast<volatile uint16_t*>(rtlRxBuffer + rxOffset);
        uint16_t size = *reinterpret_cast<volatile uint16_t*>(rtlRxBuffer + rxOffset + 2);
        if (size < 4 || size > 1600) break;
        uint8_t* frame = rtlRxBuffer + rxOffset + 4;
        if (status & 0x0001) {
            uint16_t frameLen = size >= 4 ? static_cast<uint16_t>(size - 4) : size;
            info.rxPackets++;
            handleFrame(frame, frameLen);
        }
        rxOffset = static_cast<uint16_t>((rxOffset + size + 4 + 3) & ~3);
        rxOffset %= RTL_RING;
        outw(base + 0x38, static_cast<uint16_t>(rxOffset - 16));
        outw(base + 0x3E, 0x0001);
    }
}

void Network::pollRtl8169() {
    if (!info.rtl8139Present || !info.rxEnabled) return;
    for (int packets = 0; packets < RTL8169_RX_DESC_COUNT; packets++) {
        Rtl8169Desc& desc = rtl8169RxDesc[rxOffset];
        uint32_t command = desc.command;
        if (command & RTL_DESC_OWN) break;

        uint16_t size = static_cast<uint16_t>(command & 0x3FFF);
        bool firstLast = (command & (RTL_DESC_FS | RTL_DESC_LS)) == (RTL_DESC_FS | RTL_DESC_LS);
        if (firstLast && size >= 4 && size <= RTL8169_RX_BUF_SIZE) {
            uint16_t frameLen = static_cast<uint16_t>(size - 4); // strip Ethernet FCS
            info.rxPackets++;
            handleFrame(rtl8169RxBuffers[rxOffset], frameLen);
        }

        uint32_t eor = (rxOffset == RTL8169_RX_DESC_COUNT - 1) ? RTL_DESC_EOR : 0;
        desc.vlan = 0;
        desc.lowBuf = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtl8169RxBuffers[rxOffset]));
        desc.highBuf = 0;
        desc.command = RTL_DESC_OWN | eor | RTL8169_RX_BUF_SIZE;
        rxOffset = static_cast<uint16_t>((rxOffset + 1) % RTL8169_RX_DESC_COUNT);
        if (!rtlIs8125) rtl8169Write16(0x3E, 0x0001); // acknowledge RxOK if pending
    }
}

void Network::pollE1000() {
    if (!info.rtl8139Present || !info.rxEnabled) return;
    for (int packets = 0; packets < E1000_RX_DESC_COUNT; packets++) {
        E1000RxDesc& desc = e1000RxDesc[rxOffset];
        if ((desc.status & 0x01) == 0) break; // DD

        uint16_t size = desc.length;
        if ((desc.status & 0x02) && size >= 14 && size <= E1000_RX_BUF_SIZE) { // EOP
            info.rxPackets++;
            handleFrame(e1000RxBuffers[rxOffset], size);
        }

        desc.status = 0;
        desc.errors = 0;
        desc.length = 0;
        e1000Write32(0x2818, rxOffset);
        rxOffset = static_cast<uint16_t>((rxOffset + 1) % E1000_RX_DESC_COUNT);
    }
}

