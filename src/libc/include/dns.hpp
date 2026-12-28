#ifndef DNS_HPP
#define DNS_HPP

#include <stdint.h>
#include <heap.hpp>
#include <network.hpp>

// DNS resolver (RFC 1035, EDNS0).
//
// Public names are asked over TLS (port 853), or HTTPS where that is blocked, from
// resolvers whose certificates are checked. Local names, and everything when
// encryption is turned off, go to the servers in /etc/resolv.conf over UDP with a
// random id and source port, and TCP for long answers. In Tor mode every question
// goes as DNS over HTTPS through the circuit.

enum DnsType : uint16_t {
    DNS_A = 1, DNS_NS = 2, DNS_CNAME = 5, DNS_SOA = 6, DNS_PTR = 12, DNS_MX = 15, DNS_TXT = 16,
    DNS_AAAA = 28, DNS_SRV = 33, DNS_CAA = 257, DNS_ANY = 255
};
const char* dnsTypeName(uint16_t type);     // static buffer for unknown types
bool dnsTypeFromName(const char* name, uint16_t* type);
const char* dnsCodeName(int rcode);         // NOERROR, NXDOMAIN, ...

// One raw question and its validated reply, for dig and host.
struct DnsReply {
    Buffer raw;                 // the message; release() when done
    int rcode;
    uint32_t elapsedMs;
    char server[80];
    bool tcp;
    const char* error;          // set when there is no reply
};
// server null = follow the policy above; otherwise exactly that one, unencrypted.
bool dnsQuery(const char* name, uint16_t type, const IpAddr* server, DnsReply* reply);

struct DnsRecord {
    char name[256];
    uint16_t type, klass;
    uint32_t ttl;
    uint32_t data, dataLen;     // offset into the message
};
// Walk a message: start with offset = 0, which skips the question section.
// Returns false at the end or on malformed input.
bool dnsNextRecord(const Buffer& message, uint32_t* offset, DnsRecord* record);
void dnsPrintData(const Buffer& message, const DnsRecord& record, Buffer& out);

bool dnsEncrypted();
void dnsSetEncrypted(bool on);
bool haveIp6(bool global = false);  // a usable IPv6 address and router

// Host name to addresses (family 4 or 6 restricts them): literals, /etc/hosts, the cache, then DNS with
// the search domain. Returns the count, or 0 with *error set to a message such as
// "Name or service not known".
int dnsLookup(const char* host, IpAddr* ips, int max, const char** error, int family = 0);

// Rewrite /etc/resolv.conf after DHCP or a manual change.
void dnsConfigure(const NetworkInfo& info);
void dnsFlush();
struct DnsStats { uint32_t entries, hits, misses, queries; };
DnsStats dnsStats();

#endif
