# Learning with MrHakOS

This is a whole operating system in about 90,000 lines, small enough to follow any question to the end. You need some C++; you do not need to know about kernels.

Set up first: [Building](BUILDING.md), then `make run64-net`. Run `make ide` once, so that an editor with clangd can jump to definitions.

## The tour

Each stop has something to read, something to try, and a small exercise. Undo an exercise with `git checkout .`.

### 1. The first instructions
**Read** [`src/boot/bootloader64.asm`](../src/boot/bootloader64.asm): 512 bytes from a cold PC to 64-bit mode.
**Try** `make all64` and look at the last two bytes of the first sector: `xxd -s 510 -l 2 bin/mrhakos64.img`.
**Exercise** Why are they `55 aa`? Change them and see what the firmware does.

### 2. The kernel starts
**Read** `kernel_main` in [`src/kernel/kernel.cpp`](../src/kernel/kernel.cpp).
**Try** `sys log` in the terminal: every step has left a line.
**Exercise** Add your own line with `Serial::writeString` and find it in the log.

### 3. A command
**Read** `cmdUname` in [`src/shell/unix.cpp`](../src/shell/unix.cpp), and how [a new command](../src/shell/README.md#a-new-command) is made.
**Exercise** Write `hello`, then let it greet the user by name (`shellGet("USER")`).

### 4. Memory
**Read** [`src/kernel/heap.hpp`](../src/kernel/heap.hpp) and the beginning of `heap.cpp`.
**Try** `free`, then `head -c 100000000 /dev/zero > big`, `free`, `rm big`, `free`.
**Exercise** Where does the memory of a removed file go? Follow `rm` to `kfree`.

### 5. Tasks and interrupts
**Read** [`src/kernel/task.hpp`](../src/kernel/task.hpp), then `isr_timer_handler` in `interrupts.cpp`.
**Try** `sleep 30 &`, `jobs`, `ps`, `sys busy`.
**Exercise** Write a command that starts a task which prints a line every second, and ends with Ctrl+C.

### 6. When something goes wrong
**Read** [`src/kernel/fault.cpp`](../src/kernel/fault.cpp).
**Exercise** Let your command write to address 0. What happens to the command, and what to the system? Why the difference?

### 7. A packet
**Read** the ICMP part of [`src/net/inet.cpp`](../src/net/inet.cpp), then `cmdPing` in `nettools.cpp`.
**Try** `ping 10.0.2.2` in QEMU.
**Exercise** Follow one echo request from the command to the card in `network.cpp`.

### 8. HTTPS
**Read** [`src/net/web.cpp`](../src/net/web.cpp) and `tls.cpp`, and SHA-256 in `crypto.cpp` beside its standard (FIPS 180-4).
**Try** `curl -v https://example.com`, and `curl https://expired.badssl.com`, which has to fail.
**Exercise** Which function refuses the expired certificate?

### 9. A window
**Read** `sounds()` in [`src/desktop/apps.cpp`](../src/desktop/apps.cpp): one function draws the page and also knows what was clicked.
**Exercise** Add a switch to a page of Settings that is still there after a restart with the encrypted storage. (`settings.cpp`)

### 10. A web page
**Read** [`src/browser`](../src/browser/README.md): `html.cpp`, then how `css.cpp` finds the rules for one element.
**Try** F12 in the browser: the developer tools show tree, styles and requests.
**Exercise** Find a page that looks wrong, and find out which part is to blame. That is a real contribution.

### 11. A wall
**Read** [`src/cage/cage.hpp`](../src/cage/cage.hpp), then `answer` in `cage.cpp`.
**Exercise** Pick one call and list what an attacker could send. Is all of it checked?

## Where to look things up

- [OSDev Wiki](https://wiki.osdev.org/) — the single best resource for OS development on x86
- [Intel 64 and IA-32 Architectures Software Developer Manuals](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html) — authoritative reference for all CPU behavior
- [AMD64 Architecture Programmer's Manual](https://www.amd.com/en/support/tech-docs) — useful complement for 64-bit specifics
- [Realtek RTL8139 Programming Guide](https://web.archive.org/web/20200416023534/http://www.cs.usfca.edu/~cruse/cs326f04/RTL8139_ProgrammersGuide.pdf) — datasheet for the QEMU NIC driver
- [Writing a Simple Operating System from Scratch (Nick Blundell)](https://www.cs.bham.ac.uk/~exr/lectures/opsys/10_11/lectures/os-dev.pdf) — good starting point for bootloader + protected mode
- [USB, xHCI](https://www.intel.com/content/www/us/en/io/universal-serial-bus/extensible-host-controler-interface-usb-xhci.html) and [ACPI](https://uefi.org/specifications), for the drivers
- [RFC 9293](https://www.rfc-editor.org/rfc/rfc9293) (TCP) and [RFC 8446](https://www.rfc-editor.org/rfc/rfc8446) (TLS 1.3)
- [HTML](https://html.spec.whatwg.org/), [ECMAScript](https://tc39.es/ecma262/), for the browser

> [!NOTE]
> Learning from the code is what it is public for. Copying it into another project is not allowed: see the [license](../LICENSE).
