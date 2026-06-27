#ifndef NETWORK_HPP
#define NETWORK_HPP

#include <stdint.h>
#include <stddef.h>
#include <pci.hpp>

struct NetworkInfo {
    bool pciPresent;
    bool rtl8139Present;
    bool linkUp;
    bool rxEnabled;
    char nicName[32];
    uint8_t mac[6];
    uint32_t ioBase;
    uint8_t irqLine;
    uint32_t ipAddress;
    uint32_t gatewayIp;
    uint32_t dnsIp;
    uint32_t netmask;
    uint32_t rxPackets;
    uint32_t txPackets;
    uint32_t arpPackets;
    uint32_t ipv4Packets;
    uint32_t icmpPackets;
    bool dhcpConfigured;
};

struct PingResult {
    bool received;
    uint16_t sequence;
    uint8_t ttl;
    uint32_t elapsedMs;
    uint32_t fromIp;
};

struct TraceHopResult {
    bool received;
    bool destinationReached;
    uint8_t ttl;
    uint32_t fromIp;
    uint32_t elapsedMs;
};

// Result of a SOCKS5 (RFC 1928) client tunnel attempt through an external proxy.
// failPhase records how far negotiation progressed when it stopped:
//   0 success, 1 TCP-to-proxy failed, 2 greeting/method-reply failed,
//   3 no acceptable auth method, 4 auth required but no credentials,
//   5 auth send/reply failed, 6 auth rejected, 7 CONNECT send failed,
//   8 CONNECT reply truncated/parse failed, 9 CONNECT rejected (REP != 0).
struct Socks5Result {
    bool tcpConnected;       // TCP session to the proxy established
    bool methodSelected;     // proxy answered the greeting with a method byte
    uint8_t method;          // selected auth method: 0x00 none, 0x02 user/pass, 0xFF none acceptable
    bool authPerformed;      // username/password sub-negotiation was run
    bool authOk;             // auth succeeded, or was not required
    bool connectOk;          // CONNECT reply carried REP == 0x00
    uint8_t replyCode;       // raw SOCKS5 reply (REP) field
    uint8_t boundAtyp;       // address type in the CONNECT reply
    uint32_t boundIp;        // bound IPv4 (host order) when boundAtyp == 0x01
    uint16_t boundPort;      // bound port reported by the proxy
    uint16_t appResponseLen; // application-response bytes captured after the tunnel opened
    uint8_t failPhase;       // diagnostic phase code (see above)
};

class Network {
public:
    Network();
    void init();
    const NetworkInfo& getInfo() const;
    void formatMac(char* out, int outLen) const;
    // Replace the software source MAC used in outgoing frames (ARP/DHCP/IP).
    // Used by the boot spoofer to put a randomized address on the wire without
    // reprogramming the NIC's hardware receive filter.
    void overrideMac(const uint8_t mac[6]);
    void formatIp(uint32_t ip, char* out, int outLen) const;
    bool parseIp(const char* text, uint32_t* outIp) const;
    void poll();
    bool arping(uint32_t targetIp);
    bool ping(uint32_t targetIp);
    bool pingOnce(uint32_t targetIp, uint16_t sequence, uint32_t startMs, PingResult* outResult);
    bool tracerouteHop(uint32_t targetIp, uint8_t ttl, uint16_t sequence, uint32_t startMs, TraceHopResult* outResult);
    bool dhcpDiscover();
    bool startDhcp();
    void tickDhcp();
    uint8_t getDhcpState() const;
    bool configureStatic(uint32_t ip, uint32_t netmask, uint32_t gateway, uint32_t dns);
    void clearArpCache();
    bool sendUdpText(uint32_t targetIp, uint16_t destPort, const char* text);
    bool resolveDnsA(const char* hostname, uint32_t* outIp);
    bool sendTcpText(uint32_t targetIp, uint16_t destPort, const char* text);
    bool tcpRequestText(uint32_t targetIp, uint16_t destPort, const char* text, char* outResponse, uint16_t outLen);
    bool tcpRequestRaw(uint32_t targetIp, uint16_t destPort, const uint8_t* data, uint16_t dataLen, uint8_t* outResponse, uint16_t outCap, uint16_t* outLen);
    // Persistent raw TCP stream API. Native TLS/Tor needs several bidirectional
    // exchanges on one connection; tcpRequestRaw is one-shot and closes.
    bool tcpStreamOpen(uint32_t targetIp, uint16_t destPort);
    bool tcpStreamSend(const uint8_t* data, uint16_t len);
    bool tcpStreamWait(uint16_t needed, uint32_t totalMs);
    uint16_t tcpStreamDrain(uint8_t* out, uint16_t cap, uint32_t quietMs, uint32_t totalMs);
    // Blocking "read exactly N bytes" used by the TLS/Tor record loops. Returns
    // the number of bytes copied (== needed on success; fewer on timeout/close).
    uint16_t tcpStreamRead(uint8_t* out, uint16_t needed, uint32_t totalMs);
    bool tcpStreamAlive() const;
    void tcpStreamClose();
    // Open a TCP tunnel to destHost/destIp:destPort through a SOCKS5 proxy at
    // proxyIp:proxyPort. When destHost is non-empty it is sent as a SOCKS5
    // domain target (ATYP 0x03) so the proxy resolves it remotely (no local DNS
    // leak); otherwise destIp is used (ATYP 0x01). username/password may be null
    // for no-auth proxies. After the tunnel opens, appData (if any) is sent and
    // the reply is captured into outResponse. Details land in outResult.
    bool socks5Connect(uint32_t proxyIp, uint16_t proxyPort,
                       const char* destHost, uint32_t destIp, uint16_t destPort,
                       const char* username, const char* password,
                       const uint8_t* appData, uint16_t appLen,
                       uint8_t* outResponse, uint16_t outCap, uint16_t* outLen,
                       Socks5Result* outResult);

private:
    NetworkInfo info;
    PciDeviceInfo pciDevice;
    uint32_t rxBufferPhys;
    uint16_t rxOffset;
    uint8_t txIndex;
    uint32_t arpIp[8];
    uint8_t arpMac[8][6];
    bool arpValid[8];
    uint8_t arpNext;
    uint16_t nextIcmpSeq;
    uint16_t lastEchoId;
    uint16_t lastEchoSeq;
    uint32_t lastEchoReplyIp;
    uint8_t lastEchoReplyTtl;
    bool echoReplySeen;
    bool icmpTimeExceededSeen;
    uint32_t lastIcmpErrorIp;
    uint16_t lastIcmpErrorSeq;
    bool dnsReplySeen;
    uint16_t lastDnsId;
    uint32_t lastDnsIp;
    uint16_t lastTcpSourcePort;
    uint16_t lastTcpDestPort;
    uint32_t lastTcpRemoteIp;
    uint32_t lastTcpSeq;
    uint32_t lastTcpAck;
    bool tcpSynAckSeen;
    bool tcpFinSeen;
    bool tcpRstSeen;
    bool tcpDataSeen;
    uint16_t tcpRxLen;
    uint16_t tcpConsumed;
    char tcpRxBuffer[16384];
    bool dhcpOfferSeen;
    bool dhcpAckSeen;
    uint32_t dhcpXid;
    uint32_t dhcpOfferedIp;
    uint32_t dhcpServerIp;
    uint32_t dhcpRouterIp;
    uint32_t dhcpDnsIp;
    uint32_t dhcpNetmask;
    uint8_t dhcpState;
    uint32_t dhcpStateStartMs;
    uint8_t nicKind;

    void clearInfo();
    void initRtl8139(const PciDeviceInfo& device);
    void initRtl8169(const PciDeviceInfo& device);
    void initE1000(const PciDeviceInfo& device);
    bool sendFrame(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameRtl8139(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameRtl8169(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendFrameE1000(const uint8_t* destMac, uint16_t etherType, const uint8_t* payload, uint16_t payloadLen);
    bool sendUdpPacket(uint32_t targetIp, uint16_t sourcePort, uint16_t destPort, const uint8_t* data, uint16_t dataLen);
    bool sendTcpPacket(uint32_t targetIp, uint16_t sourcePort, uint16_t destPort, uint32_t seq, uint32_t ack, uint8_t flags, const uint8_t* data, uint16_t dataLen);
    // Persistent TCP-session helpers used by the SOCKS5 client. Unlike
    // tcpRequestRaw (one shot: SYN..send..FIN), these keep one connection open
    // across several request/response exchanges, tracking how much of
    // tcpRxBuffer the caller has already consumed via tcpConsumed.
    bool tcpSessionOpen(uint32_t targetIp, uint16_t destPort);
    bool tcpSessionSend(const uint8_t* data, uint16_t len);
    bool tcpSessionWait(uint16_t needed, uint32_t totalMs);
    uint16_t tcpSessionDrain(uint8_t* out, uint16_t cap, uint32_t quietMs, uint32_t totalMs);
    void tcpSessionClose();
    // Slide unconsumed receive bytes back to the front so a long-lived stream is
    // not capped by the buffer size (TLS/Tor exchange far more than one bufferful).
    void tcpCompact();
    void handleFrame(const uint8_t* frame, uint16_t length);
    void pollRtl8139();
    void pollRtl8169();
    void pollE1000();
    void handleArp(const uint8_t* payload, uint16_t length);
    void handleIpv4(const uint8_t* payload, uint16_t length);
    void handleUdp(const uint8_t* ipPacket, uint8_t ihl, uint16_t totalLen);
    void handleTcp(const uint8_t* ipPacket, uint8_t ihl, uint16_t totalLen);
    void handleDnsResponse(const uint8_t* data, uint16_t length);
    void handleDhcpResponse(const uint8_t* data, uint16_t length);
    bool sendDhcpMessage(uint8_t messageType, uint32_t requestedIp, uint32_t serverIp);
    void sendArpRequest(uint32_t targetIp);
    bool sendIcmpEcho(uint32_t targetIp, const uint8_t* destMac);
    bool sendIcmpEchoWithTtl(uint32_t targetIp, const uint8_t* destMac, uint8_t ttl, uint16_t sequence);
    bool lookupArp(uint32_t ip, uint8_t* outMac) const;
    void rememberArp(uint32_t ip, const uint8_t* mac);
    uint32_t routeNextHop(uint32_t targetIp) const;
};

#endif // NETWORK_HPP
