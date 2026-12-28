#ifndef USB_FRAMES_HPP
#define USB_FRAMES_HPP

#include <stdint.h>
#include <string.hpp>

// How USB network devices wrap Ethernet frames. No hardware here, so that it
// can be tested on its own. References: CDC NCM 1.0, MS-RNDIS.
enum UsbNetKind : uint8_t { USBNET_NONE, USBNET_RNDIS, USBNET_ECM, USBNET_NCM };

inline uint32_t usb16(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8; }
inline uint32_t usb32(const uint8_t* p) { return usb16(p) | usb16(p + 2) << 16; }
inline void put16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
inline void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

struct NcmLayout { uint32_t divisor, remainder, alignment; };

// Wraps one frame into `to` (at least len + 256 bytes). Returns the size to send.
inline uint32_t usbWrap(UsbNetKind kind, const NcmLayout& ncm, uint32_t sequence, uint32_t packet, uint8_t* to, const uint8_t* frame, uint32_t len) {
    if (kind == USBNET_ECM) { memcpy(to, frame, len); return len; } // the caller ends a full packet with an empty one
    uint32_t at, total;
    if (kind == USBNET_RNDIS) {
        at = 44;
        total = at + len;
        memset(to, 0, at);
        put32(to, 1); put32(to + 4, total); put32(to + 8, 36); put32(to + 12, len);
    } else {
        uint32_t table = (12 + ncm.alignment - 1) / ncm.alignment * ncm.alignment;
        at = table + 16;
        while (at % ncm.divisor != (ncm.remainder + ncm.divisor * 14 - 14) % ncm.divisor) at++; // the rule is about what follows the Ethernet header
        total = at + len;
        memset(to, 0, at);
        memcpy(to, "NCMH", 4); put16(to + 4, 12); put16(to + 6, sequence); put16(to + 8, total % packet ? total : total + 1); put16(to + 10, table);
        memcpy(to + table, "NCM0", 4); put16(to + table + 4, 16); put16(to + table + 8, at); put16(to + table + 10, len);
    }
    memcpy(to + at, frame, len);
    // A transfer ends with a packet that is not full.
    if (total % packet == 0) to[total++] = 0;
    return total;
}

// Takes the next frame out of a received transfer. `at` and `table` start at 0
// and keep the place. Returns its length, 0 = no more.
inline uint32_t usbUnwrap(UsbNetKind kind, const uint8_t* from, uint32_t size, uint32_t* at, uint32_t* table, uint8_t* frame, uint32_t cap) {
    if (kind == USBNET_ECM) {
        if (*at || size < 14 || size > cap) return 0;
        *at = size;
        memcpy(frame, from, size);
        return size;
    }
    if (kind == USBNET_RNDIS) {
        while (size - *at >= 44 && *at < size) {
            const uint8_t* m = from + *at;
            uint32_t total = usb32(m + 4), offset = usb32(m + 8), len = usb32(m + 12), room = size - *at;
            if (total < 44 || total > room) return 0;
            *at += total;
            if (usb32(m) != 1 || offset > total - 8 || len > total - 8 - offset || len < 14 || len > cap) continue;
            memcpy(frame, m + 8 + offset, len);
            return len;
        }
        return 0;
    }
    if (!*table) {
        if (size < 28 || memcmp(from, "NCMH", 4)) return 0;
        *table = usb16(from + 10);
        *at = 8;
    }
    for (int limit = 0; limit < 64; limit++) {
        if (*table < 12 || *table + 16 > size || memcmp(from + *table, "NCM0", 4)) return 0;
        const uint8_t* t = from + *table;
        uint32_t length = usb16(t + 4);
        while (*at + 4 <= length && *table + *at + 4 <= size) {
            uint32_t index = usb16(t + *at), len = usb16(t + *at + 2);
            if (!index || !len) break;
            *at += 4;
            if (index + len > size || len < 14 || len > cap) continue;
            memcpy(frame, from + index, len);
            return len;
        }
        uint32_t next = usb16(t + 6);
        if (!next || next <= *table) { *table = size; return 0; } // only forwards, so that it ends
        *table = next;
        *at = 8;
    }
    return 0;
}

#endif
