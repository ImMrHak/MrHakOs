#include <nettools.hpp>
#include <clock.hpp>
#include <dns.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <ntp.hpp>
#include <roots.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>
#include <tormode.hpp>
#include <web.hpp>
#include <x509.hpp>

// ---------------------------------------------------------------------------
// Shared
// ---------------------------------------------------------------------------
static uint32_t g_seen = 0;
void netTick() {
    g_net->service();
    if (g_net->generation() == g_seen) return;
    g_seen = g_net->generation();
    dnsConfigure(g_net->getInfo());
}
static bool runDhcp() {
    bool ok = g_net->dhcpDiscover();
    netTick();
    return ok;
}
// Starts by itself after boot. A command that comes too early waits here.
bool netReady(const char* command) {
    const NetworkInfo& i = g_net->getInfo();
    if (!i.rtl8139Present || !i.rxEnabled) { err("%s: no network: this computer has no supported network card. Connect a phone with USB tethering, or see `wifi`.\n", command); return false; }
    bool asked = false;
    for (uint32_t t = timerMillis(); !interruptRequested();) {
        netTick();
        if (i.ipAddress || haveIp6(true)) return true;
        bool idle = g_net->getDhcpState() == 0 || g_net->getDhcpState() >= 4;
        if (!i.linkUp && timerMillis() - t > 5000) { err("%s: no network: the cable is not connected. Other ways: `wifi`, or a phone with USB tethering.\n", command); return false; }
        if (i.linkUp && idle) {
            if (asked) { err("%s: no network: nothing gave this computer an address (`sudo net up` tries again)\n", command); return false; }
            asked = true;
            g_net->startDhcp();
        }
        cpuRelax();
    }
    return false;
}
bool torBlocks(const char* command) {
    if (!torModeActive()) return false;
    err("%s: blocked: Tor mode is on and this would use your real IP (`tor off` ends it)\n", command);
    return true;
}

static bool g_upkeep = false;
static void upkeep(void*) {
    if (!torModeActive() && clockUnixTime() - ntpLastSync() > 6 * 3600) { NtpResult r; ntpSync(&r); }
    if (rootsUpdateDue()) {
        Serial::writeString("[roots] authority list is over a month old, updating\n");
        const char* e = rootsUpdate();
        if (e) { Serial::writeString("[roots] update failed: "); Serial::writeString(e); Serial::writeString("\n"); }
    }
    g_upkeep = false;
}
void netIdle() {
    static uint32_t lastTry = 0;
    // Never the first to use the real address: wait until the user has made a
    // verified connection, which sets the clock, or until Tor is up.
    if (g_upkeep || (torModeActive() ? !torModeReady() : !ntpLastSync())) return;
    if (lastTry && timerMillis() - lastTry < 600000) return;
    bool clockDue = !torModeActive() && clockSource() != CLOCK_MANUAL && clockUnixTime() - ntpLastSync() > 6 * 3600;
    if (!clockDue && !rootsUpdateDue()) return;
    lastTry = timerMillis() | 1;
    g_upkeep = taskStart(upkeep, nullptr, "upkeep") != nullptr;
}

static bool resolve(const char* command, const char* host, IpAddr* ip, int family = 0) {
    const char* why = nullptr;
    if (dnsLookup(host, ip, 1, &why, family)) return true;
    if (!interruptRequested()) err("%s: %s: %s\n", command, host, why);
    return false;
}

// ---------------------------------------------------------------------------
// Addresses and routes
// ---------------------------------------------------------------------------
static uint32_t prefixOf(uint32_t mask) { uint32_t n = 0; while (n < 32 && (mask & (0x80000000u >> n))) n++; return n; }
static uint32_t maskOf(uint32_t prefix) { return prefix ? 0xFFFFFFFFu << (32 - prefix) : 0; }
static void macText(char* t) { g_net->formatMac(t, 18); for (; *t; t++) *t = lowerChar(*t); }

static bool setAddress(const char* command, uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns) {
    if (!g_net->configureStatic(ip, mask, gateway, dns)) { err("%s: cannot set the address\n", command); return false; }
    netTick();
    return true;
}
static bool parseCidr(const char* text, uint32_t* ip, uint32_t* mask) {
    char a[20];
    const char* slash = findText(text, "/");
    uint32_t prefix = 24;
    copyText(a, sizeof(a), text);
    if (slash && *slash) { if (slash - text > 15) return false; a[slash - text] = '\0'; if (!parseNumber(slash + 1, &prefix, 32) || !prefix) return false; }
    *mask = maskOf(prefix);
    return parseIpv4(a, ip) && *ip;
}

static const char* kindOf(const NetworkInfo& i) { return i.wifi ? "Wi-Fi" : i.usb ? "USB" : "Ethernet"; }
static void showDnsServers() {
    const NetworkInfo& i = g_net->getInfo();
    bool first = true;
    for (uint32_t d : i.dnsServers) if (d) { out(first ? "%s" : ", %s", ipText(d)); first = false; }
    for (const IpAddr& d : i.dns6) if (!d.none()) { out(first ? "%s" : ", %s", ipText(d)); first = false; }
    if (first) out("none");
}
static int netStatus(int, char**) {
    const NetworkInfo& i = g_net->getInfo();
    char mac[18], in[16], sent[16];
    if (!i.rtl8139Present) {
        outLabel("Connection"); out("no supported network card\n");
        outLabel("Try"); out("`wifi`, or connect a phone with USB tethering switched on\n");
        return 1;
    }
    macText(mac);
    humanSize(in, sizeof(in), i.rxBytes);
    humanSize(sent, sizeof(sent), i.txBytes);
    outLabel("Connection"); out("%s (%s), %s\n", kindOf(i), i.nicName, i.linkUp ? "connected" : "not connected");
    outLabel("Address");
    if (i.ipAddress) out("%s/%u, %s\n", ipText(i.ipAddress), prefixOf(i.netmask), i.dhcpConfigured ? "automatic" : "set by hand");
    else out("%s\n", i.linkUp && g_net->getDhcpState() && g_net->getDhcpState() < 3 ? "asking for one..." : "none");
    if (i.gatewayIp) { outLabel("Router"); out("%s\n", ipText(i.gatewayIp)); }
    for (const Ip6Address& a : i.ip6) if (a.prefix) { outLabel("IPv6"); out("%s/%u%s\n", ipText(a.ip), a.prefix, a.tentative ? ", being checked" : a.ip.linkLocal() ? ", this network only" : ""); }
    outLabel("DNS"); out("%s", torModeActive() ? "through Tor" : dnsEncrypted() ? "encrypted; local names: " : "NOT encrypted: ");
    if (!torModeActive()) showDnsServers();
    out("\n");
    outLabel("Tor"); out("%s\n", torModeActive() ? torModeReady() ? "on" : "starting" : "off");
    outLabel("Hardware ID"); out("%s (random for this boot)\n", mac);
    outLabel("Traffic"); out("%s received, %s sent\n", in, sent);
    return 0;
}
static int netRoutes(int, char**) {
    const NetworkInfo& i = g_net->getInfo();
    if (i.ipAddress) {
        out("%s/%u  direct\n", ipText(i.ipAddress & i.netmask), prefixOf(i.netmask));
        if (i.gatewayIp) out("everything else  through %s\n", ipText(i.gatewayIp));
    }
    for (const Ip6Address& a : i.ip6) if (a.prefix) {
        IpAddr net = a.ip;
        for (uint32_t b = a.prefix; b < 128; b++) net.b[b / 8] = static_cast<uint8_t>(net.b[b / 8] & ~(0x80 >> (b % 8)));
        out("%s/%u  direct\n", ipText(net), a.prefix);
    }
    if (!i.router6.none()) out("everything else (IPv6)  through %s\n", ipText(i.router6));
    return 0;
}
static int netNeighbors(int, char**) {
    for (int k = 0; k < Network::NEIGHBORS; k++) {
        const Network::Neighbor* n = g_net->neighbor(k);
        if (!n) continue;
        const uint8_t* m = n->mac;
        out("%-39s  %02x:%02x:%02x:%02x:%02x:%02x\n", ipText(n->ip), m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    return 0;
}
static int netUp(int, char**) {
    if (torBlocks("net")) return 1; // the restart would cut the circuit
    if (!g_net->getInfo().rtl8139Present) return netReady("net") ? 0 : 1;
    if (!runDhcp()) { if (!interruptRequested()) err("net: nothing on this network gives out addresses\n"); return 1; }
    const NetworkInfo& i = g_net->getInfo();
    out("Connected: %s/%u, router %s, DNS %s\n", ipText(i.ipAddress), prefixOf(i.netmask), ipText(i.gatewayIp), ipText(i.dnsIp));
    return 0;
}
static int netSet(int argc, char** argv) { // ADDRESS/BITS [ROUTER] [DNS]
    uint32_t ip, mask, router = 0, dns = 0, bits = 64;
    IpAddr ip6;
    if (argc < 2 || argc > 4) return usageError("net");
    const char* slash = findText(argv[1], "/");
    if (findText(argv[1], ":")) {
        char text[50];
        copyText(text, sizeof(text), argv[1]);
        if (slash && slash - argv[1] < 49) text[slash - argv[1]] = '\0';
        if (argc > 2 || !parseIpv6(text, &ip6) || (slash && !parseNumber(slash + 1, &bits, 128)) || !bits) return usageError("net");
        if (g_net->addIp6(ip6, static_cast<uint8_t>(bits), 0xFFFFFFFFu, 0xFFFFFFFFu)) return 0;
        err("net: cannot add the address\n");
        return 1;
    }
    if (!parseCidr(argv[1], &ip, &mask) || (argc > 2 && !parseIpv4(argv[2], &router)) || (argc > 3 && !parseIpv4(argv[3], &dns))) return usageError("net");
    if (router && (router & mask) != (ip & mask)) { err("net: the router %s is not in the network of %s\n", argv[2], argv[1]); return 1; }
    return setAddress("net", ip, mask, router, dns ? dns : router) ? 0 : 1;
}
static void endpoint(char* t, uint32_t cap, const IpAddr& ip, uint16_t port) { formatText(t, cap, ip.v4() ? "%s:%u" : "[%s]:%u", ipText(ip), port); }
static int netConnections(int, char**) {
    char a[56], b[56];
    out("      State       Unread Unsent  %-24s  %s\n", "This computer", "Other side");
    for (const TcpConn* c = g_net->connections; c; c = c->next) {
        endpoint(a, sizeof(a), c->local, c->localPort);
        endpoint(b, sizeof(b), c->remote, c->remotePort);
        out("tcp   %-11s %6u %6u  %-24s  %s\n", c->closing ? "closing" : !c->established ? "connecting" : c->finished ? "ended" : "open", c->rxLen - c->rxUsed, c->txLen, a, b);
    }
    for (const UdpSocket* s = g_net->udpSockets; s; s = s->next) {
        IpAddr from = {};
        g_net->sourceFor(s->peer, &from);
        endpoint(a, sizeof(a), from, s->localPort);
        endpoint(b, sizeof(b), s->peer, s->peerPort);
        out("udp   %-11s %6u %6u  %-24s  %s\n", "open", 0u, 0u, a, b);
    }
    return 0;
}

static int cmdNet(int argc, char** argv) {
    static const SubCommand LIST[] = {{"up", netUp, true}, {"set", netSet, true}, {"routes", netRoutes, false}, {"neighbors", netNeighbors, false}, {"connections", netConnections, false}, {nullptr, nullptr, false}};
    return argc == 1 ? netStatus(argc, argv) : runSubCommand(LIST, argc, argv);
}

// ---------------------------------------------------------------------------
// Reachability
// ---------------------------------------------------------------------------
static void waitUntil(uint32_t start, uint32_t ms) { while (timerMillis() - start < ms && !interruptRequested()) { netTick(); cpuRelax(); } }

// A new IPv6 address may be used only after a second without objections.
static void waitForSource(const IpAddr& to) {
    IpAddr from;
    bool checking = false;
    for (const Ip6Address& a : g_net->getInfo().ip6) if (a.prefix && a.tentative) checking = true;
    for (uint32_t t = timerMillis(); checking && !to.v4() && !g_net->sourceFor(to, &from) && timerMillis() - t < 1500 && !interruptRequested();) { netTick(); cpuRelax(); }
}
static int cmdPing(int argc, char** argv) {
    uint32_t count = 0, interval = 1;
    IpAddr ip;
    int family = 0;
    const char* host = nullptr;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-4") == 0 || strcmp(argv[i], "-6") == 0) family = argv[i][1] - '0';
        else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc && parseNumber(argv[i + 1], &count, 65000)) i++;
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc && parseNumber(argv[i + 1], &interval, 3600)) i++;
        else if (argv[i][0] == '-' || host) return usageError("ping");
        else host = argv[i];
    }
    if (!host) return usageError("ping");
    if (torBlocks("ping") || !netReady("ping") || !resolve("ping", host, &ip, family)) return 2;
    waitForSource(ip);
    out("PING %s (%s): 16 data bytes\n", host, ipText(ip));
    uint32_t sent = 0, got = 0, low = 0xFFFFFFFFu, high = 0, sum = 0, begin = timerMillis();
    while (!interruptRequested() && (!count || sent < count)) {
        uint32_t start = timerMillis();
        EchoResult r;
        sent++;
        bool ok = ipIsLocal(ip);
        if (ok) { r.elapsedMs = 0; r.ttl = 64; r.from = ip; } // answered by this kernel, never on the wire
        else ok = g_net->echo(ip, 64, 1500, &r) && r.reached;
        if (interruptRequested() && !ok) { sent--; break; }
        if (ok) {
            got++;
            if (r.elapsedMs < low) low = r.elapsedMs;
            if (r.elapsedMs > high) high = r.elapsedMs;
            sum += r.elapsedMs;
            out("16 bytes from %s: icmp_seq=%u ttl=%u time=%u ms\n", ipText(r.from), sent, r.ttl, r.elapsedMs);
        } else if (r.received) out("From %s: Destination unreachable\n", ipText(r.from));
        else out("no answer for icmp_seq=%u\n", sent);
        if (count && sent == count) break;
        waitUntil(start, interval * 1000);
    }
    out("\n--- %s ping statistics ---\n%u packets transmitted, %u received, %u%% packet loss, time %ums\n", host, sent, got, sent ? (sent - got) * 100 / sent : 0, timerMillis() - begin);
    if (got) out("rtt min/avg/max = %u/%u/%u ms\n", low, sum / got, high);
    return got ? 0 : 1;
}
static int cmdTraceroute(int argc, char** argv) {
    uint32_t hops = 30;
    IpAddr ip;
    int i = 1, family = 0;
    if (argc > 1 && (strcmp(argv[1], "-4") == 0 || strcmp(argv[1], "-6") == 0)) { family = argv[1][1] - '0'; argc--; argv++; }
    if (argc > 3 && strcmp(argv[1], "-m") == 0 && parseNumber(argv[2], &hops, 64)) i = 3;
    if (i + 1 != argc) return usageError("traceroute");
    if (torBlocks("traceroute") || !netReady("traceroute") || !resolve("traceroute", argv[i], &ip, family)) return 2;
    out("traceroute to %s (%s), %u hops max\n", argv[i], ipText(ip), hops);
    if (ipIsLocal(ip)) { out(" 1  %s  0 ms\n", ipText(ip)); return 0; }
    for (uint32_t ttl = 1; ttl <= hops && !interruptRequested(); ttl++) {
        out("%2u  ", ttl);
        IpAddr last = {};
        bool done = false;
        for (int probe = 0; probe < 3 && !interruptRequested(); probe++) {
            EchoResult h;
            if (!g_net->echo(ip, static_cast<uint8_t>(ttl), 1200, &h) || !h.received) { out("* "); continue; }
            if (h.from != last) out("%s  ", ipText(h.from));
            last = h.from;
            out("%u ms  ", h.elapsedMs);
            done = done || h.reached;
        }
        out("\n");
        if (done) return 0;
    }
    return 1;
}
// ---------------------------------------------------------------------------
// DNS
// ---------------------------------------------------------------------------
static bool reverseName(const char* address, char* t, uint32_t cap) {
    IpAddr ip;
    if (!parseIpAddr(address, &ip)) return false;
    if (ip.v4()) { formatText(t, cap, "%u.%u.%u.%u.in-addr.arpa", ip.b[15], ip.b[14], ip.b[13], ip.b[12]); return true; }
    for (int i = 0; i < 32; i++) formatText(t + i * 2, cap - static_cast<uint32_t>(i) * 2, "%x.", (ip.b[15 - i / 2] >> (i % 2 * 4)) & 15);
    copyText(t + 64, cap - 64, "ip6.arpa");
    return true;
}
static uint32_t word(const Buffer& b, uint32_t at) { return at + 1 < b.len ? static_cast<uint32_t>(static_cast<uint8_t>(b.data[at])) << 8 | static_cast<uint8_t>(b.data[at + 1]) : 0; }

static int dnsStatus(int, char**) {
    DnsStats k = dnsStats();
    outLabel("Lookups");
    if (torModeActive()) out("over HTTPS, through the Tor circuit\n");
    else if (dnsEncrypted()) out("encrypted (TLS, or HTTPS where that is blocked)\n");
    else out("NOT encrypted; `sudo dns encrypt on` changes that\n");
    outLabel("Servers");
    if (torModeActive() || dnsEncrypted()) out("1.1.1.1, 9.9.9.9, 8.8.8.8 (certificates are checked)\n"); else { showDnsServers(); out("\n"); }
    if (!torModeActive() && dnsEncrypted()) { outLabel("Local names"); showDnsServers(); out(" (.local, .lan and names without a dot; not encrypted)\n"); }
    outLabel("Remembered"); out("%u answers, used %u times; %u questions sent\n", k.entries, k.hits, k.queries);
    return 0;
}
static int dnsClear(int, char**) { dnsFlush(); return 0; }
static int dnsEncryptSet(int argc, char** argv) {
    if (argc != 2 || (strcmp(argv[1], "on") && strcmp(argv[1], "off"))) return usageError("dns");
    dnsSetEncrypted(argv[1][1] == 'n');
    return dnsStatus(0, nullptr);
}

// Record names end in the root dot.
static const char* bare(DnsRecord& r) { size_t n = strlen(r.name); if (n > 1 && r.name[n - 1] == '.') r.name[n - 1] = '\0'; return r.name; }

// The whole answer, with its header.
static int dnsDetail(const char* name, uint16_t type, const IpAddr* server) {
    DnsReply r;
    if (!dnsQuery(name, type, server, &r)) { if (!interruptRequested()) err("dns: %s\n", r.error); r.raw.release(); return 1; }
    const Buffer& m = r.raw;
    uint32_t flags = word(m, 2), counts[3] = {word(m, 6), word(m, 8), word(m, 10)}, offset = 0;
    outLabel("Question"); out("%s %s\n", name, dnsTypeName(type));
    outLabel("Result"); out("%s%s%s%s\n", dnsCodeName(r.rcode), flags & 0x400 ? ", from the responsible server" : "", flags & 0x20 ? ", signature checked by the server" : "", flags & 0x200 ? ", cut short" : "");
    outLabel("Server"); out("%s%s, %u ms, %u bytes\n", r.server, endsWith(r.server, ")") ? "" : r.tcp ? " (TCP)" : " (UDP)", r.elapsedMs, static_cast<uint32_t>(m.len));
    static const char* const SECTION[] = {"Answer", "Authority", "Additional"};
    DnsRecord rec;
    Buffer text;
    for (int s = 0; s < 3; s++) for (uint32_t k = 0; k < counts[s]; k++) {
        if (!dnsNextRecord(m, &offset, &rec)) { s = 3; break; }
        if (rec.type == 41) continue;
        text.clear();
        dnsPrintData(m, rec, text);
        outLabel(SECTION[s]); out("%s  %us  %s  %s\n", bare(rec), rec.ttl, dnsTypeName(rec.type), text.text());
    }
    text.release();
    int status = r.rcode ? 1 : 0;
    r.raw.release();
    return status;
}
static int dnsShort(const char* name, uint16_t type, const IpAddr* server, int* found, int* rcode) {
    DnsReply r;
    if (!dnsQuery(name, type, server, &r)) { *rcode = -1; if (!interruptRequested()) err("dns: %s\n", r.error); r.raw.release(); return 1; }
    *rcode = r.rcode;
    uint32_t offset = 0, n = word(r.raw, 6);
    DnsRecord rec;
    Buffer text;
    while (n-- && dnsNextRecord(r.raw, &offset, &rec)) {
        text.clear();
        dnsPrintData(r.raw, rec, text);
        if (rec.type != type) continue; // aliases on the way: see -v
        ++*found;
        if (outIsTerminal()) out("\033[90m%-6s\033[0m%s\n", dnsTypeName(rec.type), text.text());
        else out("%s\n", text.text());
    }
    text.release();
    r.raw.release();
    return 0;
}
static int cmdDns(int argc, char** argv) {
    static const SubCommand LIST[] = {{"status", dnsStatus, false}, {"flush", dnsClear, false}, {"encrypt", dnsEncryptSet, true}, {nullptr, nullptr, false}};
    if (argc == 1) return dnsStatus(argc, argv);
    for (const SubCommand* k = LIST; k->name; k++) if (strcmp(argv[1], k->name) == 0) return runSubCommand(LIST, argc, argv);
    uint16_t type = 0, t;
    const char* name = nullptr;
    const char* at = nullptr;
    bool detail = false;
    IpAddr given;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '@') at = argv[i] + 1;
        else if (strcmp(argv[i], "-v") == 0) detail = true;
        else if (name && dnsTypeFromName(argv[i], &t)) type = t;
        else if (argv[i][0] == '-' || name) return usageError("dns");
        else name = argv[i];
    }
    if (!name) return usageError("dns");
    if (!netReady("dns") || (at && !resolve("dns", at, &given))) return 1;
    const IpAddr* server = at ? &given : nullptr;
    char reverse[80];
    const char* asked = name;
    if (!type && reverseName(name, reverse, sizeof(reverse))) { name = reverse; type = DNS_PTR; }
    if (detail) return dnsDetail(name, type ? type : static_cast<uint16_t>(DNS_A), server);
    int found = 0, rcode = 0;
    static const uint16_t USUAL[] = {DNS_A, DNS_AAAA};
    if (type) dnsShort(name, type, server, &found, &rcode);
    else for (uint16_t u : USUAL) { if (dnsShort(name, u, server, &found, &rcode) || rcode) break; }
    if (rcode > 0) err("dns: %s: %s\n", asked, rcode == 3 ? "no such name" : dnsCodeName(rcode));
    else if (!found && !rcode) err("dns: %s has no such record\n", asked);
    return found ? 0 : 1;
}
// ---------------------------------------------------------------------------
// Clock and authorities
// ---------------------------------------------------------------------------
int dateSync(int, char**) {
    NtpResult r;
    if (!netReady("date")) return 1;
    if (!ntpSync(&r)) { if (!interruptRequested()) err("date: %s\n", r.error); return 1; }
    bool late = r.offsetMs < 0;
    uint64_t off = static_cast<uint64_t>(late ? -r.offsetMs : r.offsetMs);
    out("Clock corrected by %s%llu.%03u seconds: %s %s (%d of %d servers agree)\n", late ? "-" : "+", static_cast<unsigned long long>(off / 1000), static_cast<uint32_t>(off % 1000), r.https ? "HTTPS date of" : "authenticated server", r.server, r.agreed, r.answered);
    return 0;
}
int dateSource(int, char**) {
    static const char* const SOURCE[] = {"none", "the computer's own clock, not checked yet", "the signed Tor relay list", "authenticated time servers", "set by hand"};
    int64_t s = ntpLastSync();
    outLabel("Clock from"); out("%s\n", SOURCE[clockSource()]);
    if (s) { DateTime d = splitTime(s); outLabel("Last check"); out("%04d-%02d-%02d %02d:%02d:%02d UTC\n", d.year, d.month, d.day, d.hour, d.minute, d.second); }
    return 0;
}
static void showAuthorities() {
    DateTime d = splitTime(rootsUpdated());
    out("%u trusted authorities; list %s %04d-%02d-%02d\n", x509Roots().count, rootsAreBuiltin() ? "built into the kernel, from" : "updated from Mozilla on", d.year, d.month, d.day);
}
int sysCertificates(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "update"))) return usageError("sys");
    if (argc == 2) {
        if (needRoot("sys") || !netReady("sys")) return 1;
        out("Fetching the list from Mozilla...\n");
        const char* e = rootsUpdate();
        if (e) { if (!interruptRequested()) err("sys: %s; keeping the current list\n", e); return 1; }
        out("%u added, %u removed compared with the built-in list\n", rootsAdded(), rootsRemoved());
    }
    showAuthorities();
    return 0;
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------
static void traceLine(char kind, const char* text) { err("%c %s\n", kind, text); }
static uint32_t g_progressMs;
static void progressLine(uint32_t got, uint32_t total) {
    if (g_stderr.buffer || g_stderr.discard) return;
    if (timerMillis() - g_progressMs < 200 && got != total) return;
    g_progressMs = timerMillis();
    if (total) err("\r\033[K%3u%%  %u / %u KiB", got / (total / 100 + 1) + (got == total), got >> 10, total >> 10);
    else err("\r\033[K      %u KiB", got >> 10);
}
static void urlFileName(const char* url, char* t, uint32_t cap) {
    const char* p = findText(url, "://");
    p = p && *p ? p + 3 : url;
    const char* slash = nullptr;
    for (const char* q = p; *q && *q != '?' && *q != '#'; q++) if (*q == '/') slash = q + 1;
    uint32_t n = 0;
    for (; slash && *slash && *slash != '?' && *slash != '#' && n + 1 < cap; slash++) t[n++] = *slash;
    t[n] = '\0';
    if (!n) copyText(t, cap, "index.html");
}
static bool withScheme(const char* url, char* t, uint32_t cap) {
    formatText(t, cap, "%s%s", findText(url, "://") && *findText(url, "://") ? "" : "http://", url);
    return strlen(url) + 8 < cap;
}

static int cmdCurl(int argc, char** argv) {
    WebRequest q;
    Buffer headers, body;
    const char* file = nullptr;
    const char* write = nullptr;
    const char* urlArg = nullptr;
    bool silent = false, showErrors = false, include = false, head = false, remote = false, failMode = false, posting = false, contentType = false;
    int status = 0;
    char proxy[256], url[1100], name[128];
    for (int i = 1; i < argc && !status; i++) {
        const char* a = argv[i];
        if (a[0] != '-' || !a[1]) { if (urlArg) { err("curl: one URL at a time\n"); status = 2; } urlArg = a; continue; }
        static const struct { const char* name; char letter; bool value; } LONG[] = {
            {"--silent", 's', false}, {"--show-error", 'S', false}, {"--include", 'i', false}, {"--head", 'I', false}, {"--location", 'L', false}, {"--insecure", 'k', false}, {"--verbose", 'v', false},
            {"--fail", 'f', false}, {"--remote-name", 'O', false}, {"--ssl-revoke-best-effort", 'r', false}, {"--output", 'o', true}, {"--request", 'X', true}, {"--header", 'H', true}, {"--data", 'd', true},
            {"--data-raw", 'd', true}, {"--user-agent", 'A', true}, {"--max-time", 'm', true}, {"--proxy", 'x', true}, {"--socks5", 'x', true}, {"--socks5-hostname", 'x', true}, {"--write-out", 'w', true},
            {"--ipv4", '4', false}, {"--ipv6", '6', false}, {"--tlsv1.0", 't', false}, {"--tlsv1.1", 't', false}, {"--tlsv1", 't', false}};
        static const char* const LONG_ONLY = "rt";
        char letters[2] = "";
        bool value = false;
        const char* p = a + 1;
        if (a[1] == '-') {
            for (auto& l : LONG) if (strcmp(l.name, a) == 0) { letters[0] = l.letter; value = l.value; }
            if (!letters[0]) { err("curl: option %s: is unknown\n", a); status = 2; break; }
            p = letters;
        }
        for (; *p && !status; p++) {
            char c = *p;
            if (a[1] != '-') { value = false; for (auto& l : LONG) if (l.letter == c && c != LONG_ONLY[0] && c != LONG_ONLY[1]) value = l.value; }
            const char* v = nullptr;
            if (value) { v = a[1] != '-' && p[1] ? p + 1 : (i + 1 < argc ? argv[++i] : nullptr); if (!v) { err("curl: option -%c: requires parameter\n", c); status = 2; break; } }
            uint32_t n;
            switch (c) {
                case 's': silent = true; break;      case 'S': showErrors = true; break;  case 'i': include = true; break;
                case 'I': head = true; break;        case 'L': q.follow = true; break;    case 'k': q.insecure = true; break;
                case 'v': q.trace = traceLine; break; case 'f': failMode = true; break;   case 'O': remote = true; break;
                case 'r': if (a[1] == '-') q.ignoreRevocation = true; else status = 2; break;
                case 't': if (a[1] == '-') q.oldTls = true; else status = 2; break;
                case '4': q.family = 4; break;       case '6': q.family = 6; break;
                case 'o': file = v; break;           case 'X': q.method = v; break;       case 'A': q.userAgent = v; break;
                case 'w': write = v; break;
                case 'H': appendFormat(headers, "%s\r\n", v); if (startsWith(v, "Content-Type:") || startsWith(v, "content-type:")) contentType = true; break;
                case 'd':
                    if (posting) body.append("&");
                    posting = true;
                    if (v[0] == '@') { const char* e = g_fs.read(v + 1, body); if (e) { err("curl: %s: %s\n", v + 1, e); status = 26; } }
                    else body.append(v);
                    break;
                case 'm': if (!parseNumber(v, &n, 3600) || !n) { err("curl: bad time: %s\n", v); status = 2; } else q.timeoutMs = n * 1000; break;
                case 'x': {
                    const char* h = findText(v, "://");
                    if (h && *h && !startsWith(v, "socks5")) { err("curl: only SOCKS5 proxies are supported\n"); status = 7; break; }
                    copyText(proxy, sizeof(proxy), h && *h ? h + 3 : v);
                    for (char* k = proxy; *k; k++) if (*k == ':') { *k = '\0'; if (!parseNumber(k + 1, &n, 65535) || !n) { err("curl: bad proxy port\n"); status = 5; } q.socksPort = static_cast<uint16_t>(n); break; }
                    q.socksHost = proxy;
                    break;
                }
                default: err("curl: option -%c: is unknown\n", c); status = 2;
            }
            if (value) break;
        }
    }
    for (const char* m = q.method; *m; m++) if (*m < 'A' || *m > 'Z') { err("curl: bad method %s\n", q.method); status = 2; break; }
    for (const char* m = q.userAgent ? q.userAgent : ""; *m; m++) if (*m < ' ') status = 2;
    if (!status && !urlArg) status = usageError("curl");
    if (!status && !withScheme(urlArg, url, sizeof(url))) { err("curl: URL is too long\n"); status = 3; }
    if (remote && urlArg) { urlFileName(url, name, sizeof(name)); file = name; }
    if (!status && !netReady("curl")) status = 7;
    if (!status) {
        q.url = url;
        if (head) q.method = "HEAD";
        if (posting) {
            if (strcmp(q.method, "GET") == 0) q.method = "POST";
            if (!contentType) headers.append("Content-Type: application/x-www-form-urlencoded\r\n");
            q.body = reinterpret_cast<const uint8_t*>(body.text());
            q.bodyLen = static_cast<uint32_t>(body.len);
        }
        q.headers = headers.len ? headers.text() : nullptr;
        q.rotate = true;
        bool bar = file && !silent && strcmp(file, "-");
        if (bar) q.progress = progressLine;
        WebResult r;
        bool ok = webFetch(q, &r);
        if (bar && !g_stderr.buffer && !g_stderr.discard) err("\r\033[K");
        status = ok ? 0 : r.code;
        if (interruptRequested()) status = 130;
        if (ok && failMode && r.status >= 400) { status = 22; formatText(r.error, sizeof(r.error), "The requested URL returned error: %d", r.status); }
        // Like curl, partial data is still written when a transfer breaks.
        if (status == 0 || status == 18) {
            bool binary = false;
            for (size_t i = 0; i < r.body.len && i < 2048; i++) if (!r.body.data[i]) binary = true;
            if (file && strcmp(file, "-")) {
                if (include || head) { Buffer b; b.append(r.head.data, r.head.len); b.append(r.body.data, r.body.len); const char* e = g_fs.write(file, b.data, b.len); b.release(); if (e) { err("curl: (23) %s: %s\n", file, e); status = 23; } }
                else if (const char* e = g_fs.write(file, r.body.data, r.body.len)) { err("curl: (23) %s: %s\n", file, e); status = 23; }
                if (bar && !status) err("saved %u bytes to %s in %u.%u s\n", static_cast<uint32_t>(r.body.len), file, r.elapsedMs / 1000, r.elapsedMs / 100 % 10);
            } else {
                if (include || head) outBytes(r.head.text(), r.head.len);
                if (binary && outIsTerminal() && !file) { err("Warning: Binary output can mess up your terminal. Use \"--output -\" to print it\nWarning: anyway, or \"--output FILE\" to save to a file.\n"); status = 23; r.error[0] = '\0'; }
                else outBytes(r.body.text(), r.body.len);
            }
        }
        if (write) {
            for (const char* p = write; *p; p++) {
                if (startsWith(p, "%{http_code}")) { out("%03d", r.status); p += 11; }
                else if (startsWith(p, "%{size_download}")) { out("%u", static_cast<uint32_t>(r.body.len)); p += 15; }
                else if (startsWith(p, "%{time_total}")) { out("%u.%03u", r.elapsedMs / 1000, r.elapsedMs % 1000); p += 12; }
                else if (startsWith(p, "%{url_effective}")) { out("%s", r.url); p += 15; }
                else if (startsWith(p, "\\n")) { out("\n"); p++; }
                else outBytes(p, 1);
            }
        }
        if (status && status != 130 && r.error[0] && (!silent || showErrors)) {
            err("curl: (%d) %s\n", status, r.error);
            if (status == 60 && !q.insecure) err("More details: `curl -v`. -k skips the certificate check, which lets anyone in between read and change the data.\n");
        }
        r.release();
    }
    headers.release();
    body.release();
    return status;
}

// ---------------------------------------------------------------------------
// Raw connections
// ---------------------------------------------------------------------------
static int cmdNc(int argc, char** argv) {
    bool scan = false, udp = false, verbose = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) for (const char* p = argv[i] + 1; *p; p++) {
        if (*p == 'z') scan = true; else if (*p == 'u') udp = true; else if (*p == 'v') verbose = true; else return usageError("nc");
    }
    uint32_t port, last;
    IpAddr ip = {};
    if (argc - i != 2) return usageError("nc");
    const char* host = argv[i];
    char range[16];
    copyText(range, sizeof(range), argv[i + 1]);
    char* dash = range;
    while (*dash && *dash != '-') dash++;
    bool ranged = scan && *dash;
    if (ranged) *dash = '\0';
    if (!parseNumber(range, &port, 65535) || !port || (ranged && (!parseNumber(dash + 1, &last, 65535) || last < port))) { err("nc: port number invalid: %s\n", argv[i + 1]); return 1; }
    if (!ranged) last = port;
    bool tor = torModeActive();
    if (tor && (udp || scan || !g_stdin)) { err("nc: in Tor mode only `... | nc HOST PORT` works\n"); return 1; }
    if (!netReady("nc") || (!tor && !resolve("nc", host, &ip))) return 1;

    if (udp) { // one datagram, then print replies for a while
        if (!g_stdin || !g_stdin->len || g_stdin->len > 1400) { err("nc: -u sends piped input of up to 1400 bytes\n"); return 1; }
        uint8_t reply[1472];
        UdpSocket u;
        bool ok = !ipIsLocal(ip) && u.open(ip, static_cast<uint16_t>(port)) && u.send(reinterpret_cast<const uint8_t*>(g_stdin->data), static_cast<uint32_t>(g_stdin->len));
        while (ok) { uint32_t n = u.wait(reply, sizeof(reply), 2000); if (!n) break; outBytes(reply, n); }
        if (u.refused) err("nc: %s port %u: Connection refused\n", host, port);
        return ok && !u.refused ? 0 : 1;
    }
    TcpConn* c = nullptr;
    TorStream* s = nullptr;
    char why[96] = "Connection timed out";
    int openPorts = 0;
    for (; port <= last && !interruptRequested(); port++) {
        bool refused = false;
        if (tor) s = torModeConnect(host, static_cast<uint16_t>(port), false, true, why, sizeof(why));
        else { c = TcpConn::open(ip, static_cast<uint16_t>(port), &refused, scan ? 2000 : 6000); if (refused) copyText(why, sizeof(why), "Connection refused"); }
        if (scan) {
            if (c) { openPorts++; out("%s %u open\n", host, port); closeTcp(c); }
            else if (verbose || !ranged) err("nc: %s port %u: %s\n", host, port, refused ? "Connection refused" : "timed out");
            continue;
        }
        if (!c && !s) { if (!interruptRequested()) err("nc: %s port %u: %s\n", host, port, why); return 1; }
    }
    if (scan) return openPorts ? 0 : 1;
    if (!c && !s) return 130;
    if (verbose) err("Connected to %s port %u\n", host, last);
    TlsTransport io = s ? torModeTransport(s) : tcpTransport(c);

    uint8_t b[2048];
    bool typing = !g_stdin;
    size_t sent = 0;
    while (g_stdin && sent < g_stdin->len && !interruptRequested()) {
        uint16_t n = static_cast<uint16_t>(g_stdin->len - sent > 1024 ? 1024 : g_stdin->len - sent);
        const uint8_t* d = reinterpret_cast<const uint8_t*>(g_stdin->data) + sent;
        if (!io.send(io.ctx, d, n)) break;
        sent += n;
    }
    Buffer line;
    bool alive = true;
    for (uint32_t quiet = timerMillis(); alive && !interruptRequested();) {
        uint32_t n = s ? torModeReadSome(s, b, sizeof(b), 10000) : c->readSome(b, sizeof(b), typing ? 20 : 250);
        if (n) { outBytes(b, n); quiet = timerMillis(); }
        else alive = tor ? false : c->alive() && (typing || timerMillis() - quiet < 10000);
        for (char k; typing && alive && (k = getLastKey()) != 0;) {
            if (k == static_cast<char>(KEY_CTRL + 4)) { alive = false; break; }
            if (k == '\b') { if (line.len) { line.data[--line.len] = '\0'; termWrite("\b \b", 3); } continue; }
            if (k != '\n' && (k < ' ' || k > 126)) continue;
            line.append(&k, 1);
            termWrite(&k, 1);
            if (k == '\n') { alive = io.send(io.ctx, reinterpret_cast<const uint8_t*>(line.data), static_cast<uint32_t>(line.len)); line.clear(); }
        }
    }
    line.release();
    if (s) torModeClose(s);
    closeTcp(c);
    return 0;
}

const Command NET_COMMANDS[] = {
    {"net", cmdNet, "net [up|set ADDRESS/BITS [ROUTER] [DNS]|routes|neighbors|connections]", "show or change the network connection", G_NET},
    {"dns", cmdDns, "dns [NAME|ADDRESS [TYPE] [@SERVER] [-v]] | dns [status|flush|encrypt on|off]", "look up names, or show how that is done", G_NET},
    {"ping", cmdPing, "ping [-46] [-c COUNT] [-i SECONDS] HOST", "test whether a host answers", G_NET},
    {"traceroute", cmdTraceroute, "traceroute [-4|-6] [-m HOPS] HOST", "show the path to a host", G_NET},
    {"curl", cmdCurl, "curl [-46sSiILkvfO] [-o FILE] [-X METHOD] [-H HEADER] [-d DATA] [-A AGENT] [-m SECONDS] [-w FORMAT] [-x socks5://HOST:PORT] [--tlsv1.0] [--ssl-revoke-best-effort] URL", "fetch or send a URL (-O saves it as a file)", G_NET},
    {"nc", cmdNc, "nc [-zuv] HOST PORT[-PORT]", "open a raw connection, or test ports", G_NET},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};
