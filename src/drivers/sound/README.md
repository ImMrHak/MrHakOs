# Sound

The sound chip. What is played comes from [`../../media`](../../media/README.md) and [`../../desktop/chime.cpp`](../../desktop/README.md).

**Start reading at** `sound.hpp`.

| File | What it does |
|---|---|
| `sound.cpp` | Intel HD Audio and the older AC'97; mixes all voices |

## Good to know

The clock interrupt mixes all voices into a ring that the chip plays round and round, so sound goes on while a program computes.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
