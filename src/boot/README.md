# Boot: from the firmware to the kernel

What runs before the kernel. There are three ways in, and all end at `kernel_main` in [`../kernel/kernel.cpp`](../kernel/kernel.cpp):

- **UEFI** (nearly every PC today): the firmware starts `uefi_loader.cpp`, which contains the whole 64-bit kernel.
- **BIOS, from a disk image** (what `make run64` starts): one sector of 512 bytes loads the packed kernel, which unpacks itself.
- **GRUB**, on sticks started by a BIOS: it loads the 32-bit kernel, or `longmode_boot.asm` with the 64-bit one inside.

**Start reading at** `bootloader64.asm`. It is short, and every step has a comment.

| File | What it does |
|---|---|
| `bootloader.asm` | The boot sector for 32-bit: loads the packed kernel, switches to protected mode |
| `bootloader64.asm` | The same for 64-bit: builds the first page tables and switches to long mode |
| `unpack.asm`, `unlzma.cpp` | Stand before the packed kernel and unpack it to 1 MiB |
| `longmode_boot.asm`, `longmode_boot.ld` | For GRUB: takes the processor from 32 to 64 bits, then starts the kernel inside it |
| `uefi_loader.cpp` | The program for UEFI: finds the screen and the memory, leaves the firmware, starts the kernel. It is what Secure Boot checks |

## Good to know

- A boot sector has 510 bytes for everything. If you add to one, `make` tells you when it is too long.
- The packed kernel may be 2 MiB (`KERNEL_SECTORS` in `mk/config.mk`); the boot sector's page tables and its room in memory depend on that.
- All loaders hand over the same thing: a list in the format of Multiboot2 with the memory, the screen and words like `mrhakos.nousb`.

## Secure Boot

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

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
