# Building, starting, debugging

## Tools

On Linux; `make doctor` says what is missing.

| Tool | For |
|---|---|
| NASM, Clang, LLD, llvm-objcopy | both systems. With an `i686-elf` or `i686-linux-gnu` GCC, the 32-bit one is built with that |
| Python 3 | packing, and the tests |
| QEMU | starting it in a window, and the tests |
| GRUB (grub-mkimage), mtools, dosfstools | the USB stick and the ISO |
| sbsign, openssl | only for signing with a key of your own ([Secure Boot](../src/boot/README.md#secure-boot)) |

Debian, Ubuntu and Kali:

```bash
sudo apt-get update
sudo apt-get install -y \
    nasm qemu-system-x86 \
    clang lld llvm \
    gcc-i686-linux-gnu g++-i686-linux-gnu binutils-i686-linux-gnu \
    grub-pc-bin grub-common xorriso python3
```

Arch: `sudo pacman -S nasm clang lld llvm python qemu-desktop grub mtools dosfstools`

On Windows use WSL 2 with one of these.

## Targets

`make` alone lists the important ones.

| Target | What it does |
|---|---|
| `make run64`, `make run32` | build and start in a window; `run64-net` and `run32-net` with a network card |
| `make all64`, `make all32` | only build: `bin/mrhakos64.img`, `bin/mrhakos.img` |
| `make test` | start both systems and check what commands answer: [tests](../tests/README.md) |
| `make smoke`, `make smoke64-net` ... | the older quick tests with screenshots (`mk/smoke.mk`) |
| `make wifi-firmware` | copy the files for Wi-Fi and Bluetooth cards from this Linux into `firmware/` |
| `make usb-image` | `bin/mrhakos-usb.img`, for a stick that starts on UEFI and BIOS |
| `make release-iso` | `bin/mrhakos.iso`, the same that also starts as a CD |
| `make secureboot-key` | a key of your own for Secure Boot |
| `make ide` | `compile_flags.txt` for editors with clangd |
| `make check-docs` | are the READMEs complete, do their links work? |
| `make clean` | delete `bin/` |

How the build is made: the `Makefile` includes the files in `mk/`. **A new `.cpp` file is built without any entry.** Only its flags may need one, in `mk/sources.mk`.

## On a real PC

> [!CAUTION]
> This erases everything on the stick.

```bash
make wifi-firmware
make usb-image
lsblk -o NAME,SIZE,MODEL,TRAN
sudo python3 scripts/write_usb.py /dev/sdX bin/mrhakos-usb.img
```

More about starting it: [User guide](USER-GUIDE.md#real-hardware--grub-boot).

## Debugging

- **The log.** `sys log` in the system, or the serial port: `make run64-net` shows it in the terminal. Write to it with `Serial::writeString`.
- **A crash** names an address. `llvm-addr2line -f -e bin/kernel64.elf ADDRESS` says which function that is.
- **Something stutters.** `sys busy` lists the longest times in which one task let no other run.
- **The start stops.** Words for the boot line leave parts out: `mrhakos.nousb`, `mrhakos.nonet`, `mrhakos.nosound`, `mrhakos.nogpu`, `mrhakos.nopad`, `mrhakos.nokeep`, `mrhakos.noacpi`, `mrhakos.onecore`, `mrhakos.nofb` (text only).
- **QEMU's monitor** (Ctrl+Alt+2): `info registers`, `info mem`, `x /10i $rip`.
- **GDB:** start QEMU with `-s -S`, then `gdb bin/kernel64.elf -ex 'target remote :1234'`.
- **Parsers** are best tested as a normal program with `-fsanitize=address,undefined` and damaged input. See `tests/bluetooth/keys.sh` for how to take one file out of the kernel.

## Publishing a release

Only the author can do this: it needs the key that belongs to `UPDATE_KEY` in `install.cpp`.

1. Raise `MRHAKOS_VERSION` in `src/kernel/kernel.hpp`.
2. Build and pack:

```bash
make usb-image release-iso
python3 scripts/build/make_update.py bin/mrhakos-usb.img KEY.pem OUTPUT_DIRECTORY   # needs python-cryptography
```

3. Attach `mrhakos.sys`, `mrhakos.sig` and `mrhakos.iso` to the newest GitHub release. Installed systems get the first two by themselves with `mrhak update`.

The keys must never get into the repository. Keep a copy of them: without the first, installed systems accept no further updates.
