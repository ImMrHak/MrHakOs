# Wi-Fi

Wireless cards, and joining a network.

**Start reading at** `wireless.cpp`.

| File | What it does |
|---|---|
| `wireless.cpp` | Finds the card, gives it to its driver; scan, join, leave |
| `iwlwifi.cpp` | Intel cards from the 3160 to the AX211. The 9560 works on a real laptop |
| `mt7922.cpp` | MediaTek MT7921 and MT7922 |
| `wifi_sta.cpp` | Joining: beacons, the WPA2 handshake |
| `wifi_link.cpp` | Encryption of the frames, and the bridge to the network |
| `wireless_ath9k.cpp`, `wireless_rtlwifi.cpp`, `wireless_ralink.cpp` | **Drafts.** They are built, but were never tried with a card |
| `wireless_brcm.cpp`, `wireless_iwlwifi.cpp` | **Older drafts** that are not built |

## Good to know

- A card reports frames; `wifi_sta.cpp` and `wifi_link.cpp` do the rest and do not know which card it is (`WifiPhyOps`).
- Intel's and MediaTek's cards run a program of their maker. `make wifi-firmware` copies it from a Linux system.
- The drafts are the place where help with real hardware is needed most.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
