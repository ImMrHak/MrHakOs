# MrHakOS

A fully functional operating system written from scratch in C++ and Assembly, featuring both 32-bit (Protected Mode) and 64-bit (Long Mode) kernels, a text-only, Linux-server-like shell, an in-memory filesystem, interrupt handling, and a working TCP/IP networking stack.

---

## Table of Contents

1. [Features Overview](#features-overview)
2. [Architecture](#architecture)
3. [Project Structure](#project-structure)
4. [Source Files — Detailed Reference](#source-files--detailed-reference)
   - [Boot](#boot)
   - [Kernel Entry](#kernel-entry)
   - [Kernel Main](#kernel-main)
   - [Linker Scripts](#linker-scripts)
   - [Screen Driver](#screen-driver)
   - [Terminal](#terminal)
   - [Filesystem](#filesystem)
   - [Interrupts & IDT](#interrupts--idt)
   - [Serial Logging](#serial-logging)
   - [I/O Port Helpers](#io-port-helpers)
   - [PCI Bus](#pci-bus)
   - [Networking Stack](#networking-stack)
   - [String Library](#string-library)
   - [ISR Stubs (Assembly)](#isr-stubs-assembly)
5. [Build System](#build-system)
6. [Memory Layout](#memory-layout)
7. [Prerequisites & Installation](#prerequisites--installation)
8. [Quick Start](#quick-start)
9. [Terminal Commands Reference](#terminal-commands-reference)
10. [Networking Guide](#networking-guide)
11. [Real Hardware & GRUB Boot](#real-hardware--grub-boot)
12. [Smoke Tests](#smoke-tests)
13. [Scripts Reference](#scripts-reference)
14. [Technical Deep Dive](#technical-deep-dive)
15. [Debugging Tips](#debugging-tips)
16. [Future Roadmap](#future-roadmap)
17. [Learning Resources](#learning-resources)
18. [Author](#author)

---

## Features Overview

### Core OS
- **Dual architecture**: 32-bit (Protected Mode, IA-32) and 64-bit (Long Mode, x86-64) kernels from the same source tree
- **Custom BIOS bootloader**: loads and verifies the kernel before switching CPU modes
- **Freestanding C++ environment**: no hosted libc — every runtime dependency is implemented from scratch
- **Kernel heap**: real allocate/free with merging of free blocks, sized from the RAM the machine reports
- **Serial debug logging**: COM1 output for boot and runtime diagnostics without touching the screen

### Desktop
- Login screen, wallpaper, a bar with clock, network, Tor and power menu
- Up to 8 terminals as tabs in a window, each with its own shell and jobs
- Mouse or touchpad (PS/2 and USB): tabs, menu, scrolling, select to copy, right click to paste
- Text screens (no graphics) get one plain terminal instead

### Screen
- The panel's own resolution, up to 4K, with smooth letters whose size follows the screen (Ctrl and `+`, `-`, `0` change it)
- 80×25 text mode as the fallback
- 256 and 24-bit colours, UTF-8, 60 updates a second, scrollback
- Boot animation that opens into the login screen; any key skips it
- Task manager (`top`): processor, memory and network graphs, and the tasks, which you can end
- Asks the processor for its highest speed (Intel Speed Shift and SpeedStep, AMD CPPC and P-states) and uses all memory; runs on one core

### Browser
- Own web browser, written from nothing: HTML, CSS, layout, letters, JavaScript, video, and PNG, JPEG, GIF, WebP and SVG pictures. No code from another browser
- Goes through the built-in Tor by default, opens `.onion` sites, and gives each site its own circuit; see [Browser](#browser-1)

### Sound
- Intel HD Audio driver, for the sound chips of most computers since 2005
- `volume`, the volume keys and the loudspeaker in the bar; `play` for WAV and MP4 sound files

### Input & Interrupts
- PS/2 keyboard driver via IRQ1 interrupt with scan-code circular buffer
- Fallback **polling** of the i8042 data port for USB legacy keyboards (handles most real hardware laptops)
- USB keyboards on xHCI controllers, also behind hubs and when plugged in later
- The CPU's own timer where the PIT does not work
- PIC remapping (master 0x20–0x27, slave 0x28–0x2F)
- PIT timer at 1000 Hz for millisecond-accurate `pitSleepMs()` delays

### Terminal
- Boots straight to a `user@mrhakos:~$` prompt, behind a short boot animation; boot messages are in `sys log`
- Shell with pipes, redirection, variables, globs, `$(...)`, `if`/`case`/`for`/`while`, functions, aliases, scripts and background jobs
- Users, file owners and permissions, `sudo`, `user`
- One tool per job: `net`, `wifi`, `dns`, `tor`, `sys`, `user`, `date`. A name from another system, such as `ifconfig`, tells you the tool to use
- Tab completion (sub-commands too), colours while typing, suggestions from the history, Ctrl+R search, line editing, scrollback, Ctrl+C, `nano` and `less`
- The same session on the screen and on a serial console (COM1)

### Filesystem
- Hierarchical in-memory directory tree
- Full path navigation (`/`, `.`, `..`, relative paths)
- Standard layout (`/bin`, `/dev`, `/etc`, `/home`, `/proc`, `/root`, `/tmp`, `/usr`, `/var`); any file name; size limited only by RAM
- `/proc` and `/dev` files generated on reading; `/dev/ttyS0` and `/dev/kmsg` accept writes

### Networking
- PCI device scanner
- **RTL8139** driver (QEMU emulated NIC, 10/100 Mbps)
- **RTL8111/RTL8168/RTL8169** driver (Realtek Gigabit — real hardware descriptor-ring driver)
- **RTL8125** 2.5-gigabit driver and **Intel E1000/E1000E** driver
- **Wi-Fi** drivers for Intel (7260 to AX211) and MediaTek MT7921/MT7922, WPA2 and open networks; see [Wi-Fi](#wi-fi)
- ARP, IPv4 (static + DHCP at boot), IPv6 (router advertisements), ICMP, UDP, TCP (client), HTTP; many connections at once
- DNS: A, AAAA, MX, NS, TXT, SOA, CNAME, PTR and more; several servers, retries, TCP for long answers, a cache, `/etc/hosts` and `/etc/resolv.conf`
- DNS is encrypted (over TLS, or HTTPS where that is blocked)
- HTTPS with TLS 1.3 and 1.2 (1.1 and 1.0 on request), certificate and revocation checks, and an authority list that updates itself
- Clock set from authenticated time servers (NTS) before the first HTTPS request, then every 6 hours
- SOCKS5 client transport (RFC 1928/1929): tunnel TCP through an external proxy (e.g. Tor), with no-auth or username/password and IPv4/domain targets

---

## Architecture

### 32-bit Boot Flow

```
BIOS
 └─► Bootloader (0x7C00)
      ├── Loads kernel sectors from disk via int 0x13
      ├── Verifies kernel signature (0x8664)
      ├── Sets up flat GDT (code + data segments)
      └─► Protected Mode jump → unpacker at 0x600000 → kernel at 0x100000
           └─► entry.asm → kernel_main() [C++]
                └─► VGA · Interrupts · FileSystem · Network · Terminal
```

### 64-bit Boot Flow

```
BIOS
 └─► Bootloader64 (0x7C00)
      ├── Loads kernel sectors from disk via int 0x13
      ├── Fast A20 enable (port 0x92)
      ├── Protected Mode (temporary)
      ├── Builds identity-map page tables (2MB page, 1:1)
      │    PML4 @ 0x90000 · PDPT @ 0x91000 · PD @ 0x92000
      ├── Enables PAE → sets EFER.LME → enables paging
      ├── Loads 64-bit GDT
      └─► Long Mode jump → unpacker at 0x600010 → kernel at 0x100000
           └─► entry64.asm → kernel_main() [C++]
                └─► VGA · Interrupts · FileSystem · Network · Terminal
```

---

## Project Structure

```
MrHakOS/
├── Makefile                        # Full build system (32/64-bit, QEMU, smoke tests, GRUB ISO)
├── README.md                       # This file
├── .gitignore                      # Ignores bin/*
├── image/
│   └── meme.png                    # Motivational image
├── scripts/
│   ├── bin/
│   │   └── tcp-received.log        # Output from TCP smoke test listener
│   ├── build_iso_usb.sh            # Build GRUB ISO and write to USB drive
│   ├── qemu_sendkeys.py            # Automate keyboard input into QEMU via HMP
│   ├── tcp_smoke_server.py         # Host-side TCP listener for smoke tests
│   ├── udp_server.py               # Host-side UDP listener for manual testing
│   ├── wait_log.py                 # Lets smoke tests follow the serial log
│   └── gen_ca_roots.py             # Regenerate the built-in authority list
└── src/
    ├── boot/
    │   ├── uefi_loader.cpp          # UEFI loader (BOOTX64.EFI)
    │   ├── unpack.asm, unlzma.cpp   # Unpack the kernel at the start
    │   ├── bootloader.asm           # 32-bit BIOS bootloader
    │   └── bootloader64.asm         # 64-bit BIOS bootloader (includes paging setup)
    ├── kernel/
    │   ├── kernel.cpp               # Kernel main() — initializes all subsystems
    │   ├── entry.asm                # 32-bit assembly entry point (signature + stack + call)
    │   ├── entry64.asm              # 64-bit assembly entry point
    │   ├── linker.ld                # 32-bit ELF linker script (load at 0x100000)
    │   └── linker64.ld              # 64-bit ELF linker script (load at 0x100000)
    └── libc/
        ├── include/
        │   ├── vga.hpp              # VGA driver class declaration
        │   ├── terminal.hpp         # Terminal class + command declarations
        │   ├── filesystem.hpp       # FileSystem + Node structures + constants
        │   ├── interrupts.hpp       # IDT structures + global interrupt API
        │   ├── idt.hpp              # Raw IDT entry struct definitions (legacy)
        │   ├── serial.hpp           # Serial class (COM1 debug output)
        │   ├── io.hpp               # Inline inb/outb/inw/outw/inl/outl/io_wait
        │   ├── network.hpp          # Full networking stack class declaration
        │   ├── pci.hpp              # PCI scanner and config-space class
        │   └── string.hpp           # Freestanding strlen/strcmp/memset/memcpy
        ├── vga.cpp                  # VGA implementation
        ├── shell.cpp                # Shell language: pipes, variables, loops, builtins
        ├── top.cpp                  # task manager, and the samples behind its graphs
        ├── cpu.cpp                  # processor name, speed and speed control
        ├── coreutils.cpp            # ls, cat, grep, sed, sort, find, free, ...
        ├── nettools.cpp             # net, dns, ping, traceroute, curl, nc
        ├── editor.cpp               # nano and less
        ├── browser.cpp              # The browser: window, loading, forms, cookies
        ├── html.cpp, css.cpp, layout.cpp, paint.cpp  # Its engine
        ├── image.cpp, webp.cpp, svg.cpp  # Pictures
        ├── js_*.cpp                 # JavaScript: parser, compiler, interpreter, library
        ├── dom.cpp, dom/*.js        # What scripts see of a page
        ├── h264.cpp, aac.cpp, player.cpp  # Video, sound, and films as a whole
        ├── sound.cpp, play.cpp      # Intel HD Audio; the commands volume and play
        ├── fault.cpp                # Ends a command that made a mistake, instead of the system
        ├── privacy.cpp              # Trackers, tracking marks, which site is which
        ├── onion.cpp                # .onion sites
        ├── iwlwifi.cpp              # Intel Wi-Fi driver
        ├── mt7922.cpp               # MediaTek Wi-Fi driver
        ├── wifi_sta.cpp, wifi_link.cpp  # Joining networks, Wi-Fi encryption
        ├── terminal.cpp             # Screen, keys, line editor, Tor and Wi-Fi commands
        ├── procfs.cpp               # /proc, /dev and the default /etc files
        ├── heap.cpp, heap_setup.cpp # Kernel heap
        ├── dns.cpp, ntp.cpp, clock.cpp  # Name lookup, network time, system clock
        ├── web.cpp                  # HTTP and HTTPS client behind curl and wget
        ├── tls.cpp, aead.cpp, crypto.cpp, pubkey.cpp  # TLS and its cryptography
        ├── x509.cpp, revocation.cpp, roots.cpp  # Certificates, OCSP/CRL, authority list
        ├── tor.cpp, tor_verify.cpp  # Tor client and relay list signatures
        ├── filesystem.cpp           # In-memory filesystem implementation
        ├── interrupts.cpp           # IDT setup, PIC init, ISR registration, keyboard polling
        ├── idt.cpp                  # IDT load helper (legacy, minimal)
        ├── serial.cpp               # Serial COM1 implementation
        ├── pci.cpp                  # PCI bus enumeration and config-space access
        ├── network.cpp              # Complete networking stack implementation
        ├── string.cpp               # String library implementation
        ├── isr.asm                  # 32-bit ISR stubs (timer IRQ0, keyboard IRQ1)
        └── isr64.asm                # 64-bit ISR stubs (timer IRQ0, keyboard IRQ1)
```

---

## Source Files — Detailed Reference

### Boot

#### `src/boot/bootloader.asm` — 32-bit Bootloader
Located at physical address `0x7C00` (MBR), loaded by the BIOS on startup.

**Responsibilities:**
- Prints boot diagnostics via BIOS `int 0x10`
- Reads kernel sectors from disk using BIOS `int 0x13` (CHS mode, reads up to 96 sectors)
- Loads the packed kernel; `unpack.asm` and `unlzma.cpp` then unpack it to `0x100000` (1 MiB)
- Checks that the loaded kernel starts with the signature word `0x8664`
- Configures a minimal GDT with a flat 4GB code segment and flat 4GB data segment
- Disables interrupts, sets control register `CR0.PE`, and far-jumps into 32-bit Protected Mode
- Transfers control to the unpacker at physical address `0x600000`, which starts the kernel

#### `src/boot/bootloader64.asm` — 64-bit Bootloader
Same physical entry point (`0x7C00`), but the task is significantly more complex because x86-64 long mode requires paging to be active before the CPU can switch.

**Responsibilities:**
- Reads the same kernel sectors (loads to `0x600000`) with reduced diagnostic printing (space is tight in 512 bytes)
- Enables the A20 address line by writing bit 1 of port `0x92` (fast A20 method)
- Enters 32-bit Protected Mode temporarily
- Allocates minimal page tables in conventional memory:
  - PML4 table at `0x90000`
  - PDPT (Page Directory Pointer Table) at `0x91000`
  - PD (Page Directory) at `0x92000`
  - One 2MB huge page entry identity-maps the first 2MB of physical memory
- Sets `CR4.PAE` (Physical Address Extension), writes `EFER.LME` (Long Mode Enable) via `MSR 0xC0000080`, and enables paging with `CR0.PG`
- Loads a 64-bit GDT and far-jumps into 64-bit Long Mode
- Transfers control to the unpacker at `0x600010` (after the signature), which starts the kernel

---

### Kernel Entry

#### `src/kernel/entry.asm` — 32-bit Entry
The first code the CPU runs after leaving the bootloader in 32-bit mode.

- Contains a `.signature` section at offset 0 holding the word `0x8664` (checked by the bootloader)
- Contains a valid **Multiboot2 header** so GRUB can load the kernel as an alternative to the custom bootloader
- Clears interrupt flag (`cli`), sets the stack pointer to `0x90000`, and calls `kernel_main()`
- Infinite halt loop if `kernel_main` ever returns

#### `src/kernel/entry64.asm` — 64-bit Entry
Same role as `entry.asm` but for 64-bit mode.

- Writes a test byte to VGA memory (`0xB8000`) as an early alive-signal
- Sets RSP to the top of the 64 KiB stack in `.bss`
- Calls `kernel_main()`
- Infinite halt loop on return

---

### Kernel Main

#### `src/kernel/kernel.cpp`
The single C++ translation unit that owns `kernel_main()`. This function runs after the assembly entry stub and orchestrates the entire OS startup sequence:

```
1. Serial port and memory protection (W^X)
2. Kernel heap, sized from the detected RAM
3. Screen, interrupts, keyboard and timer
4. Filesystem with /proc, /dev and /etc
5. Network card, then DHCP
6. Shell prompt (never returns)
```

---

### Linker Scripts

#### `src/kernel/linker.ld` — 32-bit
Links the kernel ELF binary with load address `0x100000`. Defines four program headers: `signature` (read-only, must be the first 8 bytes so the bootloader's signature check works), `text` (executable code), `rodata` (constants), and `data` (writable data + BSS). Sections are 16-byte aligned.

#### `src/kernel/linker64.ld` — 64-bit
Same load address (`0x100000`) but produces a 64-bit ELF. The `.signature` section is placed first for the same signature-check reason. Linker symbols (`__text_start`, `__rodata_start`, `__data_start`, `__bss_start`, and matching `_end` symbols) are exported so the 64-bit memory-protection code can map kernel pages with Linux/Windows-style W^X permissions.

---

### Screen driver

`vga.cpp` keeps the text in memory and draws only the letters that changed, into the framebuffer from the boot loader or into VGA text memory at `0xB8000`. The letters come from `font.inc`, which `scripts/gen_font.py` makes from DejaVu Sans Mono. `splash.cpp` draws the boot animation: a ring, the name, and one dot for each finished part of the start.

---

### Desktop

`desktop.cpp` runs in the boot task: login screen, bar, window, tabs and menu. It paints only what changed. Each tab is a `Console` (`console.hpp`) with its own text grid, key queue and foreground task, and every task belongs to one. The letters of the desktop are in `font_ui.inc` (`scripts/gen_font.py --ui`).

---

### Terminal

`terminal.cpp` draws the screen (a small ANSI terminal), reads keys and edits the command line. `shell.cpp` runs what you typed: a builtin, a script, or a command from the tables in `coreutils.cpp`, `nettools.cpp`, `system.cpp`, `users.cpp` and `torcmd.cpp`. To add a command, write a `static int cmdName(int argc, char** argv)` and add one line to a table; `help` and Tab completion pick it up.

The system runs one program at a time. The stages of a pipeline run one after the other, each passing its full output to the next.

---

### Filesystem

#### `src/libc/include/filesystem.hpp` + `src/libc/filesystem.cpp`

A tree of nodes in the kernel heap. Nothing is written to disk, and everything is lost at power-off. File size and the number of files are limited only by RAM. Files under `/proc` and some under `/dev` are made by a function when read (`procfs.cpp`).

---

### Interrupts & IDT

#### `src/libc/include/interrupts.hpp` + `src/libc/interrupts.cpp`

This component owns the **Interrupt Descriptor Table** (IDT), **PIC** remapping, **PIT** timer, and the **PS/2 keyboard** driver.

**IDT layout:**
- 256 entries
- 32-bit mode: 8 bytes per entry (segment selector + offset + type flags)
- 64-bit mode: 16 bytes per entry (adds the upper 32 bits of the 64-bit handler address)

**PIC remapping:**
The BIOS leaves the 8259 PIC with IRQ0–IRQ7 mapped to interrupt vectors 8–15, which collides with CPU exception vectors. `init()` remaps:
- Master PIC → vectors 0x20–0x27
- Slave PIC → vectors 0x28–0x2F

**PIT (Programmable Interval Timer):**
Configured in mode 3 (square wave) with a divisor of 1193 (= 1193182 Hz / 1000), giving a 1 ms tick rate. IRQ0 increments `timerTicks` and `timerMillis` on each tick.

**Keyboard (IRQ1):**
The ISR reads the scan code from port `0x60` and pushes it into a 64-byte circular queue. Extended codes (`0xE0` prefix) and shift keys (`0x2A`/`0x36` press, `0xAA`/`0xB6` release) are tracked so shifted characters translate correctly.

**USB legacy fallback (polling):**
`pollKeyboard()` reads port `0x60` directly when the i8042 status register (port `0x64`) signals data ready. This catches keystrokes from USB keyboards that firmware exposes through "USB Legacy Support" without firing IRQ1.

**Global API (used by `terminal.cpp`):**

```cpp
char     getLastKey();                  // Dequeue next character (blocking-style)
bool     pollKeyboard();                // Poll i8042 for USB/legacy input
uint32_t keyboardIrqScancodes();        // Total scancodes received via IRQ1
uint32_t keyboardPolledScancodes();     // Total scancodes received via polling
uint32_t timerTicks();                  // Raw PIT tick counter
uint32_t timerMillis();                 // Milliseconds since boot
void     pitSleepMs(uint32_t ms);       // Busy-wait for N milliseconds
```

#### `src/libc/include/idt.hpp` + `src/libc/idt.cpp`
Legacy helpers that define the raw IDT entry structure and the `lidt` instruction wrapper. Most of the real work now lives in `interrupts.cpp`.

---

### Serial Logging

#### `src/libc/include/serial.hpp` + `src/libc/serial.cpp`
Sends debug text over the **COM1** UART (`0x3F8`) so you can read boot and runtime logs without them appearing on the VGA screen. Useful when QEMU is run with `-serial stdio` or `-serial file:log.txt`.

**Configuration:** 38400 baud (divisor 3), 8-N-1 (8 data bits, no parity, 1 stop bit), FIFO enabled.

**API:**

```cpp
static void init();            // Configure UART registers
static void putChar(char c);   // Transmit one byte (waits for FIFO room)
static void print(const char* s);
static void printHex8(uint8_t v);
static void printHex16(uint16_t v);
static void printHex32(uint32_t v);
```

Newlines are automatically converted to CR+LF (`\r\n`) to satisfy terminal emulators.

---

### I/O Port Helpers

#### `src/libc/include/io.hpp`
A header-only set of inline functions wrapping x86 `in`/`out` instructions. Used throughout the kernel wherever hardware register access is needed (PIC, PIT, keyboard, VGA, serial, PCI, NIC).

```cpp
void     outb(uint16_t port, uint8_t  value);
void     outw(uint16_t port, uint16_t value);
void     outl(uint16_t port, uint32_t value);
uint8_t  inb (uint16_t port);
uint16_t inw (uint16_t port);
uint32_t inl (uint16_t port);
void     io_wait();    // write to port 0x80 — introduces a ~1µs delay after fast port writes
```

---

### PCI Bus

#### `src/libc/include/pci.hpp` + `src/libc/pci.cpp`
PCI configuration space access via the standard mechanism: write the address to port `0xCF8`, read/write data via port `0xCFC`.

**Device enumeration:**
`scan()` iterates all 256 buses × 32 devices × 8 functions and collects `PciDevice` records for every slot that returns a valid vendor ID (not `0xFFFF`).

**Lookup methods:**

```cpp
PciDevice* findDevice(uint16_t vendorId, uint16_t deviceId);
PciDevice* findClass(uint8_t classCode, uint8_t subclass);
```

**Config-space I/O:**

```cpp
uint8_t  readConfig8 (uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
uint16_t readConfig16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
uint32_t readConfig32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
void     writeConfig16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint16_t val);
void     writeConfig32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t val);
```

Each `PciDevice` record stores: vendor ID, device ID, class code, subclass, revision, IRQ line, and all 6 BARs (Base Address Registers — used to find the NIC's I/O or MMIO base).

---

### Networking Stack

#### `src/libc/include/network.hpp` + `src/libc/network.cpp`
The most complex component — a complete userspace-style networking stack implemented inside the kernel.

#### Supported NICs

| Driver | Hardware | Mode |
|---|---|---|
| RTL8139 | QEMU emulated (`10ec:8139`) | Polled TX/RX |
| RTL8169/RTL8168/RTL8111 | Real Realtek Gigabit cards | Descriptor-ring, polled |

The 64-bit RTL8169 driver uses 16 RX descriptors (2 KB buffers each) and 4 TX descriptors, accessing registers via the PCI I/O BAR.

#### Protocol Stack

```
Application layer:   HTTP GET / · DNS A-record · TCP client text · UDP text
Transport layer:     TCP (SYN/SYN-ACK/ACK/PSH-ACK/FIN) · UDP
Network layer:       IPv4 (static + DHCP) · ICMP (echo request/reply + time exceeded)
Link layer:          ARP (request + reply, single-entry cache) · Ethernet II frames
Hardware:            RTL8139 (QEMU) · RTL8111/8168/8169 (real hardware)
```

#### Key Network Methods

| Method | Protocol | Description |
|---|---|---|
| `init()` | — | Scan PCI, detect NIC, read MAC, set default IP/GW/DNS |
| `sendEthernet(dst, type, payload, len)` | Ethernet | Build and transmit a raw Ethernet frame |
| `receiveEthernet()` | Ethernet | Poll RX queue; dispatch ARP/IPv4 frames |
| `sendArp(targetIp)` | ARP | Broadcast ARP request; return resolved MAC |
| `sendIcmpEcho(dstIp, seq)` | ICMP | Transmit echo-request and wait for reply |
| `ping(host)` | ICMP | 4-probe ping with RTT and statistics |
| `traceroute(host)` | ICMP | TTL 1–30, 3 probes each, report intermediate hops |
| `sendUdp(dstIp, dstPort, data, len)` | UDP | Transmit one UDP datagram |
| `dnsLookup(hostname)` | DNS | UDP query to DNS server; parse A-record answer |
| `sendTcp(host, port, data)` | TCP | Full client session: SYN→SYN-ACK→ACK→PSH-ACK→FIN |
| `httpGet(host)` | HTTP | `GET / HTTP/1.0` over TCP; return first 512 bytes |
| `dhcpDiscover()` | DHCP | Full DISCOVER→OFFER→REQUEST→ACK state machine |
| `getNetinfo()` | — | Return struct with MAC, IP, GW, link state, counters |

#### Default QEMU Network Configuration

| Parameter | Value |
|---|---|
| MrHakOS IP | `10.0.2.15` |
| Gateway | `10.0.2.2` |
| DNS server | `10.0.2.3` |
| Broadcast | `10.0.2.255` |
| NIC (QEMU) | RTL8139, MAC `52:54:00:12:34:56` |

Running `sudo net up` inside the OS can auto-configure these same values from QEMU's built-in DHCP server.

---

### String Library

#### `src/libc/include/string.hpp` + `src/libc/string.cpp`
A minimal freestanding implementation of the C string functions the kernel needs. Written without any reliance on the hosted C library.

```cpp
size_t strlen (const char* s);
int    strcmp (const char* a, const char* b);
void*  memset (void* dst, int c, size_t n);
void*  memcpy (void* dst, const void* src, size_t n);
```

---

### ISR Stubs (Assembly)

#### `src/libc/isr.asm` — 32-bit ISR stubs
Defines the interrupt service routine entry points that the CPU jumps to when IRQ0 (timer) or IRQ1 (keyboard) fires.

Each stub:
1. Saves all general-purpose registers (`pusha`)
2. Saves segment registers and sets up kernel data segment
3. Calls the C++ handler (`timer_handler` or `keyboard_handler`)
4. Sends EOI (End Of Interrupt, `0x20`) to the PIC
5. Restores registers and returns with `iret`

#### `src/libc/isr64.asm` — 64-bit ISR stubs
Same purpose, but for 64-bit mode. Pushes all 15 general-purpose registers manually (no `pusha` in 64-bit mode), maintains 16-byte stack alignment per the x86-64 ABI (the CPU pushes 5×8 = 40 bytes; the stub pushes 15×8 = 120 bytes; total 160 bytes is 16-byte aligned), and uses `iretq` (64-bit return from interrupt).

---

## Build System

The `Makefile` is the single source of truth for compilation, linking, and testing. It auto-detects whether the `i686-elf-*` cross-compiler or the `i686-linux-gnu-*` system package is installed and selects accordingly.

### Make Targets

| Target | Description |
|---|---|
| `make all32` | Compile and link the 32-bit kernel; produce bootable `bin/mrhakos.img` and `bin/mrhakos-bootable.bin` |
| `make all64` | Compile and link the 64-bit kernel; produce bootable `bin/mrhakos64.img` |
| `make run32` | Build (if needed) + run 32-bit in QEMU, no network |
| `make run64` | Build (if needed) + run 64-bit in QEMU, no network |
| `make run32-net` | 32-bit QEMU with RTL8139 NIC + user networking (NAT) |
| `make run64-net` | 64-bit QEMU with RTL8139 NIC + user networking (NAT) — **recommended for networking** |
| `make smoke` | Headless boot of both images; type test commands; save screenshots to `bin/smoke32.ppm` and `bin/smoke64.ppm` |
| `make smoke32` / `make smoke64` | Headless single-arch smoke test |
| `make smoke32-net` / `make smoke64-net` | Headless smoke test with RTL8139 NIC; captures serial log + TCP payload |
| `make usb-image` | Build `bin/mrhakos-usb.img`, a USB stick image that starts in legacy BIOS and in UEFI mode |
| `make wifi-firmware` | Copy the Intel and MediaTek Wi-Fi firmware from this Linux system into `firmware/` (files already there stay) |
| `make iso` | Build and verify the real-hardware GRUB ISO, write `bin/boot-report.txt`, and write `bin/mrhakos-grub.iso.sha256` |
| `make grubiso` | Build a GRUB2-bootable ISO image at `bin/mrhakos-grub.iso` |
| `make grub-assets` | Generate `bin/kernel.elf` + `bin/41_mrhakos` GRUB script |
| `make clean` | Remove all build artifacts from `bin/` |
| `make doctor` | Check for required tools and print their versions |
| `make install-deps-help` | Print the exact `apt-get` install command for Kali/Debian/Ubuntu |

### Compiler Flags

```makefile
# 32-bit C++
i686-elf-g++ -ffreestanding -Os -nostdlib -fno-exceptions -fno-rtti -fcheck-new -Wall -Wextra

# 64-bit C++
clang++ -target x86_64-elf -ffreestanding -Os -nostdlib -fno-exceptions -fno-rtti \
        -mno-red-zone -mgeneral-regs-only -D__x86_64__

# Assembly
nasm -f elf32   (32-bit)
nasm -f elf64   (64-bit)
```

**`-mno-red-zone`** is critical for 64-bit: without it the ABI reserves 128 bytes below RSP ("red zone"), which an interrupt could silently clobber between instructions.  
**`-mgeneral-regs-only`** prevents the compiler from emitting SSE/AVX instructions, which require saving XMM registers across interrupts — an extra burden not worth taking on in a kernel without a user mode yet.

---

## Memory Layout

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
0x00100000 – 0x004EFFFF  Kernel: code, constants, data, .bss with the kernel stack (32-bit: up to 0x3FFFFF)
0x00600000 – 0x006FFFFF  Packed kernel at the start (1 MiB at most)
0x01000000 – ...         Kernel heap (all memory; needs at least 24 MB of RAM)
```


---

## Prerequisites & Installation

### Required Tools

| Tool | Purpose | Notes |
|---|---|---|
| **NASM** | Assembles `.asm` source files | Any modern version |
| **i686-elf-g++** or **i686-linux-gnu-g++** | Compiles 32-bit freestanding C++ | Makefile prefers `i686-elf-*`; falls back to `i686-linux-gnu-*`, then to `clang`/`lld` |
| **clang++ / lld / llvm-objcopy** | Compiles and links 64-bit kernel | LLVM ≥ 12 recommended |
| **QEMU (qemu-system-x86_64)** | Emulates the OS | Required for `run*` and `smoke*` targets |
| **Python 3** | Drives smoke test keyboard input and host-side TCP/UDP listeners | Only needed for smoke tests |
| **grub-pc-bin / grub-common / xorriso** | Builds bootable ISO | Only needed for `grubiso` target |

### Kali / Debian / Ubuntu

```bash
sudo apt-get update
sudo apt-get install -y \
    nasm qemu-system-x86 \
    clang lld llvm \
    gcc-i686-linux-gnu g++-i686-linux-gnu binutils-i686-linux-gnu \
    grub-pc-bin grub-common xorriso python3
```

Run `make doctor` to verify all tools are found before building.

### macOS

```bash
brew install nasm qemu llvm
# For the 32-bit cross-compiler, build i686-elf-gcc from source
# or use a Homebrew tap such as nativeos/i686-elf-toolchain
```

### Windows

1. Install [NASM](https://www.nasm.us/)
2. Install [MSYS2](https://www.msys2.org/) and use its package manager for `clang`, `llvm`, `nasm`, and MinGW
3. Install [QEMU for Windows](https://www.qemu.org/)
4. Add all tool directories to your `PATH`

---

## Quick Start

```bash
# 32-bit — build and run
make clean && make all32 && make run32

# Important output files:
#   bin/kernel.bin            = raw kernel only, NOT directly bootable
#   bin/mrhakos.img           = bootable raw floppy/disk image
#   bin/mrhakos-bootable.bin  = same bootable raw image, .bin extension

# 64-bit — build and run
make clean && make all64 && make run64

# 64-bit with networking (recommended for network commands)
make run64-net

# 32-bit with networking
make run32-net
```

When QEMU opens you will see the boot animation. With a graphical start the login screen follows (press Enter); then the prompt:

```
MrHakOS 10.2  64-bit, 128M memory
user@mrhakos:~$
```

`make run32-net` and `make run64-net` include a network card. At boot the system only asks the local network for an address. To skip that too, add `mrhakos.nonet` to the GRUB `multiboot2` line. `mrhakos.nousb` leaves the USB controllers alone.

---

## Terminal Commands Reference

`help` lists every command, `help NAME` explains one.

| Area | Commands |
|---|---|
| Network | `net [up\|set\|routes\|neighbors\|connections]` `ping` `traceroute` `curl` `nc` |
| Names | `dns NAME [TYPE] [@SERVER] [-v]` `dns [status\|flush\|encrypt on\|off]` |
| Wi-Fi | `wifi [scan\|connect NAME\|disconnect]` |
| Tor | `tor [on\|off\|new\|ip\|status\|rotate]` |
| System | `sys [memory\|processor\|devices\|identity\|security\|certificates\|log\|name]` `date [set\|zone\|sync\|source]` `top [list]` `time` `sleep` `clear` `reboot` `shutdown` |
| Users | `user [list\|add\|remove\|password\|switch]` `sudo` `chown` |
| Files | `ls` `cd` `pwd` `cat` `mkdir` `rmdir` `rm` `cp` `mv` `touch` `chmod` `stat` `find` `du` `nano` `less` |
| Text | `echo` `printf` `head` `tail` `wc` `grep` `sed` `sort` `uniq` `cut` `tr` `tee` `xargs` `seq` `hash` `base64` `hexdump` |

```bash
ls -la /etc | sort | head -5
for i in 1 2 3; do echo "line $i" >> /tmp/list; done
grep -n 2 /tmp/list && echo found || echo missing
sys log | grep -i net | tail
curl -sI https://example.com | head -1
dns gmail.com mx
```

**Desktop keys**

| Key | Does |
|---|---|
| Windows key | menu: new terminal, task manager, full screen, lock, restart, switch off |
| Ctrl+T, Ctrl+D | open a tab, close it |
| Ctrl+Tab, Alt+1 to Alt+8 | go to another tab |
| F11 | full screen |
| Ctrl+Shift+Esc | task manager (or click the CPU and MEM gauges in the bar) |
| Ctrl+Alt+L | lock (asks for a password once `user password` has set one) |
| Shift+Page Up, Page Down, wheel | look back |

**Keys:** Tab completes, the right arrow takes the grey suggestion, Up/Down walk the history, Ctrl+R searches it, Ctrl and `+` or `-` changes the size of the letters, PgUp/PgDn scroll, Ctrl+C stops a command, Ctrl+L clears.

**The shell supports** quotes, `$VAR`, `${VAR:-default}`, `$?`, `$(...)`, `*` and `?`, `|`, `>`, `>>`, `<`, `2>`, `2>&1`, `&&`, `||`, `;`, `&`, `if`, `case`, `for`, `while`, functions, `( )`, `{ }`, aliases and script files. Ctrl+Z stops a command; `jobs`, `fg`, `bg`, `kill` and `wait` control it.

**Not supported:** here-documents.

**Users.** You start as `user`; `sudo COMMAND` runs one command as root. File permissions and root-only commands are enforced by the commands themselves. All code still runs in kernel mode, so this protects against mistakes, not against a bug in the system.

---

## Networking Guide

### QEMU User Networking (NAT)

Use `make run32-net` or `make run64-net`. QEMU provides a private NAT network:

```
MrHakOS  10.0.2.15  ──►  QEMU NAT (10.0.2.2)  ──►  Host Internet
                         DNS: 10.0.2.3
```

Whether `ping` reaches public addresses depends on the host: QEMU can forward it only if Linux allows your group to send pings (`net.ipv4.ping_group_range`). If pings are lost, test with `curl http://example.com`.

### Step-by-step networking walkthrough

```bash
net                           # card and address (DHCP already ran at boot)
sudo net up                   # ask for an address again
ping -c 3 10.0.2.2            # without -c it runs until Ctrl+C
traceroute example.com
dns example.com
curl -v https://example.com
```

### DNS

Names are looked up in `/etc/hosts`, then in a cache, then at the servers in `/etc/resolv.conf`, which DHCP fills in and you can edit. Each question uses a random id and port, answers that do not match it are ignored, a silent server is retried and then the next one is asked, and an answer too long for UDP is fetched over TCP.

```bash
dns example.com aaaa          # also: mx ns txt soa cname ptr
dns example.com @1.1.1.1 -v   # ask one server, with details
dns 1.1.1.1                   # reverse lookup
dns                           # servers in use, and the cache
```

Public names go encrypted to 1.1.1.1, 9.9.9.9 or 8.8.8.8, whose certificates are checked. Local names (without a dot, `.local`, `.lan` and similar) go unencrypted to the server from DHCP. `sudo dns encrypt off` sends everything there. In Tor mode questions go over HTTPS inside the Tor circuit.

### Clock

Nothing is asked at boot. The clock is set before the first command that needs it, such as an HTTPS request, and every 6 hours after that. The servers prove who they are (NTS), and two must agree. Times are shown in the zone set with `sudo date zone +1`. If the PC clock runs in local time, the first correction from the network finds the zone by itself. `date source` shows the state, `sudo date sync` runs it now, and `sudo date set` sets the time by hand. In Tor mode the time comes from HTTPS replies through the circuit instead.

### Wi-Fi

```bash
make wifi-firmware            # once, on Linux: the card needs its maker's own firmware
make all64                    # or make usb-image
```

```bash
wifi scan
sudo wifi connect "My network"    # asks for the passphrase, then gets an address
wifi                              # state
sudo wifi disconnect              # back to the cable
```

| Card | State |
|---|---|
| MediaTek MT7921, MT7922 | Complete driver, 64-bit system only. Tested against a model of the chip, **never on a real card** |
| Atheros ath9k, Ralink, Realtek rtl81xx | Use the same tested join and encryption code; the chip parts are **untested** |
| Intel 3160, 3165, 3168, 7260, 7265, 8260, 8265, 9260, 9560, AX200, AX201, AX210, AX211 | Complete driver. Tested with Intel's real firmware files against a model of ten of these chips, **never on a real card** |
| Broadcom, Intel before 2013, Intel Wi-Fi 7 | Recognised, but scanning and joining are not written |

It joins open and WPA2 (AES) networks at up to 54 Mbit/s. WPA3-only, company logins (802.1X), WEP and TKIP networks are refused with the reason. If the access point drops the connection, run `wifi connect` again; traffic does not move to the cable by itself.

To try an MT7921/MT7922 card of this computer in QEMU: `sudo scripts/try_wifi.sh`. Linux gets the card back afterwards.

Use the 64-bit system for these cards: the 32-bit one cannot reach a card that the firmware placed above 4 GB. While scanning, the Intel driver only listens, so it does not announce itself.

There is no driver that fits every Wi-Fi chip: each maker's chip needs its own. For any other computer, use a phone:

### Browser

```bash
browser                           # or click the menu; opens in the tab, through Tor
browser example.com
browser -d example.com            # without Tor
browser text example.com          # print a page in the terminal
```

Keys: Ctrl+L address, Ctrl+F find, Ctrl+R reload, Ctrl+D bookmark, Ctrl+N new identity, Ctrl+Q close, Tab to the next link or field, Ctrl and `+`/`-` size, middle click opens a new tab.

What it does for your privacy:

- **Tor by default**, one circuit per site. If Tor cannot connect, nothing is loaded. The purple button shows the way and gives a new circuit
- **Scripts** run in an interpreter of our own that makes no machine code. All see the same computer: Windows, English, UTC, two processors, a clock that counts in steps, and drawings that come back empty. The purple button also switches scripts off; Esc ends those that hang
- **Sound** only after you clicked or typed something in the page
- Public pages may not reach your own network, and what scripts store is gone on closing
- **HTTPS first**: an unencrypted page opens only if you agree
- **Trackers** from a built-in list are never contacted, and marks such as `utm_source` are cut from addresses
- **Cookies** only for the site you are on. Cookies and history live in memory and are overwritten on closing; bookmarks and downloads are files in memory
- Sites get no referrer, and the same description as Tor Browser on Windows
- **New identity** forgets everything and changes all circuits

Video is H.264 with AAC sound, in MP4, also when a page delivers it in pieces.

What it cannot do:

- YouTube finds and plays films, but stops them after about 40 seconds, because it wants proof of a browser it knows. Other sites with such checks may refuse as well
- VP9, AV1, HEVC, Opus and copy-protected video; WebGL, WebSocket, workers; pages inside pages are shown as links
- Chinese, Japanese, Korean and Arabic letters, and fonts that pages bring with them
- Onion sites that need a key

Its TLS looks different from Tor Browser's, so an attentive site can tell that you use MrHakOS. Nobody has audited it: if your safety depends on it, use Tor Browser.

### Phone or USB adapter

Connect an Android phone by cable and switch on **USB tethering**. The system uses it by itself while there is no cable and no Wi-Fi; `net` shows it. The phone may use Wi-Fi or mobile data. USB Ethernet adapters that speak a standard protocol (CDC-ECM or CDC-NCM) work too. iPhones do not: they need Apple's own pairing.

Tested in QEMU with RNDIS and CDC-ECM; NCM only against made-up frames, and none of it on a real phone yet. It needs an xHCI (USB 3) controller.

### Testing UDP

On the host, before starting QEMU:

```bash
python3 scripts/udp_server.py
# or manually:
python3 -c "
import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
s.bind(('0.0.0.0',9001)); print('UDP 9001 ready'); print(s.recvfrom(2048))"
```

Inside MrHakOS:

```bash
echo hello-from-mrhakos | nc -u 10.0.2.2 9001
```

### Testing TCP

On the host, before starting QEMU:

```bash
python3 scripts/tcp_smoke_server.py
# or manually:
python3 -c "
import socket; s=socket.socket(socket.AF_INET,socket.SOCK_STREAM)
s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind(('0.0.0.0',8080))
s.listen(1); print('TCP 8080 ready'); c,a=s.accept(); print(a,c.recv(2048)); c.close()"
```

Inside MrHakOS:

```bash
echo hello-tcp-from-mrhakos | nc 10.0.2.2 8080
```

### SOCKS5 proxy

`curl -x socks5://USER:PASSWORD@HOST:PORT URL` goes through an external proxy (RFC 1928 and 1929). The name is looked up by the proxy, and nothing is sent directly if it fails.

### Native Tor

MrHakOS has its own Tor client; no Tor daemon is needed on the host.

```text
tor on                              # build a 3-hop circuit and enable Tor mode
tor ip                              # show the exit relay's public IP
curl http://example.com/            # goes through Tor
curl https://check.torproject.org/api/ip   # {"IsTor":true,...}
tor new                             # switch to a new exit = new public IP, as often as you like
tor rotate each                     # new IP for every request (or: tor rotate 5 = every 5 minutes, off = manual)
tor status                          # directory, circuit and relays in use
tor off                             # back to a direct connection
```

- **Signed relay list**: the consensus is used only if at least 5 of the 9 directory authorities built into Tor signed it (RSA signatures and key certificates are both checked) and it is current.
- **Relay choice**: guard, middle and exit are picked at random with Tor's bandwidth and position weights, never two from the same /16 or the same declared family. The guard stays the same for the session; each new circuit uses an exit not used recently.
- **Private path**: only the guard is looked up in the clear. The middle's key is requested from the guard and the exit's from the middle, inside the circuit, so your ISP sees only the guard.
- **Rotation**: like Tor, a circuit is retired 10 minutes after first use unless `tor rotate` says otherwise.
- **Fail-closed**: while Tor mode is on, `ping`, `traceroute`, `nc -u`, `wifi connect`, `net up` and `curl -x` are refused, and DNS goes through Tor. If no circuit can be built, `curl` fails instead of going direct. A lost circuit is rebuilt on the next request.
- **Diagnostics**: `tor consensus`, `tor descriptor`, `tor tls`, `tor link`, `tor circuit`, `tor stream`.

**Limits.** No software gives perfect anonymity, and this is a hobby client that nobody has audited. For anything that matters, use Tor Browser or Tails.

- Plain `http://` pages can be read and changed by the exit relay. Use `https://`.
- `.onion` addresses (version 3) work in `browser` and with `tor onion ADDRESS`; those that need a client key do not.
- The guard is forgotten at reboot, because nothing is stored on disk. Real Tor keeps it for months.
- No bridges or pluggable transports, traffic padding, congestion control or Conflux. An observer can tell you use Tor, and may recognise this client.
- Signing in to an account, or anything else that identifies you, does so whatever your IP is.

### HTTPS certificate checks

`curl https://...` sends nothing until the server has proved who it is, both directly and through Tor. The certificate must:

- chain to a trusted root authority, with every signature valid;
- be within its dates, by the network-set clock;
- name the site you typed, and be meant for web servers;
- come from issuers that are allowed to issue certificates, and for that site;
- not have been revoked. The status comes with the handshake when the server supplies it, otherwise from the authority (OCSP or CRL).

The server must also sign the handshake with the certificate's private key. If a check fails, the request is blocked and the reason is shown. If the revocation status cannot be obtained, the request is blocked too; `curl --ssl-revoke-best-effort` accepts that risk. `curl -k` skips the certificate checks, as on Linux.

**TLS options:** TLS 1.3 and TLS 1.2 with ECDHE, using AES-GCM or ChaCha20-Poly1305. Sites that offer only older CBC ciphers or TLS 1.1 and below are refused.

**Authority list:** 112 roots from Mozilla are built in. When the list is more than 30 days old the system downloads Mozilla's current one while the prompt is idle, checks it, and starts using it. `update-ca-certificates` does this now, and `trust` shows the list's age. The download lives in RAM, so a reboot returns to the built-in list. To refresh that, update your PC's `ca-certificates` and rebuild:

```bash
python3 scripts/gen_ca_roots.py > src/libc/ca_roots.inc.new && mv src/libc/ca_roots.inc.new src/libc/ca_roots.inc
make clean all64
```

### Expected `net` output (QEMU)

```
  Connection    Ethernet (RTL8139), connected
  Address       10.0.2.15/24, automatic
  Router        10.0.2.2
```

---

## Real Hardware & GRUB Boot

### Laptop / desktop with a Realtek Gigabit NIC

MrHakOS includes a descriptor-ring driver for RTL8111/RTL8168/RTL8169 chipsets (PCI vendor `10ec`, device `8168`). The driver is polled (not interrupt-driven). It reads the MAC address from the NIC, detects link state, and handles DHCP.

Boot using GRUB Multiboot2 (see below). Then inside MrHakOS:

```bash
net       # should show RTL8169, connected, and an address
ping 192.168.1.1   # your router
```

RTL8125 and Intel E1000/E1000E cards have drivers too. The RTL8125 driver was only tested against a model of the chip.

If `net` shows `no supported network card`, there is no driver for the card yet.

### Booting with GRUB (Multiboot2 — for existing Kali/Linux install)

```bash
# Build kernel ELF + GRUB menu script
make clean && make all32 && make grub-assets

# Install on the running system
sudo mkdir -p /boot/mrhakos
sudo cp bin/kernel.elf /boot/mrhakos/kernel.elf
sudo cp bin/41_mrhakos /etc/grub.d/41_mrhakos
sudo chmod +x /etc/grub.d/41_mrhakos
sudo update-grub
```

The GRUB entry added to `/etc/grub.d/41_mrhakos`:

```grub
menuentry "MrHakOS 32-bit (Multiboot2)" {
    insmod multiboot2
    multiboot2 /mrhakos/kernel.elf
    boot
}
```

Reboot and select **MrHakOS 32-bit (Multiboot2)** from the GRUB menu.

### Bootable USB/ISO

The simplest way is a stick that starts in both legacy BIOS and UEFI mode. **It erases the stick.**

```bash
make usb-image                      # needs grub, mtools and dosfstools
lsblk -o NAME,SIZE,MODEL,TRAN       # find the stick
sudo python3 scripts/write_usb.py /dev/sdX bin/mrhakos-usb.img
```

Turn Secure Boot off and choose the stick in the boot menu. There is no menu: it starts by itself.

| Computer | What starts |
|---|---|
| UEFI, 64-bit | `src/boot/uefi_loader.cpp`, in the panel's own resolution |
| Legacy BIOS | GRUB, hidden; it picks the 64-bit or 32-bit kernel for the processor |
| UEFI, 32-bit | GRUB |

If something goes wrong, press Esc just as it starts (UEFI) or hold Shift (BIOS). That shows a safe start without USB and network.

There is also a GRUB ISO:

```bash
# Build + verify + checksum the current real-hardware ISO
make iso

# Output files:
#   bin/mrhakos-grub.iso          bootable ISO to write/use
#   bin/mrhakos-grub.iso.sha256   checksum for verifying the copy
#   bin/boot-report.txt           BIOS MBR + GPT/EFI metadata report

# Write to USB using the safety-checked helper:
lsblk -o NAME,SIZE,MODEL,TRAN,TYPE,MOUNTPOINTS
./scripts/build_iso_usb.sh --device /dev/sdX

# Or write manually:
sudo dd if=bin/mrhakos-grub.iso of=/dev/sdX bs=4M status=progress conv=fsync
sync
```

`make boot-report` writes `bin/boot-report.txt`. On the current Kali toolchain the report shows `System area summary: MBR protective-msdos-label grub2-mbr ... GPT ...` plus an `EFI boot partition`, so the ISO image is hybrid metadata-wise. This improves boot coverage across legacy BIOS/MBR and modern GPT/UEFI-style machines. It still does not mean every PC is guaranteed: Secure Boot may need to be disabled, some machines need CSM/Legacy Boot, and full UEFI-native graphics/input support is still future work.

The custom BIOS raw image is also bootable and now has a `.bin` alias if you specifically want a bootable `.bin` file:

```bash
make all32
sudo dd if=bin/mrhakos-bootable.bin of=/dev/sdX bs=4M status=progress conv=fsync
```

Do not write `bin/kernel.bin` to USB by itself: it is only the kernel payload and intentionally has no `0x55AA` boot-sector signature. Use `bin/mrhakos-grub.iso`, `bin/mrhakos.img`, or `bin/mrhakos-bootable.bin` instead.

Use `scripts/build_iso_usb.sh` for an interactive script with safety checks (verifies you are targeting a whole disk, not a partition, and prompts for confirmation).

### USB Keyboard on Real Hardware

If the keyboard is unresponsive after GRUB boot, MrHakOS has a fallback polling path. `sys devices` counts the key events of both paths.

If both are 0, enter your BIOS/UEFI setup and enable **USB Legacy Support**, **Legacy USB Keyboard**, or **CSM/Legacy Boot**.

---

## Smoke Tests

Smoke tests boot the OS headlessly in QEMU, automate keyboard input, and verify the output via screenshots and serial logs.

```bash
make smoke            # Both 32-bit and 64-bit, no networking
make smoke32          # 32-bit only
make smoke64          # 64-bit only
make smoke32-net      # 32-bit + RTL8139 networking
make smoke64-net      # 64-bit + RTL8139 networking (most comprehensive)
make smoke32-net-e1000    # Intel E1000 card
make smoke32-https        # HTTPS with certificate checks
make smoke32-curl-socks5   # through a SOCKS5 proxy
make smoke32-tor smoke32-tor-anon smoke32-tor-ip smoke32-tor-curl   # real Tor network
```

**What the basic smoke test does:**
1. Boots the kernel
2. Types a few file commands and checks the output on the serial port
3. Saves a screenshot to `bin/smoke32.ppm` / `bin/smoke64.ppm`

**What the network smoke test adds:**
1. Runs `net`, `dns`, `ping` and `nc`
2. Starts a host TCP listener (`scripts/tcp_smoke_server.py`) and verifies the received payload
3. Captures COM1 serial output to `bin/serial32-net.log` / `bin/serial64-net.log`
4. Saves network screenshot to `bin/smoke32-net.ppm` / `bin/smoke64-net.ppm`
5. Saves TCP received data to `bin/tcp32-received.log` / `bin/tcp64-received.log`

---

## Scripts Reference

### `scripts/qemu_sendkeys.py`

Converts text from stdin into a sequence of QEMU HMP `sendkey` commands sent over the QEMU monitor socket. Used by the `smoke*` Makefile targets to automate typed input.

```
Usage: python3 qemu_sendkeys.py [--delay MS] < commands.txt
       --delay: milliseconds between keystrokes (default 40)
```

Supports the full US layout including shift for uppercase letters and symbols. Special keys: `spc` (space), `ret` (Enter), `.`, `-`, `/`.

### `scripts/tcp_smoke_server.py`

A simple host-side TCP server used during `smoke*-net` tests to verify that MrHakOS's TCP stack successfully delivers a payload.

```
Usage: python3 tcp_smoke_server.py [PORT] [OUTPUT_FILE]
       Default: port 8080, output scripts/bin/tcp-received.log
       Timeout: 45 seconds overall, 5 seconds per read
```

Accepts one connection, captures all received bytes, and writes them to the output file. Exits after the connection closes.

### `scripts/udp_server.py`

A minimal UDP listener for manual testing of `nc -u`.

```
Usage: python3 scripts/udp_server.py
       Listens on 0.0.0.0:9001 indefinitely
```

Prints each received datagram with its source address.

### `scripts/socks5_proxy.py`

A minimal host-side SOCKS5 proxy used to test `curl -x`. It
implements the no-auth and username/password (RFC 1929) methods, the `CONNECT`
command, and IPv4 (`0x01`) and domain-name (`0x03`) targets, relaying each
connection to the requested host. Useful when you do not have a real Tor daemon
running but still want to exercise the kernel SOCKS5 client end to end.

```
Usage: python3 scripts/socks5_proxy.py [--host H] [--port P] [--user U --password W]
       Default: 0.0.0.0:1080, no authentication
```

### `scripts/make_usb.py`, `scripts/write_usb.py`, `scripts/try_wifi.sh`

Build the USB image, write it to a stick (USB disks only, read back afterwards), and lend this computer's Wi-Fi card to QEMU.

### `scripts/build_iso_usb.sh`

An interactive helper for writing `bin/mrhakos-grub.iso` to a USB drive. Includes safety checks:

- Confirms the target is a whole disk device (e.g., `/dev/sdb`), not a partition (`/dev/sdb1`)
- Checks the device is not mounted
- Shows device info and asks for explicit confirmation
- Supports `--yes` to skip the prompt and `--dry-run` to skip the actual `dd`

```bash
./scripts/build_iso_usb.sh --device /dev/sdX          # with confirmation prompt
./scripts/build_iso_usb.sh --device /dev/sdX --yes    # no prompt
./scripts/build_iso_usb.sh --device /dev/sdX --dry-run
```

---

## Technical Deep Dive

### 64-bit Stack Overflow

In 64-bit mode, the kernel stack is only 4 KB. Large local arrays overflow it silently, causing a crash when the corrupted stack is used. The fix is to mark buffers as `static` — they then live in BSS/data instead of on the stack.

```cpp
// WRONG — 512+ bytes on the stack → crash in 64-bit
void processCommand(const char* cmd) {
    char inputBuf[256];
    char argsBuf[256];
    // ...
}

// RIGHT — static storage, no stack pressure
void processCommand(const char* cmd) {
    static char inputBuf[256];
    static char argsBuf[256];
    // ...
}
```

This is especially important inside `terminal.cpp` and `network.cpp` where many intermediate buffers are needed.

### ISR Stack Alignment (x86-64)

The x86-64 System V ABI requires the stack pointer to be 16-byte aligned before every `call` instruction. Interrupt handlers are called by the CPU, not by software, so the alignment must be enforced manually.

When an interrupt fires in 64-bit mode:
- CPU pushes: SS, RSP, RFLAGS, CS, RIP → **5 × 8 = 40 bytes**
- `isr64.asm` pushes: RAX, RCX, RDX, RBX, RBP, RSI, RDI, R8–R15 → **15 × 8 = 120 bytes**
- Total on entry to C handler: **160 bytes = 16-byte aligned** ✓

Without this, calling any C++ function from the ISR could corrupt SSE/AVX register state or cause a misalignment fault.

### Bootloader Size Constraint

The entire bootloader must fit within 510 bytes (512 bytes minus the 2-byte MBR signature `0x55AA`). NASM assembles the bootloader, and QEMU verifies the last two bytes. The 64-bit bootloader (`bootloader64.asm`) is more space-constrained because it also builds page tables and loads a 64-bit GDT, which is why it uses fewer diagnostic `print` calls.

### Freestanding C++

MrHakOS compiles with `-ffreestanding -nostdlib`. This means:
- No `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<new>`, or any standard library header is available
- `operator new` / `operator delete` must be implemented manually (they use the kernel heap in `heap.cpp`)
- `memset` / `memcpy` are provided by `string.cpp` (the linker would otherwise emit an undefined symbol for the compiler-generated intrinsic calls)
- Exceptions and RTTI are disabled (`-fno-exceptions -fno-rtti`) — they require runtime support that does not exist

---

## Debugging Tips

### Serial Output

Run QEMU with serial connected to your terminal:

```bash
qemu-system-x86_64 -serial stdio -drive format=raw,file=bin/mrhakos64.img
```

Serial output from `Serial::print()` calls in the kernel will appear in your terminal. The network stack logs each packet send/receive step.

### QEMU Monitor

Press `Ctrl+Alt+2` inside QEMU to open the monitor:

```
info registers         # dump all CPU registers
info mem               # dump page table / memory mappings
x /10i $rip            # disassemble 10 instructions at current RIP
x /10xg 0xb8000        # inspect VGA text buffer
```

Press `Ctrl+Alt+1` to return to the VGA display.

### Common Issues

| Symptom | Likely Cause | Fix |
|---|---|---|
| Black screen after boot | GDT descriptor malformed or 64-bit jump target wrong | Check `dq` vs `dd` in GDT; verify entry point offset |
| Keyboard types nothing | IRQ1 not firing; USB legacy not enabled | Run `sys devices` to check counters; enable USB Legacy in BIOS |
| Crash on first command | Stack overflow from large local arrays | Change `char buf[N]` to `static char buf[N]` in the crashing function |
| No network detected | PCI scan returned no RTL NIC | Ensure `make run64-net` is used (not `make run64`); check `net` |
| `ping` works locally but not public IPs | The host does not let QEMU send pings | Test with `curl http://example.com` instead |
| GRUB shows blank screen after selecting MrHakOS | Wrong GRUB command (`linux` instead of `multiboot2`) | Use `multiboot2 /mrhakos/kernel.elf` in the GRUB entry |

---

## Future Roadmap

### Boot, memory, and RAM-only OS plan

MrHakOS is intended to behave more like a real Linux/Windows-style operating system while staying RAM-only for privacy. That means the kernel should improve boot discovery and memory management without depending on a hard disk:

- Parse the Multiboot2 memory map from GRUB and detect usable/reserved physical RAM instead of assuming fixed low-memory ranges.
- Add a physical page-frame allocator for all usable RAM, then a virtual memory manager with page tables, guard pages, and kernel/user separation.
- Keep the filesystem as a tmpfs-style in-memory filesystem: all files, chat state, keys, and logs live in RAM and are lost at reboot unless the user explicitly exports them.
- Add RAM pressure accounting like Linux/Windows: total/free/used pages, heap stats, per-subsystem pools, and emergency reclaim for caches.
- Improve boot reliability: early serial logs, clear boot stages, hardware detection summaries, and safer fallback paths.
- Add security hardening before real private communication: entropy collection, secure random generator, zeroization of secrets, stack canaries/guard pages, W^X page permissions, and fail-closed networking policy.

### Feature checklist

- [ ] Multiboot2 memory map parser and boot information handoff
- [ ] Physical page-frame allocator
- [x] Early x86-64 4 KiB paging permission layer: text RX, rodata R/NX, data/BSS RW/NX, CR0.WP, NX when supported
- [ ] Full virtual memory manager, guard pages, and kernel/user separation
- [x] Real kernel heap
- [x] RAM-only filesystem limited only by memory
- [ ] User mode and ring-3 isolation
- [ ] System calls (syscall/sysret)
- [x] Process scheduling and multitasking (cooperative tasks and background jobs)
- [ ] Disk I/O driver (IDE/AHCI) and persistent filesystem
- [x] TCP retransmission and receive buffering, many connections at once
- [ ] TCP listen/accept sockets
- [x] TLS 1.3/HTTPS support
- [x] TLS 1.2, and more TLS 1.3 ciphers and key exchanges
- [x] Certificate revocation checks (OCSP and CRL)
- [x] Network time, and an authority list that updates itself
- [x] Linux-like shell, command set and editor
- [x] Authenticated network time (NTS)
- [x] IPv6
- [x] Tor directory authority bootstrap reachability check (`tor bootstrap`)
- [x] Native Tor TLS/cell protocol, ntor handshake, circuits, and streams
- [x] Verify Tor consensus signatures
- [x] Verify HTTPS certificates
- [x] Visit v3 onion services
- [x] Own web browser
- [x] JavaScript, video and sound
- [ ] Offer an onion service
- [ ] Onion service support for secure chat
- [x] SOCKS5 client transport through an external proxy (RFC 1928/1929: no-auth + username/password, CONNECT, IPv4/domain targets) via `curl -x`
- [ ] Native onion/Tor transport for anonymous chat
- [ ] Secure P2P text chat over direct TCP
- [x] UEFI bootloader
- [x] Graphics mode (VESA / GOP framebuffer)
- [x] RTL8139 Ethernet + ARP + IPv4 + DHCP
- [x] ICMP ping and traceroute
- [x] UDP text send
- [x] DNS: common record types, TCP fallback, cache, and HTTPS through Tor
- [x] TCP minimal client (SYN/ACK/PSH/FIN)
- [x] HTTP GET response receive
- [x] RTL8111/RTL8168/RTL8169 real hardware driver
- [x] USB legacy keyboard fallback polling
- [x] USB keyboards (xHCI)
- [ ] Wi-Fi confirmed on a real card
- [x] GRUB Multiboot2 boot path
- [x] Hybrid GRUB ISO boot metadata verified with MBR protective label, GPT, and EFI boot partition (`make boot-report`)
- [x] `cp` and `mv` filesystem commands

---

## Learning Resources

- [OSDev Wiki](https://wiki.osdev.org/) — the single best resource for OS development on x86
- [Intel 64 and IA-32 Architectures Software Developer Manuals](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html) — authoritative reference for all CPU behavior
- [AMD64 Architecture Programmer's Manual](https://www.amd.com/en/support/tech-docs) — useful complement for 64-bit specifics
- [Realtek RTL8139 Programming Guide](https://web.archive.org/web/20200416023534/http://www.cs.usfca.edu/~cruse/cs326f04/RTL8139_ProgrammersGuide.pdf) — datasheet for the QEMU NIC driver
- [Writing a Simple Operating System from Scratch (Nick Blundell)](https://www.cs.bham.ac.uk/~exr/lectures/opsys/10_11/lectures/os-dev.pdf) — good starting point for bootloader + protected mode

---

## Author

**Mohamed Hakkou (ImMrHak)**

---

*Built with Assembly, C++, and an unreasonable amount of debugging.*

> If you can't explain your code three months later — that's not a bug, that's a feature.
