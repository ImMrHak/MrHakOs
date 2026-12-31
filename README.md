<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo-on-dark.png">
  <img src="docs/images/logo-on-light.png" alt="MrHakOS" width="360">
</picture>

### An operating system written from scratch, with its own desktop, private web browser and Tor.

Starts from a USB stick or a hard disk. Runs in memory and forgets everything when you switch it off, unless you ask it to keep your files, encrypted.

[![Version 14.3](https://img.shields.io/badge/version-14.3-2563eb)](https://github.com/ImMrHak/MrHakOs/releases/latest)
[![License: all rights reserved](https://img.shields.io/badge/license-all%20rights%20reserved-b91c1c)](LICENSE)
[![C++17 and Assembly](https://img.shields.io/badge/C%2B%2B17-Assembly-2563eb)](src/README.md)
[![x86: 32 and 64-bit](https://img.shields.io/badge/x86-32%20%7C%2064--bit-0f766e)](#requirements)
[![Boot: UEFI and BIOS](https://img.shields.io/badge/boot-UEFI%20%7C%20BIOS-0f766e)](#put-it-on-a-usb-stick)
[![Tor built in](https://img.shields.io/badge/Tor-built%20in-7D4698?logo=torproject&logoColor=white)](docs/USER-GUIDE.md#native-tor)

**[Quick start](#quick-start)** · **[Releases](https://github.com/ImMrHak/MrHakOs/releases)** · **[User guide](docs/USER-GUIDE.md)** · **[Learn from it](docs/LEARNING.md)** · **[Contribute](CONTRIBUTING.md)** · **[Report a bug](https://github.com/ImMrHak/MrHakOs/issues/new)**

<img src="docs/images/desktop.png" alt="The MrHakOS desktop with folders, a text file and the right-click menu" width="900">

</div>

> [!WARNING]
> **MrHakOS is a hobby project and nobody has audited its security.** Its Tor client and browser are our own, not the
> official ones. If your safety depends on staying anonymous, use [Tor Browser](https://www.torproject.org) or
> [Tails](https://tails.net).

## What is MrHakOS?

MrHakOS is a complete operating system that isn't based on Linux or any other system. The kernel, the drivers, the
network, the encryption, the desktop and even the web browser are written from scratch in C++ and Assembly.

When you want to program, it runs the real thing: GCC, Python, Rust, Go, Node.js and other programs made for Linux,
installed from [Alpine Linux](https://alpinelinux.org) with one command. Those are other people's work, not ours, and
aren't part of MrHakOS: they are downloaded when you ask for them.

You start it from a USB stick or install it on a hard disk, connect to your network and browse the web, through Tor if you like. Everything you do
lives in memory: switch the computer off, and it's gone. If you'd rather keep your files, tick one box at the start and they're stored
encrypted on the stick or disk you started from.

## Features

|  |  |
|---|---|
| 🖥️ **A real desktop** | Folders and files on the desktop, right-click menus, windows you move and resize, drag and drop, a trash, a login screen, and your screen's own resolution up to 4K. |
| 📝 **MrHakEditor** | A code editor of our own: tabs, a folder tree, colours for 22 languages, word completion, find and replace, and a button that runs what you wrote. |
| ⚙️ **Settings and task manager** | Dark or light style, colours, background, sound, network, privacy, mouse, time, account and programs in one window. Another one shows what the computer is busy with, and ends it. |
| 👩‍💻 **Real programming tools** | C, C++, Python, Rust, Go, JavaScript, Bash, Git, Make and Vim: `sudo pkg install gcc`, or one click in Settings. Signatures are checked. 64-bit only. |
| 🌐 **Its own web browser** | HTML, CSS, JavaScript, pictures, pages inside pages, Arabic and Hebrew from right to left, and MP4 video with sound. No code from any other browser. |
| 🔧 **Developer tools** | Press F12: console, elements with their styles, network, storage and source. They lie over the page and tell it nothing: no change of size, no key, no click. |
| 🧅 **Tor built in** | Its own Tor client with `.onion` sites and a new IP address whenever you want. If Tor fails, nothing goes out directly. |
| 🛡️ **Privacy by default** | Advertising and trackers are blocked, cookies stay with their site, HTTPS comes first and DNS is encrypted. |
| 📶 **Wi-Fi and cable** | Drivers for Intel and MediaTek Wi-Fi, Realtek and Intel network cards, and Android phones over USB. |
| 🔐 **Checked connections** | TLS 1.3 and 1.2 with full certificate and revocation checks, and a clock set from servers that prove who they are. |
| 🖱️ **Bluetooth** | Wireless keyboards and mice, written from the specification. Off until you switch it on, and your real Bluetooth address is never sent. |
| ⌨️ **A shell you already know** | Over 100 commands, pipes, scripts, variables, background jobs, users and `sudo`, with completion and colours while you type. |
| 🔊 **Sound** | Intel HD Audio driver, volume keys, and soft system sounds that are worked out while they play. |
| 🔋 **Laptops** | Battery in the bar with a warning when it is low, brightness, and sleep when the lid is closed. The programs in the firmware run in an interpreter of our own. |
| 🔎 **Search and screenshots** | Press the Windows key and type: programs, settings, files or the web. PrtSc takes a picture of the screen, Windows+V lists what you copied, and the clock opens a calendar with the notices. |
| 🎵 **Music and films** | MP3, FLAC, M4A, AAC and WAV with cover and titles, and MP4 films in full screen. Goes on by itself through the folder. |
| 📄 **PDF documents** | A reader of its own: contents, search, links, zoom, copying text, and documents with a password. |
| 🔌 **USB sticks** | Sticks with FAT or exFAT show up in Files by themselves: open, copy, change, eject. |
| 💽 **Install and update** | Puts itself on a hard disk, only the system and nothing of yours. `mrhak update` gets a signed new version; the old one stays whole until the new one is written and checked. |
| ✨ **Movement** | Windows grow, fly to the dock and back, menus and messages slide, dock icons hop. One switch turns it off. |
| 🔐 **Encrypted storage, if you want it** | Off until you ask for it. Keeps files, settings, Wi-Fi passwords and installed programs with ChaCha20-Poly1305 and a key made from your password by Argon2id. A power failure while saving loses nothing that was saved before. |
| 🧱 **Browser behind a wall** | Pages, scripts, pictures and encryption run in a closed process of their own. A page that hangs or breaks the browser leaves the rest of the system running. PDF documents, pictures, music and films from Files are opened behind the same wall. 64-bit only. |
| 💨 **Runs in memory** | Leaves the disks of your PC alone unless you install it, and writes to your USB sticks only what you put there. Without the storage your files are gone after switching off, and history and cookies always are: memory is overwritten with random data first. |

## How it works

```mermaid
flowchart LR
    A["USB stick or disk<br/>UEFI or BIOS"] --> B["Boot loader"]
    B --> C["Kernel<br/>32 or 64-bit"]
    C --> D["Drivers<br/>screen, USB, Wi-Fi, sound"]
    C --> E["Desktop<br/>and shell"]
    E --> F["Browser<br/>and commands"]
    F --> G{"Tor on?"}
    G -- "yes" --> H["Three relays"]
    G -- "no" --> I["Encrypted DNS<br/>and HTTPS"]
    H --> J["Internet"]
    I --> J
```

## Screenshots

| Login screen | Boot animation |
|---|---|
| <img src="docs/images/login.png" alt="The login screen with a clock and a greeting" width="440"> | <img src="docs/images/boot.png" alt="The boot animation" width="440"> |
| **Web browser** | **Tor in the browser** |
| <img src="docs/images/browser.png" alt="The browser showing Wikipedia in a window" width="440"> | <img src="docs/images/tor.png" alt="The browser on check.torproject.org, which confirms that it uses Tor" width="440"> |
| **MrHakEditor** | **Settings** |
| <img src="docs/images/programming.png" alt="MrHakEditor with a C++ program, the folder tree and the Run button" width="440"> | <img src="docs/images/settings.png" alt="The Settings window with style, colours and backgrounds" width="440"> |
| **Task manager** | **Terminal** |
| <img src="docs/images/task-manager.png" alt="The task manager with processor, memory and network graphs" width="440"> | <img src="docs/images/terminal.png" alt="The terminal with system information, a DNS lookup, an HTTPS request and a loop" width="440"> |

## Requirements

**To run it**

- A PC with an Intel or AMD processor, or [QEMU](https://www.qemu.org) to try it in a window.
- For a real PC: a USB stick. Secure Boot can stay on: the first start then asks you once to
  [allow the key of MrHakOS](docs/USER-GUIDE.md#secure-boot).

**To build it**

- Linux with NASM, Clang and LLD, Python 3 and QEMU. For the USB stick also GRUB, mtools and dosfstools.
  `make doctor` tells you what's missing; other systems are in the
  [building guide](docs/BUILDING.md#tools).

## Quick start

```bash
git clone https://github.com/ImMrHak/MrHakOs.git
cd MrHakOs
make doctor          # checks your tools
make run64-net       # builds MrHakOS and starts it in QEMU, with network
```

Then try these:

```bash
help                              # every command
browser                           # the web browser, through Tor
browser -d en.wikipedia.org       # the same without Tor
top                               # task manager
tor on                            # send everything through Tor
sudo pkg install python3          # get a program: also gcc, g++, rust, go, nodejs, git, vim ...
```

### Put it on a USB stick

> [!CAUTION]
> This erases everything on the stick. Check its name with `lsblk` first.

The quick way: download `mrhakos.iso` from the [latest release](https://github.com/ImMrHak/MrHakOs/releases/latest) and write it with
`sudo dd if=mrhakos.iso of=/dev/sdX bs=4M conv=fsync`, or with Rufus in "DD image" mode. It also starts as a CD in a virtual machine.

To build it yourself:

```bash
make wifi-firmware                # once: copies the Wi-Fi and Bluetooth files from your Linux
make usb-image
lsblk -o NAME,SIZE,MODEL,TRAN     # find your stick
sudo python3 scripts/write_usb.py /dev/sdX bin/mrhakos-usb.img
```

Start the PC from the stick. Choose a name or press **Skip**, then click the network
name at the bottom right, pick your Wi-Fi and type its password. In a terminal:

```bash
wifi scan
sudo wifi connect "My network"
```

### Install it on a hard disk

> [!CAUTION]
> This erases the whole disk, with every other system and file on it.

Start from the stick and choose **Install on this computer** on the welcome page, or type:

```bash
sudo mrhak disks                  # which disks there are
sudo mrhak install                # asks which one, and asks again
```

Only the system is written. It still runs in memory: names, passwords, files and history are gone after switching off, unless you
keep them as described next.

### Keep your files

On the welcome page type a name and a password of 8 letters or more, and tick **Keep my files on this stick, encrypted**. From then on
the welcome page asks for the password, and everything is back: files, settings, Wi-Fi passwords and installed programs.

```bash
keep                              # what is kept, and where
sudo keep on                      # start keeping, later on
sudo keep save                    # save now; it also happens every minute and when switching off
sudo keep off                     # erase the storage
```

> [!IMPORTANT]
> There is no way around a forgotten password. Updates leave the storage alone; installing anew erases it.

### Update an installed system

```bash
sudo mrhak update                 # gets the newest release and saves it on the disk
```

Then restart. MrHakOS checks the signature of the update, writes it beside the running version, reads it back, and only
then switches over. The files come from the [releases](https://github.com/ImMrHak/MrHakOs/releases); there is no need to
download them yourself. `sudo mrhak install` can get them too, when it can't read the stick.

<details>
<summary><b>Common problems</b></summary>
<br>

| You see | What to do |
|---|---|
| A blue page with "Security Violation" | Secure Boot doesn't know the key yet: [allow it](docs/USER-GUIDE.md#secure-boot), or switch Secure Boot off. |
| The stick isn't in the boot menu | Switch off Fast Boot, and shut Windows down with **Shift** held. Plug the stick in before you switch on. |
| It starts, then stops | Press **Esc** (UEFI) or hold **Shift** (BIOS) right at the start and choose the safe start. |
| The installer finds no disk | Set the storage mode to AHCI in the firmware setup (not Intel RST or RAID). A Windows on that computer may no longer start then. |
| No Wi-Fi card found | Run `make wifi-firmware` before `make usb-image`. A phone with USB tethering works too. |
| Wi-Fi doesn't connect | Run `sys log \| tail -n 30`. It names the step that failed. |
| It stutters, or stands still for a moment | A part of the system that hangs for 10 seconds is closed by itself. `sys busy` shows which one kept the others waiting. |
| The pointer doesn't move | Wait 20 seconds, or plug in a USB mouse. `sys log \| grep mouse` shows what was found. |
| A page asks to open unencrypted | The site has no HTTPS. Open it only if you don't mind others reading along. |

More in the [user guide](docs/USER-GUIDE.md).

</details>

## What works, and what doesn't yet

| Part | State |
|---|---|
| Start from USB | Works on a real laptop. UEFI and BIOS both tested in virtual machines |
| USB sticks in Files | FAT12, FAT16, FAT32 and exFAT, tested with `fsck`, power cuts and damaged sticks, and in virtual machines. Not NTFS or Linux file systems, and not yet tried with a real stick |
| Music and films | Decoders compared with FFmpeg and tried with damaged files; the player in virtual machines. No Ogg, Opus, MKV or WebM; films need H.264 with AAC and must fit in memory |
| PDF documents | 262 pages compared with another reader, and thousands of damaged files. JPEG 2000 and JBIG2 pictures (some scans) show as a grey box. Forms are shown but cannot be filled in; no printing |
| Install on a disk | NVMe, SATA (AHCI) and USB disks, tested in virtual machines only. No eMMC, no old IDE, no disks with 4096-byte sectors, and not next to another system on the same disk |
| Wi-Fi | Works on a real laptop with an Intel 9560. Other Intel cards and MediaTek MT7921/MT7922 are tested in simulation only |
| Bluetooth | Keyboards and mice with Low Energy, on USB and laptop adapters. Tested with simulated devices only, among them the start of Intel's adapters (8260 to AX200). No older devices without Low Energy, no headphones, no files; AX210 and newer, MediaTek and some Realtek adapters lack the file of their maker |
| Touchpad | PS/2 pads, with gestures on those from Synaptics and Elan. I2C precision touchpads with Intel and AMD chipsets. The gestures and the I2C drivers are tested in simulation only |
| Battery, lid, brightness | The interpreter for the firmware's programs gives the same answers as Intel's reference on the tables of 150 laptops. On a real laptop none of it has been tried yet. Sleep keeps memory and devices on; the deep sleep of other systems is missing |
| Sound | Works in virtual machines, not yet confirmed on a real PC |
| Video | H.264 with AAC. No VP9, AV1 or copy-protected video. YouTube stops after about 40 seconds |
| Websites | Most sites we tried open: Wikipedia, Reddit, GitHub, Amazon, IMDb, Stack Overflow, Pinterest, TikTok, Instagram, Twitch, Kick, TradingView, CoinGecko, Steam, YouTube and others. Small flaws in the layout are common. WebAssembly programs run, charts and drawings on a canvas are shown. Some sites do not work: eBay and the New York Times turn the browser away, X says that something went wrong, WhatsApp and Discord are tested up to their login pages. There is no WebGL. YouTube refuses most Tor addresses |
| Languages | Latin, Greek, Cyrillic, Arabic, Hebrew and Tifinagh letters. No Chinese, Japanese or Korean, and no emoji yet |
| Programs for Linux | 64-bit system only. The tools above are tested; many others should run. No programs with windows of their own, none that wait for connections (web servers, `tmux`), and `htop` shows no tasks. They are gone after switching off and need memory: Python 35 MB, GCC 190 MB, Rust about 700 MB |
| Processor | Up to 16 cores: programs, browser tabs and decoders calculate on all of them; the kernel itself stays on one |
| Isolation | The browser (64-bit system) is a closed process of its own: whoever takes it over through a website still cannot reach your files, other programs or the kernel's memory, nor get around Tor. Only its window, the network, your bookmarks and new files in Downloads are open to it. Programs for Linux have memory of their own too, and are kept out of your other files, sticks and passwords until you open them with `allow`. PDF documents, pictures, music and films from Files are opened in closed processes, too. Everything else, such as the desktop and the drivers, runs in kernel mode, where a fault can reach everything. On the 32-bit system the browser and those files do too. Shell scripts have all your rights |

## Documentation

| | |
|---|---|
| **[User guide](docs/USER-GUIDE.md)** | Commands, desktop keys, settings, programming, browser, Wi-Fi, Tor, certificates, starting on real hardware |
| **[Architecture](docs/ARCHITECTURE.md)** | How the system works, on one page |
| **[Learning](docs/LEARNING.md)** | A tour through the code in eleven stops, with exercises |
| **[Building](docs/BUILDING.md)** | Tools, targets, debugging |
| **[Contributing](CONTRIBUTING.md)** | How to help, where things go, the rules |
| **[Roadmap](docs/ROADMAP.md)** | What is missing, and what is easy to begin with |

<details>
<summary><b>Project layout</b></summary>
<br>

| Folder | What's in it |
|---|---|
| [`src`](src/README.md) | the system: one folder for each topic, each with a README |
| [`docs`](docs/README.md) | the guides |
| [`tests`](tests/README.md) | tests, and simulated devices |
| `mk` | the parts of the Makefile |
| `scripts` | `build`: packing, sticks, updates; `generate`: tables and fonts; and the USB stick writer |
| `firmware` | files that Wi-Fi and Bluetooth cards need from their makers |
| `secureboot` | shim, which Secure Boot trusts |
| `licenses` | of what others made: see [THIRD-PARTY.md](THIRD-PARTY.md) |

</details>

## Contributing

Issues and pull requests are welcome.

- **Found a bug or have an idea?** [Open an issue](https://github.com/ImMrHak/MrHakOs/issues/new). For hardware
  problems, add your PC's model and a photo of `sys log | tail -n 30`.
- **Sending code?** [CONTRIBUTING.md](CONTRIBUTING.md) says how, and [docs/LEARNING.md](docs/LEARNING.md) helps you find your way. The [license](LICENSE) says
  what happens with code you send.
- **Tried it on a real PC?** Tell us what worked, even if everything did. That helps a lot.

## Author

Made by **Mohamed Hakkou** ([@ImMrHak](https://github.com/ImMrHak)).

## License

Copyright © Mohamed Hakkou. **All rights reserved.** This isn't open source: you may read the code and run it
unchanged to try it, but copying, changing, sharing, selling or reusing it needs written permission. The details are in
[LICENSE](LICENSE).

Firmware and fonts belong to their makers and come under their own terms, listed in [THIRD-PARTY.md](THIRD-PARTY.md).
So do the programs that `pkg` installs: they come unchanged from Alpine Linux, each with its own licence. MrHakOS isn't connected to Alpine Linux.
