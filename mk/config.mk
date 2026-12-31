# The tools, the names of the results and the limits of the disk image.
#
# Works with either an OSDev i686-elf toolchain or Kali/Debian's
# i686-linux-gnu cross toolchain.

BUILD_DIR := bin
SRC_DIR   := src

# Prefer the freestanding OSDev toolchain when installed, otherwise fall back
# to Kali/Debian package names installed by gcc-i686-linux-gnu/g++-i686-linux-gnu.
I686_PREFIX := $(if $(shell command -v i686-elf-g++ 2>/dev/null),i686-elf,$(if $(shell command -v i686-linux-gnu-g++ 2>/dev/null),i686-linux-gnu,i686-elf))

# With no i686 cross GCC at all (e.g. stock Arch), clang/lld build the 32-bit
# kernel too, so no extra toolchain is needed.
ifneq ($(shell command -v $(I686_PREFIX)-g++ 2>/dev/null),)
CC      = $(I686_PREFIX)-gcc
CXX     = $(I686_PREFIX)-g++
LD      = $(I686_PREFIX)-ld
OBJCOPY = $(I686_PREFIX)-objcopy
else
I686_PREFIX := clang
# The kernel never enables SSE, which clang would otherwise use by default.
CC      = clang -target i686-elf -march=i686 -mgeneral-regs-only
CXX     = clang++ -target i686-elf -march=i686 -mgeneral-regs-only -Wno-new-returns-null
LD      = ld.lld
OBJCOPY = llvm-objcopy
endif
AS      = nasm

X64_CXX     = clang++
X64_LD      = ld.lld
X64_OBJCOPY = llvm-objcopy

QEMU32 = qemu-system-i386
QEMU64 = qemu-system-x86_64
QEMU_SENDKEYS := tests/smoke/qemu_sendkeys.py
SMOKE_COMMANDS := help\nmkdir docs\ntouch hello.hak\necho hello > hello.hak\ncat hello.hak | tee /dev/ttyS0\nls\n
# Smoke tests follow the serial log instead of sleeping: $(WAIT_LOG) FILE REGEX SECONDS
WAIT_LOG := python3 tests/smoke/wait_log.py

BOOT_SRC     := $(SRC_DIR)/boot/bootloader.asm
BOOT64_SRC   := $(SRC_DIR)/boot/bootloader64.asm
LONGBOOT_ASM := $(SRC_DIR)/boot/longmode_boot.asm

BOOT_BIN      := $(BUILD_DIR)/boot.bin
KERNEL_ELF    := $(BUILD_DIR)/kernel.elf
KERNEL_BIN    := $(BUILD_DIR)/kernel.bin
KERNEL_PACK   := $(BUILD_DIR)/kernel.pack
KERNEL64_PACK := $(BUILD_DIR)/kernel64.pack
IMAGE_FILE    := $(BUILD_DIR)/mrhakos.img
BOOTABLE_BIN  := $(BUILD_DIR)/mrhakos-bootable.bin
BOOT64_BIN    := $(BUILD_DIR)/boot64.bin
KERNEL64_ELF  := $(BUILD_DIR)/kernel64.elf
KERNEL64_BIN  := $(BUILD_DIR)/kernel64.bin
IMAGE_FILE_64 := $(BUILD_DIR)/mrhakos64.img
GRUB_ISO      := $(BUILD_DIR)/mrhakos-grub.iso
GRUB_ISO_SHA  := $(GRUB_ISO).sha256
GRUB_SECUREBOOT_EFI := $(BUILD_DIR)/secureboot/efi-signed.img
LONGBOOT_ELF  := $(BUILD_DIR)/mrhakos-longmode.elf
UEFI_LOADER   := $(BUILD_DIR)/BOOTX64.EFI
LONGBOOT_OBJ  := $(BUILD_DIR)/longmode_boot.o
LONGBOOT_LD   := $(SRC_DIR)/boot/longmode_boot.ld
# Staging directory for assembling the GRUB ISO tree. A previous "sudo make iso"
# can leave this owned by root, so a normal user can no longer delete or write it
# and the build fails with "rm: Permission denied". If that is the case, fall
# back transparently to a user-writable directory so "make iso" still works
# without sudo. Tidy the stale one up any time with: sudo rm -rf bin/grub-isodir
GRUB_ISODIR   := $(shell d='$(BUILD_DIR)/grub-isodir'; if [ -e "$$d" ] && [ ! -w "$$d" ]; then echo "$$d-user"; else echo "$$d"; fi)
GRUB_MENU_CFG := $(BUILD_DIR)/41_mrhakos
SECUREBOOT_SIGN_SCRIPT := scripts/build/sign_secureboot_iso.sh
OVMF_PATHS    := /usr/share/OVMF/OVMF_CODE.fd /usr/share/ovmf/OVMF.fd /usr/share/qemu/OVMF.fd
OVMF_FD      := $(firstword $(wildcard $(OVMF_PATHS)))

DISK_IMAGE_SIZE_BYTES := 33554432
SECTOR_SIZE       := 512
# The boot sector reads the packed kernel in pieces of 64 sectors and has the BIOS move
# them to 6 MiB. On the disk it ends before the firmware directory (FIRMWARE_DIR_SECTOR =
# 4112, see firmware.hpp / scripts/build/embed_firmware.py). It unpacks to 1 MiB.
# No more than 4096: the boot sector maps 2 MiB there, and has a room of 2 MiB there.
KERNEL_SECTORS_32 := 4096
KERNEL_SECTORS_64 := 4096

KERNEL_MAX_32     := $(shell expr $(KERNEL_SECTORS_32) \* $(SECTOR_SIZE))
KERNEL_MAX_64     := $(shell expr $(KERNEL_SECTORS_64) \* $(SECTOR_SIZE))
