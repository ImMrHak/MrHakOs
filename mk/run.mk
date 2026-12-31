# Starts the system in QEMU.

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
