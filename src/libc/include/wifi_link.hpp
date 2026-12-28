#ifndef WIFI_LINK_HPP
#define WIFI_LINK_HPP

#include <stdint.h>
#include <stddef.h>
#include <wifi_sta.hpp>

// ===========================================================================
// Chip-independent 802.11 data-path bridge.
//
// Every wireless driver (ath9k, iwlwifi, rtlwifi, brcm, ralink) can associate
// with an AP, but the IPv4 stack (ARP/DHCP/ICMP/UDP/TCP/TLS/Tor) only knows how
// to push and pull *Ethernet* frames.  WifiLink is the glue: it converts the
// Ethernet frames produced by the IP stack into encrypted 802.11 data frames
// and back, so the existing stack runs transparently over Wi-Fi once a station
// is associated.
//
// Polymorphism note: the kernel does NOT run global C++ constructors (the
// 32-bit linker script has no .init_array / call_constructors), so a virtual
// dispatch table on a global driver object would have a NULL vptr and crash.
// We therefore use an explicit function-pointer ops table that each driver
// fills in from its own (already initialized) state.
// ===========================================================================

// A driver exposes its raw 802.11 frame TX/RX through this ops table.  `self`
// is the driver instance; the thunks forward to its txFrame()/rxFrame().
struct WifiPhyOps {
    void* self;
    // Transmit one fully-formed 802.11 frame.  Returns true on success.
    bool (*tx)(void* self, const uint8_t* frame, uint16_t len);
    // Receive one 802.11 frame if available.  Returns bytes copied, or 0.
    uint16_t (*rx)(void* self, uint8_t* buf, uint16_t bufLen);
};

class WifiLink {
public:
    // Zero all state.  Safe to call on a freshly (BSS-)zeroed instance.
    void reset();

    // Bind to an associated station; keys come from staJoin().  With them CCMP
    // (AES-CCM-128) is applied in software to every data frame.
    void configure(const WifiPhyOps& ops, const uint8_t staMac[6], const uint8_t bssid[6], const StaKeys& keys);

    bool active() const { return configured; }
    // The access point ended the connection. The link stays active() but carries
    // nothing: traffic must not move to the wired card without being asked.
    bool wasLost() const { return lost; }
    // While the card scans, nothing is sent: the packets must not go out through
    // the wired card instead.
    void pause(bool on) { paused = on; }

    // Copy the associated station MAC into out[6].  The IP stack must use this
    // as its source hardware address (DHCP chaddr, ARP sender) so the L3 MAC
    // matches the L2 transmitter address the AP actually sees.
    void getStationMac(uint8_t out[6]) const { for (int i = 0; i < 6; i++) out[i] = sta[i]; }

    // Encapsulate an Ethernet payload (dstMac + etherType + payload) into an
    // 802.11 data frame (ToDS) and transmit it through the bound PHY.
    bool sendEthernet(const uint8_t dstMac[6], uint16_t etherType,
                      const uint8_t* payload, uint16_t payloadLen);

    // Poll one received 802.11 data frame (FromDS) and decode it into an
    // Ethernet frame (14-byte header + payload) written to `out`.  Returns the
    // Ethernet frame length, or 0 if nothing decodable was available.
    uint16_t pollEthernet(uint8_t* out, uint16_t cap);

private:
    bool configured, paused, lost;
    WifiPhyOps ops;
    uint8_t sta[6], bssid[6];
    StaKeys keys;
    uint64_t txPn;          // 48-bit packet number to use next
    uint64_t rxPn[16];      // highest one received, per traffic class
    uint16_t decode(uint8_t* frame, uint32_t len, uint8_t* out, uint16_t cap);
};

// ---------------------------------------------------------------------------
// Global active-link registry.  Wireless::connect() installs the configured
// WifiLink here; Network consults it so it can route the IP stack over Wi-Fi
// without a compile-time dependency on the Wireless subsystem.
// ---------------------------------------------------------------------------
void wifiLinkSetActive(WifiLink* link);
WifiLink* wifiLinkActive();

#endif // WIFI_LINK_HPP
