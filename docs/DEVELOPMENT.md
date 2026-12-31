# MrHakOS development guide

How to build MrHakOS, how it works inside and what is planned. To use it, see [USER-GUIDE.md](USER-GUIDE.md); for a short overview, the [README](../README.md).

- [Prerequisites & Installation](#prerequisites--installation)
- [Quick Start](#quick-start)
- [Build System](#build-system)
- [Architecture](#architecture)
- [Project Structure](#project-structure)
- [Source Files — Detailed Reference](#source-files--detailed-reference)
- [Memory Layout](#memory-layout)
- [Smoke Tests](#smoke-tests)
- [Scripts Reference](#scripts-reference)
- [Technical Deep Dive](#technical-deep-dive)
- [Debugging Tips](#debugging-tips)
- [Future Roadmap](#future-roadmap)
- [Learning Resources](#learning-resources)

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

When QEMU opens you will see the boot animation. With a graphical start the welcome page follows (press Enter to skip it); then the prompt:

```
MrHakOS 14.2  64-bit, 128M memory
user@mrhakos:~$
```

`make run32-net` and `make run64-net` include a network card. At boot the system only asks the local network for an address. To skip that too, add `mrhakos.nonet` to the GRUB `multiboot2` line. `mrhakos.nousb` leaves the USB controllers alone, `mrhakos.nogpu` the graphics card, `mrhakos.nopad` the touchpad's own language and the I2C buses, `mrhakos.nokeep` the encrypted storage, `mrhakos.noacpi` the firmware's programs (battery, lid, sleep).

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
| `make wifi-firmware` | Copy the Intel and MediaTek Wi-Fi firmware and Intel's Bluetooth firmware from this Linux system into `firmware/` (files already there stay) |
| `make iso` | Build and verify the real-hardware GRUB ISO, write `bin/boot-report.txt`, and write `bin/mrhakos-grub.iso.sha256` |
| `make release-iso` | Build `bin/mrhakos.iso`: the stick image that also starts from a CD (`scripts/build/make_iso.py`) |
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
├── secureboot/                      # shim and MokManager, signed by Microsoft and Debian (see Secure Boot)
└── src/
    ├── cage/                        # The browser as a program (64-bit): its start, and the kernel functions it expects; decoders.cpp for files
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
        ├── unix.cpp                # ln, tree, diff, ps, uname, neofetch, ...
        ├── apps.cpp                 # Settings and task manager windows
        ├── fence.cpp               # What an installed program may reach, and `allow`
        ├── linux.cpp, linux_mem.cpp # Runs programs made for Linux: system calls, processes, memory
        ├── pkg.cpp, pkg_key.inc     # Installs Alpine packages; the key they are signed with
        ├── nettools.cpp             # net, dns, ping, traceroute, curl, nc
        ├── editor.cpp               # nano and less
        ├── code.cpp                 # MrHakEditor
        ├── land.cpp                 # The hills of the background and the boot animation
        ├── browser.cpp              # The browser: window, loading, forms, cookies
        ├── cage.cpp                 # The wall around the browser: every call it can make, and its start
        ├── helper.cpp               # PDF, pictures, music and films behind the same wall, for the desktop
        ├── address.cpp              # IPv4 and IPv6 addresses as text
        ├── html.cpp, css.cpp, layout.cpp, paint.cpp  # Its engine
        ├── image.cpp, webp.cpp, svg.cpp, color.cpp  # Pictures
        ├── tune.cpp, mp3_tables.inc # Sound files: MP3, FLAC, WAV, AAC, and the names in them; tables from scripts/generate/make_mp3_tables.py
        ├── jukebox.cpp             # The window that plays music and films
        ├── pdf.cpp, pdf_*.inc      # PDF documents: file, fonts, drawing; tables from scripts/generate/make_pdf_tables.py
        ├── reader.cpp              # The window that shows them
        ├── wasm.cpp                      # WebAssembly for web pages
        ├── js_*.cpp                 # JavaScript: parser, compiler, interpreter, library
        ├── dom.cpp, dom/*.js        # What scripts see of a page
        ├── h264.cpp, aac.cpp, player.cpp  # Video, sound, and films as a whole
        ├── sound.cpp, play.cpp      # Intel HD Audio; the commands volume and play
        ├── chime.cpp, motion.cpp    # The system sounds; pictures on the move
        ├── desktop_pane.inc        # Part of desktop.cpp: search, copied texts, notices and calendar, screenshots
        ├── shot.cpp                # Writes PNG files
        ├── stick.cpp               # USB sticks with FAT and exFAT in /media
        ├── power.cpp, aml.cpp      # Battery, lid, brightness, sleep; interpreter for the firmware's programs
        ├── keep.cpp, argon2.cpp    # Encrypted storage, and the key from a password
        ├── settings.cpp            # The user's choices and known Wi-Fi networks, as files
        ├── gpu.cpp                  # Graphics cards; the driver for Intel
        ├── touch.cpp, touch_i2c.cpp # Touchpads: gestures and PS/2 pads; pads on an I2C bus
        ├── bluetooth.cpp            # Bluetooth keyboards and mice
        ├── touch_acpi.cpp           # Where the I2C pad of an AMD laptop is, asked from the firmware
        ├── fault.cpp                # Ends a command that made a mistake, instead of the system; stack checks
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

`vga.cpp` keeps the text in memory and draws only the letters that changed, into the framebuffer from the boot loader or into VGA text memory at `0xB8000`. The letters come from `font.inc`, which `scripts/generate/gen_font.py` makes from DejaVu Sans Mono. `splash.cpp` draws the boot animation: the lines of a map (`land.cpp`), the M, the name, and a line that grows with each finished part of the start (`splashStage`).

---

### Desktop

`erase.cpp` ends every session. It stops the devices that write into memory, moves to a stack and page tables of its own, overwrites all usable memory with random data and then switches off or restarts. Only that room and the kernel's code and constants stay. Nothing in `lastSteps()` may use another variable, call the heap or wait for an interrupt.

`desktop.cpp` runs in its own task: welcome page, login screen, Wi-Fi panel (scanning and joining run in a task called `wifi`), wallpaper, bar, dock, windows, menus and dialogs. `files.cpp` holds the folders: icons, selection, renaming, copy and paste, drag and drop, and the trash (`~/.local/share/Trash`). `ui.cpp` draws the shapes, letters and icons that both use. The picture is put together in memory and only the changed part goes to the screen. File actions run as the normal user, never as root.

Graphics cards: every card shows the framebuffer the firmware set up, and the processor mixes the pictures with SSE2 (`motion.cpp`, the only part of the desktop that may use those registers). `gpu.cpp` finds the cards and has a driver for the graphics built into Intel processors of generations 8 and 9 (about 2014 to 2020), written after Intel's public Programmer's Reference Manuals: the blitter copies finished pictures to the screen while the processor computes the next one (`Vga::send`). It is used only after it has copied test pictures in memory without a mistake; if it ever stops answering, the processor draws again. It has been tested against a software model of the engine, not yet on a real card. Cards of AMD and NVIDIA need signed programs of their makers and have no driver. `sys graphics` shows what is used and how long a picture takes.

Laptops: `aml.cpp` runs the programs in the firmware's tables (ACPI Machine Language) and touches the machine only through an `AmlDoor`, so it can be built and tested as a normal program. It was compared with `acpiexec` on the public tables of 150 laptops: 98 of 100 answers are the same, and the others we looked at are repairs `acpiexec` makes to wrong tables, or memory that two regions share. `power.cpp` is a task that asks for battery, charger, lid and buttons by turns; no ACPI interrupt is used, and only this task may call the interpreter. Sleep (`sleepNow`) blackens the screen, slows the clock to 20 interrupts a second (`timerSlow`) and rests the processor with MWAIT. The sleep state S3 is not used: afterwards the graphics card would have to be started from nothing. The embedded controller and the brightness registers of Intel graphics have not been tried on real hardware.

The panel (`desktop_pane.inc`) is one list with three uses: search, copied texts and notices. `filesFind` in `files.cpp` looks through the names in the home folder and on USB sticks. While a list closes and another opens, `g_keepKeys` holds the keys back so that none reaches a window in between. Screenshots are a copy of the finished picture without the pointer; a task of its own packs it (`shot.cpp`) and saves it as the normal user. Code that draws must not call `interruptRequested()`, because that lets the screen and other tasks draw in the middle: `g_drawing` makes it do nothing while a picture is scaled.

USB sticks: `stick.cpp` puts the names and sizes into the normal tree when a stick is plugged in; `Node::away` says where a file lies. Its contents come when somebody asks (`stickRead`, or `stickLoad` for code that uses `Node::data`) and go again after half a minute. **`data.len` is 0 for a file that is only on the stick: use `fileSize()`.** Everybody changes the tree as usual, and the task "sticks" compares it with the stick and writes the difference: new contents to free clusters, then the table, then the folders, and only then are the old clusters free. A pulled plug leaves a file old or new, never half. The driver was built as a normal program with memory checks and run on images: random work checked by `fsck`, stops after any sector, changes while it writes, and damaged images.

Touchpads: `touchMoved` in `touch.cpp` gets the places of all fingers in hundredths of a millimetre and makes movements, clicks and gestures of them; it does not know what kind of pad they come from. Pads at the PS/2 port are asked at the start whether they are from Synaptics or Elan (versions 3 and 4, after the description in the Linux documentation) and then send packets of six bytes. `touch_i2c.cpp` looks at the I2C controllers of Intel chipsets (slots 15, 16, 17 and 19 of bus 0), takes the address of the pad from the firmware's tables or tries the usual ones, reads its HID descriptor and switches it to finger mode. AMD's controllers are the same kind but no PCI devices: `touch_acpi.cpp` runs in the task "power", finds HID devices (`PNP0C50`) on a controller `AMDI0010` in the firmware's tables, switches both on (`_PR0`, `_PS0`), asks `_DSM` where the description begins and leaves that in `g_padPlace` for the driver. Controllers shared with the security processor (`AMDI0019`) are left alone. The driver asks for reports by itself, because the interrupt line differs from laptop to laptop. All of this was tested against models of the pads and of the controller, not yet on a real one.

Bluetooth: `usb.cpp` knows the pipes of an adapter and gives them to `bluetooth.cpp` as a `BtRadio`; commands go through the task "usb", which alone may use control pipes. The task "bluetooth" does everything in sequence: `order` sends a command and waits, `question` asks a device for an attribute, `hear` waits for a step of the pairing. All of them take in what arrives with `pump`, so a mouse goes on working while a keyboard is paired. Pairing knows both kinds, the older one (`btC1`, `btS1`) and Secure Connections (`btF4` to `btF6`), refuses keys shorter than 16 bytes, and asks for a number whenever the device has keys. Reports are only believed on an encrypted link. The layout of a device is kept in memory, so it is quick after a rest. Intel's adapters get their program first (`intelStart`). It was tested with a simulated adapter over usbredir, whose devices do their own cryptography with another library, with dishonest devices, and against the examples of the specification.

Movement: `moving(change)` in `desktop.cpp` runs a change while `ui::paint` only collects what it would draw, then turns the old picture into the new one (`motion.cpp`, only the part that changed, by the clock). `windowMoves` works out from the window before and after whether it opens, closes, goes to the dock or changes its size. Calls inside another one join it. It ends early when a button is pressed, and without memory or a clock interrupt the change is simply shown. The dock and the messages move in `motions()` and stop nobody. The short sounds are made at once by `cueMake` in `chime.cpp` and played by the mixer, so `cuePlay` never waits.

The first window holds the terminals and the second one the browsers, each with its own tabs (`Console::web` says where a tab belongs). `browser` typed in a terminal opens the browser window.

`code.cpp` is MrHakEditor. A text is one piece of memory; where its lines start and in what state each begins is kept beside it. `land.cpp` works out the hills behind the desktop, whose lines the boot animation draws too.

USB keyboards: letters come in the simple reports of the boot protocol. Loudness, playing and brightness come from another interface; `include/hid.hpp` reads the description of its reports and `usb.cpp` turns such keys into PC scancodes. If the controller refuses the extra endpoint, the keyboard starts without it.

Sound: `tune.cpp` cuts a sound file into pieces (`tuneLook`, `tuneNext`), which `player.cpp` takes as the samples of a sound track, so seeking and timing are the same as for MP4, in web pages and in the player window alike. `tuneDecode` hides which decoder is at work. `jukebox.cpp` keeps a `Player` going in a task of its own.

PDF documents: `pdf.cpp` knows nothing of windows; `include/pdf.hpp` is all of it that others see. It keeps shared state, so only one task may call it: `reader.cpp` has a task that opens, draws, searches and copies, and hands finished pages (`Sheet`) to the window. That task has a large stack because forms and patterns nest. `stopped()` ends the drawing of a page nobody wants any more. The shape code in `include/shapes.hpp` is shared with `svg.cpp`.

Files in `WARY` (Makefile) read data from strangers and are built with stack protection: a random number set by `guardStacks()` at the start. A changed number ends the program. New parsers belong in that list.

`apps.cpp` holds Settings and the task manager. One function describes each page; it runs to draw the page, to find what is under the pointer, and to press it (`Mode`), so there is no list of controls to keep in step.

Painting never waits: do not call `cpuRelax` or anything that yields from a drawing function. Each tab is a `Console` (`console.hpp`) with its own text grid, key queue and foreground task, and every task belongs to one. The letters of the desktop are in `font_ui.inc` (`scripts/generate/gen_font.py --ui`).

---

### Terminal

`terminal.cpp` draws the screen (a small ANSI terminal), reads keys and edits the command line. `shell.cpp` runs what you typed: a builtin, a script, or a command from the tables in `coreutils.cpp`, `unix.cpp`, `nettools.cpp`, `system.cpp`, `users.cpp` and `torcmd.cpp`. To add a command, write a `static int cmdName(int argc, char** argv)` and add one line to a table; `help` and Tab completion pick it up.

The stages of a pipeline run one after the other, each passing its full output to the next.

---

### Programs for Linux (64-bit)

`linux.cpp` runs unmodified x86-64 Linux programs by answering their system calls; no Linux code is involved. `linux_mem.cpp` gives each program its own page tables, with pages filled on first use and shared after `fork` until one side writes.

- **Two worlds.** A program's tables contain only the first 4 MB of the kernel (`USER_LOW`), closed to user mode. That is why code, constants and the section `.bss.low` have to end below 4 MB: the descriptor tables, the stack for faults, and what the way in and out needs. The other variables may lie above, up to 4.9 MB. Every system call, interrupt and fault switches to the kernel's own tables (`isr64.asm`), and `linuxReturn` switches back.
- **Threads are tasks.** Each thread is a cooperative task with a 384 KB kernel stack. The timer gives the others a turn while a program computes.
- **Waiting.** `relax()` waits and says when a signal ends the wait. Futex waiters are known by address and by memory, because a page moves when it is written after `fork`.
- **Network.** Outgoing TCP only, through `TcpConn`, or `torModeConnect` while Tor is on, with no way around it. Packets to port 53 are answered by the system's own `dnsQuery`.
- **The fence** (`fence.cpp`). `g_fence`, a value of each task like `g_cred`, holds what a program may reach; all its processes share it. `FileSystem::may()` asks `fenceLets()` first, so every way to a file passes it: a new function of the file system that does not call `may()` has to ask itself. `closedPlace()` knows the closed places by where they lie, which is why their parents cannot be renamed. `AsRoot` lifts the fence for the system's own work. Signals reach only processes behind the same fence, and only the program in front reads keys.
- **Open files** remember what they were opened for. `canRead()` and `canWrite()` check that, as nothing else does later. A shared mapping of a file opened for reading stays read-only (`Vma::fixed`).
- **A missing call** returns `ENOSYS` and is named once in the serial log: `[linux] NAME asked for system call N, which is missing`.

`pkg.cpp` reads Alpine's index, checks its RSA signature with the key in `pkg_key.inc`, works out what a package needs, and checks each file against the index. Scripts inside packages are not run; the links of busybox and the list of certificate authorities are taken care of in `pkg.cpp`.


---

### The wall around the browser (64-bit)

`cage.hpp` lists all calls between the browser and the kernel. The browser and the page engine are built twice: into the 32-bit kernel, and with `-DCAGE` into a program for the unprivileged mode (`bin/cage`). `src/cage/program.cpp` supplies what they expect of a kernel, such as `taskStart`, `TcpConn` or `soundWrite`, made of those calls. TLS and the certificates are on the browser's side; the kernel carries bytes. `scripts/build/pack_cage.py` makes one packed piece of the program, `cage.cpp` puts it at a random address in a `Space` of its own (`linux_mem.cpp`), and `linux.cpp` runs its threads.

- **Believe nothing.** The program may be in the hands of an attacker. `cage.cpp` checks every number and copies everything with `copyIn` and `copyOut`. A new call needs a reason why it is harmless when anybody can make it at any time.
- **One thread at a time.** The browser was written for cooperative tasks. `cageTake` and `cageGive` let only one of its threads run its code, and change only in calls that wait. The timer still gives the rest of the system its turns.
- **Tor cannot be left.** Whether a process uses Tor is settled when it starts.
- **Memory.** Pages come when they are first touched (`cageRoom` refuses before the PC runs out), and are overwritten when they go (`Space::secret`).
- The 64-bit kernel is linked with `--gc-sections`, so code that only this program uses is not in it.

The same program also takes files from strangers apart for the desktop (`CageKind`): one process for each PDF document, picture or film. `src/cage/decoders.cpp` is the work inside. `helper.cpp` offers the functions of `pdf.hpp` and `player.hpp`, `decodeImage` and `tuneTags` to the rest of the kernel as before, and hands the work over. The 32-bit kernel does it all by itself.

- Such a process sees its one file, lent for reading without a copy (`spaceLend`), and may make only the few calls in `forHelpers`: no network, no other file, no window.
- `helper.cpp` checks every size and number that comes back. A broken decoder can show a wrong picture, nothing more; the window then says that the document or film was closed.
- The file must stay in memory until `helperEnd` has returned.

### Tasks and the timer

`task.cpp` runs the tasks of the system. Most code gives up the processor only in `cpuRelax()` and `interruptRequested()`, so it needs no locks between those calls. The timer steps in three times:

- **Programs and the browser** are interrupted anywhere.
- **`TaskOpen`** marks a long calculation on memory that no other task uses, such as unpacking or sorting. There the timer lets the others run after 15 ms. Memory may be allocated inside; files, windows and other shared things may not be touched.
- **The watchdog**: a task that lets nobody run for 10 seconds is closed, like one that made a mistake. Code that holds `g_noSwitch` is left alone.

`taskWaitUntil(ms)` lets the others run and puts this task first when the time has come; the movements of the desktop use it between two pictures. `sys busy` lists the longest times in which one task let no other run, with the address in the kernel: `llvm-addr2line -f -e bin/kernel64.elf ADDRESS` names the function.

### Filesystem

#### `src/storage/filesystem.hpp` + `src/storage/filesystem.cpp`

A tree of nodes in the kernel heap. Everything is lost at power-off, unless the user keeps it: see [Encrypted storage](#encrypted-storage). File size and the number of files are limited only by RAM. Files under `/proc` and some under `/dev` are made by a function when read (`procfs.cpp`).

---

### Interrupts & IDT

#### `src/kernel/interrupts.hpp` + `src/kernel/interrupts.cpp`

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

#### `src/kernel/idt.hpp` + `src/kernel/idt.cpp`
Legacy helpers that define the raw IDT entry structure and the `lidt` instruction wrapper. Most of the real work now lives in `interrupts.cpp`.

---

### Serial Logging

#### `src/kernel/serial.hpp` + `src/kernel/serial.cpp`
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

#### `src/kernel/io.hpp`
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

#### `src/drivers/platform/pci.hpp` + `src/drivers/platform/pci.cpp`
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

#### `src/drivers/network/network.hpp` + `src/drivers/network/network.cpp`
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

#### `src/kernel/string.hpp` + `src/kernel/string.cpp`
A minimal freestanding implementation of the C string functions the kernel needs. Written without any reliance on the hosted C library.

```cpp
size_t strlen (const char* s);
int    strcmp (const char* a, const char* b);
void*  memset (void* dst, int c, size_t n);
void*  memcpy (void* dst, const void* src, size_t n);
```

---

### ISR Stubs (Assembly)

#### `src/kernel/isr.asm` — 32-bit ISR stubs
Defines the interrupt service routine entry points that the CPU jumps to when IRQ0 (timer) or IRQ1 (keyboard) fires.

Each stub:
1. Saves all general-purpose registers (`pusha`)
2. Saves segment registers and sets up kernel data segment
3. Calls the C++ handler (`timer_handler` or `keyboard_handler`)
4. Sends EOI (End Of Interrupt, `0x20`) to the PIC
5. Restores registers and returns with `iret`

#### `src/kernel/isr64.asm` — 64-bit ISR stubs
Same purpose, but for 64-bit mode. Pushes all 15 general-purpose registers manually (no `pusha` in 64-bit mode), maintains 16-byte stack alignment per the x86-64 ABI (the CPU pushes 5×8 = 40 bytes; the stub pushes 15×8 = 120 bytes; total 160 bytes is 16-byte aligned), and uses `iretq` (64-bit return from interrupt).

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
0x00100000 – 0x004EFFFF  Kernel: code, constants, data, .bss with the kernel stack
0x00600000 – 0x007FFFFF  Packed kernel at the start (2 MiB at most)
0x01000000 – ...         Kernel heap (all memory; needs at least 24 MB of RAM)
```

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
2. Starts a host TCP listener (`tests/smoke/tcp_smoke_server.py`) and verifies the received payload
3. Captures COM1 serial output to `bin/serial32-net.log` / `bin/serial64-net.log`
4. Saves network screenshot to `bin/smoke32-net.ppm` / `bin/smoke64-net.ppm`
5. Saves TCP received data to `bin/tcp32-received.log` / `bin/tcp64-received.log`

## Scripts Reference

### `tests/smoke/qemu_sendkeys.py`

Converts text from stdin into a sequence of QEMU HMP `sendkey` commands sent over the QEMU monitor socket. Used by the `smoke*` Makefile targets to automate typed input.

```
Usage: python3 qemu_sendkeys.py [--delay MS] < commands.txt
       --delay: milliseconds between keystrokes (default 40)
```

Supports the full US layout including shift for uppercase letters and symbols. Special keys: `spc` (space), `ret` (Enter), `.`, `-`, `/`.

### `tests/smoke/tcp_smoke_server.py`

A simple host-side TCP server used during `smoke*-net` tests to verify that MrHakOS's TCP stack successfully delivers a payload.

```
Usage: python3 tcp_smoke_server.py [PORT] [OUTPUT_FILE]
       Default: port 8080, output scripts/bin/tcp-received.log
       Timeout: 45 seconds overall, 5 seconds per read
```

Accepts one connection, captures all received bytes, and writes them to the output file. Exits after the connection closes.

### `tests/smoke/udp_server.py`

A minimal UDP listener for manual testing of `nc -u`.

```
Usage: python3 tests/smoke/udp_server.py
       Listens on 0.0.0.0:9001 indefinitely
```

Prints each received datagram with its source address.

### `tests/smoke/socks5_proxy.py`

A minimal host-side SOCKS5 proxy used to test `curl -x`. It
implements the no-auth and username/password (RFC 1929) methods, the `CONNECT`
command, and IPv4 (`0x01`) and domain-name (`0x03`) targets, relaying each
connection to the requested host. Useful when you do not have a real Tor daemon
running but still want to exercise the kernel SOCKS5 client end to end.

```
Usage: python3 tests/smoke/socks5_proxy.py [--host H] [--port P] [--user U --password W]
       Default: 0.0.0.0:1080, no authentication
```

### `scripts/build/make_usb.py`, `scripts/write_usb.py`, `scripts/try_wifi.sh`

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
- [x] User mode and system calls, for programs made for Linux (64-bit)
- [ ] The system's own commands in user mode
- [x] C, C++, Python, Rust, Go and Node.js, from Alpine packages
- [ ] Listening sockets for programs, `/proc` with all tasks
- [x] Process scheduling and multitasking (cooperative tasks, helped by the timer, and background jobs)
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
- [x] Wi-Fi confirmed on a real card (Intel 9560)
- [x] GRUB Multiboot2 boot path
- [x] Hybrid GRUB ISO boot metadata verified with MBR protective label, GPT, and EFI boot partition (`make boot-report`)
- [x] `cp` and `mv` filesystem commands

## Learning Resources

- [OSDev Wiki](https://wiki.osdev.org/) — the single best resource for OS development on x86
- [Intel 64 and IA-32 Architectures Software Developer Manuals](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html) — authoritative reference for all CPU behavior
- [AMD64 Architecture Programmer's Manual](https://www.amd.com/en/support/tech-docs) — useful complement for 64-bit specifics
- [Realtek RTL8139 Programming Guide](https://web.archive.org/web/20200416023534/http://www.cs.usfca.edu/~cruse/cs326f04/RTL8139_ProgrammersGuide.pdf) — datasheet for the QEMU NIC driver
- [Writing a Simple Operating System from Scratch (Nick Blundell)](https://www.cs.bham.ac.uk/~exr/lectures/opsys/10_11/lectures/os-dev.pdf) — good starting point for bootloader + protected mode

## Installed systems and updates

`src/storage/install.cpp` writes them, `drives.cpp` (NVMe, AHCI) and `usb.cpp` (USB) move the sectors.
A disk has two places of 96 MiB for the system, at sectors 2048 and 198656, and two for GRUB. An update goes to
the place not in use, is read back and compared, and then one sector is written: the GPT header, or the boot
sector on disks set up from a BIOS computer. Before that sector the old system counts, after it the new one.
The version is in the serial number of the FAT partition (`4D48` and 1402 for 14.2).

### Secure Boot

| File on the stick | What it is |
|---|---|
| `EFI/BOOT/BOOTX64.EFI` | shim 16.1 from Debian, signed by Microsoft (`secureboot/shimx64.efi`) |
| `EFI/BOOT/grubx64.efi` | our `uefi_loader.cpp` with the kernel inside. Shim starts this name and checks its signature |
| `EFI/BOOT/mmx64.efi` | MokManager, the blue page that allows a key; signed by Debian |
| `mrhakos.cer` | the certificate to allow |
| `EFI/BOOT/GRUBFULL.EFI` | GRUB, not signed. The loader starts it on Esc or in odd conditions, never with Secure Boot on |
| `boot/place.txt` | `mrhakos.from=stick` or `disk `. The installer changes it, as it cannot change a signed file |

`make secureboot-key` makes a key in `~/.config/mrhakos` (or `SB_DIR`). It must never get into the repository: whoever has it
can sign other systems that these PCs start. `make usb-image` signs with it if it is there; without it the loader is `BOOTX64.EFI` itself.

- What shim starts is the whole 64-bit system in one file, so nothing unsigned is loaded after it. `place.txt` can only choose between two words.
- If an old version must not start any more, raise the number of `mrhakos` in the `.sbat` text of the loader.
- Test with OVMF: `OVMF_CODE.secboot.4m.fd` on `-M q35,smm=on`, and variables from `virt-fw-vars --enroll-generate test --secure-boot`.

### Encrypted storage

`src/storage/keep.cpp` saves the file system behind the second place for the system, from sector 397312 (194 MiB) on. The partition table
has an entry for it, so that other systems leave it alone, but it is found by its place. The comment at the top of the file
describes the format: the main key locked with Argon2id (`argon2.cpp`), two alternating states, and pieces of up to 4 MiB in
ChaCha20-Poly1305, each with a random key of its own. Nothing that counts is overwritten; one sector switches from the old
list of files to the new one.

- Whoever changes the contents of a `Node` outside `filesystem.cpp` calls `FileSystem::changed(node)`, or the change is not saved.
- Files that the system makes at every start are marked (`Node::made`) and only stored once somebody has changed them.
- `settings.cpp` turns the choices of the user and the known Wi-Fi networks into files in `/etc/mrhakos`. A new setting needs a line there.
- Saving gives the other tasks their turn. A file that changes meanwhile is written again.

It was tested with a second reader written in Python, and with the recorded writes of a virtual stick cut off at more than 300 places.

To publish an update, with the key that belongs to `UPDATE_KEY` in `install.cpp`:

```bash
make usb-image
python3 scripts/build/make_update.py bin/mrhakos-usb.img KEY.pem OUTPUT_DIRECTORY   # needs python-cryptography
make release-iso
```

Attach `mrhakos.sys`, `mrhakos.sig` and `mrhakos.iso` to the newest GitHub release. Keep the key out of the repository, and keep a
copy: without it, installed systems accept no further updates.
