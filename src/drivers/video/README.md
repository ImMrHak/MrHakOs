# Video

The screen: letters, and pictures from the desktop.

**Start reading at** `vga.cpp`.

| File | What it does |
|---|---|
| `vga.cpp` | Text and pictures to the framebuffer that the boot loader found, or to the old text mode |
| `gpu.cpp` | Finds graphics cards; the driver for Intel graphics of about 2014 to 2020 |

## Good to know

`vga.cpp` keeps the text in memory and draws only the letters that changed.

Graphics cards: every card shows the framebuffer the firmware set up, and the processor mixes the pictures with SSE2 (`motion.cpp`, the only part of the desktop that may use those registers). `gpu.cpp` finds the cards and has a driver for the graphics built into Intel processors of generations 8 and 9 (about 2014 to 2020), written after Intel's public Programmer's Reference Manuals: the blitter copies finished pictures to the screen while the processor computes the next one (`Vga::send`). It is used only after it has copied test pictures in memory without a mistake; if it ever stops answering, the processor draws again. It has been tested against a software model of the engine, not yet on a real card. Cards of AMD and NVIDIA need signed programs of their makers and have no driver. `sys graphics` shows what is used and how long a picture takes.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
