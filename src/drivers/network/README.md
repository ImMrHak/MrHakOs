# Network cards

Cards with a cable. Everything above the frames is in [`../../net`](../../net/README.md).

**Start reading at** `Network::init`.

| File | What it does |
|---|---|
| `network.cpp` | Finds the card, sends and takes in frames: over a cable, Wi-Fi or USB |
| `realtek.cpp` | RTL8139, RTL8111/8168/8169, and the queues of the RTL8125 |
| `intel_e1000.cpp` | Intel cards of laptops and boards |
| `cards.hpp` | What a card with a file of its own offers to the network |
| `intel_gigabit.cpp` | Intel I210, I350, I225, I226 and relatives |
| `virtio_net.cpp` | The card of virtual machines |
| `rtl8125.cpp` | The start-up of Realtek's 2.5 Gbit cards |

## Good to know

QEMU's cards are the easy way to try something: `make run64-net` uses an RTL8139.

A new card needs a file with one start function that returns a `WiredCard`, a line in `cards.hpp`, and its numbers in `isKnown` and `startCard` of `network.cpp`. None of them uses interrupts: the network asks for new frames whenever it looks.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
