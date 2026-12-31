#ifndef NETWORK_HPP
#define NETWORK_HPP

#include <stdint.h>
#include <stddef.h>
#include <heap.hpp>
#include <pci.hpp>

// ---------------------------------------------------------------------------
// Addresses. IPv4 is stored as ::ffff:a.b.c.d, so one type serves both.
// ---------------------------------------------------------------------------
struct IpAddr {
    uint8_t b[16];
    bool v4() const { for (int i = 0; i < 10; i++) if (b[i]) return false; return b[10] == 0xFF && b[11] == 0xFF; }
    uint32_t ip4() const { return (static_cast<uint32_t>(b[12]) << 24) | (static_cast<uint32_t>(b[13]) << 16) | (static_cast<uint32_t>(b[14]) << 8) | b[15]; }
    bool none() const { for (uint8_t x : b) if (x) return false; return true; }
    bool linkLocal() const { return b[0] == 0xFE && (b[1] & 0xC0) == 0x80; }
    bool multicast() const { return b[0] == 0xFF; }
    bool global6() const { return (b[0] & 0xE0) == 0x20; }      // 2000::/3
    bool operator==(const IpAddr& o) const { for (int i = 0; i < 16; i++) if (b[i] != o.b[i]) return false; return true; }
    bool operator!=(const IpAddr& o) const { return !(*this == o); }
};
bool netOnline();                                   // this computer has an address
IpAddr ipFrom4(uint32_t ip);
bool parseIpAddr(const char* text, IpAddr* out);    // either family
bool parseIpv6(const char* text, IpAddr* out);
// Text form in one of eight rotating buffers (RFC 5952 for IPv6).
const char* ipText(const IpAddr& ip);
bool ipIsLocal(const IpAddr& ip);                   // loopback or one of our own

struct Ip6Address {
    IpAddr ip;
    uint8_t prefix;         // 0 = slot unused
    bool tentative;         // duplicate check still running
    uint32_t bornMs, validS, preferredS;
};

struct NetworkInfo {
    bool pciPresent;
    bool rtl8139Present;    // any supported Ethernet card, or a Wi-Fi link
    bool wifi, usb;         // what the network runs over; neither: a cable
    const char* name() const { return wifi ? "wlan0" : usb ? "usb0" : "eth0"; }
    bool linkUp;
    bool rxEnabled;
    char nicName[32];
    uint8_t mac[6];
    uint32_t ioBase;
    uint8_t irqLine;
    uint32_t ipAddress;
    uint32_t gatewayIp;
    uint32_t dnsIp;            // first of dnsServers
    uint32_t dnsServers[3];    // from DHCP option 6; 0 = unused
    char domain[64];           // DHCP option 15, may be empty
    uint32_t leaseSeconds;
    uint32_t leaseStartMs;
    uint32_t netmask;
    uint32_t rxPackets;
    uint32_t txPackets;
    uint64_t rxBytes;
    uint64_t txBytes;
    uint32_t arpPackets;
    uint32_t ipv4Packets;
    uint32_t ipv6Packets;
    uint32_t icmpPackets;
    bool dhcpConfigured;
    // IPv6, from router advertisements. ip6[0] is the link-local address.
    static const int IP6_MAX = 4;
    Ip6Address ip6[IP6_MAX];
    IpAddr router6;             // none() = no IPv6 router
    IpAddr dns6[2];
};

// A network card behind another driver: whole Ethernet frames, without checksum.
struct EthernetPort {
    void* self;
    bool (*send)(void* self, const uint8_t* frame, uint32_t len);
    uint32_t (*receive)(void* self, uint8_t* frame, uint32_t cap); // 0 = nothing there
    uint8_t mac[6];
    const char* name;
};

struct EchoResult {
    bool received;              // something came back
    bool reached;               // it was the destination itself
    uint8_t ttl;
    uint32_t elapsedMs;
    IpAddr from;
};

// ---------------------------------------------------------------------------
// Sockets. Any number can be open; each belongs to whoever opened it. They work
// the same over IPv4 and IPv6.
// ---------------------------------------------------------------------------
struct TcpConn {
    // Connect, or null. *refused (optional) tells a refusal from silence.
    static TcpConn* open(const IpAddr& to, uint16_t port, bool* refused = nullptr, uint32_t timeoutMs = 6000);
    bool send(const uint8_t* data, uint32_t len);
    // Exactly `needed` bytes, or fewer on timeout, interrupt or close.
    uint32_t read(uint8_t* out, uint32_t needed, uint32_t timeoutMs);
    uint32_t room() const;          // bytes that send() takes without waiting
    // Whatever is there, up to cap, waiting for at least one byte.
    uint32_t readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs);
#if defined(CAGE)
    bool alive() const;             // src/cage: asks the kernel
#else
    bool alive() const { return established && !reset && !finished; }
#endif
    bool ended() const { return finished && !reset; }   // the peer closed normally
    void close();                   // frees it; safe on null via closeTcp()

    IpAddr local, remote;
    uint16_t localPort, remotePort;
    bool established, finished, reset, sawData, closing;
    bool patient;                   // Ctrl+C does not cut a send() short
    uint32_t sendNext, recvNext;
    uint16_t mss;
    uint8_t* rx;                    // rxLen bytes, rxUsed of them already read
    uint32_t rxLen, rxUsed;
    uint32_t advertised;            // window last sent
    uint32_t peerWindow;
    uint8_t* tx;                    // sent but not acknowledged, for repeats
    uint32_t txLen, txBase, txLastMs;
    uint8_t txRetries;
    bool finSent;
    uint32_t closedMs;
    struct Range { uint32_t from, to; };
    Range held[4];                  // data that arrived ahead of a gap, already in rx
    TcpConn* next;
    bool inside;                    // to a program on this computer: nothing of it reaches a network card
    TcpConn* mate;                  // its other end; null: closed there

    static const uint32_t RX_SIZE = 32768, TX_SIZE = 16384;
private:
    friend class Network;
    uint32_t window() const;
    bool segment(uint8_t flags, uint32_t seq, const uint8_t* data, uint32_t len);
    bool give(const uint8_t* data, uint32_t len);
    void compact();
    void retransmit();
    void input(const uint8_t* tcp, uint32_t len);
    bool wait(uint32_t needed, uint32_t timeoutMs);
};

// A program that offers a service. Only other programs on this computer reach it: what comes
// from the network is never let in.
struct TcpListener {
    static TcpListener* open(uint16_t port, const void* owner); // null: the port is taken. 0: any
    static TcpListener* at(uint16_t port);
    TcpConn* take();                // the next one who has called, or null
    void close();                   // frees it
    uint16_t port;
    const void* owner;              // the rules of the program (fence.hpp)
    TcpConn* waiting[16];
    int count;
    TcpListener* next;
};
inline void closeTcp(TcpConn*& c) { if (c) c->close(); c = nullptr; }

struct UdpSocket {
    bool open(const IpAddr& peer, uint16_t peerPort);
    bool send(const uint8_t* data, uint32_t len);
    // Payload length, or 0 on timeout, interrupt or ICMP "port unreachable".
    uint32_t wait(uint8_t* out, uint32_t cap, uint32_t timeoutMs);
    void close();
    ~UdpSocket() { close(); }

    IpAddr peer;
    uint16_t peerPort = 0, localPort = 0;   // local port 0 = closed
    bool refused = false;
    Buffer* queue[4] = {};
    UdpSocket* next = nullptr;
};

class Network {
public:
    Network();
    void init();
    const NetworkInfo& getInfo() const { return info; }
    void formatMac(char* out, int outLen) const;
    // Replace the MAC address in the card and in outgoing frames.
    void overrideMac(const uint8_t mac[6]);
    void formatIp(uint32_t ip, char* out, int outLen) const;
    bool parseIp(const char* text, uint32_t* outIp) const;

    void poll();                    // receive everything waiting
    void service();                 // poll + timers; called from idle loops

    // Configuration
    bool dhcpDiscover();
    bool startDhcp();
    void tickDhcp();
    uint8_t getDhcpState() const { return dhcpState; }
    void useWifi(class WifiLink* link);
    // A USB network device came (null: went). It is used while there is no
    // cable and no Wi-Fi.
    void offerPort(EthernetPort* port);
    bool refreshLink();     // is the cable connected?
    bool configureStatic(uint32_t ip, uint32_t netmask, uint32_t gateway, uint32_t dns);
    void startIp6();                // link-local address, then ask for a router
    bool addIp6(const IpAddr& ip, uint8_t prefix, uint32_t validS, uint32_t preferredS);
    // Bumped whenever addresses or name servers change.
    uint32_t generation() const { return changes; }

    // Neighbours (ARP and IPv6 neighbour discovery)
    bool resolveNeighbor(const IpAddr& ip, uint8_t mac[6]);
    struct Neighbor { IpAddr ip; uint8_t mac[6]; bool valid; uint32_t seenMs; };
    static const int NEIGHBORS = 16;
    const Neighbor* neighbor(int index) const { return neighbors[index].valid ? &neighbors[index] : nullptr; }

    // One echo request with the given TTL; waits for the reply, a "time
    // exceeded" from a router on the way, or the timeout.
    bool echo(const IpAddr& to, uint8_t ttl, uint32_t timeoutMs, EchoResult* result);

    // For the sockets
    bool sourceFor(const IpAddr& to, IpAddr* from) const;
    bool sendIp(const IpAddr& from, const IpAddr& to, uint8_t protocol, const uint8_t* a, uint32_t aLen, const uint8_t* b, uint32_t bLen, uint8_t ttl = 64);
    TcpConn* connections;
    UdpSocket* udpSockets;

private:
    NetworkInfo info;
    PciDeviceInfo pciDevice;
    uint16_t rxOffset;
    uint8_t txIndex;
    uint8_t nicKind;
    bool polling;
    uint32_t changes;
    uint16_t nextIpId;
    Neighbor neighbors[NEIGHBORS];

    struct Echo { IpAddr to; uint16_t seq; bool done; EchoResult result; Echo* next; };
    Echo* echoes;
    uint16_t nextEcho;

    bool dhcpOfferSeen;
    bool dhcpAckSeen;
    uint32_t dhcpXid;
    uint32_t dhcpOfferedIp;
    uint32_t dhcpServerIp;
    uint32_t dhcpRouterIp;
    uint32_t dhcpDnsServers[3];
    char dhcpDomain[64];
    uint32_t dhcpLease;
    uint8_t dhcpAttempts;
    bool dhcpRenewing;
    uint32_t dhcpNetmask;
    uint8_t dhcpState;
    uint32_t dhcpStateStartMs;

    EthernetPort *offered, *port;   // port: in use
    void moveTo(class WifiLink* link, EthernetPort* usb);

    uint8_t router6Mac[6];
    uint32_t router6Until;          // seconds of uptime
    uint32_t solicitMs;
    uint8_t solicits;

    void clearInfo();
    void initRtl8139(const PciDeviceInfo& device);
    void initRtl8169(const PciDeviceInfo& device);
    void realtekRings();
    void initRtl8125(const PciDeviceInfo& device);
    void initE1000(const PciDeviceInfo& device);
    bool sendFrame(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameRtl8139(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameRtl8169(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameE1000(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    void receive();
    void pollRtl8139();
    void pollRtl8169();
    void pollE1000();

    void handleFrame(const uint8_t* frame, uint16_t length);
    void handleArp(const uint8_t* payload, uint16_t length);
    void handleIpv4(const uint8_t* payload, uint16_t length);
    void handleIpv6(const uint8_t* payload, uint16_t length);
    void handleTransport(const IpAddr& from, const IpAddr& to, uint8_t protocol, const uint8_t* data, uint32_t len);
    void handleIcmp4(const IpAddr& from, uint8_t ttl, const uint8_t* icmp, uint32_t len);
    void handleIcmp6(const IpAddr& from, const IpAddr& to, uint8_t hops, const uint8_t* icmp, uint32_t len);
    void handleRouterAdvert(const IpAddr& from, const uint8_t* icmp, uint32_t len);
    void handleIcmpError(const uint8_t* inner, uint32_t len, bool v6, bool timeExceeded, bool portUnreachable, const IpAddr& from, uint8_t ttl);
    void handleDhcpResponse(const uint8_t* data, uint16_t length);
    void echoDone(uint16_t seq, const IpAddr& from, uint8_t ttl, bool reached, const IpAddr* expected);
    bool sendDhcpMessage(uint8_t messageType, uint32_t requestedIp, uint32_t serverIp);
    void sendArpRequest(uint32_t targetIp);
    void sendNeighborSolicit(const IpAddr& target, bool probe);
    void sendNeighborAdvert(const IpAddr& target, const IpAddr& to, bool solicited);
    void sendRouterSolicit();
    void tickIp6();
    IpAddr nextHop(const IpAddr& to) const;
    bool lookupNeighbor(const IpAddr& ip, uint8_t mac[6]) const;
    void rememberNeighbor(const IpAddr& ip, const uint8_t* mac);
    void clearNeighbors();
};

extern Network* g_net;

#endif // NETWORK_HPP
