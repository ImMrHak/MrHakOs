# MrHakOS user guide

Everything you can do with MrHakOS, and what it can't do yet. To build or change it, see [the other guides](README.md); for a short overview, the [README](../README.md).

- [Features Overview](#features-overview)
- [Terminal Commands Reference](#terminal-commands-reference)
- [Programming, and other programs for Linux](#programming-and-other-programs-for-linux)
- [Settings and task manager](#settings-and-task-manager)
- [Networking Guide](#networking-guide)
- [Real Hardware & GRUB Boot](#real-hardware--grub-boot)

## Features Overview

### Core OS
- **Dual architecture**: 32-bit (Protected Mode, IA-32) and 64-bit (Long Mode, x86-64) kernels from the same source tree
- **Custom BIOS bootloader**: loads and verifies the kernel before switching CPU modes
- **Freestanding C++ environment**: no hosted libc — every runtime dependency is implemented from scratch
- **Kernel heap**: real allocate/free with merging of free blocks, sized from the RAM the machine reports
- **Serial debug logging**: COM1 output for boot and runtime diagnostics without touching the screen

### Desktop
- Login screen, five wallpapers (or your own picture), dark and light style, and one bar at the bottom with the menu, your programs, clock, network, Tor and power
- Folders and files on the desktop and in windows: create, rename, copy, move, drag and drop, trash and restore
- Windows that move, resize, maximise, minimise, and snap to the sides of the screen
- The terminal and the browser each have a window with tabs, up to 8 tabs in all, each with its own shell and jobs
- Mouse or touchpad (PS/2 and USB): tabs, menu, scrolling, select to copy, right click to paste
- Text screens (no graphics) get one plain terminal instead

### Screen
- The panel's own resolution, up to 4K, with smooth letters whose size follows the screen (Ctrl and `+`, `-`, `0` change it)
- 80×25 text mode as the fallback
- 256 and 24-bit colours, UTF-8, 60 updates a second, scrollback
- Boot animation that opens into the login screen; any key skips it
- A welcome page: choose a name and, if you like, a password, or press Skip (Esc) and go straight in. It asks at every start, unless you keep your files: then it asks for the password that opens them
- Click the speaker at the bottom right for a volume slider: pull it, use the mouse wheel or the arrow keys, and click the speaker in the panel to mute. A right click on the speaker in the bar mutes at once
- Windows, menus and messages move softly; a click ends a movement at once, and **Settings → Appearance → Animations** turns all of it off
- A sound at the start and a short one when switching off or restarting, worked out while they play (`play chime` and `play goodbye` play them again); no sound when muted
- Task manager, as a window and as `top` in the terminal: processor, memory and network graphs, and the tasks, which you can end
- Asks the processor for its highest speed (Intel Speed Shift and SpeedStep, AMD CPPC and P-states) and uses all memory; the 64-bit system lets programs, browser tabs and decoders calculate on all cores, up to 16

### Browser
- Own web browser, written from nothing: HTML, CSS, layout, letters, JavaScript, video, and PNG, JPEG, GIF, WebP and SVG pictures. No code from another browser
- Goes through the built-in Tor by default, opens `.onion` sites, and gives each site its own circuit; see [Browser](#browser-1)

### Sound
- Intel HD Audio driver, for the sound chips of most computers since 2005
- USB headsets and loudspeakers: plug one in and the sound moves there, pull it out and it comes back
- SD cards in readers that follow the standard; they appear like USB sticks. Small laptops with eMMC memory instead of a disk can have the system installed there
- `volume`, the volume keys and the loudspeaker in the bar; `play` for sound files (MP3, FLAC, WAV, AAC, M4A)
- Short sounds for messages, a wrong password, locking and unlocking, the trash and the loudness. **Settings → Sound → System sounds** turns them off; `play message`, `wrong`, `unlock`, `lock`, `trash` and `step` play them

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
- One tool per job: `net`, `wifi`, `dns`, `tor`, `sys`, `user`, `date`. Names from other systems, such as `ifconfig`, `wget` or `sha256sum`, run the tool that does the job here
- Tab completion (sub-commands too), colours while typing, suggestions from the history, Ctrl+R search, line editing, scrollback, Ctrl+C, `edit`, `nano` and `less`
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
- **RTL8125** 2.5-gigabit driver and drivers for the wired **Intel** cards: those of laptops and boards since 2002 (E1000, 82566 to I219), of servers (82575 to I354, I210, I211) and with 2.5 gigabits (I225, I226); and for **virtio**, the card of virtual machines
- **Wi-Fi** drivers for Intel (7260 to AX211) and MediaTek MT7921/MT7922, WPA2 and open networks; see [Wi-Fi](#wi-fi)
- ARP, IPv4 (static + DHCP at boot), IPv6 (router advertisements), ICMP, UDP, TCP (client), HTTP; many connections at once
- DNS: A, AAAA, MX, NS, TXT, SOA, CNAME, PTR and more; several servers, retries, TCP for long answers, a cache, `/etc/hosts` and `/etc/resolv.conf`
- DNS is encrypted (over TLS, or HTTPS where that is blocked)
- HTTPS with TLS 1.3 and 1.2 (1.1 and 1.0 on request), certificate and revocation checks, and an authority list that updates itself
- Clock set from authenticated time servers (NTS) before the first HTTPS request, then every 6 hours
- SOCKS5 client transport (RFC 1928/1929): tunnel TCP through an external proxy (e.g. Tor), with no-auth or username/password and IPv4/domain targets

## Terminal Commands Reference

`help` lists every command, `help NAME` explains one.

| Area | Commands |
|---|---|
| Network | `net [up\|set\|routes\|neighbors\|connections]` `ping` `traceroute` `curl` `nc` |
| Names | `dns NAME [TYPE] [@SERVER] [-v]` `dns [status\|flush\|encrypt on\|off]` |
| Wi-Fi | `wifi [scan\|connect NAME\|disconnect]` |
| Tor | `tor [on\|off\|new\|ip\|status\|rotate]` |
| Programs | `pkg [install\|remove\|search\|list\|update]` |
| System | `sys [memory\|processor\|devices\|identity\|security\|certificates\|log\|name]` `date [set\|zone\|sync\|source]` `top [list]` `ps` `pgrep` `pkill` `killall` `free` `uptime` `uname` `arch` `lscpu` `nproc` `neofetch` `watch` `cal` `time` `sleep` `clear` `reboot` `shutdown` |
| Users | `user [list\|add\|remove\|password\|switch]` `whoami` `id` `sudo` `chown` |
| Rights of programs | `allow [PROGRAM everything\|offline\|online\|PLACE... \| -d PROGRAM]` |
| Files | `ls` `cd` `pwd` `cat` `mkdir` `rmdir` `rm` `cp` `mv` `touch` `chmod` `stat` `find` `du` `df` `ln` `readlink` `realpath` `tree` `mktemp` `truncate` `split` `edit` `nano` `less` |
| Text | `echo` `printf` `head` `tail` `wc` `grep` `sed` `sort` `uniq` `cut` `tr` `tac` `rev` `nl` `fold` `paste` `comm` `cmp` `diff` `strings` `shuf` `yes` `factor` `tee` `xargs` `seq` `hash` `base64` `hexdump` |

```bash
ls -la /etc | sort | head -5
for i in 1 2 3; do echo "line $i" >> /tmp/list; done
grep -n 2 /tmp/list && echo found || echo missing
sys log | grep -i net | tail
curl -sI https://example.com | head -1
dns gmail.com mx
```

**Using the desktop**

- Right-click the desktop for **New folder**, **New text file**, **Paste**, **Arrange icons**, **Change background** and **Settings**.
- No right button? Press and hold for a moment, hold Ctrl and click an empty place, or press the Menu key or Shift+F10. All open the same menu.
- The bar above a folder shows where you are. Click a part of it to go there, or click the empty space behind it (or press Ctrl+L) to type a path: Tab completes, Enter goes, Esc cancels.
- Right-click a title bar to minimise, maximise or close, and the terminal to copy, paste or open a tab.
- Right-click a file or folder to open, cut, copy, rename or delete it, or to see its properties. Right-click a picture to use it as the background.
- Double-click opens: folders in a window, text in MrHakEditor, PDF documents in the reader, pictures in their own window, music and films in the player.
- Drag files onto a folder to move them, or onto the trash to delete them. Right-click a file in the trash to restore it.
- What is on the desktop is in `~/Desktop`, so files made in the terminal appear there too.
- Files live in memory, so folders you create are gone after switching off, unless you [keep your files](#keep-your-files).
- **Switch off**, **Restart**, `shutdown` and `reboot` overwrite memory with random data before the computer goes off, so passwords, pages and files cannot be read from it afterwards. A bar shows how far it is. Always leave this way: holding the power button or pulling the plug skips it. What stays is the system's own code, the same at every start, and small areas that belong to the firmware. The 32-bit system only reaches, and only erases, the first 4 GB.

| Key | Does |
|---|---|
| Ctrl+Shift+N | new folder |
| Enter, F2, Del | open, rename, move to trash |
| Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+A | copy, cut, paste, select all |
| Arrows, or the first letters of a name | choose a file |
| Ctrl+L | type a path |
| Menu key, Shift+F10 | the right-click menu |

**Desktop keys**

| Key | Does |
|---|---|
| Windows key | menu; just type to search |
| PrtSc, Alt+PrtSc | picture of the screen, or of the window in front |
| Shift+PrtSc, Windows+Shift+S | picture of a part: drag over it, or click a window |
| Windows+V | what you copied before: choose one to paste it |
| Windows+N, or click the clock | calendar and notices |
| Ctrl+T, Ctrl+D | open a tab, close it |
| Ctrl+Tab, Alt+1 to Alt+8 | go to another tab |
| Alt+Tab | list of the open windows while Alt is held: Tab and the arrows move on, Shift+Tab goes back, Esc leaves it |
| Alt+F4 | close the window |
| Windows+Tab | the same list, and it stays until you choose |
| Windows+D | show the empty desktop, and the windows again |
| Windows+Left, Right | put the window on one half of the screen |
| Windows+Up, Down | as large as possible; back, then away |
| Windows+E, T, R, B, I, L | files, terminal (T and R), browser, settings, lock |
| F11 | full screen |
| Ctrl+Shift+Esc | task manager (or click the CPU and RAM gauges at the bottom right) |
| Ctrl+Alt+L | lock (asks for a password once `user password` has set one) |
| Shift+Page Up, Page Down, wheel | look back |

**Lock keys.** Caps Lock and Num Lock switch their lights on the keyboard. Num Lock is on at the start, so the number pad types numbers; without it, or with Shift, its keys are the arrows, Home, End, Page Up, Page Down and Del.

**Touchpad**

| Fingers | Does |
|---|---|
| One: move, tap, tap and then hold | the pointer, a click, drag. At the edge of the pad, lift the finger, put it down again at once and drag on |
| Two: up or down | scroll |
| Two: tap, or press the pad | right click |
| Two: left or right | forward and back in the browser and in folders |
| Two: apart or together | larger and smaller |
| Three: left or right | the list of windows, like Alt+Tab; lifting them chooses |
| Three: up | the list, and it stays |
| Three: down | show the empty desktop, and the windows again |
| Three: tap | middle click |

This needs a pad that tells where the fingers are: Synaptics and Elan pads at the PS/2 port, and precision touchpads on an I2C bus of an Intel or AMD chipset. `sys devices` and Settings, Mouse, say what was found. Any other pad works as a plain mouse. Tapping and the direction of scrolling can be changed in Settings, Mouse. If the pointer does not move any more, choose the safe start in the start menu, or add `mrhakos.nopad` to the `multiboot2` line: then a pad at the PS/2 port stays a plain mouse. `sys log` has lines with `[touch]` that say how far it got.

**Bluetooth keyboards and mice.** Open Settings, Bluetooth, and switch it on. Switch on the pairing mode of the device, press Search, then Pair. For a keyboard a number appears: type it there and press Enter. The device then connects by itself whenever you use it. After switching off it is forgotten, unless you use the [encrypted storage](#keep-your-files). In the terminal: `bluetooth on`, `bluetooth search`, `bluetooth pair NUMBER`, `bluetooth forget NUMBER`.

- Only devices with Bluetooth Low Energy work. Most made since about 2015 have it; headphones and older keyboards don't.
- The adapter uses a made-up address. It is new at every start until something is paired, and stays the same for paired devices, or they would not know this computer.
- A Bluetooth keyboard works only once MrHakOS runs and, with the storage, only after you have typed its password. Keep another one at hand for that.

**Keys:** Tab completes, the right arrow takes the grey suggestion, Up/Down walk the history, Ctrl+R searches it, Ctrl and `+` or `-` changes the size of the letters, PgUp/PgDn scroll, Ctrl+C stops a command, Ctrl+L clears.

**The shell supports** quotes, `$VAR`, `${VAR:-default}`, `$?`, `$(...)`, `*` and `?`, `|`, `>`, `>>`, `<`, `2>`, `2>&1`, `&&`, `||`, `;`, `&`, `if`, `case`, `for`, `while`, functions, `( )`, `{ }`, aliases and script files. Ctrl+Z stops a command; `jobs`, `fg`, `bg`, `kill` and `wait` control it.

**Users.** You start as `user`; `sudo COMMAND` runs one command as root. File permissions and root-only commands are enforced by the commands themselves. The system itself runs in kernel mode, so this protects against mistakes, not against a bug in the system. The browser of the 64-bit system is apart: it runs in a [closed process](#what-the-browser-may-reach).

## Programming, and other programs for Linux

The 64-bit system runs programs made for Linux. They come unchanged from [Alpine Linux](https://alpinelinux.org) 3.25:

```bash
sudo pkg install gcc g++ python3 rust cargo    # or: go nodejs npm bash git make vim ...
pkg search editor                              # find others
pkg list                                       # what is installed
sudo pkg remove rust
```

**Settings → Programs** installs the usual ones with a click. Then they work as on any Linux:

```bash
gcc -O2 hello.c -o hello && ./hello
g++ -std=c++20 hello.cpp -o hello && ./hello
python3 script.py
rustc hello.rs && ./hello
cargo new demo && cd demo && cargo run
```

**Scripts.** `sh FILE` runs a script in the system's own shell, and so does `./FILE` after `chmod +x FILE` when it starts with `#!/bin/sh`. For arrays, `[[ ]]` and the rest of Bash, install `bash`. Scripts for Python and others work by their first line too, for example `#!/usr/bin/env python3`.

**What to know**

- Programs live in memory. They are gone after switching off, and downloaded again when you want them, unless you [keep your files](#keep-your-files). Python takes 35 MB, GCC 190 MB, Go 380 MB and Rust about 700 MB.
- The list of packages is accepted only with Alpine's signature, and every package has to match the list.
- An installed program comes before a command of the system with the same name, such as `nano`. Commands that control the system stay its own.
- With `tor on`, programs reach the internet through Tor or not at all. Names are looked up by the system, encrypted or through Tor.
- A program can offer a service, such as `python3 -m http.server 8000`. Only programs on this computer reach it, with `http://127.0.0.1:8000` in the browser or `curl`; from the network nobody gets in.
- Not possible: programs with windows of their own, sockets as files (`tmux`), UDP other than name lookups, debuggers, and hard links (you get a copy). `ps` shows the programs of the same start; for all of them there is the task manager.
- Programs run in user mode, each with memory of its own, and their threads on all cores of the processor.
- `/etc/pkg.conf` can name another Alpine mirror in its first line.

### What a program may reach

A program from the internet does not get all your files. Open to it are:

- the folder you start it in. In your home folder itself, that is the files lying there, not the folders
- the files and folders you name on its command line, and the folder the program lies in
- what it makes itself
- the files of the system, to read, `/tmp`, and the settings of programs (names in your home folder that begin with a dot)
- the network

Closed are your other files and folders, USB sticks, the trash, keys and passwords (`.ssh`, `.gnupg`, `.git-credentials` and others) and the known Wi-Fi networks. This also holds with `sudo`. If a program asked for something closed, a line says so when it ends:

```text
python3 was kept out of /home/user/Documents. Only if you trust it with that: allow python3 /home/user/Documents
```

| Command | What it does |
|---|---|
| `allow` | Show what you opened |
| `allow git ~/.ssh` | Open a file or folder to a program |
| `allow python3 everything` | No limits |
| `allow gcc offline` | No network, for the program and all it starts. `online` takes it back |
| `allow -d python3` | Back to the usual |

A rule for `python3` holds for every Python script started with `python3 FILE`. A script started by its own name (`./FILE`) has its own rules. The rules are forgotten when you switch off, unless you [keep your files](#keep-your-files).

What this does not stop: a program can send what it may read over the network, and it can change the settings of other programs. **Shell scripts** that the system's own shell runs, and the commands of the system, have all your rights. Read a script before you run it.

## Settings and task manager

Open **Settings** from the dock, the menu or a right click on the desktop.

| Page | What you can change |
|---|---|
| Appearance | dark or light, colour, background, animations, size of the letters in the terminal |
| Sound | loudness, silence, system sounds |
| Network | see the connection, open the Wi-Fi list, encrypted name lookups |
| Privacy | Tor for everything, a new identity at every start or always the same |
| Mouse | speed of the pointer, left and right swapped, press and hold for the menu |
| Power | brightness, battery, what closing the lid and the power button do |
| Date and time | time zone |
| Your account | set or change the password, lock the screen |
| Programs | install languages and tools |
| About | version, processor, memory, screen |

Settings last until you switch off, like everything else, unless you [keep your files](#keep-your-files).

### Battery, brightness and sleep

- The bar shows the battery of a laptop. A click opens a panel with the time that is left and the brightness. Warnings come at 15, 7 and 3 percent.
- **Brightness:** the panel, Settings, Power, `power light 60`, the Windows key with `+` or `-`, and on many laptops the keys made for it.
- **Sleep:** close the lid, or choose it at the power sign or with `power sleep`. The screen goes dark and locks, the processor rests. Opening the lid, a key, the mouse or the power button wakes it. Memory and devices stay on, so it needs more power than the deep sleep of other systems. When the battery is nearly empty, it saves what you keep and switches off.
- **The power button** saves, erases memory and switches off, like the menu. Settings, Power, can change that.
- `power` tells what was found. If the computer misbehaves, `mrhakos.noacpi` on the `multiboot2` line (the safe start has it) leaves the firmware alone.

The **Task manager** (dock, or Ctrl+Shift+Esc) shows processor, memory and network over time and lists what is running. Click a heading to sort, choose a task, and press **End task** or Del. Tasks of the system itself cannot be ended.

## MrHakEditor

Open it from the bar or the menu, double-click a text file, or type `edit FILE`. It colours C, C++, Java, Python, JavaScript, TypeScript, Rust, Go, C#, Kotlin, PHP, Ruby, Lua, Shell, Assembly, HTML, CSS, JSON, SQL, Markdown, makefiles and settings files.

**Run** saves the file and runs it in a terminal. If the language is missing, it offers to install it (64-bit system only).

| Key | Does |
|---|---|
| Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+W | new, open, save, close; Ctrl+Shift+S saves under another name |
| Ctrl+R | run |
| Ctrl+F, Ctrl+U | find; find and replace |
| Ctrl+G | go to a line |
| Ctrl+Z, Ctrl+Y | undo, redo |
| Ctrl+D, Ctrl+K | repeat the line, cut the line |
| Ctrl+/ | turn lines into a remark and back |
| Ctrl+B | show or hide the folders |
| Ctrl and `+`, `-`, `0` | size of the letters |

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

Click the network name at the bottom right ("Offline" when there is none). The panel lists the networks in range, strongest first. Choose one, type its password and press **Connect**. **Look again** searches again, and a connected network offers **Disconnect**. The arrow keys, Enter and Esc work too.

The same from a terminal:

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
| Intel 9560 | Complete driver. **Works on a real laptop** |
| Intel 3160, 3165, 3168, 7260, 7265, 8260, 8265, 9260, AX200, AX201, AX210, AX211 | Same driver. Tested with Intel's real firmware files against a model of ten of these chips, not yet on a real card |
| Broadcom, Intel before 2013, Intel Wi-Fi 7 | Recognised, but scanning and joining are not written |

It joins open and WPA2 (AES) networks at up to 54 Mbit/s. WPA3-only, company logins (802.1X), WEP and TKIP networks are refused with the reason. If the access point drops the connection, run `wifi connect` again; traffic does not move to the cable by itself.

To try an MT7921/MT7922 card of this computer in QEMU: `sudo scripts/try_wifi.sh`. Linux gets the card back afterwards.

Use the 64-bit system for these cards: the 32-bit one cannot reach a card that the firmware placed above 4 GB. While scanning, the Intel driver only listens, so it does not announce itself.

There is no driver that fits every Wi-Fi chip: each maker's chip needs its own. For any other computer, use a phone:

### Browser

```bash
browser                           # or click the menu; opens in its own window, through Tor
browser example.com
browser -d example.com            # without Tor
browser text example.com          # print a page in the terminal
```

Keys: Ctrl+L address, Ctrl+F find, Ctrl+R reload, Ctrl+D bookmark (again: remove it), Ctrl+S save the page or file, Ctrl+J downloads, Ctrl+N new identity, Ctrl+Q close, Ctrl+V paste, Tab to the next link or field, Ctrl and `+`/`-` size, middle click opens a new tab.

What it does for your privacy:

- **Tor by default**, one circuit per site. If Tor cannot connect, nothing is loaded. The **Tor** button shows the way and gives a new circuit
- **Scripts** run in an interpreter of our own that makes no machine code. All see the same computer: English, UTC, two processors, a clock that counts in steps, and drawings that come back empty. The same button also switches scripts off; Esc ends those that hang
- **Sound** only after you clicked or typed something in the page
- Public pages may not reach your own network, and what scripts store is gone on closing
- **HTTPS first**: an unencrypted page opens only if you agree
- **Advertising and trackers** from a built-in list are never contacted, nor other addresses that are plainly made for it, and the gaps they leave are closed. The **Tor**/**Direct** button lists who was not contacted. If a site does not work, switch the blocker off for it there; that lasts until you close the browser
- **Downloads** never start by themselves: a file gets a page with *Save it*, and for PDF, music and films *Save and open*. The name is made safe and never replaces another file
- Marks such as `utm_source` are cut from addresses
- **Cookies** only for the site you are on. Cookies and history live in memory and are overwritten on closing; bookmarks and downloads are files in memory
- **Through Tor or not:** the first time, the browser asks how you want to browse. Settings, Privacy changes it later; the button beside the address switches for a while. Many sites turn Tor visitors away or ask again and again whether they are robots: a button at the bottom then offers to open that one page without Tor
- Sites get no referrer. Through Tor everybody sends the description of Tor Browser; without Tor the browser says that it is MrHakOS
- **Searching:** what you type into the address line and is no address goes to a search engine. Settings, Privacy has Startpage (the results of Google, without telling Google who asks), Google, DuckDuckGo and Bing. Google often wants one tick at "I'm not a robot" first. Through Tor it is always DuckDuckGo
- **New identity** forgets everything and changes all circuits
- **Cookies:** tabs without Tor share them until you switch off or choose New identity, as in other browsers. So a site that has checked once that you are a person does not ask again in the next tab. Each tab with Tor keeps its own, and loses them when it closes

Video is H.264 with AAC sound, in MP4, also when a page delivers it in pieces.

**Chinese, Japanese, Korean and emoji.** These letters are too many to lie in the system. The first page, file name or title that has some makes the system ask; if you agree, it fetches two fonts (about 15 MB, signed by Alpine Linux, through Tor if the tab uses Tor). They stay until you switch off, or for good if you [keep your files](#keep-your-files).

What it cannot do:

- YouTube finds and plays films, but stops them after about 40 seconds, because it wants proof of a browser it knows. Other sites with such checks may refuse as well
- VP9, AV1, HEVC, Opus and copy-protected video; WebGL, service workers; WebAssembly works, but without its extensions for SIMD, threads and exceptions; scripts cannot read back what they drew on a canvas, which keeps sites from recognizing the computer by it. What pages keep in IndexedDB is gone when the page closes
- Fonts that pages bring with them, and emoji of several people at once (you see the first one)
- YouTube turns most Tor addresses away; the browser says so and offers a direct connection. Twitch shows channels but not its home page, and eBay and the New York Times turn the browser away
- Onion sites that need a key

Its TLS looks different from Tor Browser's, so an attentive site can tell that you use MrHakOS. Nobody has audited it: if your safety depends on it, use Tor Browser.

#### Developer tools

Press **F12** or **Ctrl+Shift+I**, or click `</>` beside the address.

| Tab | What it does |
|---|---|
| Console | Messages and errors of the page. Type JavaScript; `$0` is the chosen element |
| Elements | The tree of the page with the styles of the chosen element. **Pick** chooses by pointing |
| Network | What was loaded, with status, size and time |
| Storage | Cookies and stored data |
| Source | The page as it arrived |

The panel lies over the page, so the page sees no change of its size, and it gets none of the keys or clicks that go
to the panel. Code that you run yourself in the console can of course be noticed.

### What the browser may reach

On the 64-bit system each browser tab is a process of its own, in memory of its own. If a website breaks into the browser, it is still stuck there. The system lets a tab do only this:

- draw its own window, read the keys and clicks meant for it, and play sound
- use the network. A tab with Tor can use nothing else: turning Tor off starts a new, empty tab and closes the old one
- read and change your bookmarks, list the names in Downloads, and put new files there. It cannot open, change or replace what is there already
- open a tab or a download, take the whole screen, or get what you copied, but only right after you press a key or click

A page that hangs stops only its own tab; close it and it is gone. When a tab closes, all of its memory is overwritten. A tab without Tor can still reach devices in your own network, such as your router. On the 32-bit system the browser runs inside the system, without this wall.

### Phone or USB adapter

Connect an Android phone by cable and switch on **USB tethering**. The system uses it by itself while there is no cable and no Wi-Fi; `net` shows it. The phone may use Wi-Fi or mobile data. USB Ethernet adapters that speak a standard protocol (CDC-ECM or CDC-NCM) work too. iPhones do not: they need Apple's own pairing.

Tested in QEMU with RNDIS and CDC-ECM; NCM only against made-up frames, and none of it on a real phone yet. It needs an xHCI (USB 3) controller.

### Testing UDP

On the host, before starting QEMU:

```bash
python3 tests/smoke/udp_server.py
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
python3 tests/smoke/tcp_smoke_server.py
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
python3 scripts/generate/gen_ca_roots.py > src/net/ca_roots.inc.new && mv src/net/ca_roots.inc.new src/net/ca_roots.inc
make clean all64
```

### Expected `net` output (QEMU)

```
  Connection    Ethernet (RTL8139), connected
  Address       10.0.2.15/24, automatic
  Router        10.0.2.2
```

## Real Hardware & GRUB Boot

### Laptop / desktop with a Realtek Gigabit NIC

MrHakOS includes a descriptor-ring driver for RTL8111/RTL8168/RTL8169 chipsets (PCI vendor `10ec`, device `8168`). The driver is polled (not interrupt-driven). It reads the MAC address from the NIC, detects link state, and handles DHCP.

Boot using GRUB Multiboot2 (see below). Then inside MrHakOS:

```bash
net       # should show RTL8169, connected, and an address
ping 192.168.1.1   # your router
```

RTL8125 and Intel cards have drivers too. The RTL8125 driver was only tested against a model of the chip; of the Intel ones the 82540, 82574 and 82576 were tested in virtual machines, the others follow the same documents and wait for a report from a real PC.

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

Choose the stick in the boot menu. There is no menu: it starts by itself.

| Computer | What starts |
|---|---|
| UEFI, 64-bit | `src/boot/uefi_loader.cpp`, in the panel's own resolution |
| Legacy BIOS | GRUB, hidden; it picks the 64-bit or 32-bit kernel for the processor |
| UEFI, 32-bit | GRUB |

If something goes wrong, press Esc just as it starts (UEFI) or hold Shift (BIOS). That shows a safe start without USB and network. With Secure Boot on there is no menu: Esc makes the safe start at once.

#### Secure Boot

The releases start with Secure Boot on. The first time, your PC doesn't know the key of MrHakOS and shows a blue page:

1. "Verification failed: Security Violation": press Enter.
2. "Press any key to perform MOK management": press a key within 10 seconds.
3. Choose **Enroll key from disk**, then **MRHAKOS**, then **mrhakos.cer**.
4. Choose **Continue**, **Yes** and **Reboot**.

That is needed once for each PC, and it also counts for an installed system and its updates. From then on your PC starts everything signed with this key, until you reset the keys in its firmware setup. `sys security` shows whether Secure Boot is on.

- Some PCs only accept systems from Microsoft at first. Their firmware setup has a switch such as "Allow Microsoft 3rd party UEFI CA".
- The check covers the file with the 64-bit system. It does not cover a PC with a 32-bit UEFI or a BIOS.
- An image you build yourself has no signature unless you make a key: `make secureboot-key`, then `make usb-image`. Without one, switch Secure Boot off.

`make release-iso` makes the same thing as `bin/mrhakos.iso`, which also starts from a CD, real or virtual. That is the file attached to the releases. Written to a stick byte by byte it equals the stick image, and the system can be installed from it. In Rufus choose "DD image" mode. Started as a CD, `mrhak install` gets the system from the network.

There is also an older kind of ISO, made by GRUB's own tool. It cannot install the system:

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

### Install on a hard disk, and update

On the welcome page you have the choice: type a name and a password for this session, **Skip**, or **Install on this
computer**. The installer shows the disks, and you have to type `ERASE` before anything is written. **The whole disk is
erased.** Then take the stick out and restart.

| Command | |
|---|---|
| `mrhak` | Version, and how it was started |
| `sudo mrhak disks` | The disks, and which version is on them |
| `sudo mrhak install [DISK]` | Install; asks for the disk and for confirmation |
| `sudo mrhak update [DISK]` | Get the newest version and save it on the disk. `--force` also takes an older one |

- Only the system is on the disk. Everything you do stays in memory and is forgotten, unless you [keep your files](#keep-your-files).
- An update leaves the encrypted storage alone. Installing anew destroys its keys, and with them everything in it.
- What was on the disk before is overwritten only where the system lies now. Special programs could still find old
  files in the rest. Erase the disk with other tools first if that matters.
- Updates are signed. A damaged or foreign one is refused, and nothing is changed.
- If the power fails during an update, the computer starts the old or the new version, whichever was complete.

### Keep your files

Without your doing, everything is forgotten when the computer is switched off. If you want to keep things, tick **Keep my
files on this stick, encrypted** on the welcome page (the Tab key reaches it, the space bar ticks it), or type `sudo keep on`
later. It needs a password of 8 letters or more, and MrHakOS on a stick or disk of 256 MB or more.

| Command | |
|---|---|
| `keep` | Whether something is kept, where, and when it was last saved |
| `sudo keep on` | Make the storage. Its password becomes the password of the user |
| `sudo keep open` | Unlock it, when the welcome page was passed with **Go on without** |
| `sudo keep save` | Save now. `--anyway` also when a part of the storage could not be read, and gives that part up |
| `sudo keep off` | Erase the storage |

- **Kept:** all files, settings, Wi-Fi passwords, users and installed programs. **Not kept:** `/tmp`, the history of the
  terminal, and the history and cookies of the browser.
- Changes are saved once a minute and when you switch off or restart. If saving fails, for example because the stick was
  pulled out, MrHakOS says so before it switches off. In text mode, without a desktop, only `keep save`, `shutdown` and
  `reboot` save.
- The storage lies on the stick or disk the computer was started from, behind the system. When you start from a stick, the disks
  inside the computer are not touched, not even to look for a storage. When you start from a disk, a few sectors of each disk inside are read for that.
- All files are in memory while you work, so what you keep has to fit there too.
- Changing the password (Settings, Your account, or `user password`) changes it for the storage as well.
- **What it protects:** whoever finds the stick or the computer switched off learns that there is a storage and how large it is, and
  nothing else. It does not protect against somebody who changes the system on the stick while you are away and waits for
  you to type the password, or puts back an older copy of the storage. A forgotten password cannot be replaced.
- `mrhakos.nokeep` on the `multiboot2` line, which the safe start has, does not look for a storage at all.

### USB sticks

Plug one in, before or after the start: it appears at the left in Files, and in the terminal below `/media`. FAT12, FAT16, FAT32
and exFAT work, with or without partitions, up to four at once.

- Dragging to or from a stick copies. Cut and paste moves.
- The trash is in memory, so deleting on a stick asks first and is for good.
- Changes are written within a few seconds. **Before you pull a stick out, click the arrow beside its name** or type `stick eject NAME`.
  Switching off and going to sleep write what is left too.
- `stick` shows the sticks and how much room they have.
- A file is held in memory while it is copied or open, so it must fit there. On FAT, files end at 4 GB.
- Links and rights cannot be kept on a stick, and names cannot have `: * ? " < > |` in them.
- The stick the system started from is not shown.

### Music and films

Double-click a song or a film. The player shows the other songs of the folder at the right and goes on with the next one by itself, also behind other windows. Closing it stops the music.

| Keys | What they do |
|---|---|
| Space | play or pause |
| Left, Right / PgUp, PgDn | 5 seconds / one minute back or on |
| Up, Down, M | louder, quieter, silent |
| N, P | next one, the one before |
| F or F11, Esc | full screen, and back; a double-click on a film does the same |
| R, L | this one again and again; show or hide the list |

- The keys for play, next, before and stop of a keyboard work too, whatever window is in front. So do its keys for loudness and brightness, on USB keyboards as well.
- Music: MP3, FLAC, M4A, AAC and WAV. Films: MP4, M4V and MOV with H.264 pictures and AAC sound.
- Not yet: Ogg, Opus, WMA, MKV, WebM, AVI, H.265 and AV1.
- A file is held in memory while it plays, so it must fit there.
- In the terminal, `play FILE` does without a window.

### PDF documents

Double-click a PDF, or press the Windows key and type its name.

| Keys | What they do |
|---|---|
| arrows, PgUp, PgDn, Space, Home, End | move |
| Ctrl and + or -, Ctrl+wheel, Ctrl+0 | larger, smaller, 100 % |
| Ctrl+G | go to a page |
| Ctrl+F, then Enter or Shift+Enter | search, next place, place before |
| drag, double-click, three clicks | choose text, a word, a line |
| Ctrl+A, Ctrl+C | choose everything, copy |

- The button at the left shows the contents, if the document has any.
- A link into the web opens in the browser, after you click it. The document itself cannot load anything or run scripts.
- A document with a password asks for it.
- JBIG2 pictures with Huffman codes, which almost no scanner writes, show as a grey box, and a note says so.

### Search, screenshots, copied texts and notices

- **Search:** press the Windows key and type. Enter opens the first result, the arrows choose another. It finds programs, pages of
  Settings, and names of files and folders in your home folder and on USB sticks. A command can be run in the terminal, and the last line
  searches the web with DuckDuckGo through Tor. What you type goes out only when you choose that line.
- **Screenshots** are saved as PNG files in Pictures.
- **Copied texts:** the last 12 stay in memory until you switch off, or press **Forget all**. A password you copied is among them.
- **Notices:** a dot at the clock means there is something new. `notify TEXT` shows a notice of your own: `make; notify "It is built"`.

### USB Keyboard on Real Hardware

If the keyboard is unresponsive after GRUB boot, MrHakOS has a fallback polling path. `sys devices` counts the key events of both paths.

If both are 0, enter your BIOS/UEFI setup and enable **USB Legacy Support**, **Legacy USB Keyboard**, or **CSM/Legacy Boot**.
