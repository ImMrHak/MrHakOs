#include <network.hpp>
#include <cards.hpp>
#include <crypto.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <task.hpp>
#include <wifi_link.hpp>
#include <text.hpp>

static const uint16_t REALTEK = 0x10EC, INTEL = 0x8086, VIRTIO = 0x1AF4;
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

static uint8_t txFrame[1536] __attribute__((aligned(4)));

static WiredCard* g_card = nullptr;      // cards.hpp

static void wr16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }

Network::Network() {
    clearInfo();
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
}

static bool isKnown(uint16_t vendor, uint16_t device) { return vendor == REALTEK ? realtekKnown(device) : vendor == INTEL ? intelKind(device) != 0 : vendor == VIRTIO && (device == 0x1000 || device == 0x1041); }
static WiredCard* startCard(const PciDeviceInfo& d) { return d.vendorId == REALTEK ? realtekStart(d) : d.vendorId == VIRTIO ? virtioStart(d) : intelKind(d.deviceId) == 1 ? e1000Start(d) : intelStart(d); }
void Network::init() {
    clearInfo();
    bool other = false;
    for (int bus = 0; bus < 256 && !g_card; bus++) for (uint8_t dev = 0; dev < 32 && !g_card; dev++) for (uint8_t f = 0; f < 8 && !g_card; f++) {
        const uint8_t b = static_cast<uint8_t>(bus);
        const uint32_t id = Pci::readConfig32(b, dev, f, 0);
        if ((id & 0xFFFF) == 0xFFFF) { if (!f) break; continue; }
        if (Pci::readConfig16(b, dev, f, 0x0A) == 0x0200) {
            if (isKnown(static_cast<uint16_t>(id), static_cast<uint16_t>(id >> 16))) { PciDeviceInfo d; Pci::fillDeviceInfo(b, dev, f, &d); g_card = startCard(d); }
            else { Serial::writeString("[net] an Ethernet card without a driver: "); Serial::writeHex16(static_cast<uint16_t>(id)); Serial::writeString(" "); Serial::writeHex16(static_cast<uint16_t>(id >> 16)); Serial::writeString("\n"); other = true; }
        }
        if (!f && !(Pci::readConfig8(b, dev, 0, 0x0E) & 0x80)) break;
    }
    if (!g_card) { if (other) copyText(info.nicName, sizeof(info.nicName), "Ethernet"); Serial::writeString("[net] no Ethernet card\n"); return; }
    copyText(info.nicName, sizeof(info.nicName), g_card->port.name);
    memcpy(info.mac, g_card->port.mac, 6);
    info.ready = info.rxEnabled = true;
    refreshLink();
    Serial::writeString("[net] "); Serial::writeString(info.nicName); Serial::writeString(info.linkUp ? " started\n" : " started, no cable yet\n");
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
        cable.present = info.ready; cable.rx = info.rxEnabled; cable.up = info.linkUp;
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
        info.ready = info.rxEnabled = info.linkUp = true;
        copyText(info.nicName, sizeof(info.nicName), port->name);
        memcpy(info.mac, port->mac, 6);
    } else if (link) {
        info.ready = info.rxEnabled = info.linkUp = true;
        memcpy(info.nicName, "Wi-Fi", 6);
        link->getStationMac(info.mac);
    } else if (cable.saved) {
        info.ready = cable.present; info.rxEnabled = cable.rx; info.linkUp = cable.up;
        memcpy(info.nicName, cable.name, sizeof(cable.name));
        memcpy(info.mac, cable.mac, 6);
        cable.saved = false;
    }
    if (!startDhcp()) { info.ipAddress = info.gatewayIp = info.dnsIp = 0; info.dhcpConfigured = false; }
}

bool Network::refreshLink() {
    if (!info.ready) return false;
    bool was = info.linkUp;
    if (WifiLink* link = wifiLinkActive()) info.linkUp = !link->wasLost();
    else if (port) info.linkUp = true;
    else info.linkUp = g_card && g_card->linked();
    if (info.linkUp != was) Serial::writeString(info.wifi ? "[net] the access point ended the connection\n" : info.linkUp ? "[net] cable connected\n" : "[net] no cable, or it was unplugged\n");
    return info.linkUp;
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

    // The card itself uses it, too, so the one it was built with never reaches the wire.
    const bool hw = g_card != nullptr;
    if (hw) g_card->use(mac);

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
    EthernetPort* const port = this->port ? this->port : g_card ? &g_card->port : nullptr;
    if (port) {
        if (port != this->port) info.txPackets++;
        if (payloadLen + 14u > sizeof(txFrame)) return false;
        memcpy(txFrame, destMac, 6);
        memcpy(txFrame + 6, info.mac, 6);
        wr16(txFrame + 12, etherType);
        memcpy(txFrame + 14, payload, payloadLen);
        return port->send(port->self, txFrame, payloadLen + 14u);
    }
    return false;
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
    EthernetPort* const port = this->port ? this->port : g_card ? &g_card->port : nullptr;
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
}

