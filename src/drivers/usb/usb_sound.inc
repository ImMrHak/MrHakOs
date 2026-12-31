// Headsets and loudspeakers on USB, part of usb.cpp. Reference: USB Audio Class 1.0; for packets
// on time, xHCI 1.2 chapter 4.10.3. The device takes one packet in each interval, on its own clock.
// The clock interrupt (soundTimer) puts them down a little ahead of it, straight from the mixer.
static const uint32_t SOUND_PACKET = 512, SOUND_AHEAD = 24; // bytes for each; how many lie ready
struct UsbSound {
    Controller* c;
    Device* d;                              // null: none
    uint8_t* room;                          // the ring, then the packets; kept for the next one
    Ring ring;
    uint8_t target, channels, width;        // width: bytes of one value
    uint32_t moments, every;                // in a packet; microframes between two
    uint32_t sent, passed, last, rest;      // packets put down, and gone; where the clock of the controller stood
    char name[48];
};
static UsbSound g_usbSound;

static uint32_t usbSoundAt() { // how many moments have been played; puts more down. From the clock interrupt
    UsbSound& s = g_usbSound;
    if (!s.d) return 0;
    const uint32_t now = read32(s.c->runtime) & 0x3FFF;
    s.rest += (now - s.last) & 0x3FFF;
    s.last = now;
    s.passed += s.rest / s.every;
    s.rest %= s.every;
    if (s.sent - s.passed > SOUND_AHEAD) s.sent = s.passed; // it ran dry: go on from here
    bool any = false;
    while (s.sent - s.passed < SOUND_AHEAD) {
        uint8_t* p = s.room + 4096 + s.ring.at * SOUND_PACKET;
        for (uint32_t i = 0; i < s.moments; i++) {
            const int16_t* v = soundAt(s.sent * s.moments + i);
            for (int k = 0; k < s.channels; k++) {
                const int16_t x = s.channels == 1 ? static_cast<int16_t>((v[0] + v[1]) / 2) : k < 2 ? v[k] : static_cast<int16_t>(0);
                for (int b = 0; b < s.width - 2; b++) *p++ = 0;
                *p++ = static_cast<uint8_t>(x); *p++ = static_cast<uint8_t>(x >> 8);
            }
        }
        const uint32_t bytes = s.moments * s.channels * s.width;
        s.ring.push(low(p - bytes), 0, bytes, 1u << 31 | 5 << 10); // as soon as possible, isochronous
        s.sent++;
        any = true;
    }
    if (any) ring(s.c, s.d->slot, s.target);
    return s.passed * s.moments;
}
static void endSound() {
    soundElsewhere(nullptr, nullptr);       // the built-in chip again
    g_usbSound.d = nullptr;
    Serial::writeString("[usb] sound device removed\n");
    deskSay("Headset removed");
}
static bool startSound(Controller* c, Device* d, const uint8_t* conf, uint32_t len) {
    UsbSound& s = g_usbSound;
    if (s.d) return false;
    struct { uint8_t face, alternate, address, channels, width, interval, rate; uint32_t packet; int worth; } best = {}, k = {};
    uint8_t control = 0xFF, unit = 0, kind = 0;
    const uint8_t* units[32] = {};          // the parts of the device, by their number
    for (uint32_t i = 0; i + 2 <= len && conf[i] >= 2 && i + conf[i] <= len; i += conf[i]) {
        const uint8_t* p = conf + i;
        if (p[1] == 4 && p[0] >= 9) { kind = p[5] == 1 ? p[6] : 0; k = {}; k.face = p[2]; k.alternate = p[3]; if (kind == 1) control = p[2]; if (p[5] == 1 && p[7] == 0x20) return false; } // version 2 is another language
        else if (kind == 1 && p[1] == 0x24 && p[0] >= 8 && p[2] >= 2 && p[2] <= 6 && p[3] < 32) units[p[3]] = p;
        else if (kind == 2 && p[1] == 0x24 && p[2] == 2 && p[0] >= 8 && p[3] == 1) { // plain numbers
            bool fits = false;
            auto rate = [&](uint32_t at) { return at + 3 <= p[0] ? p[at] | static_cast<uint32_t>(p[at + 1]) << 8 | static_cast<uint32_t>(p[at + 2]) << 16 : 0u; };
            if (!p[7]) fits = rate(8) <= 48000 && rate(11) >= 48000; else for (uint32_t q = 0; q < p[7]; q++) fits = fits || rate(8 + q * 3) == 48000;
            k.channels = p[4]; k.width = p[5];
            k.worth = fits && p[4] >= 1 && p[4] <= 8 && p[5] >= 2 && p[5] <= 4 ? 10 + (p[4] == 2 ? 8 : p[4] == 1 ? 1 : 4) + (p[5] == 2 ? 2 : 0) : 0;
        } else if (kind == 2 && p[1] == 5 && p[0] >= 7 && !(p[2] & 0x80) && (p[3] & 3) == 1 && k.worth) {
            k.address = p[2]; k.packet = usb16(p + 4) & 0x7FF; k.interval = p[6] ? p[6] : 1;
            const uint32_t every = d->speed >= SPEED_HIGH ? 1u << (k.interval - 1 > 3 ? 3 : k.interval - 1) : 8;
            if (k.packet < 6 * every * k.channels * k.width || 6 * every * k.channels * k.width > SOUND_PACKET || (d->speed >= SPEED_HIGH ? k.interval > 4 : k.interval != 1)) k.worth = 0;
            if (k.worth > best.worth) best = k;
        } else if (kind == 2 && p[1] == 0x25 && p[0] >= 4 && best.address && best.face == k.face && best.alternate == k.alternate) best.rate = p[3] & 1;
    }
    if (!best.worth || best.channels > 2) return false;
    // From the loudspeaker back to where the data comes in: is there a part for the loudness?
    for (const uint8_t* o : units) if (o && o[2] == 3 && usb16(o + 4) != 0x0101 && o[0] >= 9) {
        uint8_t at = o[7], found = 0;
        for (int step = 0; step < 8 && at < 32 && units[at]; step++) {
            const uint8_t* u = units[at];
            if (u[2] == 2) { if (usb16(u + 4) == 0x0101) unit = found; break; }
            if (u[2] == 6) { found = at; at = u[4]; } else at = u[5];
        }
        if (unit) break;
    }
    if (!s.room) { // on a boundary of 64 KiB, as no packet may cross one
        uint8_t* raw = static_cast<uint8_t*>(kmalloc(2 * 65536));
        if (!raw) return false;
        s.room = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 65535) & ~static_cast<uintptr_t>(65535));
    }
    memset(s.room, 0, 4096 + RING * SOUND_PACKET);
    s.ring.init(reinterpret_cast<Trb*>(s.room));
    const uint8_t target = static_cast<uint8_t>((best.address & 15) * 2);
    const uint32_t step = d->speed >= SPEED_HIGH ? best.interval - 1u : 3u; // 2 to this power, in microframes
    clearInput(c, d, 1u | 1u << target);
    slotContext(c, d, target);
    endpointContext(c, d, target, 1, best.packet, step, s.ring);
    uint32_t* e = inputContext(c, d, target + 1u);
    e[1] &= ~6u;                            // nothing is repeated: it would come too late
    if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) != CC_SUCCESS) { Serial::writeString("[usb] no room on the bus for sound\n"); return false; }
    if (request(c, d, 0x01, 0x0B, best.alternate, best.face, 0) < 0) return false;
    uint8_t* b = d->buffer();
    if (best.rate) { b[0] = 0x80; b[1] = 0xBB; b[2] = 0; request(c, d, 0x22, 0x01, 0x0100, best.address, 3); } // 48000
    if (unit && control != 0xFF) {
        const uint16_t where = static_cast<uint16_t>(unit << 8 | control);
        for (uint16_t channel = 0; channel < 3; channel++) {
            b[0] = 0;
            request(c, d, 0x21, 0x01, static_cast<uint16_t>(0x0100 | channel), where, 1); // not mute
            if (request(c, d, 0xA1, 0x83, static_cast<uint16_t>(0x0200 | channel), where, 2) < 0) continue; // the loudest it can
            if (static_cast<int16_t>(usb16(b)) > 0) b[0] = b[1] = 0;                      // but not more than it gets: the system has a volume of its own
            request(c, d, 0x21, 0x01, static_cast<uint16_t>(0x0200 | channel), where, 2);
        }
    }
    s.c = c; s.target = target; s.channels = best.channels; s.width = best.width;
    s.every = 1u << step; s.moments = 6 * s.every;
    s.sent = s.passed = s.rest = 0;
    s.last = read32(c->runtime) & 0x3FFF;
    formatText(s.name, sizeof(s.name), "USB [%04x:%04x]", d->vendor, d->product);
    s.d = d;
    soundElsewhere(usbSoundAt, s.name);
    Serial::writeString("[usb] sound device ready\n");
    deskSay("Headset connected");
    return true;
}
