# Disk

Hard disks. The system runs in memory: these are used only for installing, updating and the encrypted storage. The layout on the disk is in
[`../../storage`](../../storage/README.md).

**Start reading at** `drives.cpp`.

| File | What it does |
|---|---|
| `drives.cpp` | NVMe and SATA (AHCI) |
| `sd.cpp` | SD cards, and the eMMC chips of small laptops, on standard controllers |
| `disk.cpp` | Old IDE disks; the disk images in QEMU use it for the firmware files |

## Good to know

**Test only on virtual disks.** A mistake here erases somebody's files.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
