# MrHakOS Makefile - 32-bit + 64-bit
# Works with either an OSDev i686-elf toolchain or Kali/Debian's
# i686-linux-gnu cross toolchain.

BUILD_DIR := bin
SRC_DIR   := src

# Prefer the freestanding OSDev toolchain when installed, otherwise fall back
# to Kali/Debian package names installed by gcc-i686-linux-gnu/g++-i686-linux-gnu.
I686_PREFIX := $(if $(shell command -v i686-elf-g++ 2>/dev/null),i686-elf,$(if $(shell command -v i686-linux-gnu-g++ 2>/dev/null),i686-linux-gnu,i686-elf))

CC      = $(I686_PREFIX)-gcc
CXX     = $(I686_PREFIX)-g++
LD      = $(I686_PREFIX)-ld
OBJCOPY = $(I686_PREFIX)-objcopy
AS      = nasm

X64_CXX     = clang++
X64_LD      = ld.lld
X64_OBJCOPY = llvm-objcopy

QEMU32 = qemu-system-i386
QEMU64 = qemu-system-x86_64
QEMU_SENDKEYS := scripts/qemu_sendkeys.py
SMOKE_COMMANDS := help\nmkdir docs\ntouch hello.hak\necho hello > hello.hak\ncat hello.hak\nls\n
# Wait long enough for the 10-second secure boot animation to hand off to the terminal.
BOOT_READY_WAIT := 11

# Object sources live in src/kernel and src/libc. The consolidated pattern
# rules near the bottom resolve a bare basename (the pattern stem) to its source
# through vpath, so only the few "special" sources still need a path variable.
BOOT_SRC     := $(SRC_DIR)/boot/bootloader.asm
BOOT64_SRC   := $(SRC_DIR)/boot/bootloader64.asm
LONGBOOT_ASM := $(SRC_DIR)/kernel/longmode_boot.asm

BOOT_BIN      := $(BUILD_DIR)/boot.bin
KERNEL_ELF    := $(BUILD_DIR)/kernel.elf
KERNEL_BIN    := $(BUILD_DIR)/kernel.bin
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
LONGBOOT_OBJ  := $(BUILD_DIR)/longmode_boot.o
LONGBOOT_LD   := $(SRC_DIR)/kernel/longmode_boot.ld
# Staging directory for assembling the GRUB ISO tree. A previous "sudo make iso"
# can leave this owned by root, so a normal user can no longer delete or write it
# and the build fails with "rm: Permission denied". If that is the case, fall
# back transparently to a user-writable directory so "make iso" still works
# without sudo. Tidy the stale one up any time with: sudo rm -rf bin/grub-isodir
GRUB_ISODIR   := $(shell d='$(BUILD_DIR)/grub-isodir'; if [ -e "$$d" ] && [ ! -w "$$d" ]; then echo "$$d-user"; else echo "$$d"; fi)
GRUB_MENU_CFG := $(BUILD_DIR)/41_mrhakos
SECUREBOOT_SIGN_SCRIPT := scripts/sign_secureboot_iso.sh
OVMF_PATHS    := /usr/share/OVMF/OVMF_CODE.fd /usr/share/ovmf/OVMF.fd /usr/share/qemu/OVMF.fd
OVMF_FD      := $(firstword $(wildcard $(OVMF_PATHS)))

DISK_IMAGE_SIZE_BYTES := 16777216
SECTOR_SIZE       := 512
# Bumped to fit the native TLS/Tor crypto stack plus the 802.11 data-path
# bridge and per-vendor Wi-Fi firmware opmode. The image is now a 16 MB IDE
# disk (not a floppy), so the only real constraint is that the kernel must end
# before the firmware directory sector (FIRMWARE_DIR_SECTOR = 720, see
# firmware.hpp / scripts/embed_firmware.py). The bootloader loads the kernel at
# 0x10000; 700 sectors ends near physical 0x67800, well clear of the stack.
KERNEL_SECTORS_32 := 700
KERNEL_SECTORS_64 := 700

KERNEL_MAX_32     := $(shell expr $(KERNEL_SECTORS_32) \* $(SECTOR_SIZE))
KERNEL_MAX_64     := $(shell expr $(KERNEL_SECTORS_64) \* $(SECTOR_SIZE))

OBJS := \
	$(BUILD_DIR)/entry.o \
	$(BUILD_DIR)/kernel.o \
	$(BUILD_DIR)/string.o \
	$(BUILD_DIR)/vga.o \
	$(BUILD_DIR)/terminal.o \
	$(BUILD_DIR)/interrupts.o \
	$(BUILD_DIR)/idt.o \
	$(BUILD_DIR)/filesystem.o \
	$(BUILD_DIR)/disk.o \
	$(BUILD_DIR)/firmware.o \
	$(BUILD_DIR)/serial.o \
	$(BUILD_DIR)/memory.o \
	$(BUILD_DIR)/crypto.o \
	$(BUILD_DIR)/tls.o \
	$(BUILD_DIR)/tor.o \
	$(BUILD_DIR)/spoof.o \
	$(BUILD_DIR)/pci.o \
	$(BUILD_DIR)/network.o \
	$(BUILD_DIR)/wifi_link.o \
	$(BUILD_DIR)/wireless.o \
	$(BUILD_DIR)/wireless_ath9k.o \
	$(BUILD_DIR)/wireless_iwlwifi.o \
	$(BUILD_DIR)/wireless_rtlwifi.o \
	$(BUILD_DIR)/wireless_brcm.o \
	$(BUILD_DIR)/wireless_ralink.o \
	$(BUILD_DIR)/isr.o

X64_OBJS := \
	$(BUILD_DIR)/entry64.o \
	$(BUILD_DIR)/kernel64.o \
	$(BUILD_DIR)/string64.o \
	$(BUILD_DIR)/vga64.o \
	$(BUILD_DIR)/terminal64.o \
	$(BUILD_DIR)/interrupts64.o \
	$(BUILD_DIR)/filesystem64.o \
	$(BUILD_DIR)/disk64.o \
	$(BUILD_DIR)/firmware64.o \
	$(BUILD_DIR)/serial64.o \
	$(BUILD_DIR)/memory64.o \
	$(BUILD_DIR)/crypto64.o \
	$(BUILD_DIR)/tls64.o \
	$(BUILD_DIR)/tor64.o \
	$(BUILD_DIR)/spoof64.o \
	$(BUILD_DIR)/pci64.o \
	$(BUILD_DIR)/network64.o \
	$(BUILD_DIR)/wifi_link64.o \
	$(BUILD_DIR)/wireless64.o \
	$(BUILD_DIR)/wireless_ath9k64.o \
	$(BUILD_DIR)/wireless_iwlwifi64.o \
	$(BUILD_DIR)/wireless_rtlwifi64.o \
	$(BUILD_DIR)/wireless_brcm64.o \
	$(BUILD_DIR)/wireless_ralink64.o \
	$(BUILD_DIR)/isr64.o

INCLUDES := -I$(SRC_DIR)/libc/include
# Every object depends on all headers (see the catch-all rule below). The
# explicit per-object rules only list .cpp prerequisites, so without this a
# header change (e.g. adding a class member) would leave stale objects with a
# mismatched struct layout -> stack corruption -> black screen. Rebuilds are
# cheap here, so depend coarsely on all headers rather than tracking each.
HEADERS := $(wildcard $(SRC_DIR)/libc/include/*.hpp) $(wildcard $(SRC_DIR)/libc/include/*.h)
COMMON_CXXFLAGS := -ffreestanding -Os -nostdlib -fno-exceptions -fno-rtti -fcheck-new -Wall -Wextra $(INCLUDES)
CFLAGS   := -ffreestanding -Os -nostdlib -Wall -Wextra $(INCLUDES)
CXXFLAGS := $(COMMON_CXXFLAGS)
X64_CXXFLAGS := -target x86_64-elf -D__x86_64__ $(COMMON_CXXFLAGS) -mno-red-zone -mgeneral-regs-only -Wno-new-returns-null
LDFLAGS  := -T $(SRC_DIR)/kernel/linker.ld -nostdlib
X64_LDFLAGS := -T $(SRC_DIR)/kernel/linker64.ld -nostdlib

# Prerequisite-only rule (no recipe): merges $(HEADERS) into every object's
# prerequisites so any header edit forces a recompile. Prevents stale objects.
$(OBJS) $(X64_OBJS): $(HEADERS)

.PHONY: all all32 all64 run run32 run32-net run64 run64-net run-grub run-uefi check-tools check-grub-tools doctor install-deps-help check-sizes32 check-sizes64 smoke smoke32 smoke64 smoke32-net smoke32-net-e1000 smoke64-net smoke32-tor smoke32-tor-anon smoke32-https smoke32-socks5 iso grubiso secureboot-files iso-checksum boot-report grub-menu-config grub-assets clean

all: all32

all32: $(IMAGE_FILE) $(BOOTABLE_BIN)

all64: $(IMAGE_FILE_64)

check-tools:
	@echo "=> Toolchain selection"
	@echo "   I686_PREFIX = $(I686_PREFIX)"
	@for tool in $(AS) $(CC) $(CXX) $(LD) $(OBJCOPY) $(X64_CXX) $(X64_LD) $(X64_OBJCOPY) $(QEMU32) $(QEMU64); do \
		if ! command -v $$tool >/dev/null 2>&1; then \
			echo "Missing required tool: $$tool"; \
			echo ""; \
			echo "On Kali/Debian, install the expected tools with:"; \
			echo "  sudo apt-get update"; \
			echo '  sudo apt-get install -y nasm qemu-system-x86 clang lld llvm \\'; \
			echo '      gcc-i686-linux-gnu g++-i686-linux-gnu binutils-i686-linux-gnu'; \
			exit 1; \
		fi; \
		printf '   %-24s %s\n' $$tool "$$(command -v $$tool)"; \
	done

check-grub-tools:
	@for tool in grub-file grub-mkrescue xorriso mformat mdir mcopy grub-mkstandalone; do \
		if ! command -v $$tool >/dev/null 2>&1; then \
			echo "Missing GRUB ISO tool: $$tool"; \
			echo ""; \
			echo "On Kali/Debian, install GRUB ISO tools with:"; \
			echo "  sudo apt-get update"; \
			echo "  sudo apt-get install -y grub-pc-bin grub-efi-amd64-bin grub-efi-ia32-bin xorriso mtools"; \
			exit 1; \
		fi; \
		printf '   %-24s %s\n' $$tool "$$(command -v $$tool)"; \
	done
	@if [ ! -d /usr/lib/grub/i386-pc ]; then \
		echo "Missing GRUB BIOS modules: /usr/lib/grub/i386-pc"; \
		echo "Install with: sudo apt-get install -y grub-pc-bin"; \
		exit 1; \
	fi
	@if [ ! -d /usr/lib/grub/x86_64-efi ]; then \
		echo "Missing GRUB UEFI x86_64 modules: /usr/lib/grub/x86_64-efi"; \
		echo "Install with: sudo apt-get install -y grub-efi-amd64-bin mtools"; \
		exit 1; \
	fi
	@if [ ! -d /usr/lib/grub/i386-efi ]; then \
		echo "Missing GRUB UEFI IA32 modules: /usr/lib/grub/i386-efi"; \
		echo "Install with: sudo apt-get install -y grub-efi-ia32-bin"; \
		exit 1; \
	fi

doctor: check-tools
	@echo "=> Disk image limits"
	@echo "   32-bit kernel: $(KERNEL_SECTORS_32) sectors / $(KERNEL_MAX_32) bytes"
	@echo "   64-bit kernel: $(KERNEL_SECTORS_64) sectors / $(KERNEL_MAX_64) bytes"

install-deps-help:
	@echo "Kali/Debian dependencies:"
	@echo "  sudo apt-get update"
	@echo '  sudo apt-get install -y nasm qemu-system-x86 clang lld llvm \'
	@echo '      gcc-i686-linux-gnu g++-i686-linux-gnu binutils-i686-linux-gnu \'
	@echo '      grub-pc-bin grub-efi-amd64-bin grub-efi-ia32-bin xorriso mtools sbsigntool ovmf'

run: run32

run32: all32
	@$(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -no-reboot -no-shutdown

run32-net: all32
	@$(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial stdio -no-reboot -no-shutdown

run64: all64
	@$(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -no-reboot -no-shutdown

run64-net: all64
	@$(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial stdio -no-reboot -no-shutdown

# Boot GRUB ISO with BIOS firmware (no UEFI)
run-grub: iso
	@$(QEMU64) -cdrom $(GRUB_ISO) -no-reboot -no-shutdown

# Boot GRUB ISO with UEFI firmware (OVMF). Requires ovmf package:
#   sudo apt-get install ovmf
run-uefi: iso
	@if [ -z "$(OVMF_FD)" ]; then \
		echo "ERROR: OVMF firmware not found. Install with: sudo apt-get install ovmf"; \
		exit 1; \
	fi
	@echo "=> Using OVMF: $(OVMF_FD)"
	@echo "=> Serial log: $(BUILD_DIR)/serial-uefi.log  (tail -f it in another terminal)"
	@$(QEMU64) -bios $(OVMF_FD) -cdrom $(GRUB_ISO) \
		-serial file:$(BUILD_DIR)/serial-uefi.log -no-reboot -no-shutdown

smoke: smoke32 smoke64

smoke32: all32
	@echo "=> Interactive boot smoke test: 32-bit"
	@(sleep $(BOOT_READY_WAIT); printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); sleep 2; echo 'screendump $(BUILD_DIR)/smoke32.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32.ppm
	@echo "=> Wrote $(BUILD_DIR)/smoke32.ppm"

smoke64: all64
	@echo "=> Interactive boot smoke test: 64-bit"
	@(sleep $(BOOT_READY_WAIT); printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); sleep 2; echo 'screendump $(BUILD_DIR)/smoke64.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke64.ppm
	@echo "=> Wrote $(BUILD_DIR)/smoke64.ppm"

smoke32-net: all32
	@echo "=> Network boot smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-received.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp32-received.log 8080 & server=$$!; \
	(sleep $(BOOT_READY_WAIT); printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 1; printf 'dhcp\n' | $(QEMU_SENDKEYS); sleep 12; printf 'dns example.com\n' | $(QEMU_SENDKEYS); sleep 3; printf 'arping 10.0.2.2\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping 10.0.2.2\n' | $(QEMU_SENDKEYS); sleep 2; printf 'udp 10.0.2.2 hello-from-mrhakos\n' | $(QEMU_SENDKEYS); sleep 1; printf 'tcp 10.0.2.2 8080 hello-tcp-from-mrhakos\n' | $(QEMU_SENDKEYS); sleep 4; printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-net.ppm
	@test -s $(BUILD_DIR)/serial32-net.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-net.log
	@grep -q 'DNS A reply received' $(BUILD_DIR)/serial32-net.log
	@grep -q 'ICMP echo reply received' $(BUILD_DIR)/serial32-net.log
	@grep -q 'TCP SYN-ACK received' $(BUILD_DIR)/serial32-net.log
	@grep -q 'hello-tcp-from-mrhakos' $(BUILD_DIR)/tcp32-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-net.ppm and $(BUILD_DIR)/serial32-net.log"

smoke32-net-e1000: all32
	@echo "=> Network boot smoke test: 32-bit Intel E1000 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-e1000-received.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp32-e1000-received.log 8080 & server=$$!; \
	(sleep $(BOOT_READY_WAIT); printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 1; printf 'dhcp\n' | $(QEMU_SENDKEYS); sleep 12; printf 'dns example.com\n' | $(QEMU_SENDKEYS); sleep 3; printf 'ping 10.0.2.2\n' | $(QEMU_SENDKEYS); sleep 2; printf 'tcp 10.0.2.2 8080 hello-e1000-from-mrhakos\n' | $(QEMU_SENDKEYS); sleep 4; printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-e1000-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device e1000,netdev=net0 -serial file:$(BUILD_DIR)/serial32-e1000-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-e1000-net.ppm
	@test -s $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'Intel E1000 detected' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'DNS A reply received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'ICMP echo reply received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'TCP SYN-ACK received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -q 'hello-e1000-from-mrhakos' $(BUILD_DIR)/tcp32-e1000-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-e1000-net.ppm and $(BUILD_DIR)/serial32-e1000-net.log"

smoke32-tor: all32
	@echo "=> Native Tor smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor.ppm $(BUILD_DIR)/serial32-tor.log
	@(sleep $(BOOT_READY_WAIT); printf 'tor stream\n' | $(QEMU_SENDKEYS); sleep 110; echo 'screendump $(BUILD_DIR)/smoke32-tor.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor.ppm
	@test -s $(BUILD_DIR)/serial32-tor.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-tor.log
	@grep -q 'TLS 1.3 handshake established' $(BUILD_DIR)/serial32-tor.log
	@grep -q 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor.log
	@grep -q 'RELAY stream data received' $(BUILD_DIR)/serial32-tor.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor.ppm and $(BUILD_DIR)/serial32-tor.log"

smoke32-tor-anon: all32
	@echo "=> Native Tor 3-hop smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-anon.ppm $(BUILD_DIR)/serial32-tor-anon.log
	@(sleep $(BOOT_READY_WAIT); printf 'tor anon example.com /\n' | $(QEMU_SENDKEYS); sleep 195; echo 'screendump $(BUILD_DIR)/smoke32-tor-anon.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-anon.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-anon.ppm
	@test -s $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'TLS 1.3 handshake established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'EXTEND2 middle hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'EXTEND2 exit hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q '3-hop circuit established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -q 'exit stream data received' $(BUILD_DIR)/serial32-tor-anon.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-anon.ppm and $(BUILD_DIR)/serial32-tor-anon.log"

smoke32-tor-ip: all32
	@echo "=> Native Tor 3-hop public-IP smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-ip.ppm $(BUILD_DIR)/serial32-tor-ip.log
	@(sleep $(BOOT_READY_WAIT); printf 'tor ip\n' | $(QEMU_SENDKEYS); sleep 210; echo 'screendump $(BUILD_DIR)/smoke32-tor-ip.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-ip.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-ip.ppm
	@test -s $(BUILD_DIR)/serial32-tor-ip.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -q 'TLS 1.3 handshake established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -q '3-hop circuit established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -q 'public IP over Tor exit:' $(BUILD_DIR)/serial32-tor-ip.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-ip.ppm and $(BUILD_DIR)/serial32-tor-ip.log"

smoke32-https: all32
	@echo "=> HTTPS smoke test: 32-bit RTL8139 + TLS 1.3 curl"
	@rm -f $(BUILD_DIR)/smoke32-https.ppm $(BUILD_DIR)/serial32-https.log
	@(sleep $(BOOT_READY_WAIT); printf 'curl https://example.com/\n' | $(QEMU_SENDKEYS); sleep 45; echo 'screendump $(BUILD_DIR)/smoke32-https.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-https.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-https.ppm
	@test -s $(BUILD_DIR)/serial32-https.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-https.log
	@grep -q 'TLS 1.3 handshake established' $(BUILD_DIR)/serial32-https.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-https.ppm and $(BUILD_DIR)/serial32-https.log"

smoke32-socks5: all32
	@echo "=> SOCKS5 smoke test: 32-bit RTL8139 + external SOCKS5 proxy"
	@rm -f $(BUILD_DIR)/smoke32-socks5.ppm $(BUILD_DIR)/serial32-socks5.log $(BUILD_DIR)/socks5-received.log
	@python3 scripts/socks5_smoke_server.py $(BUILD_DIR)/socks5-received.log 1080 & server=$$!; \
	(sleep $(BOOT_READY_WAIT); printf 'socks5 10.0.2.2 1080 example.com 80 http\n' | $(QEMU_SENDKEYS); sleep 25; echo 'screendump $(BUILD_DIR)/smoke32-socks5.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-socks5.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-socks5.ppm
	@test -s $(BUILD_DIR)/serial32-socks5.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-socks5.log
	@grep -q 'SOCKS5 tunnel established' $(BUILD_DIR)/serial32-socks5.log
	@grep -q 'GET / HTTP/1.0' $(BUILD_DIR)/socks5-received.log
	@grep -q 'dest=example.com:80' $(BUILD_DIR)/socks5-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-socks5.ppm and $(BUILD_DIR)/serial32-socks5.log"

smoke32-curl-socks5: all32
	@echo "=> curl over SOCKS5 smoke test: 32-bit RTL8139 + external SOCKS5 proxy"
	@rm -f $(BUILD_DIR)/smoke32-curl-socks5.ppm $(BUILD_DIR)/serial32-curl-socks5.log $(BUILD_DIR)/curl-socks5-received.log
	@python3 scripts/socks5_smoke_server.py $(BUILD_DIR)/curl-socks5-received.log 1080 & server=$$!; \
	(sleep $(BOOT_READY_WAIT); printf 'curl -x socks5://10.0.2.2:1080 http://example.com/\n' | $(QEMU_SENDKEYS); sleep 25; echo 'screendump $(BUILD_DIR)/smoke32-curl-socks5.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-curl-socks5.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-curl-socks5.ppm
	@test -s $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -q 'hello-through-socks5' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -q 'GET / HTTP/1.0' $(BUILD_DIR)/curl-socks5-received.log
	@grep -q 'dest=example.com:80' $(BUILD_DIR)/curl-socks5-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-curl-socks5.ppm and $(BUILD_DIR)/serial32-curl-socks5.log"

smoke32-tor-curl: all32
	@echo "=> Persistent Tor + curl smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-curl.ppm $(BUILD_DIR)/serial32-tor-curl.log
	@(sleep $(BOOT_READY_WAIT); printf 'tor on\n' | $(QEMU_SENDKEYS); sleep 245; printf 'curl http://api.ipify.org/\n' | $(QEMU_SENDKEYS); sleep 25; echo 'screendump $(BUILD_DIR)/smoke32-tor-curl.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-curl.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-curl.ppm
	@test -s $(BUILD_DIR)/serial32-tor-curl.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -q 'persistent Tor mode ON' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -q '3-hop circuit established' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -q '\[curl\] public IP over Tor exit:' $(BUILD_DIR)/serial32-tor-curl.log
	@echo "=> Persistent Tor + curl smoke PASSED"
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-curl.ppm and $(BUILD_DIR)/serial32-tor-curl.log"

smoke64-net: all64
	@echo "=> Network boot smoke test: 64-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp64-received.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp64-received.log 8080 & server=$$!; \
	(sleep $(BOOT_READY_WAIT); printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 1; printf 'dhcp\n' | $(QEMU_SENDKEYS); sleep 12; printf 'dns example.com\n' | $(QEMU_SENDKEYS); sleep 3; printf 'arping 10.0.2.2\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping 10.0.2.2\n' | $(QEMU_SENDKEYS); sleep 2; printf 'udp 10.0.2.2 hello-from-mrhakos\n' | $(QEMU_SENDKEYS); sleep 1; printf 'tcp 10.0.2.2 8080 hello-tcp-from-mrhakos64\n' | $(QEMU_SENDKEYS); sleep 4; printf 'netinfo\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke64-net.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial64-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke64-net.ppm
	@test -s $(BUILD_DIR)/serial64-net.log
	@grep -q 'DHCPACK received' $(BUILD_DIR)/serial64-net.log
	@grep -q 'DNS A reply received' $(BUILD_DIR)/serial64-net.log
	@grep -q 'ICMP echo reply received' $(BUILD_DIR)/serial64-net.log
	@grep -q 'TCP SYN-ACK received' $(BUILD_DIR)/serial64-net.log
	@grep -q 'hello-tcp-from-mrhakos64' $(BUILD_DIR)/tcp64-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke64-net.ppm and $(BUILD_DIR)/serial64-net.log"

# Build a GRUB-bootable ISO for real hardware/USB testing. GRUB loads the
# 32-bit kernel ELF directly through Multiboot2; do not use Linux's `linux`
# command or try to chainload the raw floppy image from Kali GRUB.
iso: boot-report iso-checksum
	@echo "=> Real-hardware ISO ready: $(GRUB_ISO)"
	@echo "=> SHA256: $$(cut -d' ' -f1 $(GRUB_ISO_SHA))"

grubiso: $(KERNEL_ELF) $(KERNEL64_BIN) $(LONGBOOT_ELF) check-grub-tools
	@echo "=> Checking Multiboot2 headers in $(KERNEL_ELF) and $(LONGBOOT_ELF)"
	@grub-file --is-x86-multiboot2 $(KERNEL_ELF)
	@grub-file --is-x86-multiboot2 $(LONGBOOT_ELF)
	@rm -rf $(GRUB_ISODIR)
	@mkdir -p $(GRUB_ISODIR)/boot/grub
	@cp $(KERNEL_ELF) $(GRUB_ISODIR)/boot/mrhakos-kernel.elf
	@cp $(LONGBOOT_ELF) $(GRUB_ISODIR)/boot/mrhakos-longmode.elf
	@cp $(KERNEL64_BIN) $(GRUB_ISODIR)/boot/mrhakos-kernel64.bin
	@printf '%s\n' \
		'insmod all_video' \
		'insmod efi_gop' \
		'insmod video_bochs' \
		'insmod video_cirrus' \
		'insmod gfxterm' \
		'insmod multiboot2' \
		'terminal_output gfxterm' \
		'set default=0' \
		'set timeout=8' \
		'' \
		'menuentry "MrHakOS 64-bit LONG MODE (Secure Boot / modern UEFI default)" {' \
		'    set gfxpayload=800x600x32' \
		'    multiboot2 /boot/mrhakos-longmode.elf' \
		'    module2 /boot/mrhakos-kernel64.bin kernel64' \
		'    boot' \
		'}' \
		'' \
		'menuentry "MrHakOS 64-bit LONG MODE (NVIDIA fallback 1024x768)" {' \
		'    set gfxpayload=1024x768x32' \
		'    multiboot2 /boot/mrhakos-longmode.elf' \
		'    module2 /boot/mrhakos-kernel64.bin kernel64' \
		'    boot' \
		'}' \
		'' \
		'menuentry "MrHakOS 64-bit LONG MODE (lowest graphics 640x480)" {' \
		'    set gfxpayload=640x480x32' \
		'    multiboot2 /boot/mrhakos-longmode.elf' \
		'    module2 /boot/mrhakos-kernel64.bin kernel64' \
		'    boot' \
		'}' \
		'' \
		'menuentry "MrHakOS 64-bit LONG MODE (safe: no boot animation, 800x600)" {' \
		'    set gfxpayload=800x600x32' \
		'    multiboot2 /boot/mrhakos-longmode.elf mrhakos.noanim' \
		'    module2 /boot/mrhakos-kernel64.bin kernel64' \
		'    boot' \
		'}' \
		'' \
		'menuentry "MrHakOS 32-bit fallback (forced 800x600)" {' \
		'    set gfxpayload=800x600x32' \
		'    multiboot2 /boot/mrhakos-kernel.elf' \
		'    boot' \
		'}' \
		'' \
		'menuentry "MrHakOS 32-bit plain VGA text fallback (BIOS/CSM only, no animation)" {' \
		'    set gfxpayload=text' \
		'    multiboot2 /boot/mrhakos-kernel.elf mrhakos.noanim mrhakos.nofb' \
		'    boot' \
		'}' > $(GRUB_ISODIR)/boot/grub/grub.cfg
	@grub-mkrescue -o $(GRUB_ISO) $(GRUB_ISODIR) >/dev/null
	@echo "=> Wrote $(GRUB_ISO)"

iso-checksum: $(GRUB_ISO)
	@sha256sum $(GRUB_ISO) | tee $(GRUB_ISO_SHA)

boot-report: grubiso
	@echo "=> Verifying ISO hybrid boot metadata (BIOS MBR + GPT/EFI when GRUB tools provide it)"
	@file $(GRUB_ISO)
	@xorriso -indev $(GRUB_ISO) -report_system_area plain 2>/dev/null | tee $(BUILD_DIR)/boot-report.txt
	@xorriso -indev $(GRUB_ISO) -report_el_torito plain 2>/dev/null | tee $(BUILD_DIR)/eltorito-report.txt
	@rm -f $(BUILD_DIR)/efi.img
	@xorriso -osirrox on -indev $(GRUB_ISO) -extract /efi.img $(BUILD_DIR)/efi.img >/dev/null 2>&1
	@mdir -i $(BUILD_DIR)/efi.img ::/EFI/BOOT | tee $(BUILD_DIR)/efi-boot-files.txt
	@grep -q 'MBR' $(BUILD_DIR)/boot-report.txt
	@grep -q 'GPT' $(BUILD_DIR)/boot-report.txt
	@grep -q 'BIOS' $(BUILD_DIR)/eltorito-report.txt
	@grep -q 'UEFI' $(BUILD_DIR)/eltorito-report.txt
	@grep -qi 'bootx64' $(BUILD_DIR)/efi-boot-files.txt
	@grep -qi 'bootia32' $(BUILD_DIR)/efi-boot-files.txt
	@echo "=> Boot report wrote $(BUILD_DIR)/boot-report.txt, $(BUILD_DIR)/eltorito-report.txt, and $(BUILD_DIR)/efi-boot-files.txt"

secureboot-files: iso
	@for tool in openssl sbsign; do \
		if ! command -v $$tool >/dev/null 2>&1; then \
			echo "Missing Secure Boot signing tool: $$tool"; \
			echo "Install with: sudo apt-get install -y sbsigntool openssl"; \
			exit 1; \
		fi; \
	done
	@$(SECUREBOOT_SIGN_SCRIPT) $(GRUB_ISO) $(GRUB_SECUREBOOT_EFI)
	@echo "=> Self-signed Secure Boot EFI files ready under: $(BUILD_DIR)/secureboot"
	@echo "=> Enroll cert first: $(BUILD_DIR)/secureboot/MrHakOS-SecureBoot.der"

# Generate a standalone Kali /etc/grub.d script. Install manually with sudo
# after copying bin/kernel.elf to /boot/mrhakos/kernel.elf.
grub-menu-config: $(KERNEL_ELF)
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' \
		'#!/bin/sh' \
		'exec tail -n +3 $$0' \
		'' \
		'menuentry "MrHakOS 32-bit (Multiboot2)" {' \
		'    insmod multiboot2' \
		'    multiboot2 /mrhakos/kernel.elf' \
		'    boot' \
		'}' > $(GRUB_MENU_CFG)
	@echo "=> Wrote $(GRUB_MENU_CFG)"
	@echo "=> Copy $(KERNEL_ELF) to /boot/mrhakos/kernel.elf before using this menuentry."

grub-assets: $(KERNEL_ELF) grub-menu-config
	@grub-file --is-x86-multiboot2 $(KERNEL_ELF)
	@echo "=> GRUB assets ready:"
	@echo "   Kernel: $(KERNEL_ELF)"
	@echo "   Kali GRUB snippet: $(GRUB_MENU_CFG)"

$(IMAGE_FILE): $(BOOT_BIN) $(KERNEL_BIN) check-sizes32 $(wildcard firmware/*)
	@echo "=> Creating final disk image: $@"
	@truncate -s $(DISK_IMAGE_SIZE_BYTES) $@
	@dd if=$(BOOT_BIN) of=$@ bs=$(SECTOR_SIZE) count=1 conv=notrunc status=none
	@dd if=$(KERNEL_BIN) of=$@ bs=$(SECTOR_SIZE) seek=1 conv=notrunc status=none
	@if [ -d firmware ] && [ "$$(ls -A firmware 2>/dev/null)" ]; then \
		python3 scripts/embed_firmware.py $@ firmware; \
	fi

# USB/raw-disk friendly alias with a .bin extension. This is the bootable
# artifact; bin/kernel.bin is only the flat kernel payload and cannot boot by
# itself because it intentionally does not contain the 512-byte boot sector.
$(BOOTABLE_BIN): $(IMAGE_FILE)
	@cp $< $@
	@echo "=> Wrote bootable raw image alias: $@"

$(IMAGE_FILE_64): $(BOOT64_BIN) $(KERNEL64_BIN) check-sizes64 $(wildcard firmware/*)
	@echo "=> Creating 64-bit disk image: $@"
	@truncate -s $(DISK_IMAGE_SIZE_BYTES) $@
	@dd if=$(BOOT64_BIN) of=$@ bs=$(SECTOR_SIZE) count=1 conv=notrunc status=none
	@dd if=$(KERNEL64_BIN) of=$@ bs=$(SECTOR_SIZE) seek=1 conv=notrunc status=none
	@if [ -d firmware ] && [ "$$(ls -A firmware 2>/dev/null)" ]; then \
		python3 scripts/embed_firmware.py $@ firmware; \
	fi

check-sizes32: $(BOOT_BIN) $(KERNEL_BIN)
	@boot_size=$$(wc -c < $(BOOT_BIN)); \
	kernel_size=$$(wc -c < $(KERNEL_BIN)); \
	if [ $$boot_size -gt $(SECTOR_SIZE) ]; then \
		echo "ERROR: 32-bit bootloader is $$boot_size bytes; max is $(SECTOR_SIZE)"; \
		exit 1; \
	fi; \
	if [ $$kernel_size -gt $(KERNEL_MAX_32) ]; then \
		echo "ERROR: 32-bit kernel is $$kernel_size bytes; bootloader reads only $(KERNEL_SECTORS_32) sectors ($(KERNEL_MAX_32) bytes)"; \
		exit 1; \
	fi; \
	echo "=> Size check 32-bit: boot=$$boot_size bytes, kernel=$$kernel_size/$(KERNEL_MAX_32) bytes"

check-sizes64: $(BOOT64_BIN) $(KERNEL64_BIN)
	@boot_size=$$(wc -c < $(BOOT64_BIN)); \
	kernel_size=$$(wc -c < $(KERNEL64_BIN)); \
	if [ $$boot_size -gt $(SECTOR_SIZE) ]; then \
		echo "ERROR: 64-bit bootloader is $$boot_size bytes; max is $(SECTOR_SIZE)"; \
		exit 1; \
	fi; \
	if [ $$kernel_size -gt $(KERNEL_MAX_64) ]; then \
		echo "ERROR: 64-bit kernel is $$kernel_size bytes; bootloader reads only $(KERNEL_SECTORS_64) sectors ($(KERNEL_MAX_64) bytes)"; \
		exit 1; \
	fi; \
	echo "=> Size check 64-bit: boot=$$boot_size bytes, kernel=$$kernel_size/$(KERNEL_MAX_64) bytes"

$(KERNEL_ELF): $(OBJS)
	@echo "=> Linking kernel ELF: $@"
	@$(LD) $(LDFLAGS) -o $@ $^

$(KERNEL_BIN): $(KERNEL_ELF)
	@echo "=> Converting to flat binary: $@"
	@$(OBJCOPY) -O binary $< $@

$(KERNEL64_ELF): $(X64_OBJS)
	@echo "=> Linking 64-bit kernel ELF: $@"
	@$(X64_LD) $(X64_LDFLAGS) -o $@ $^

$(LONGBOOT_ELF): $(LONGBOOT_OBJ) $(LONGBOOT_LD)
	@echo "=> Linking Multiboot2 long-mode bootstrap: $@"
	@$(LD) -m elf_i386 -T $(LONGBOOT_LD) -o $@ $(LONGBOOT_OBJ)

$(KERNEL64_BIN): $(KERNEL64_ELF)
	@echo "=> Converting 64-bit to flat binary: $@"
	@$(X64_OBJCOPY) -O binary $< $@

# ---------------------------------------------------------------------------
# Object build rules.
#
# Every per-file compile/assemble rule was collapsed into the pattern rules
# below. vpath resolves a bare basename (the pattern stem) to its source in
# either src/kernel or src/libc, so the rules never need explicit paths. The
# 32-bit and 64-bit builds stay strictly separate: 64-bit objects carry the
# `<name>64.o` suffix and go through the clang/lld x86_64 toolchain; every other
# object goes through the i686 toolchain. For any given object only one
# pattern's prerequisite actually exists, so make never has to guess -- e.g.
# string64.o -> string.cpp via the x64 C++ rule, while string.o -> string.cpp
# via the i686 C++ rule; entry64.o -> entry64.asm via the x64 asm rule.
# ---------------------------------------------------------------------------
vpath %.cpp $(SRC_DIR)/kernel $(SRC_DIR)/libc
vpath %.asm $(SRC_DIR)/kernel $(SRC_DIR)/libc

# --- 64-bit objects (clang/lld x86_64) -------------------------------------
$(BUILD_DIR)/%64.o: %.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "=> Compiling C++ (64-bit): $<"
	@$(X64_CXX) $(X64_CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%64.o: %64.asm
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling (64-bit): $<"
	@$(AS) -f elf64 $< -o $@

# --- 32-bit objects (i686) -------------------------------------------------
$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "=> Compiling C++ (32-bit): $<"
	@$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.asm
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling (32-bit): $<"
	@$(AS) -f elf32 $< -o $@

# The bootstrap embeds the 64-bit kernel via `incbin "bin/kernel64.bin"`, so it
# must be (re)assembled whenever that flat binary changes and only after it is
# built. The incbin path is relative to the make working directory (repo root).
$(LONGBOOT_OBJ): $(LONGBOOT_ASM) $(KERNEL64_BIN)
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling Multiboot2 long-mode bootstrap (embeds $(KERNEL64_BIN)): $<"
	@$(AS) -f elf32 $< -o $@

$(BOOT_BIN): $(BOOT_SRC)
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling bootloader: $<"
	@$(AS) -DKERNEL_SECTORS=$(KERNEL_SECTORS_32) -f bin $< -o $@

$(BOOT64_BIN): $(BOOT64_SRC)
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling 64-bit bootloader: $<"
	@$(AS) -DKERNEL_SECTORS=$(KERNEL_SECTORS_64) -f bin $< -o $@

clean:
	@echo "=> Cleaning build directory"
	@rm -rf $(BUILD_DIR) 2>/dev/null; \
	if [ -e $(BUILD_DIR) ]; then \
		echo "   Note: some files under $(BUILD_DIR) are root-owned (left by a previous 'sudo make')"; \
		echo "         and could not be removed. Clear them with: sudo rm -rf $(BUILD_DIR)"; \
	fi
