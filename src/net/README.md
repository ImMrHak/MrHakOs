# Network: from IP to HTTPS

The protocols, from the bottom to the top. The cards are in [`../drivers/network`](../drivers/network/README.md).

**Start reading at** `web.cpp` from the top down, or `inet.cpp` from the bottom up.

| File | What it does |
|---|---|
| `inet.cpp` | IPv4 and IPv6, ICMP, UDP, TCP (`TcpConn`), DHCP |
| `address.cpp` | Addresses as text and back |
| `dns.cpp` | Names to addresses, encrypted if possible |
| `ntp.cpp`, `clock.cpp` | The time from servers that prove who they are; the system clock |
| `tls.cpp` | TLS 1.3 and 1.2 |
| `x509.cpp` | Certificates: reading and checking them |
| `revocation.cpp` | Was a certificate withdrawn? (OCSP, CRL) |
| `roots.cpp`, `ca_roots.inc` | The authorities that are trusted, and how that list is renewed |
| `web.cpp` | HTTP and HTTPS, for `curl`, `wget`, the browser and updates |

## Good to know

- With Tor switched on there must be no way around it. Whoever opens a connection goes through `web.cpp`, `torModeConnect` or asks `torModeActive()`.
- In QEMU the system gets `10.0.2.15`, the host is `10.0.2.2`.
- `ca_roots.inc` is made by `scripts/generate/gen_ca_roots.py`.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
