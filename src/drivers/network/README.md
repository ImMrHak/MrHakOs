# Network cards

Cards with a cable. Everything above the frames is in [`../../net`](../../net/README.md).

**Start reading at** `Network::init`.

| File | What it does |
|---|---|
| `network.cpp` | The class `Network`: Intel E1000, Realtek RTL8139 and RTL8111/8168/8169, and the loop that takes in frames |
| `cards.hpp` | What a card with a file of its own offers to the network |
| `intel_gigabit.cpp` | Intel I210, I350, I225, I226 and relatives |
| `virtio_net.cpp` | The card of virtual machines |
| `rtl8125.cpp` | The start-up of Realtek's 2.5 Gbit cards |

## Good to know

QEMU's cards are the easy way to try something: `make run64-net` uses an RTL8139.

`network.hpp` still holds the card and the protocols in one class. Separating them would be a good contribution.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
