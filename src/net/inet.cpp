// IPv4 and IPv6: neighbours, ICMP, UDP and TCP sockets, DHCP, router discovery.
// The card drivers and the frame loop are in network.cpp.
#include <network.hpp>
#include <crypto.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

static const uint16_t ETH_ARP = 0x0806, ETH_IPV4 = 0x0800, ETH_IPV6 = 0x86DD;
static const uint8_t BROADCAST_MAC[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static const uint8_t ICMP = 1, TCP = 6, UDP = 17, ICMP6 = 58;
static const uint8_t FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16;
static const uint16_t ECHO_ID = 0x484B;

static void wr16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }
static void wr32(uint8_t* p, uint32_t v) { wr16(p, v >> 16); wr16(p + 2, v); }
static uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t* p) { return (static_cast<uint32_t>(rd16(p)) << 16) | rd16(p + 2); }

// ---------------------------------------------------------------------------
// Addresses
// ---------------------------------------------------------------------------
static const IpAddr NONE = {{0}};
static const IpAddr ALL_NODES = {{0xFF, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}};
static const IpAddr ALL_ROUTERS = {{0xFF, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2}};

bool ipIsLocal(const IpAddr& ip) {
    const NetworkInfo& i = g_net->getInfo();
    if (ip.v4()) return (ip.ip4() >> 24) == 127 || (i.ipAddress && ip.ip4() == i.ipAddress);
    IpAddr one = NONE;
    one.b[15] = 1;
    if (ip == one) return true;
    for (const Ip6Address& a : i.ip6) if (a.prefix && a.ip == ip) return true;
    return false;
}
static bool samePrefix(const IpAddr& a, const IpAddr& b, uint32_t bits) {
    uint32_t i = 0;
    for (; bits >= 8; bits -= 8, i++) if (a.b[i] != b.b[i]) return false;
    return !bits || (a.b[i] >> (8 - bits)) == (b.b[i] >> (8 - bits));
}

// ---------------------------------------------------------------------------
// Checksums
// ---------------------------------------------------------------------------
static uint32_t sum16(const uint8_t* d, uint32_t n, uint32_t sum) {
    for (; n > 1; d += 2, n -= 2) sum += static_cast<uint32_t>((d[0] << 8) | d[1]);
    if (n) sum += static_cast<uint32_t>(d[0] << 8);
    return sum;
}
static uint16_t fold(uint32_t sum) { while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); return static_cast<uint16_t>(~sum); }
static uint32_t pseudo(const IpAddr& from, const IpAddr& to, uint8_t protocol, uint32_t len) {
    uint32_t skip = from.v4() ? 12 : 0, n = 16 - skip;
    if (to.v4()) { skip = 12; n = 4; }
    return sum16(from.b + skip, n, sum16(to.b + skip, n, protocol + len));
}

// ---------------------------------------------------------------------------
// Neighbours
// ---------------------------------------------------------------------------
bool Network::lookupNeighbor(const IpAddr& ip, uint8_t mac[6]) const {
    for (const Neighbor& n : neighbors) if (n.valid && n.ip == ip && timerMillis() - n.seenMs < 600000) { memcpy(mac, n.mac, 6); return true; }
    return false;
}
void Network::rememberNeighbor(const IpAddr& ip, const uint8_t* mac) {
    Neighbor* slot = &neighbors[0];
    for (Neighbor& n : neighbors) {
        if (n.valid && n.ip == ip) { slot = &n; break; }
        if (!n.valid) { if (slot->valid) slot = &n; }
        else if (slot->valid && timerMillis() - n.seenMs > timerMillis() - slot->seenMs) slot = &n;
    }
    slot->ip = ip;
    memcpy(slot->mac, mac, 6);
    slot->seenMs = timerMillis();
    slot->valid = true;
}
void Network::clearNeighbors() { for (Neighbor& n : neighbors) n.valid = false; }

IpAddr Network::nextHop(const IpAddr& to) const {
    if (to.v4()) {
        uint32_t ip = to.ip4();
        return info.gatewayIp && !(info.netmask && (ip & info.netmask) == (info.ipAddress & info.netmask)) ? ipFrom4(info.gatewayIp) : to;
    }
    if (to.linkLocal() || to.multicast()) return to;
    for (const Ip6Address& a : info.ip6) if (a.prefix && a.prefix < 128 && samePrefix(a.ip, to, a.prefix)) return to;
    return info.router6; // none() = unreachable
}
bool Network::resolveNeighbor(const IpAddr& ip, uint8_t mac[6]) {
    if (ip.none()) return false;
    if (ip.multicast()) { mac[0] = mac[1] = 0x33; memcpy(mac + 2, ip.b + 12, 4); return true; }
    if (ip.v4() && (ip.ip4() == 0xFFFFFFFFu || (info.netmask && ip.ip4() == (info.ipAddress | ~info.netmask)))) { memcpy(mac, BROADCAST_MAC, 6); return true; }
    if (lookupNeighbor(ip, mac)) return true;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (ip.v4()) sendArpRequest(ip.ip4()); else sendNeighborSolicit(ip, false);
        if (polling) return false; // inside the receive path: the peer will repeat
        for (uint32_t start = timerMillis(); timerMillis() - start < 700;) {
            service();
            if (lookupNeighbor(ip, mac)) return true;
            if (interruptRequested()) return false;
            cpuRelax();
        }
    }
    return false;
}

void Network::sendArpRequest(uint32_t target) {
    uint8_t p[28];
    wr16(p, 1); wr16(p + 2, ETH_IPV4); p[4] = 6; p[5] = 4; wr16(p + 6, 1);
    memcpy(p + 8, info.mac, 6);
    wr32(p + 14, info.ipAddress);
    memset(p + 18, 0, 6);
    wr32(p + 24, target);
    sendFrame(BROADCAST_MAC, ETH_ARP, p, 28);
}
void Network::handleArp(const uint8_t* p, uint16_t length) {
    if (length < 28 || rd16(p) != 1 || rd16(p + 2) != ETH_IPV4 || p[4] != 6 || p[5] != 4) return;
    info.arpPackets++;
    uint32_t sender = rd32(p + 14), target = rd32(p + 24);
    if (!info.ipAddress || target != info.ipAddress || !sender || sender == info.ipAddress) return;
    rememberNeighbor(ipFrom4(sender), p + 8);
    if (rd16(p + 6) != 1) return;
    uint8_t reply[28];
    memcpy(reply, p, 8);
    wr16(reply + 6, 2);
    memcpy(reply + 8, info.mac, 6);
    wr32(reply + 14, info.ipAddress);
    memcpy(reply + 18, p + 8, 10);
    sendFrame(p + 8, ETH_ARP, reply, 28);
}

// ---------------------------------------------------------------------------
// Sending
// ---------------------------------------------------------------------------
bool Network::sourceFor(const IpAddr& to, IpAddr* from) const {
    if (to.v4()) { *from = ipFrom4(info.ipAddress); return info.ipAddress != 0; }
    bool local = to.linkLocal() || (to.multicast() && (to.b[1] & 15) == 2);
    const Ip6Address* best = nullptr;
    for (const Ip6Address& a : info.ip6) {
        if (!a.prefix || a.tentative || a.ip.linkLocal() != local) continue;
        if (!best || samePrefix(a.ip, to, a.prefix) || (a.ip.global6() && !best->ip.global6())) best = &a;
    }
    if (best) *from = best->ip;
    return best != nullptr;
}

bool Network::sendIp(const IpAddr& from, const IpAddr& to, uint8_t protocol, const uint8_t* a, uint32_t aLen, const uint8_t* b, uint32_t bLen, uint8_t ttl) {
    uint8_t mac[6], packet[1514];
    bool v4 = to.v4();
    uint32_t head = v4 ? 20 : 40, len = aLen + bLen;
    if (!info.rtl8139Present || head + len > 1500 || !resolveNeighbor(nextHop(to), mac)) return false;
    memset(packet, 0, head);
    if (v4) {
        packet[0] = 0x45;
        wr16(packet + 2, head + len);
        wr16(packet + 4, nextIpId++);
        packet[6] = 0x40; // don't fragment
        packet[8] = ttl;
        packet[9] = protocol;
        memcpy(packet + 12, from.b + 12, 4);
        memcpy(packet + 16, to.b + 12, 4);
        wr16(packet + 10, fold(sum16(packet, 20, 0)));
    } else {
        packet[0] = 0x60;
        wr16(packet + 4, len);
        packet[6] = protocol;
        packet[7] = ttl;
        memcpy(packet + 8, from.b, 16);
        memcpy(packet + 24, to.b, 16);
    }
    uint8_t* body = packet + head;
    memcpy(body, a, aLen);
    if (bLen) memcpy(body + aLen, b, bLen);
    // Fill in the transport checksum, where every protocol but ICMPv4 covers
    // the addresses too.
    uint32_t at = protocol == TCP ? 16 : protocol == UDP ? 6 : 2;
    wr16(body + at, 0);
    uint16_t sum = fold(sum16(body, len, protocol == ICMP ? 0 : pseudo(from, to, protocol, len)));
    if (protocol == UDP && !sum) sum = 0xFFFF;
    wr16(body + at, sum);
    return sendFrame(mac, v4 ? ETH_IPV4 : ETH_IPV6, packet, static_cast<uint16_t>(head + len));
}

// ---------------------------------------------------------------------------
// Receiving
// ---------------------------------------------------------------------------
void Network::handleFrame(const uint8_t* frame, uint16_t length) {
    if (length < 14) return;
    info.rxBytes += length;
    bool mine = true;
    for (int i = 0; i < 6; i++) if (frame[i] != info.mac[i]) mine = false;
    if (!mine && !(frame[0] & 1)) return; // for somebody else
    uint16_t type = rd16(frame + 12);
    if (type == ETH_ARP) handleArp(frame + 14, static_cast<uint16_t>(length - 14));
    else if (type == ETH_IPV4) handleIpv4(frame + 14, static_cast<uint16_t>(length - 14));
    else if (type == ETH_IPV6) handleIpv6(frame + 14, static_cast<uint16_t>(length - 14));
}

void Network::handleIpv4(const uint8_t* p, uint16_t length) {
    if (length < 20 || (p[0] >> 4) != 4) return;
    uint32_t head = (p[0] & 15u) * 4, total = rd16(p + 2);
    if (head < 20 || total < head || total > length || fold(sum16(p, head, 0)) != 0) return;
    info.ipv4Packets++;
    if (rd16(p + 6) & 0x3FFF) return; // fragments are not reassembled
    uint32_t to = rd32(p + 16);
    const uint8_t* d = p + head;
    uint32_t n = total - head;
    if (p[9] == UDP && n >= 8 && rd16(d + 2) == 68 && rd16(d) == 67) { // DHCP: we may have no address yet
        uint32_t len = rd16(d + 4);
        if (len >= 8 && len <= n) handleDhcpResponse(d + 8, static_cast<uint16_t>(len - 8));
        return;
    }
    if (!info.ipAddress || to != info.ipAddress) return;
    if (p[9] == ICMP) handleIcmp4(ipFrom4(rd32(p + 12)), p[8], d, n);
    else handleTransport(ipFrom4(rd32(p + 12)), ipFrom4(to), p[9], d, n);
}

void Network::handleIpv6(const uint8_t* p, uint16_t length) {
    if (length < 40 || (p[0] >> 4) != 6) return;
    uint32_t n = rd16(p + 4);
    if (n + 40 > length) return;
    info.ipv6Packets++;
    IpAddr from, to;
    memcpy(from.b, p + 8, 16);
    memcpy(to.b, p + 24, 16);
    if (from.multicast() || from.v4() || to.v4()) return;
    bool mine = to == ALL_NODES;
    for (const Ip6Address& a : info.ip6) {
        if (!a.prefix) continue;
        if (a.ip == to) mine = true;
        // solicited-node group ff02::1:ffXX:XXXX
        if (to.b[0] == 0xFF && to.b[1] == 2 && to.b[11] == 1 && to.b[12] == 0xFF && to.b[13] == a.ip.b[13] && to.b[14] == a.ip.b[14] && to.b[15] == a.ip.b[15]) mine = true;
    }
    if (!mine) return;
    uint8_t next = p[6];
    const uint8_t* d = p + 40;
    while (next == 0 || next == 43 || next == 60) { // skip option headers
        if (n < 8 || n < (d[1] + 1u) * 8) return;
        uint32_t skip = (d[1] + 1u) * 8;
        next = d[0];
        d += skip;
        n -= skip;
    }
    if (next == ICMP6) {
        if (n >= 8 && fold(sum16(d, n, pseudo(from, to, ICMP6, n))) == 0) handleIcmp6(from, to, p[7], d, n);
    } else if (!to.multicast()) handleTransport(from, to, next, d, n);
}

void Network::handleTransport(const IpAddr& from, const IpAddr& to, uint8_t protocol, const uint8_t* d, uint32_t n) {
    if (protocol == TCP) {
        if (n < 20 || (d[12] >> 4) < 5 || (d[12] >> 4) * 4u > n || fold(sum16(d, n, pseudo(from, to, TCP, n)))) return;
        uint16_t sourcePort = rd16(d), port = rd16(d + 2);
        for (TcpConn* c = connections; c; c = c->next)
            if (c->localPort == port && c->remotePort == sourcePort && c->remote == from && c->local == to) { c->input(d, n); return; }
    } else if (protocol == UDP) {
        if (n < 8) return;
        uint32_t len = rd16(d + 4);
        if (len < 8 || len > n || ((rd16(d + 6) || !to.v4()) && fold(sum16(d, len, pseudo(from, to, UDP, len))))) return;
        for (UdpSocket* s = udpSockets; s; s = s->next) {
            // Only the peer we asked may answer, on the port we asked from.
            if (s->localPort != rd16(d + 2) || s->peerPort != rd16(d) || s->peer != from) continue;
            for (Buffer*& q : s->queue) {
                if (q) continue;
                q = static_cast<Buffer*>(kmalloc(sizeof(Buffer)));
                if (!q) return;
                *q = Buffer();
                q->append(d + 8, len - 8);
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// ICMP
// ---------------------------------------------------------------------------
void Network::echoDone(uint16_t seq, const IpAddr& from, uint8_t ttl, bool reached, const IpAddr* expected) {
    for (Echo* e = echoes; e; e = e->next) {
        if (e->seq != seq || e->done || (expected && *expected != e->to)) continue;
        e->done = true;
        e->result.received = true;
        e->result.reached = reached;
        e->result.from = from;
        e->result.ttl = ttl;
    }
}
// An error about a packet we sent; `inner` is the start of that packet.
void Network::handleIcmpError(const uint8_t* inner, uint32_t len, bool v6, bool timeExceeded, bool portUnreachable, const IpAddr& from, uint8_t ttl) {
    uint32_t head = v6 ? 40 : len ? (inner[0] & 15u) * 4 : 0;
    if (len < head + 8 || head < 20) return;
    uint8_t protocol = v6 ? inner[6] : inner[9];
    IpAddr to;
    if (v6) memcpy(to.b, inner + 24, 16); else to = ipFrom4(rd32(inner + 16));
    const uint8_t* d = inner + head;
    if (protocol == (v6 ? ICMP6 : ICMP)) {
        if (rd16(d + 4) == ECHO_ID) echoDone(rd16(d + 6), from, ttl, !timeExceeded && from == to, &to);
    } else if (protocol == UDP && portUnreachable) {
        for (UdpSocket* s = udpSockets; s; s = s->next) if (s->localPort == rd16(d) && s->peerPort == rd16(d + 2) && s->peer == to) s->refused = true;
    }
}
void Network::handleIcmp4(const IpAddr& from, uint8_t ttl, const uint8_t* d, uint32_t n) {
    if (n < 8 || fold(sum16(d, n, 0)) != 0) return;
    info.icmpPackets++;
    if (d[0] == 8 && n <= 1480) {
        uint8_t reply[1480];
        memcpy(reply, d, n);
        reply[0] = 0;
        sendIp(ipFrom4(info.ipAddress), from, ICMP, reply, n, nullptr, 0);
    } else if (d[0] == 0 && rd16(d + 4) == ECHO_ID) echoDone(rd16(d + 6), from, ttl, true, &from);
    else if (d[0] == 11 || d[0] == 3) handleIcmpError(d + 8, n - 8, false, d[0] == 11, d[0] == 3 && d[1] == 3, from, ttl);
}

bool Network::echo(const IpAddr& to, uint8_t ttl, uint32_t timeoutMs, EchoResult* r) {
    memset(r, 0, sizeof(*r));
    IpAddr from;
    if (!sourceFor(to, &from)) return false;
    uint8_t p[24];
    memset(p, 0, sizeof(p));
    p[0] = to.v4() ? 8 : 128;
    Echo e = {to, nextEcho++, false, *r, echoes};
    wr16(p + 4, ECHO_ID);
    wr16(p + 6, e.seq);
    for (uint8_t i = 8; i < 24; i++) p[i] = static_cast<uint8_t>('a' + i - 8);
    echoes = &e;
    uint8_t mac[6]; // resolve first, so that it does not count as round-trip time
    uint32_t start = timerMillis();
    bool sent = resolveNeighbor(nextHop(to), mac);
    if (sent) { start = timerMillis(); sent = sendIp(from, to, to.v4() ? ICMP : ICMP6, p, sizeof(p), nullptr, 0, ttl); }
    while (sent && !e.done && timerMillis() - start < timeoutMs && !interruptRequested()) {
        service();
        if (!e.done) cpuRelax();
    }
    for (Echo** at = &echoes; *at; at = &(*at)->next) if (*at == &e) { *at = e.next; break; }
    *r = e.result;
    r->elapsedMs = timerMillis() - start;
    return r->received;
}

// ---------------------------------------------------------------------------
// IPv6 neighbour and router discovery
// ---------------------------------------------------------------------------
static IpAddr solicitedNode(const IpAddr& ip) {
    IpAddr g = NONE;
    g.b[0] = 0xFF; g.b[1] = 2; g.b[11] = 1; g.b[12] = 0xFF;
    memcpy(g.b + 13, ip.b + 13, 3);
    return g;
}
void Network::sendNeighborSolicit(const IpAddr& target, bool probe) {
    uint8_t p[32];
    memset(p, 0, sizeof(p));
    p[0] = 135;
    memcpy(p + 8, target.b, 16);
    p[24] = 1; p[25] = 1;
    memcpy(p + 26, info.mac, 6);
    IpAddr from = NONE;
    if (!probe && !sourceFor(target, &from)) return;
    sendIp(from, solicitedNode(target), ICMP6, p, probe ? 24 : 32, nullptr, 0, 255);
}
void Network::sendNeighborAdvert(const IpAddr& target, const IpAddr& to, bool solicited) {
    uint8_t p[32];
    memset(p, 0, sizeof(p));
    p[0] = 136;
    p[4] = static_cast<uint8_t>(0x20 | (solicited ? 0x40 : 0)); // override, solicited
    memcpy(p + 8, target.b, 16);
    p[24] = 2; p[25] = 1;
    memcpy(p + 26, info.mac, 6);
    sendIp(target, to, ICMP6, p, 32, nullptr, 0, 255);
}
void Network::sendRouterSolicit() {
    uint8_t p[8];
    memset(p, 0, sizeof(p));
    p[0] = 133;
    sendIp(info.ip6[0].ip, ALL_ROUTERS, ICMP6, p, 8, nullptr, 0, 255);
}

void Network::startIp6() {
    if (info.ip6[0].prefix || !info.rtl8139Present) return;
    IpAddr a = NONE;
    a.b[0] = 0xFE; a.b[1] = 0x80;
    addIp6(a, 64, 0xFFFFFFFFu, 0xFFFFFFFFu);
    solicits = 0;
    solicitMs = timerMillis();
}
// The interface half is random, never derived from the MAC, so that addresses
// cannot be linked across networks or boots.
bool Network::addIp6(const IpAddr& ip, uint8_t prefix, uint32_t validS, uint32_t preferredS) {
    Ip6Address* slot = nullptr;
    for (Ip6Address& a : info.ip6) {
        if (a.prefix == prefix && samePrefix(a.ip, ip, prefix)) { a.validS = validS; a.preferredS = preferredS; a.bornMs = timerMillis(); return true; }
        if (!a.prefix && !slot) slot = &a;
    }
    if (!slot) return false;
    slot->ip = ip;
    bool given = false;
    for (int i = prefix / 8; i < 16; i++) if (ip.b[i]) given = true;
    if (!given) do rng_bytes(slot->ip.b + 8, 8); while (slot->ip.b[8] == 0 && slot->ip.b[9] == 0);
    slot->prefix = prefix;
    slot->tentative = true;
    slot->validS = validS;
    slot->preferredS = preferredS;
    slot->bornMs = timerMillis();
    sendNeighborSolicit(slot->ip, true); // is anybody using it already?
    changes++;
    return true;
}
void Network::tickIp6() {
    uint32_t now = timerMillis();
    if (!info.ip6[0].prefix) return;
    for (Ip6Address& a : info.ip6) {
        if (!a.prefix) continue;
        if (a.tentative && now - a.bornMs > 1000) { a.tentative = false; changes++; }
        if (a.validS != 0xFFFFFFFFu && (now - a.bornMs) / 1000 > a.validS) { a.prefix = 0; changes++; }
    }
    if (!info.router6.none() && router6Until && now / 1000 > router6Until) { info.router6 = NONE; solicits = 0; changes++; }
    if (info.router6.none() && !info.ip6[0].tentative && solicits < 3 && now - solicitMs > (solicits ? 4000u : 0u)) {
        sendRouterSolicit();
        solicits++;
        solicitMs = now;
    }
}

void Network::handleRouterAdvert(const IpAddr& from, const uint8_t* d, uint32_t n) {
    if (n < 16 || !from.linkLocal()) return;
    uint32_t life = rd16(d + 6);
    bool found = false;
    for (uint32_t at = 16; at + 8 <= n && d[at + 1];) {
        const uint8_t* o = d + at;
        uint32_t len = o[1] * 8u;
        if (at + len > n) break;
        if (o[0] == 1) { rememberNeighbor(from, o + 2); found = true; }
        else if (o[0] == 3 && len >= 32 && (o[3] & 0x40) && o[2] == 64) { // prefix for automatic addresses
            IpAddr p;
            memcpy(p.b, o + 16, 16);
            memset(p.b + 8, 0, 8);
            uint32_t valid = rd32(o + 4);
            if (!p.linkLocal() && !p.multicast() && valid) addIp6(p, 64, valid, rd32(o + 8));
        } else if (o[0] == 25 && len >= 24) { // name servers
            for (uint32_t i = 0; i < 2; i++) {
                IpAddr s = NONE;
                if (rd32(o + 4) && 8 + i * 16 + 16 <= len) memcpy(s.b, o + 8 + i * 16, 16);
                if (s != info.dns6[i]) { info.dns6[i] = s; changes++; }
            }
        }
        at += len;
    }
    (void)found;
    if (life && (info.router6.none() || info.router6 == from)) {
        if (info.router6 != from) { changes++; Serial::writeString("[net] IPv6 router found\n"); }
        info.router6 = from;
        router6Until = timerMillis() / 1000 + life;
    } else if (!life && info.router6 == from) { info.router6 = NONE; changes++; }
}

void Network::handleIcmp6(const IpAddr& from, const IpAddr& to, uint8_t hops, const uint8_t* d, uint32_t n) {
    info.icmpPackets++;
    if (d[0] >= 133 && d[0] <= 137) {
        if (hops != 255 || d[1] != 0) return; // must come from this very link
        if (d[0] == 134) { handleRouterAdvert(from, d, n); return; }
        if (n < 24 || (d[0] != 135 && d[0] != 136)) return;
        IpAddr target;
        memcpy(target.b, d + 8, 16);
        const uint8_t* mac = nullptr;
        for (uint32_t at = 24; at + 8 <= n && d[at + 1]; at += d[at + 1] * 8u) if (d[at] == (d[0] == 135 ? 1 : 2)) mac = d + at + 2;
        for (Ip6Address& a : info.ip6) {
            if (!a.prefix || a.ip != target) continue;
            if (a.tentative) { // somebody has it or wants it too: pick another
                Ip6Address old = a;
                a.prefix = 0;
                memset(old.ip.b + 8, 0, 8);
                addIp6(old.ip, 64, old.validS, old.preferredS);
                return;
            }
            if (d[0] == 135) {
                if (mac && !from.none()) rememberNeighbor(from, mac);
                sendNeighborAdvert(target, from.none() ? ALL_NODES : from, !from.none());
            }
            return;
        }
        if (d[0] == 136 && mac) rememberNeighbor(target, mac);
        return;
    }
    if (d[0] == 128 && !to.multicast() && n <= 1400) {
        uint8_t reply[1400];
        memcpy(reply, d, n);
        reply[0] = 129;
        sendIp(to, from, ICMP6, reply, n, nullptr, 0);
    } else if (d[0] == 129 && rd16(d + 4) == ECHO_ID) echoDone(rd16(d + 6), from, hops, true, &from);
    else if (d[0] == 1 || d[0] == 3) handleIcmpError(d + 8, n - 8, true, d[0] == 3, d[0] == 1 && d[1] == 4, from, hops);
}

// ---------------------------------------------------------------------------
// UDP sockets
// ---------------------------------------------------------------------------
static uint16_t freePort() {
    for (;;) {
        uint8_t r[2];
        rng_bytes(r, 2);
        uint16_t p = static_cast<uint16_t>(rd16(r) | 0xC000);
        bool used = false;
        for (TcpConn* c = g_net->connections; c; c = c->next) if (c->localPort == p) used = true;
        for (UdpSocket* s = g_net->udpSockets; s; s = s->next) if (s->localPort == p) used = true;
        if (!used) return p;
    }
}
bool UdpSocket::open(const IpAddr& to, uint16_t port) {
    close();
    IpAddr from;
    if (!g_net->sourceFor(to, &from)) return false;
    peer = to;
    peerPort = port;
    refused = false;
    localPort = freePort();
    next = g_net->udpSockets;
    g_net->udpSockets = this;
    return true;
}
bool UdpSocket::send(const uint8_t* data, uint32_t len) {
    uint8_t h[8];
    IpAddr from;
    if (!localPort || len > 1440 || !g_net->sourceFor(peer, &from)) return false;
    wr16(h, localPort);
    wr16(h + 2, peerPort);
    wr16(h + 4, len + 8);
    return g_net->sendIp(from, peer, UDP, h, 8, data, len);
}
uint32_t UdpSocket::wait(uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    for (uint32_t start = timerMillis(); localPort;) {
        g_net->service();
        if (Buffer* b = queue[0]) {
            for (int i = 0; i < 3; i++) queue[i] = queue[i + 1];
            queue[3] = nullptr;
            uint32_t n = static_cast<uint32_t>(b->len < cap ? b->len : cap);
            memcpy(out, b->data, n);
            b->release();
            kfree(b);
            if (n) return n;
            continue;
        }
        if (refused || timerMillis() - start >= timeoutMs || interruptRequested()) return 0;
        cpuRelax();
    }
    return 0;
}
void UdpSocket::close() {
    if (!localPort) return;
    for (UdpSocket** at = &g_net->udpSockets; *at; at = &(*at)->next) if (*at == this) { *at = next; break; }
    for (Buffer*& b : queue) { if (b) { b->release(); kfree(b); } b = nullptr; }
    localPort = 0;
}

// ---------------------------------------------------------------------------
// TCP
// ---------------------------------------------------------------------------
static bool before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

uint32_t TcpConn::window() const { return RX_SIZE - (rxLen - rxUsed); }
void TcpConn::compact() {
    if (!rxUsed) return;
    memmove(rx, rx + rxUsed, RX_SIZE - rxUsed); // with segments that came early
    rxLen -= rxUsed;
    rxUsed = 0;
}
bool TcpConn::segment(uint8_t flags, uint32_t seq, const uint8_t* data, uint32_t len) {
    uint8_t h[24];
    uint32_t head = flags & SYN ? 24 : 20;
    memset(h, 0, sizeof(h));
    wr16(h, localPort);
    wr16(h + 2, remotePort);
    wr32(h + 4, seq);
    if (flags & ACK) wr32(h + 8, recvNext);
    h[12] = static_cast<uint8_t>(head / 4 << 4);
    h[13] = flags;
    advertised = window();
    wr16(h + 14, advertised);
    if (flags & SYN) { h[20] = 2; h[21] = 4; wr16(h + 22, remote.v4() ? 1460 : 1220); }
    return g_net->sendIp(local, remote, TCP, h, head, data, len);
}

// ---- Between programs on this computer ----
static TcpListener* g_listeners = nullptr;
TcpListener* TcpListener::at(uint16_t port) { for (TcpListener* l = g_listeners; l; l = l->next) if (l->port == port) return l; return nullptr; }
TcpListener* TcpListener::open(uint16_t port, const void* owner) {
    if (!port) do port = freePort(); while (at(port));
    if (at(port)) return nullptr;
    TcpListener* l = static_cast<TcpListener*>(kmalloc(sizeof(TcpListener)));
    if (!l) return nullptr;
    memset(l, 0, sizeof(*l));
    l->port = port; l->owner = owner;
    l->next = g_listeners;
    g_listeners = l;
    return l;
}
TcpConn* TcpListener::take() {
    if (!count) return nullptr;
    TcpConn* c = waiting[0];
    for (int i = 1; i < count; i++) waiting[i - 1] = waiting[i];
    count--;
    return c;
}
void TcpListener::close() {
    while (TcpConn* c = take()) c->close();
    for (TcpListener** l = &g_listeners; *l; l = &(*l)->next) if (*l == this) { *l = next; break; }
    kfree(this);
}
static TcpConn* insideEnd(const IpAddr& local, uint16_t localPort, const IpAddr& remote, uint16_t remotePort) {
    TcpConn* c = static_cast<TcpConn*>(kmalloc(sizeof(TcpConn)));
    uint8_t* rx = static_cast<uint8_t*>(kmalloc(TcpConn::RX_SIZE));
    if (!c || !rx) { kfree(c); kfree(rx); return nullptr; }
    memset(c, 0, sizeof(*c));
    c->rx = rx;
    c->local = local; c->localPort = localPort; c->remote = remote; c->remotePort = remotePort;
    c->inside = c->established = true;
    return c;
}
static TcpConn* openInside(const IpAddr& to, uint16_t port, bool* refused) {
    TcpListener* l = TcpListener::at(port);
    if (!l || l->count == 16) { if (refused) *refused = true; return nullptr; }
    const uint16_t mine = freePort();
    TcpConn *c = insideEnd(to, mine, to, port), *d = insideEnd(to, port, to, mine);
    if (!c || !d) { if (c) { kfree(c->rx); kfree(c); } if (d) { kfree(d->rx); kfree(d); } return nullptr; }
    c->mate = d; d->mate = c;
    l->waiting[l->count++] = d;
    return c;
}
uint32_t TcpConn::room() const {
    if (inside) return mate ? RX_SIZE - (mate->rxLen - mate->rxUsed) : 1; // closed: send() says so at once
    return TX_SIZE - txLen;
}
bool TcpConn::give(const uint8_t* data, uint32_t len) {
    while (len) {
        if (!mate || reset || closing) return false;
        const uint32_t space = room();
        if (!space) { if (!patient && interruptRequested()) return false; cpuRelax(); continue; }
        const uint32_t n = len < space ? len : space;
        mate->compact();
        memcpy(mate->rx + mate->rxLen, data, n);
        mate->rxLen += n;
        mate->sawData = true;
        data += n; len -= n;
    }
    return true;
}

TcpConn* TcpConn::open(const IpAddr& to, uint16_t port, bool* refused, uint32_t timeoutMs) {
    if (refused) *refused = false;
    if (ipIsLocal(to)) return openInside(to, port, refused);
    IpAddr from;
    if (!g_net->sourceFor(to, &from)) return nullptr;
    TcpConn* c = static_cast<TcpConn*>(kmalloc(sizeof(TcpConn)));
    if (!c) return nullptr;
    memset(c, 0, sizeof(*c));
    c->rx = static_cast<uint8_t*>(kmalloc(RX_SIZE));
    c->tx = static_cast<uint8_t*>(kmalloc(TX_SIZE));
    if (!c->rx || !c->tx) { kfree(c->rx); kfree(c->tx); kfree(c); return nullptr; }
    c->local = from;
    c->remote = to;
    c->remotePort = port;
    c->localPort = freePort();
    c->mss = 536;
    uint8_t r[4];
    rng_bytes(r, 4);
    c->txBase = rd32(r);
    c->sendNext = c->txBase + 1;
    c->next = g_net->connections;
    g_net->connections = c;
    uint32_t start = timerMillis(), sentAt = 0, gap = 1000;
    while (!c->established && !c->reset && timerMillis() - start < timeoutMs && !interruptRequested()) {
        if (!sentAt || timerMillis() - sentAt > gap) {
            if (sentAt) gap *= 2;
            if (!c->segment(SYN, c->txBase, nullptr, 0)) break; // no route
            sentAt = timerMillis();
        }
        g_net->service();
        if (!c->established) cpuRelax();
    }
    if (c->established) return c;
    if (refused) *refused = c->reset;
    c->reset = true;
    c->close();
    return nullptr;
}

void TcpConn::input(const uint8_t* t, uint32_t n) {
    uint32_t head = (t[12] >> 4) * 4u, seq = rd32(t + 4), ack = rd32(t + 8);
    uint8_t flags = t[13];
    const uint8_t* data = t + head;
    uint32_t len = n - head;
    if (!established) {
        if (closing) return;
        if (!(flags & ACK) || ack != sendNext) return;
        if (flags & RST) { reset = true; return; }
        if (!(flags & SYN)) return;
        recvNext = seq + 1;
        txBase = ack;
        peerWindow = rd16(t + 14);
        for (uint32_t i = 20; i < head && t[i];) {
            if (t[i] == 1) { i++; continue; }
            if (i + 1 >= head || t[i + 1] < 2) break;
            if (t[i] == 2 && t[i + 1] == 4 && i + 4 <= head) mss = rd16(t + i + 2);
            i += t[i + 1];
        }
        uint16_t most = remote.v4() ? 1400 : 1220;
        if (mss > most) mss = most;
        if (mss < 200) mss = 200;
        established = true;
        segment(ACK, sendNext, nullptr, 0);
        return;
    }
    if (flags & RST) { // only when exactly in place, so it cannot be guessed blindly
        if (seq == recvNext) reset = true;
        else if (!before(seq, recvNext) && before(seq, recvNext + RX_SIZE)) segment(ACK, sendNext, nullptr, 0);
        return;
    }
    if (flags & SYN) { segment(ACK, sendNext, nullptr, 0); return; }
    if (flags & ACK) {
        if (before(sendNext, ack)) return;
        if (before(txBase, ack)) {
            uint32_t done = ack - txBase;
            if (done > txLen) done = txLen; // the rest is our FIN
            memmove(tx, tx + done, txLen - done);
            txLen -= done;
            txBase = ack;
            txLastMs = timerMillis();
            txRetries = 0;
        }
        peerWindow = rd16(t + 14);
    }
    if (closing && len) { reset = true; segment(RST | ACK, sendNext, nullptr, 0); return; }
    if (!len && !(flags & FIN)) return;
    // Cut off what we already have.
    if (before(seq, recvNext)) {
        uint32_t old = recvNext - seq;
        if (old > len || (old == len && !(flags & FIN))) { segment(ACK, sendNext, nullptr, 0); return; }
        data += old;
        len -= old;
        seq = recvNext;
    }
    uint32_t ahead = seq - recvNext;
    if (ahead + len > RX_SIZE - rxLen) compact();
    uint32_t room = RX_SIZE - rxLen;
    if (ahead > room) { segment(ACK, sendNext, nullptr, 0); return; }
    if (ahead + len > room) { len = room - ahead; flags &= static_cast<uint8_t>(~FIN); }
    memcpy(rx + rxLen + ahead, data, len);
    if (ahead) { // early: keep it and remember the range
        for (int i = 0; i < 4; i++) {
            Range& h = held[i];
            if (h.to == h.from) { h.from = seq; h.to = seq + len; break; }
            if (!before(h.to, seq) && !before(seq + len, h.from)) {
                if (before(seq, h.from)) h.from = seq;
                if (before(h.to, seq + len)) h.to = seq + len;
                break;
            }
        }
        segment(ACK, sendNext, nullptr, 0);
        return;
    }
    if (len) sawData = true;
    recvNext += len;
    rxLen += len;
    for (bool again = true; again;) {
        again = false;
        for (Range& h : held) {
            if (h.from == h.to || before(recvNext, h.from)) continue;
            if (before(recvNext, h.to)) { rxLen += h.to - recvNext; recvNext = h.to; again = true; }
            h.from = h.to = 0;
        }
    }
    if ((flags & FIN) && recvNext == seq + len && !finished) { recvNext++; finished = true; }
    segment(ACK, sendNext, nullptr, 0);
}

void TcpConn::retransmit() {
    bool finWaits = finSent && before(txBase + txLen, sendNext);
    if (!established || reset || (!txLen && !finWaits)) return;
    uint32_t wait = 400u << (txRetries > 5 ? 5 : txRetries);
    if (timerMillis() - txLastMs < wait) return;
    if (++txRetries > 9) { reset = true; return; }
    txLastMs = timerMillis();
    if (txLen) segment(PSH | ACK, txBase, tx, txLen < mss ? txLen : mss);
    else segment(FIN | ACK, txBase, nullptr, 0);
}

bool TcpConn::send(const uint8_t* data, uint32_t len) {
    if (inside) return give(data, len);
    uint32_t start = timerMillis();
    while (len) {
        if (!established || reset || closing) return false;
        uint32_t n = len < mss ? len : mss, room = TX_SIZE - txLen;
        uint32_t open = peerWindow > txLen ? peerWindow - txLen : 0;
        // A closed window is probed one segment at a time by the repeats.
        if (n > room || (n > open && txLen)) {
            if (timerMillis() - start > 20000 || (!patient && interruptRequested())) return false;
            g_net->service();
            cpuRelax();
            continue;
        }
        if (!txLen) txLastMs = timerMillis();
        memcpy(tx + txLen, data, n);
        txLen += n;
        uint32_t seq = sendNext;
        sendNext += n;
        segment(PSH | ACK, seq, tx + txLen - n, n);
        data += n;
        len -= n;
        start = timerMillis();
        g_net->poll();
    }
    return true;
}
bool TcpConn::wait(uint32_t needed, uint32_t timeoutMs) {
    for (uint32_t start = timerMillis();;) {
        g_net->service();
        if (rxLen - rxUsed >= needed) { taskSlice(); return true; } // a fast download never waits
        if (reset || finished || timerMillis() - start >= timeoutMs || interruptRequested()) return false;
        // Tell the peer about room it does not know of yet.
        if (!inside && window() >= advertised + 8192) { compact(); segment(ACK, sendNext, nullptr, 0); }
        cpuRelax();
    }
}
uint32_t TcpConn::readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    wait(1, timeoutMs);
    uint32_t n = rxLen - rxUsed;
    if (n > cap) n = cap;
    memcpy(out, rx + rxUsed, n);
    rxUsed += n;
    if (!inside && established && !reset && !finished && window() >= advertised + 8192) { compact(); segment(ACK, sendNext, nullptr, 0); }
    return n;
}
uint32_t TcpConn::read(uint8_t* out, uint32_t needed, uint32_t timeoutMs) {
    uint32_t got = 0, start = timerMillis();
    while (got < needed) {
        uint32_t passed = timerMillis() - start;
        uint32_t n = readSome(out + got, needed - got, passed < timeoutMs ? timeoutMs - passed : 0);
        if (!n) break;
        got += n;
    }
    return got;
}
void TcpConn::close() {
    if (inside) { // the other end still reads what was sent
        if (mate) { mate->mate = nullptr; mate->finished = true; if (rxLen > rxUsed) mate->reset = true; }
        kfree(rx);
        kfree(this);
        return;
    }
    closing = true;
    closedMs = timerMillis();
    if (!established || reset) return; // freed by the next service()
    if (rxLen > rxUsed) { segment(RST | ACK, sendNext, nullptr, 0); reset = true; return; }
    finSent = true;
    if (!txLen) txLastMs = timerMillis();
    segment(FIN | ACK, sendNext++, nullptr, 0);
}

void Network::service() {
    static uint32_t linkMs = 0, offerMs = 0;
    // A phone on USB helps out when the cable carries nothing.
    if (offered && !port && !info.wifi && !(info.rtl8139Present && info.linkUp) && timerMillis() - offerMs > 500 && !polling) {
        offerMs = timerMillis();
        if (!refreshLink()) { Serial::writeString("[net] using the USB network device\n"); moveTo(nullptr, offered); }
    }
    if (!info.rtl8139Present) return;
    poll();
    if (polling) return;
    if (timerMillis() - linkMs > 500) {
        linkMs = timerMillis();
        bool was = info.linkUp;
        // Plugged in after DHCP had given up: ask again.
        if (refreshLink() && !was && !info.ipAddress && dhcpState == 4) startDhcp();
    }
    tickDhcp();
    polling = true; // nothing below may wait
    g_noSwitch++;
    tickIp6();
    for (TcpConn** at = &connections; *at;) {
        TcpConn* c = *at;
        c->retransmit();
        bool quiet = c->finished && c->txBase == c->sendNext;
        if (c->closing && (c->reset || !c->established || quiet || timerMillis() - c->closedMs > 10000)) {
            *at = c->next;
            kfree(c->rx);
            kfree(c->tx);
            kfree(c);
            continue;
        }
        at = &c->next;
    }
    g_noSwitch--;
    polling = false;
}

// ---------------------------------------------------------------------------
// DHCP
// ---------------------------------------------------------------------------

static uint32_t defaultNetmaskForIp(uint32_t ip) {
    uint8_t first = static_cast<uint8_t>(ip >> 24);
    if (first < 128) return 0xff000000u;
    if (first < 192) return 0xffff0000u;
    return 0xffffff00u;
}

bool Network::sendDhcpMessage(uint8_t messageType, uint32_t requestedIp, uint32_t serverIp) {
    if (!info.rtl8139Present) return false;
    uint8_t dhcp[300];
    memset(dhcp, 0, sizeof(dhcp));
    dhcp[0] = 1; // BOOTREQUEST
    dhcp[1] = 1; // Ethernet
    dhcp[2] = 6;
    dhcp[3] = 0;
    wr32(dhcp + 4, dhcpXid);
    wr16(dhcp + 10, 0x8000); // broadcast flag
    memcpy(dhcp + 28, info.mac, 6);
    dhcp[236] = 99; dhcp[237] = 130; dhcp[238] = 83; dhcp[239] = 99;
    uint16_t o = 240;
    dhcp[o++] = 53; dhcp[o++] = 1; dhcp[o++] = messageType;
    dhcp[o++] = 55; dhcp[o++] = 5; dhcp[o++] = 1; dhcp[o++] = 3; dhcp[o++] = 6; dhcp[o++] = 15; dhcp[o++] = 51;
    if (requestedIp) { dhcp[o++] = 50; dhcp[o++] = 4; wr32(dhcp + o, requestedIp); o += 4; }
    if (serverIp) { dhcp[o++] = 54; dhcp[o++] = 4; wr32(dhcp + o, serverIp); o += 4; }
    dhcp[o++] = 255;
    if (o < 300) o = 300; // the BOOTP minimum, which some servers insist on

    uint8_t udp[8];
    wr16(udp, 68);
    wr16(udp + 2, 67);
    wr16(udp + 4, 8u + o);
    bool ok = sendIp(ipFrom4(0), ipFrom4(0xFFFFFFFFu), UDP, udp, 8, dhcp, o);
    if (ok) Serial::writeString(messageType == 1 ? "[net] DHCPDISCOVER sent\n" : "[net] DHCPREQUEST sent\n");
    return ok;
}

void Network::handleDhcpResponse(const uint8_t* data, uint16_t length) {
    if (length < 240 || data[0] != 2 || data[1] != 1 || data[2] != 6) return;
    if (rd32(data + 4) != dhcpXid) return;
    for (int m = 0; m < 6; m++) { if (data[28 + m] != info.mac[m]) return; }
    if (data[236] != 99 || data[237] != 130 || data[238] != 83 || data[239] != 99) return;

    uint32_t yiaddr = rd32(data + 16);
    uint8_t msgType = 0;
    uint32_t router = 0;
    uint32_t dns[3] = {};
    char domain[64] = {};
    uint32_t lease = 0;
    uint32_t mask = 0;
    uint32_t server = 0;
    uint16_t off = 240;
    while (off < length) {
        uint8_t opt = data[off++];
        if (opt == 0) continue;
        if (opt == 255) break;
        if (off >= length) break;
        uint8_t len = data[off++];
        if (off + len > length) break;
        if (opt == 53 && len >= 1) msgType = data[off];
        else if (opt == 1 && len >= 4) mask = rd32(data + off);
        else if (opt == 3 && len >= 4) router = rd32(data + off);
        else if (opt == 6) { for (int i = 0; i < 3 && i * 4 + 4 <= len; i++) dns[i] = rd32(data + off + i * 4); }
        else if (opt == 15 && len < sizeof(domain)) {
            bool ok = true; // goes into a config file: plain host name characters only
            for (int i = 0; i < len; i++) {
                char c = static_cast<char>(data[off + i]);
                if (c == 0 && i == len - 1) break;
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) ok = false;
                domain[i] = c;
            }
            if (!ok) domain[0] = '\0';
        }
        else if (opt == 51 && len >= 4) lease = rd32(data + off);
        else if (opt == 54 && len >= 4) server = rd32(data + off);
        off = static_cast<uint16_t>(off + len);
    }

    if (msgType == 2 && dhcpState == 1 && !dhcpOfferSeen) {
        dhcpOfferedIp = yiaddr;
        dhcpServerIp = server;
        dhcpRouterIp = router;
        memcpy(dhcpDnsServers, dns, sizeof(dns));
        memcpy(dhcpDomain, domain, sizeof(domain));
        dhcpLease = lease;
        dhcpNetmask = mask;
        dhcpOfferSeen = true;
        Serial::writeString("[net] DHCPOFFER received\n");
    } else if (msgType == 6 && (dhcpState == 2 || dhcpRenewing)) {
        Serial::writeString("[net] DHCPNAK received\n");
        dhcpRenewing = false;
        dhcpState = 5; // start over
    } else if (msgType == 5 && (dhcpState == 2 || dhcpRenewing)) {
        info.ipAddress = yiaddr;
        if (router) info.gatewayIp = router;
        else if (dhcpRouterIp) info.gatewayIp = dhcpRouterIp;
        memcpy(info.dnsServers, dns[0] ? dns : dhcpDnsServers, sizeof(info.dnsServers));
        memcpy(info.domain, domain[0] ? domain : dhcpDomain, sizeof(info.domain));
        info.dnsIp = info.dnsServers[0];
        info.leaseSeconds = lease ? lease : (dhcpLease ? dhcpLease : 86400);
        info.leaseStartMs = timerMillis();
        dhcpRenewing = false;
        info.netmask = mask ? mask : (dhcpNetmask ? dhcpNetmask : defaultNetmaskForIp(yiaddr));
        info.dhcpConfigured = true;
        dhcpAckSeen = true;
        if (dhcpState != 3) clearNeighbors();
        changes++;
        Serial::writeString("[net] DHCPACK received\n");
    }
}

bool Network::startDhcp() {
    if (!info.rtl8139Present) return false;
    dhcpOfferSeen = false;
    dhcpAckSeen = false;
    dhcpOfferedIp = 0;
    dhcpServerIp = 0;
    dhcpRouterIp = 0;
    memset(dhcpDnsServers, 0, sizeof(dhcpDnsServers));
    dhcpDomain[0] = '\0';
    dhcpLease = 0;
    dhcpAttempts = 1;
    dhcpRenewing = false;
    dhcpNetmask = 0;
    uint8_t rnd[4];
    rng_bytes(rnd, 4); // unpredictable, so replies are hard to forge
    dhcpXid = rd32(rnd);
    clearNeighbors();
    startIp6();
    info.dhcpConfigured = false;
    info.ipAddress = 0;
    info.gatewayIp = 0;
    info.dnsIp = 0;
    memset(info.dnsServers, 0, sizeof(info.dnsServers));
    info.domain[0] = '\0';
    info.netmask = 0;

    if (!sendDhcpMessage(1, 0, 0)) {
        dhcpState = 4;
        return false;
    }
    dhcpState = 1;
    dhcpStateStartMs = timerMillis();
    return true;
}

void Network::tickDhcp() {
    uint32_t now = timerMillis();
    if (dhcpState == 3) { // bound: renew from half the lease time on
        uint32_t age = (now - info.leaseStartMs) / 1000;
        if (info.leaseSeconds == 0xFFFFFFFFu || age < info.leaseSeconds / 2) return;
        if (age >= info.leaseSeconds) { startDhcp(); return; }
        if (!dhcpRenewing || now - dhcpStateStartMs > 60000) {
            dhcpRenewing = sendDhcpMessage(3, info.ipAddress, 0);
            dhcpStateStartMs = now;
        }
        return;
    }
    if (dhcpState == 5) { startDhcp(); return; }
    if (dhcpState != 1 && dhcpState != 2) return;
    if (dhcpState == 1 && dhcpOfferSeen && dhcpOfferedIp) {
        dhcpState = sendDhcpMessage(3, dhcpOfferedIp, dhcpServerIp) ? 2 : 4;
        dhcpStateStartMs = now;
        dhcpAttempts = 1;
    } else if (dhcpState == 2 && dhcpAckSeen) {
        dhcpState = 3;
    } else if (now - dhcpStateStartMs >= 2000u * dhcpAttempts) { // 2, 4, 6 s
        if (dhcpAttempts++ >= 3) { dhcpState = 4; return; }
        dhcpStateStartMs = now;
        if (dhcpState == 1) sendDhcpMessage(1, 0, 0);
        else sendDhcpMessage(3, dhcpOfferedIp, dhcpServerIp);
    }
}

bool Network::configureStatic(uint32_t ip, uint32_t netmask, uint32_t gateway, uint32_t dns) {
    if (!info.rtl8139Present || ip == 0 || netmask == 0) return false;
    dhcpState = 0;
    dhcpOfferSeen = false;
    dhcpAckSeen = false;
    info.ipAddress = ip;
    info.netmask = netmask;
    info.gatewayIp = gateway;
    info.dnsIp = dns;
    memset(info.dnsServers, 0, sizeof(info.dnsServers));
    info.dnsServers[0] = dns;
    info.dhcpConfigured = false;
    clearNeighbors();
    startIp6();
    changes++;
    Serial::writeString("[net] static IPv4 configured\n");
    return true;
}

bool Network::dhcpDiscover() {
    if (!startDhcp()) return false;
    while (dhcpState != 3 && dhcpState != 4 && !interruptRequested()) {
        service();
        cpuRelax();
    }
    if (dhcpState != 3) dhcpState = 4;
    return dhcpState == 3;
}
