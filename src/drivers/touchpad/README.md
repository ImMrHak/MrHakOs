# Touchpads

From the reports of a pad to movements, clicks and gestures.

**Start reading at** `touch.hpp`, then `touchMoved` in `touch.cpp`.

| File | What it does |
|---|---|
| `touch.cpp` | Fingers to gestures; pads at the PS/2 port (Synaptics, Elan) |
| `touch_i2c.cpp` | Pads on an I2C bus, as in most newer laptops |
| `touch_acpi.cpp` | Where such a pad is in a laptop with an AMD chipset |

## Good to know

Touchpads: `touchMoved` in `touch.cpp` gets the places of all fingers in hundredths of a millimetre and makes movements, clicks and gestures of them; it does not know what kind of pad they come from. Pads at the PS/2 port are asked at the start whether they are from Synaptics or Elan (versions 3 and 4, after the description in the Linux documentation) and then send packets of six bytes. `touch_i2c.cpp` looks at the I2C controllers of Intel chipsets (slots 15, 16, 17 and 19 of bus 0), takes the address of the pad from the firmware's tables or tries the usual ones, reads its HID descriptor and switches it to finger mode. AMD's controllers are the same kind but no PCI devices: `touch_acpi.cpp` runs in the task "power", finds HID devices (`PNP0C50`) on a controller `AMDI0010` in the firmware's tables, switches both on (`_PR0`, `_PS0`), asks `_DSM` where the description begins and leaves that in `g_padPlace` for the driver. Controllers shared with the security processor (`AMDI0019`) are left alone. The driver asks for reports by itself, because the interrupt line differs from laptop to laptop. All of this was tested against models of the pads and of the controller ([`tests/touchpad`](../../../tests/README.md)), not yet on a real one.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
