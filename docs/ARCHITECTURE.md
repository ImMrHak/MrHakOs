# Architecture

MrHakOS is one kernel that holds nearly everything: drivers, network, desktop and commands. Around it there are walls for what is dangerous. Everything runs in
memory; disks are only touched when the user asks for it.

```
            ┌──────────────────────────────────────────────────────────┐
 no rights  │  browser and decoders (src/cage)     programs for Linux  │   64-bit only
            └───────────────▲──────────────────────────────▲───────────┘
                            │ calls that are checked       │ system calls
            ┌───────────────▼──────────────────────────────▼───────────┐
            │  desktop · shell and commands                            │
            │  network, TLS, Tor · files, encrypted storage            │
   kernel   │  drivers: screen, USB, disks, Wi-Fi, sound               │
            │  tasks · memory · interrupts                             │
            └───────────────▲──────────────────────────────────────────┘
                            │
                     boot loaders (src/boot)
```

What is in which folder: [the source code](../src/README.md).

## From switching on to the desktop

1. **The firmware** starts a loader: `uefi_loader.cpp` on UEFI, a boot sector or GRUB on a BIOS. With Secure Boot, shim checks the loader first.
2. **The loader** finds the memory and the screen, switches the processor to 64 bits (or 32), puts the kernel at 1 MiB and jumps to `entry64.asm` (or `entry.asm`).
3. **`kernel_main`** in [`src/kernel/kernel.cpp`](../src/kernel/kernel.cpp) starts, in this order: the log, page protection, the heap, the made-up identity, the screen, tasks and interrupts,
   the boot animation, the files, the network card, USB, sound, the graphics card, power, sticks, the encrypted storage, and at last the desktop.
4. **The desktop** runs in a task of its own, and each terminal tab runs a shell.

```
BIOS ─► boot sector (0x7C00) ─► unpacker (0x600000) ─► kernel (0x100000)
UEFI ─► shim ─► uefi_loader.cpp with the kernel inside ─► kernel (0x100000)
GRUB ─► longmode_boot.asm with the kernel inside ─► kernel (0x100000)
```

## Two systems from one source

The same files make a 32-bit and a 64-bit system. What differs is behind `#if defined(__x86_64__)`. Only the 64-bit system runs programs for Linux and has the closed
process for the browser; the 32-bit one keeps the browser in the kernel. `mk/sources.mk` lists the few files that belong to only one of them.

## Memory

```
Physical Address         Contents
────────────────────────────────────────────────────────────
0x00000000 – 0x000003FF  Real Mode Interrupt Vector Table (IVT)
0x00000400 – 0x000004FF  BIOS Data Area (BDA)
0x00000500 – 0x00007BFF  Free conventional memory
0x00007C00 – 0x00007DFF  Bootloader (512 bytes, MBR position)
0x00007E00 – 0x0000FFFF  Additional conventional memory
0x00090000 – 0x00090FFF  64-bit PML4 page table
0x00091000 – 0x00091FFF  64-bit PDPT page table
0x00092000 – 0x00092FFF  64-bit PD page table
0x000A0000 – 0x000AFFFF  VGA memory (general)
0x000B8000 – 0x000B8F9F  VGA text buffer (80×25 = 4000 bytes)
0x00100000 – 0x004EFFFF  Kernel: code, constants, data, .bss with the kernel stack
0x00600000 – 0x007FFFFF  Packed kernel at the start (2 MiB at most)
0x01000000 – ...         Kernel heap (all memory; needs at least 24 MB of RAM)
```

The 64-bit kernel has to end below `0x4F0000`, and its beginning, up to `__low_end`, below 4 MiB. The linker script checks both.

- **Code cannot be changed, data cannot run** (W^X, `memory.cpp`). `sys security` checks it in the running system.
- **The heap** gives out everything else: [`src/kernel`](../src/kernel/README.md).
- **When the system ends**, all memory is overwritten with random data (`erase.cpp`).

## Tasks

The kernel works with **cooperative tasks**: one runs until it waits. That makes the code simple, because nothing changes under its hands between two calls that wait, and needs a
rule: *whoever computes for long has to let the others in.* The details, and the three times when the timer steps in, are in [`src/kernel`](../src/kernel/README.md#tasks-and-the-timer).

The kernel itself runs on one core of the processor. The others (64-bit only) do one thing: a program that calculates for longer than a tick of the clock goes on there, until it needs the kernel (`src/kernel/cores.cpp`). So no two cores are ever inside the kernel, and the kernel needs no locks between them. Each tab of the browser and each decoder is such a program.

## Security

| Danger | What stands against it |
|---|---|
| A website attacks the browser | The browser is a [closed process](../src/cage/README.md); every call is checked |
| A document, picture or film is made to do harm | A closed process for each one (64-bit) |
| An installed program is malicious | The [fence](../src/linux/README.md): it does not reach other files, sticks and passwords |
| Somebody changes the system on the stick | [Secure Boot](../src/boot/README.md#secure-boot), and signed updates |
| Somebody finds the PC or the stick | Nothing is kept, or it is [encrypted](../src/storage/README.md#encrypted-storage) |
| Somebody watches the network | TLS with full checks, encrypted name lookups, [Tor](../src/tor/README.md) |

What is **not** protected: drivers, the network protocols and TLS of the commands run in the kernel, and a mistake there can reach everything. Nobody has audited the system.

## Rules that hold everywhere

- **Freestanding C++17.** There is no standard library, there are no exceptions, no RTTI and no static constructors.
- **No floating point or vectors** outside the files that `mk/sources.mk` names. Interrupts and system calls do not save those registers for the kernel.
- **Everything from outside is hostile:** packets, files, web pages, USB devices, the firmware's tables. Check a length before you use it.
- **Memory can run out.** `kmalloc` returns null, and the caller deals with it.
- **Drawing never waits**, or the picture is torn apart by other tasks.
