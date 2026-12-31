# What can be started: disk images, the USB stick, ISOs, and the signature for Secure Boot.

$(IMAGE_FILE): $(BOOT_BIN) $(KERNEL_PACK) check-sizes32 $(wildcard firmware/*)
	@echo "=> Creating final disk image: $@"
	@truncate -s $(DISK_IMAGE_SIZE_BYTES) $@
	@dd if=$(BOOT_BIN) of=$@ bs=$(SECTOR_SIZE) count=1 conv=notrunc status=none
	@dd if=$(KERNEL_PACK) of=$@ bs=$(SECTOR_SIZE) seek=1 conv=notrunc status=none
	@if [ -d firmware ] && [ "$$(ls -A firmware 2>/dev/null)" ]; then \
		python3 scripts/build/embed_firmware.py $@ firmware; \
	fi

# USB/raw-disk friendly alias with a .bin extension. This is the bootable
# artifact; bin/kernel.bin is only the flat kernel payload and cannot boot by
# itself because it intentionally does not contain the 512-byte boot sector.
$(BOOTABLE_BIN): $(IMAGE_FILE)
	@cp $< $@
	@echo "=> Wrote bootable raw image alias: $@"

$(IMAGE_FILE_64): $(BOOT64_BIN) $(KERNEL64_PACK) check-sizes64 $(wildcard firmware/*)
	@echo "=> Creating 64-bit disk image: $@"
	@truncate -s $(DISK_IMAGE_SIZE_BYTES) $@
	@dd if=$(BOOT64_BIN) of=$@ bs=$(SECTOR_SIZE) count=1 conv=notrunc status=none
	@dd if=$(KERNEL64_PACK) of=$@ bs=$(SECTOR_SIZE) seek=1 conv=notrunc status=none
	@if [ -d firmware ] && [ "$$(ls -A firmware 2>/dev/null)" ]; then \
		python3 scripts/build/embed_firmware.py $@ firmware; \
	fi

check-sizes32: $(BOOT_BIN) $(KERNEL_PACK)
	@boot_size=$$(wc -c < $(BOOT_BIN)); \
	kernel_size=$$(wc -c < $(KERNEL_PACK)); \
	if [ $$boot_size -gt $(SECTOR_SIZE) ]; then \
		echo "ERROR: 32-bit bootloader is $$boot_size bytes; max is $(SECTOR_SIZE)"; \
		exit 1; \
	fi; \
	if [ $$kernel_size -gt $(KERNEL_MAX_32) ]; then \
		echo "ERROR: 32-bit kernel is $$kernel_size bytes; bootloader reads only $(KERNEL_SECTORS_32) sectors ($(KERNEL_MAX_32) bytes)"; \
		exit 1; \
	fi; \
	echo "=> Size check 32-bit: boot=$$boot_size bytes, packed kernel=$$kernel_size/$(KERNEL_MAX_32) bytes"

check-sizes64: $(BOOT64_BIN) $(KERNEL64_PACK)
	@boot_size=$$(wc -c < $(BOOT64_BIN)); \
	kernel_size=$$(wc -c < $(KERNEL64_PACK)); \
	if [ $$boot_size -gt $(SECTOR_SIZE) ]; then \
		echo "ERROR: 64-bit bootloader is $$boot_size bytes; max is $(SECTOR_SIZE)"; \
		exit 1; \
	fi; \
	if [ $$kernel_size -gt $(KERNEL_MAX_64) ]; then \
		echo "ERROR: 64-bit kernel is $$kernel_size bytes; bootloader reads only $(KERNEL_SECTORS_64) sectors ($(KERNEL_MAX_64) bytes)"; \
		exit 1; \
	fi; \
	echo "=> Size check 64-bit: boot=$$boot_size bytes, packed kernel=$$kernel_size/$(KERNEL_MAX_64) bytes"

# The bootstrap embeds the 64-bit kernel via `incbin "bin/kernel64.bin"`, so it
# must be (re)assembled whenever that flat binary changes and only after it is
# built. The incbin path is relative to the make working directory (repo root).
WIFI_FIRMWARE := $(wildcard firmware/WIFI_*.bin firmware/iwlwifi-*-*.ucode firmware/iwlwifi-*.pnvm firmware/ibt-*.sfi)
WIFI_FIRMWARE := $(filter-out firmware/iwlwifi-1000-5.ucode,$(WIFI_FIRMWARE))
$(LONGBOOT_OBJ): $(LONGBOOT_ASM) $(KERNEL64_BIN) $(WIFI_FIRMWARE) scripts/build/pack_wifi.py
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling Multiboot2 long-mode bootstrap (embeds $(KERNEL64_BIN)): $<"
	@python3 scripts/build/pack_wifi.py $(BUILD_DIR)/wifi-pack.bin $(WIFI_FIRMWARE)
	@$(AS) -DKERNEL64_BIN='"$(KERNEL64_BIN)"' -DWIFI_PACK='"$(BUILD_DIR)/wifi-pack.bin"' -f elf32 $< -o $@

# The UEFI loader is a Windows-style program that contains the same two files.
$(UEFI_LOADER): $(SRC_DIR)/boot/uefi_loader.cpp $(LONGBOOT_OBJ)
	@echo "=> Building the UEFI loader: $<"
	@clang++ -target x86_64-unknown-windows -std=c++17 -Os -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -mno-red-zone -mgeneral-regs-only -Wall -Wextra \
		-DKERNEL64_BIN='"$(KERNEL64_BIN)"' -DWIFI_PACK='"$(BUILD_DIR)/wifi-pack.bin"' -c $< -o $(BUILD_DIR)/uefi_loader.o
	@lld-link /nologo /subsystem:efi_application /entry:efi_main /out:$@ $(BUILD_DIR)/uefi_loader.o

# Build a GRUB-bootable ISO for real hardware/USB testing. GRUB loads the
# 32-bit kernel ELF directly through Multiboot2; do not use Linux's `linux`
# command or try to chainload the raw floppy image from Kali GRUB.
iso: boot-report iso-checksum
	@echo "=> Real-hardware ISO ready: $(GRUB_ISO)"
	@echo "=> SHA256: $$(cut -d' ' -f1 $(GRUB_ISO_SHA))"

# A stick that starts in legacy BIOS and in UEFI mode.
# With a key of your own (make secureboot-key) the image also starts with Secure Boot.
# The key stays out of the repository: whoever has it can sign other systems that such PCs accept.
SB_DIR ?= $(HOME)/.config/mrhakos
SB_FILES := $(and $(wildcard $(SB_DIR)/secureboot.key),$(wildcard $(SB_DIR)/secureboot.crt))
UEFI_SIGNED := $(BUILD_DIR)/BOOTX64.signed.EFI
$(UEFI_SIGNED): $(UEFI_LOADER) $(wildcard $(SB_DIR)/secureboot.*)
	@echo "=> Signing the UEFI loader"
	@sbsign --key $(SB_DIR)/secureboot.key --cert $(SB_DIR)/secureboot.crt --output $@ $< 2>&1 | grep -v "^Signing Unsigned\|gaps in the section table\|gap in section table" || true
	@sbverify --cert $(SB_DIR)/secureboot.crt $@ >/dev/null
	@openssl x509 -in $(SB_DIR)/secureboot.crt -outform der -out $(BUILD_DIR)/mrhakos.cer
secureboot-key:
	@test ! -e $(SB_DIR)/secureboot.key || { echo "There is a key already: $(SB_DIR)/secureboot.key"; exit 1; }
	@mkdir -p $(SB_DIR); umask 077; openssl req -x509 -newkey rsa:2048 -sha256 -nodes -days 7300 -subj "/CN=MrHakOS Secure Boot" \
		-addext basicConstraints=critical,CA:FALSE -addext keyUsage=critical,digitalSignature -addext extendedKeyUsage=codeSigning \
		-keyout $(SB_DIR)/secureboot.key -out $(SB_DIR)/secureboot.crt 2>/dev/null
	@echo "=> $(SB_DIR)/secureboot.key. Keep a copy: without it, PCs have to allow a new key"
usb-image: $(KERNEL_ELF) $(LONGBOOT_ELF) $(if $(SB_FILES),$(UEFI_SIGNED),$(UEFI_LOADER))
	@python3 scripts/build/make_usb.py $(BUILD_DIR)/mrhakos-usb.img $(LONGBOOT_ELF) $(KERNEL_ELF) $(if $(SB_FILES),$(UEFI_SIGNED),$(UEFI_LOADER)) $(shell sed -n 's/.*MRHAKOS_VERSION "\(.*\)"/\1/p' $(SRC_DIR)/kernel/kernel.hpp) $(if $(SB_FILES),$(BUILD_DIR)/mrhakos.cer)

# The same as a file that also starts from a CD, for virtual machines and for releases.
release-iso: usb-image
	@python3 scripts/build/make_iso.py $(BUILD_DIR)/mrhakos-usb.img $(BUILD_DIR)/mrhakos.iso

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
		'if [ "$$grub_platform" = efi ]; then insmod efi_gop; else insmod vbe; insmod keystatus; fi' \
		'insmod cpuid' \
		'insmod multiboot2' \
		'set default=0' \
		'set timeout_style=hidden' \
		'set timeout=0' \
		'if keystatus --shift; then set timeout_style=menu; set timeout=-1; fi' \
		'if cpuid -l; then set kernel=mrhakos-longmode; else set kernel=mrhakos-kernel; fi' \
		'menuentry "MrHakOS" {' \
		'    multiboot2 /boot/$$kernel.elf' \
		'    set gfxpayload=auto' \
		'    boot' \
		'}' \
		'menuentry "MrHakOS, safe start (no USB, no network, simple screen)" {' \
		'    multiboot2 /boot/$$kernel.elf mrhakos.nousb mrhakos.nonet mrhakos.nogpu mrhakos.nopad' \
		'    set gfxpayload=1024x768x32,auto' \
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
	@grep -aq 'MBR' $(BUILD_DIR)/boot-report.txt
	@grep -aq 'GPT' $(BUILD_DIR)/boot-report.txt
	@grep -aq 'BIOS' $(BUILD_DIR)/eltorito-report.txt
	@grep -aq 'UEFI' $(BUILD_DIR)/eltorito-report.txt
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
