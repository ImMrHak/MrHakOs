# Drivers

Everything that talks to hardware, one folder for each kind.

| Folder | What is in it |
|---|---|
| [`platform`](platform/README.md) | PCI, the firmware's tables, power and battery |
| [`video`](video/README.md) | the screen |
| [`disk`](disk/README.md) | hard disks |
| [`usb`](usb/README.md) | USB and Bluetooth |
| [`touchpad`](touchpad/README.md) | touchpads and their gestures |
| [`sound`](sound/README.md) | sound chips |
| [`network`](network/README.md) | network cards with a cable |
| [`wifi`](wifi/README.md) | wireless cards |

A driver should not know who uses it: it offers a few functions in its header, and the desktop or the network calls them.
A new driver needs a source: a specification, a manual, or a description. Write which one at the top of the file, and never copy code
from another project ([why](../../CONTRIBUTING.md#rules)).

**A good first one to read** is [`platform/pci.cpp`](platform/pci.cpp): how the kernel finds devices.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
