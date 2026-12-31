# USB and Bluetooth

USB keyboards, mice, sticks, network adapters and phones, hubs, and Bluetooth, whose adapters are USB devices too.

**Start reading at** `usb.cpp`, from `usbTask` at its end upwards.

| File | What it does |
|---|---|
| `usb.cpp` | xHCI controllers, finding devices, and the simple drivers |
| `usb_sound.inc` | Headsets and loudspeakers, part of `usb.cpp` |
| `bluetooth.cpp` | Bluetooth Low Energy: search, pairing, keyboards and mice |
| `hid.hpp` | What the reports of a keyboard mean, for its extra keys |
| `usb_frames.hpp` | How USB network devices wrap Ethernet frames |

## Good to know

USB keyboards: letters come in the simple reports of the boot protocol. Loudness, playing and brightness come from another interface; `include/hid.hpp` reads the description of its reports and `usb.cpp` turns such keys into PC scancodes. If the controller refuses the extra endpoint, the keyboard starts without it.

Sticks: `usb.cpp` moves the sectors; the files on them are the business of [`stick.cpp`](../../storage/README.md).

Bluetooth: `usb.cpp` knows the pipes of an adapter and gives them to `bluetooth.cpp` as a `BtRadio`; commands go through the task "usb", which alone may use control pipes. The task "bluetooth" does everything in sequence: `order` sends a command and waits, `question` asks a device for an attribute, `hear` waits for a step of the pairing. All of them take in what arrives with `pump`, so a mouse goes on working while a keyboard is paired. Pairing knows both kinds, the older one (`btC1`, `btS1`) and Secure Connections (`btF4` to `btF6`), refuses keys shorter than 16 bytes, and asks for a number whenever the device has keys. Reports are only believed on an encrypted link. The layout of a device is kept in memory, so it is quick after a rest. Intel's adapters get their program first (`intelStart`). It was tested ([`tests/bluetooth`](../../../tests/README.md)) with a simulated adapter over usbredir, whose devices do their own cryptography with another library, with dishonest devices, and against the examples of the specification.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
