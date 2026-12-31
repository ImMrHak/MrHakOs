# Tor

A Tor client written from Tor's specifications: circuits over three relays, and `.onion` sites.

**Start reading at** `tor.hpp`.

| File | What it does |
|---|---|
| `tor.cpp` | The connection to a relay, the handshakes, cells and streams |
| `tor_verify.cpp` | Checks the signatures of the list of relays |
| `tormode.cpp` | "Everything through Tor": choosing relays, spare circuits, new identities |
| `onion.cpp` | `.onion` sites (version 3) |

## Good to know

- **This is not the Tor of the Tor Project**, and nobody has audited it. If your safety depends on it, use Tor Browser.
- `tor crypto`, `tor bootstrap` and `tor anon` in the terminal try one layer after the other.
- Specifications: [spec.torproject.org](https://spec.torproject.org).

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
