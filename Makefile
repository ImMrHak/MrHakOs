# MrHakOS
#
#   make            shows what can be made
#   make run64      builds the 64-bit system and starts it in a window
#
# The rules are in mk/, one file for each topic:
#   config.mk    tools, names, limits           images.mk    disk image, USB stick, ISO
#   sources.mk   which files, which flags       firmware.mk  files for Wi-Fi and Bluetooth cards
#   rules.mk     compile, link, pack            run.mk, smoke.mk, tools.mk

.DEFAULT_GOAL := help

include mk/config.mk
include mk/sources.mk

.PHONY: help all ide test check-docs wifi-firmware usb-image secureboot-key release-iso all32 all64 run run32 run32-net run64 run64-net run-grub run-uefi check-tools check-grub-tools doctor install-deps-help check-sizes32 check-sizes64 smoke smoke32 smoke64 smoke32-net smoke32-net-e1000 smoke64-net smoke32-tor smoke32-tor-anon smoke32-https smoke32-curl-socks5 iso grubiso secureboot-files iso-checksum boot-report grub-menu-config grub-assets clean

help:
	@echo "Build and try"
	@echo "  make run64            build the 64-bit system and start it in a window (run64-net: with network)"
	@echo "  make run32            the same for 32-bit"
	@echo "  make all64 all32      only build: bin/mrhakos64.img, bin/mrhakos.img"
	@echo "  make test             start both and check what commands answer (tests/README.md)"
	@echo ""
	@echo "For a real PC"
	@echo "  make wifi-firmware    once: copy the files for Wi-Fi and Bluetooth cards from this Linux"
	@echo "  make usb-image        bin/mrhakos-usb.img; scripts/write_usb.py writes it to a stick"
	@echo "  make release-iso      bin/mrhakos.iso"
	@echo ""
	@echo "Help"
	@echo "  make doctor           are all tools there?"
	@echo "  make ide              compile_flags.txt, so that editors with clangd find everything"
	@echo "  make clean            delete bin/"
	@echo ""
	@echo "Where to begin: docs/README.md and CONTRIBUTING.md"

all: all32

all32: $(IMAGE_FILE) $(BOOTABLE_BIN)

all64: $(IMAGE_FILE_64)

include mk/tools.mk
include mk/run.mk
include mk/smoke.mk
include mk/images.mk
include mk/rules.mk
include mk/firmware.mk

ide:
	@printf '%s\n' --target=x86_64-elf -std=c++17 -ffreestanding -fno-exceptions -fno-rtti -D__x86_64__ $(INCLUDES) > compile_flags.txt
	@echo "=> compile_flags.txt"

clean:
	@echo "=> Cleaning build directory"
	@rm -rf $(BUILD_DIR) 2>/dev/null; \
	if [ -e $(BUILD_DIR) ]; then \
		echo "   Note: some files under $(BUILD_DIR) are root-owned (left by a previous 'sudo make')"; \
		echo "         and could not be removed. Clear them with: sudo rm -rf $(BUILD_DIR)"; \
	fi
