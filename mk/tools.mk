# Are the tools for building there?

check-tools:
	@echo "=> Toolchain selection"
	@echo "   I686_PREFIX = $(I686_PREFIX)"
	@for tool in $(AS) $(firstword $(CC)) $(firstword $(CXX)) $(LD) $(OBJCOPY) $(X64_CXX) $(X64_LD) $(X64_OBJCOPY) $(QEMU32) $(QEMU64); do \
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
