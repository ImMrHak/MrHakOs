# MrHakOS Makefile - 32-bit + 64-bit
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
QEMU_SENDKEYS := scripts/qemu_sendkeys.py
SMOKE_COMMANDS := help\nmkdir docs\ntouch hello.hak\necho hello > hello.hak\ncat hello.hak | tee /dev/ttyS0\nls\n
# Smoke tests follow the serial log instead of sleeping: $(WAIT_LOG) FILE REGEX SECONDS
WAIT_LOG := python3 scripts/wait_log.py

# Object sources live in src/kernel and src/libc. The consolidated pattern
# rules near the bottom resolve a bare basename (the pattern stem) to its source
# through vpath, so only the few "special" sources still need a path variable.
BOOT_SRC     := $(SRC_DIR)/boot/bootloader.asm
BOOT64_SRC   := $(SRC_DIR)/boot/bootloader64.asm
LONGBOOT_ASM := $(SRC_DIR)/kernel/longmode_boot.asm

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

DISK_IMAGE_SIZE_BYTES := 33554432
SECTOR_SIZE       := 512
# The boot sector reads the packed kernel in pieces of 64 sectors and has the BIOS move
# them to 6 MiB. On the disk it ends before the firmware directory (FIRMWARE_DIR_SECTOR =
# 4112, see firmware.hpp / scripts/embed_firmware.py). It unpacks to 1 MiB.
# No more than 4096: the boot sector maps 2 MiB there, and has a room of 2 MiB there.
KERNEL_SECTORS_32 := 4096
KERNEL_SECTORS_64 := 4096

KERNEL_MAX_32     := $(shell expr $(KERNEL_SECTORS_32) \* $(SECTOR_SIZE))
KERNEL_MAX_64     := $(shell expr $(KERNEL_SECTORS_64) \* $(SECTOR_SIZE))

OBJS := \
	$(BUILD_DIR)/entry.o \
	$(BUILD_DIR)/kernel.o \
	$(BUILD_DIR)/string.o \
	$(BUILD_DIR)/vga.o \
	$(BUILD_DIR)/terminal.o \
	$(BUILD_DIR)/system.o \
	$(BUILD_DIR)/splash.o \
	$(BUILD_DIR)/desktop.o \
	$(BUILD_DIR)/ui.o \
	$(BUILD_DIR)/files.o \
	$(BUILD_DIR)/top.o \
	$(BUILD_DIR)/cpu.o \
	$(BUILD_DIR)/fault.o \
	$(BUILD_DIR)/acpi.o \
	$(BUILD_DIR)/interrupts.o \
	$(BUILD_DIR)/idt.o \
	$(BUILD_DIR)/filesystem.o \
	$(BUILD_DIR)/disk.o \
	$(BUILD_DIR)/drives.o \
	$(BUILD_DIR)/install.o \
	$(BUILD_DIR)/keep.o \
	$(BUILD_DIR)/power.o \
	$(BUILD_DIR)/stick.o \
	$(BUILD_DIR)/shot.o \
	$(BUILD_DIR)/aml.o \
	$(BUILD_DIR)/settings.o \
	$(BUILD_DIR)/argon2.o \
	$(BUILD_DIR)/firmware.o \
	$(BUILD_DIR)/serial.o \
	$(BUILD_DIR)/memory.o \
	$(BUILD_DIR)/crypto.o \
	$(BUILD_DIR)/tls.o \
	$(BUILD_DIR)/tor.o \
	$(BUILD_DIR)/tor_verify.o \
	$(BUILD_DIR)/clock.o \
	$(BUILD_DIR)/pubkey.o \
	$(BUILD_DIR)/x509.o \
	$(BUILD_DIR)/aead.o \
	$(BUILD_DIR)/editor.o \
	$(BUILD_DIR)/nettools.o \
	$(BUILD_DIR)/procfs.o \
	$(BUILD_DIR)/coreutils.o \
	$(BUILD_DIR)/browser.o \
	$(BUILD_DIR)/onion.o \
	$(BUILD_DIR)/ed25519.o \
	$(BUILD_DIR)/dom.o \
	$(BUILD_DIR)/js_parse.o \
	$(BUILD_DIR)/js_compile.o \
	$(BUILD_DIR)/js_vm.o \
	$(BUILD_DIR)/js_num.o \
	$(BUILD_DIR)/js_lib.o \
	$(BUILD_DIR)/js_regex.o \
	$(BUILD_DIR)/js_text.o \
	$(BUILD_DIR)/js_async.o \
	$(BUILD_DIR)/js_data.o \
	$(BUILD_DIR)/wasm.o \
	$(BUILD_DIR)/color.o \
	$(BUILD_DIR)/html.o \
	$(BUILD_DIR)/css.o \
	$(BUILD_DIR)/layout.o \
	$(BUILD_DIR)/paint.o \
	$(BUILD_DIR)/image.o \
	$(BUILD_DIR)/svg.o \
	$(BUILD_DIR)/pdf.o \
	$(BUILD_DIR)/reader.o \
	$(BUILD_DIR)/jukebox.o \
	$(BUILD_DIR)/tune.o \
	$(BUILD_DIR)/h264.o \
	$(BUILD_DIR)/aac.o \
	$(BUILD_DIR)/player.o \
	$(BUILD_DIR)/sound.o \
	$(BUILD_DIR)/chime.o \
	$(BUILD_DIR)/motion.o \
	$(BUILD_DIR)/touch.o \
	$(BUILD_DIR)/touch_i2c.o $(BUILD_DIR)/touch_acpi.o \
	$(BUILD_DIR)/gpu.o \
	$(BUILD_DIR)/land.o \
	$(BUILD_DIR)/code.o \
	$(BUILD_DIR)/erase.o \
	$(BUILD_DIR)/unix.o \
	$(BUILD_DIR)/apps.o \
	$(BUILD_DIR)/linux.o \
	$(BUILD_DIR)/linux_mem.o \
	$(BUILD_DIR)/pkg.o \
	$(BUILD_DIR)/play.o \
	$(BUILD_DIR)/webp.o \
	$(BUILD_DIR)/privacy.o \
	$(BUILD_DIR)/shell.o \
	$(BUILD_DIR)/roots.o \
	$(BUILD_DIR)/revocation.o \
	$(BUILD_DIR)/web.o \
	$(BUILD_DIR)/ntp.o \
	$(BUILD_DIR)/task.o \
	$(BUILD_DIR)/inet.o \
	$(BUILD_DIR)/address.o \
	$(BUILD_DIR)/users.o \
	$(BUILD_DIR)/fence.o \
	$(BUILD_DIR)/usb.o \
	$(BUILD_DIR)/rtl8125.o \
	$(BUILD_DIR)/tormode.o \
	$(BUILD_DIR)/torcmd.o \
	$(BUILD_DIR)/dns.o \
	$(BUILD_DIR)/heap_setup.o \
	$(BUILD_DIR)/heap.o \
	$(BUILD_DIR)/text.o \
	$(BUILD_DIR)/spoof.o \
	$(BUILD_DIR)/pci.o \
	$(BUILD_DIR)/network.o \
	$(BUILD_DIR)/wifi_link.o \
	$(BUILD_DIR)/wifi_sta.o \
	$(BUILD_DIR)/mt7922.o \
	$(BUILD_DIR)/iwlwifi.o \
	$(BUILD_DIR)/unlzma.o \
	$(BUILD_DIR)/wireless.o \
	$(BUILD_DIR)/wireless_ath9k.o \
	$(BUILD_DIR)/wireless_rtlwifi.o \
	$(BUILD_DIR)/wireless_ralink.o \
	$(BUILD_DIR)/isr.o

X64_OBJS := \
	$(BUILD_DIR)/entry64.o \
	$(BUILD_DIR)/kernel64.o \
	$(BUILD_DIR)/string64.o \
	$(BUILD_DIR)/vga64.o \
	$(BUILD_DIR)/terminal64.o \
	$(BUILD_DIR)/system64.o \
	$(BUILD_DIR)/splash64.o \
	$(BUILD_DIR)/desktop64.o \
	$(BUILD_DIR)/ui64.o \
	$(BUILD_DIR)/files64.o \
	$(BUILD_DIR)/top64.o \
	$(BUILD_DIR)/cpu64.o \
	$(BUILD_DIR)/fault64.o \
	$(BUILD_DIR)/acpi64.o \
	$(BUILD_DIR)/interrupts64.o \
	$(BUILD_DIR)/filesystem64.o \
	$(BUILD_DIR)/disk64.o \
	$(BUILD_DIR)/drives64.o \
	$(BUILD_DIR)/install64.o \
	$(BUILD_DIR)/keep64.o \
	$(BUILD_DIR)/power64.o \
	$(BUILD_DIR)/stick64.o \
	$(BUILD_DIR)/shot64.o \
	$(BUILD_DIR)/aml64.o \
	$(BUILD_DIR)/settings64.o \
	$(BUILD_DIR)/argon264.o \
	$(BUILD_DIR)/firmware64.o \
	$(BUILD_DIR)/serial64.o \
	$(BUILD_DIR)/memory64.o \
	$(BUILD_DIR)/crypto64.o \
	$(BUILD_DIR)/tls64.o \
	$(BUILD_DIR)/tor64.o \
	$(BUILD_DIR)/tor_verify64.o \
	$(BUILD_DIR)/clock64.o \
	$(BUILD_DIR)/pubkey64.o \
	$(BUILD_DIR)/x50964.o \
	$(BUILD_DIR)/aead64.o \
	$(BUILD_DIR)/editor64.o \
	$(BUILD_DIR)/nettools64.o \
	$(BUILD_DIR)/procfs64.o \
	$(BUILD_DIR)/coreutils64.o \
	$(BUILD_DIR)/onion64.o \
	$(BUILD_DIR)/ed2551964.o \
	$(BUILD_DIR)/color64.o \
	$(BUILD_DIR)/html64.o \
	$(BUILD_DIR)/paint64.o \
	$(BUILD_DIR)/image64.o \
	$(BUILD_DIR)/pdf64.o \
	$(BUILD_DIR)/reader64.o \
	$(BUILD_DIR)/jukebox64.o \
	$(BUILD_DIR)/tune64.o \
	$(BUILD_DIR)/h26464.o \
	$(BUILD_DIR)/aac64.o \
	$(BUILD_DIR)/player64.o \
	$(BUILD_DIR)/sound64.o \
	$(BUILD_DIR)/chime64.o \
	$(BUILD_DIR)/motion64.o \
	$(BUILD_DIR)/touch64.o \
	$(BUILD_DIR)/touch_i2c64.o $(BUILD_DIR)/touch_acpi64.o \
	$(BUILD_DIR)/gpu64.o \
	$(BUILD_DIR)/land64.o \
	$(BUILD_DIR)/code64.o \
	$(BUILD_DIR)/erase64.o \
	$(BUILD_DIR)/unix64.o \
	$(BUILD_DIR)/apps64.o \
	$(BUILD_DIR)/linux64.o \
	$(BUILD_DIR)/linux_mem64.o \
	$(BUILD_DIR)/pkg64.o \
	$(BUILD_DIR)/play64.o \
	$(BUILD_DIR)/webp64.o \
	$(BUILD_DIR)/shell64.o \
	$(BUILD_DIR)/roots64.o \
	$(BUILD_DIR)/revocation64.o \
	$(BUILD_DIR)/web64.o \
	$(BUILD_DIR)/ntp64.o \
	$(BUILD_DIR)/task64.o \
	$(BUILD_DIR)/inet64.o \
	$(BUILD_DIR)/address64.o \
	$(BUILD_DIR)/users64.o \
	$(BUILD_DIR)/fence64.o \
	$(BUILD_DIR)/usb64.o \
	$(BUILD_DIR)/rtl812564.o \
	$(BUILD_DIR)/tormode64.o \
	$(BUILD_DIR)/torcmd64.o \
	$(BUILD_DIR)/dns64.o \
	$(BUILD_DIR)/heap_setup64.o \
	$(BUILD_DIR)/heap64.o \
	$(BUILD_DIR)/text64.o \
	$(BUILD_DIR)/spoof64.o \
	$(BUILD_DIR)/pci64.o \
	$(BUILD_DIR)/network64.o \
	$(BUILD_DIR)/wifi_link64.o \
	$(BUILD_DIR)/wifi_sta64.o \
	$(BUILD_DIR)/mt792264.o \
	$(BUILD_DIR)/iwlwifi64.o \
	$(BUILD_DIR)/unlzma64.o \
	$(BUILD_DIR)/svg64.o \
	$(BUILD_DIR)/css64.o \
	$(BUILD_DIR)/js_num64.o \
	$(BUILD_DIR)/cage64.o \
	$(BUILD_DIR)/wireless64.o \
	$(BUILD_DIR)/wireless_ath9k64.o \
	$(BUILD_DIR)/wireless_rtlwifi64.o \
	$(BUILD_DIR)/wireless_ralink64.o \
	$(BUILD_DIR)/isr64.o

INCLUDES := -I$(SRC_DIR)/libc/include
# Every object depends on all headers (see the catch-all rule below). The
# explicit per-object rules only list .cpp prerequisites, so without this a
# header change (e.g. adding a class member) would leave stale objects with a
# mismatched struct layout -> stack corruption -> black screen. Rebuilds are
# cheap here, so depend coarsely on all headers rather than tracking each.
HEADERS := $(wildcard $(SRC_DIR)/libc/include/*.hpp) $(wildcard $(SRC_DIR)/libc/include/*.h)
COMMON_CXXFLAGS := -ffreestanding -fwrapv -Os -nostdlib -fno-exceptions -fno-rtti -fcheck-new -Wall -Wextra -Wno-unused-const-variable $(INCLUDES)
CFLAGS   := -ffreestanding -Os -nostdlib -Wall -Wextra $(INCLUDES)
CXXFLAGS := $(COMMON_CXXFLAGS)
X64_CXXFLAGS := -target x86_64-elf -D__x86_64__ $(COMMON_CXXFLAGS) -ffunction-sections -fdata-sections -mno-red-zone -mgeneral-regs-only -Wno-new-returns-null
# What mostly waits for people or the network is built for size only.
SMALL := address cage fence jukebox reader shot stick aml power keep settings touch touch_i2c touch_acpi gpu drives install unix apps code pkg play sound browser onion ed25519 html image privacy shell coreutils nettools users system top editor terminal torcmd text dns web inet tls x509 procfs usb acpi cpu firmware wireless iwlwifi mt7922 unlzma wireless_ath9k wireless_rtlwifi wireless_ralink
$(SMALL:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -Oz

# Scripts of web pages count with floating point, motion.cpp mixes many pixels at once; nothing else may use those registers.
DRAWS := tune svg pdf color motion
$(DRAWS:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS := $(filter-out -mgeneral-regs-only,$(X64_CXXFLAGS)) -Os -fno-math-errno
$(DRAWS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(DRAWS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -Os -fno-math-errno
$(BUILD_DIR)/pdf64.o: X64_CXXFLAGS += -Oz
$(BUILD_DIR)/pdf.o: CXXFLAGS += -Oz
FILMS := h264 aac
$(FILMS:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS := $(filter-out -mgeneral-regs-only,$(X64_CXXFLAGS)) -O2 -fno-math-errno
$(FILMS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(FILMS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -O2 -fno-math-errno
SCRIPTS := dom js_parse js_compile js_vm js_num js_lib js_regex js_text js_async js_data wasm
$(SCRIPTS:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS := $(filter-out -mgeneral-regs-only,$(X64_CXXFLAGS)) -Oz
$(SCRIPTS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(SCRIPTS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -Oz
$(SCRIPTS:%=$(BUILD_DIR)/%.o) $(SCRIPTS:%=$(BUILD_DIR)/%64.o): $(wildcard $(SRC_DIR)/libc/js_*.hpp)
$(BUILD_DIR)/dom.o $(BUILD_DIR)/dom64.o: $(BUILD_DIR)/dom/ready
$(BUILD_DIR)/dom/ready: $(sort $(wildcard $(SRC_DIR)/libc/dom/*.js)) scripts/strip_scripts.py
	@python3 scripts/strip_scripts.py $(BUILD_DIR)/dom $(filter %.js,$^)
	@touch $@

# What a page keeps busy, and what draws the desktop.
QUICK := linux linux_mem css layout js_vm wasm js_text js_regex ui vga desktop splash chime motion erase land
$(QUICK:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -O2
$(QUICK:%=$(BUILD_DIR)/%.o): CXXFLAGS += -O2

# What reads data from strangers checks its stack before it returns: see fault.cpp.
WARY := address cage tune image webp svg pdf h264 aac html css dom wasm js_regex js_num web tls x509 dns inet tor onion pkg wifi_link wifi_sta usb network install drives keep aml stick touch_acpi
$(WARY:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -fstack-protector-strong -mstack-protector-guard=global
$(WARY:%=$(BUILD_DIR)/%.o): CXXFLAGS += -fstack-protector-strong -mstack-protector-guard=global

# The browser of the 64-bit system is a program of its own in the unprivileged mode (src/cage): the same sources
# as in the 32-bit kernel, built to lie anywhere, and joined to one piece that cage.cpp carries.
CAGE_DIR := $(BUILD_DIR)/cage
CAGE_FILE := $(CAGE_DIR)/browser.pack
CAGE_NAMES := program browser html css layout dom js_parse js_compile js_vm js_num js_lib js_regex js_text js_async js_data wasm svg image webp h264 aac color paint tune player privacy web tls x509 revocation aead crypto pubkey address tor_verify text string heap
CAGE_OBJS := $(CAGE_NAMES:%=$(CAGE_DIR)/%.o)
CAGE_CXXFLAGS := -target x86_64-elf -D__x86_64__ -DCAGE $(COMMON_CXXFLAGS) -fPIE -fvisibility=hidden -ffunction-sections -fdata-sections -fno-math-errno -Wno-new-returns-null -fno-asynchronous-unwind-tables -fstack-protector-strong -mstack-protector-guard=global
$(filter-out $(patsubst %,$(CAGE_DIR)/%.o,css layout js_vm js_text js_regex wasm paint image webp h264 aac color string heap),$(CAGE_OBJS)): CAGE_CXXFLAGS += -Oz
$(patsubst %,$(CAGE_DIR)/%.o,css layout js_vm js_text js_regex wasm paint image webp h264 aac color string heap): CAGE_CXXFLAGS += -O2
$(CAGE_DIR)/program.o $(CAGE_DIR)/string.o: CAGE_CXXFLAGS += -fno-stack-protector
$(BUILD_DIR)/cage64.o: X64_CXXFLAGS += -DCAGE_FILE='"$(CAGE_FILE)"'
$(BUILD_DIR)/cage64.o: $(CAGE_FILE)
$(CAGE_OBJS): $(HEADERS) Makefile $(wildcard $(SRC_DIR)/libc/*.inc) $(wildcard $(SRC_DIR)/libc/js_*.hpp)
$(CAGE_DIR)/dom.o: $(BUILD_DIR)/dom/ready
$(CAGE_DIR)/%.o: $(SRC_DIR)/libc/%.cpp
	@mkdir -p $(CAGE_DIR)
	@echo "=> Compiling C++ (browser): $<"
	@$(X64_CXX) $(CAGE_CXXFLAGS) -c $< -o $@
$(CAGE_DIR)/%.o: $(SRC_DIR)/cage/%.cpp
	@mkdir -p $(CAGE_DIR)
	@echo "=> Compiling C++ (browser): $<"
	@$(X64_CXX) $(CAGE_CXXFLAGS) -c $< -o $@
$(CAGE_DIR)/browser.elf: $(CAGE_OBJS) $(SRC_DIR)/cage/program.ld
	@$(X64_LD) -pie --no-dynamic-linker --gc-sections -z norelro -T $(SRC_DIR)/cage/program.ld -o $@ $(CAGE_OBJS)
$(CAGE_FILE): $(CAGE_DIR)/browser.elf scripts/pack_cage.py scripts/pack_kernel.py
	@python3 scripts/pack_cage.py $< $@

LDFLAGS  := -T $(SRC_DIR)/kernel/linker.ld -nostdlib
X64_LDFLAGS := --gc-sections -T $(SRC_DIR)/kernel/linker64.ld -nostdlib

# Prerequisite-only rule (no recipe): merges $(HEADERS) into every object's
# prerequisites so any header edit forces a recompile. Prevents stale objects.
$(OBJS) $(X64_OBJS): $(HEADERS)

# Sizes and flags live in this file: a stale boot sector would load only part of
# a grown kernel. ca_roots.inc is included by one source file.
$(OBJS) $(X64_OBJS) $(BOOT_BIN) $(BOOT64_BIN): Makefile
$(BUILD_DIR)/x509.o $(BUILD_DIR)/x50964.o: $(SRC_DIR)/libc/ca_roots.inc
$(BUILD_DIR)/vga.o $(BUILD_DIR)/vga64.o $(BUILD_DIR)/splash.o $(BUILD_DIR)/splash64.o: $(SRC_DIR)/libc/font.inc
$(BUILD_DIR)/paint.o $(BUILD_DIR)/paint64.o: $(SRC_DIR)/libc/font_web.inc $(SRC_DIR)/libc/font_more.inc
$(BUILD_DIR)/ui.o $(BUILD_DIR)/ui64.o: $(SRC_DIR)/libc/font_ui.inc
$(BUILD_DIR)/browser.o $(BUILD_DIR)/browser64.o: $(SRC_DIR)/libc/devtools.inc
$(BUILD_DIR)/desktop.o $(BUILD_DIR)/desktop64.o: $(SRC_DIR)/libc/desktop_pane.inc
$(BUILD_DIR)/tune.o $(BUILD_DIR)/tune64.o: $(SRC_DIR)/libc/mp3_tables.inc
$(BUILD_DIR)/pdf.o $(BUILD_DIR)/pdf64.o: $(wildcard $(SRC_DIR)/libc/pdf_*.inc)

.PHONY: all wifi-firmware usb-image secureboot-key release-iso all32 all64 run run32 run32-net run64 run64-net run-grub run-uefi check-tools check-grub-tools doctor install-deps-help check-sizes32 check-sizes64 smoke smoke32 smoke64 smoke32-net smoke32-net-e1000 smoke64-net smoke32-tor smoke32-tor-anon smoke32-https smoke32-curl-socks5 iso grubiso secureboot-files iso-checksum boot-report grub-menu-config grub-assets clean

all: all32

all32: $(IMAGE_FILE) $(BOOTABLE_BIN)

all64: $(IMAGE_FILE_64)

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
	@rm -f $(BUILD_DIR)/smoke32.ppm $(BUILD_DIR)/serial32.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32.log 'entering terminal' 30; printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32.log '^hello\r?$$' 15; echo 'screendump $(BUILD_DIR)/smoke32.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -serial file:$(BUILD_DIR)/serial32.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32.ppm
	@grep -aq '^hello' $(BUILD_DIR)/serial32.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32.ppm"

smoke64: all64
	@echo "=> Interactive boot smoke test: 64-bit"
	@rm -f $(BUILD_DIR)/smoke64.ppm $(BUILD_DIR)/serial64.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial64.log 'entering terminal' 30; printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64.log '^hello\r?$$' 15; echo 'screendump $(BUILD_DIR)/smoke64.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -serial file:$(BUILD_DIR)/serial64.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke64.ppm
	@grep -aq '^hello' $(BUILD_DIR)/serial64.log
	@echo "=> Wrote $(BUILD_DIR)/smoke64.ppm"

smoke32-net: all32
	@echo "=> Network boot smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-received.log $(BUILD_DIR)/serial32-net.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp32-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'net neighbors\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-tcp-from-mrhakos | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-net.ppm
	@test -s $(BUILD_DIR)/serial32-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial32-net.log
	@grep -aq 'hello-tcp-from-mrhakos' $(BUILD_DIR)/tcp32-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-net.ppm and $(BUILD_DIR)/serial32-net.log"

smoke32-net-e1000: all32
	@echo "=> Network boot smoke test: 32-bit Intel E1000 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-e1000-received.log $(BUILD_DIR)/serial32-e1000-net.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp32-e1000-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-e1000-from-mrhakos | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-e1000-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device e1000,netdev=net0 -serial file:$(BUILD_DIR)/serial32-e1000-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-e1000-net.ppm
	@test -s $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'Intel E1000 detected' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'hello-e1000-from-mrhakos' $(BUILD_DIR)/tcp32-e1000-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-e1000-net.ppm and $(BUILD_DIR)/serial32-e1000-net.log"

smoke32-tor: all32
	@echo "=> Native Tor smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor.ppm $(BUILD_DIR)/serial32-tor.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor.log 'entering terminal' 30; printf 'tor stream\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor.log 'RELAY stream data received' 110; echo 'screendump $(BUILD_DIR)/smoke32-tor.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor.ppm
	@test -s $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'RELAY stream data received' $(BUILD_DIR)/serial32-tor.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor.ppm and $(BUILD_DIR)/serial32-tor.log"

smoke32-tor-anon: all32
	@echo "=> Native Tor 3-hop smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-anon.ppm $(BUILD_DIR)/serial32-tor-anon.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-anon.log 'entering terminal' 30; printf 'tor anon example.com /\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-anon.log 'exit stream data received' 195; echo 'screendump $(BUILD_DIR)/smoke32-tor-anon.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-anon.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-anon.ppm
	@test -s $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'EXTEND2 middle hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'EXTEND2 exit hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'exit stream data received' $(BUILD_DIR)/serial32-tor-anon.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-anon.ppm and $(BUILD_DIR)/serial32-tor-anon.log"

smoke32-tor-ip: all32
	@echo "=> Native Tor 3-hop public-IP smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-ip.ppm $(BUILD_DIR)/serial32-tor-ip.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-ip.log 'entering terminal' 30; printf 'tor ip\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-ip.log 'public IP over Tor exit:' 210; echo 'screendump $(BUILD_DIR)/smoke32-tor-ip.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-ip.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-ip.ppm
	@test -s $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'public IP over Tor exit:' $(BUILD_DIR)/serial32-tor-ip.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-ip.ppm and $(BUILD_DIR)/serial32-tor-ip.log"

smoke32-https: all32
	@echo "=> HTTPS smoke test: 32-bit RTL8139 + TLS 1.3 curl"
	@rm -f $(BUILD_DIR)/smoke32-https.ppm $(BUILD_DIR)/serial32-https.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-https.log 'entering terminal' 30; printf 'curl https://example.com/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-https.log '</html>' 45; echo 'screendump $(BUILD_DIR)/smoke32-https.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-https.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-https.ppm
	@test -s $(BUILD_DIR)/serial32-https.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-https.log
	@grep -aq 'certificate verified' $(BUILD_DIR)/serial32-https.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-https.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-https.ppm and $(BUILD_DIR)/serial32-https.log"

smoke32-curl-socks5: all32
	@echo "=> curl over SOCKS5 smoke test: 32-bit RTL8139 + external SOCKS5 proxy"
	@rm -f $(BUILD_DIR)/smoke32-curl-socks5.ppm $(BUILD_DIR)/serial32-curl-socks5.log $(BUILD_DIR)/curl-socks5-received.log
	@python3 scripts/socks5_smoke_server.py $(BUILD_DIR)/curl-socks5-received.log 1080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-curl-socks5.log 'entering terminal' 30; printf 'curl -x socks5://10.0.2.2:1080 http://example.com/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-curl-socks5.log 'hello-through-socks5' 25; echo 'screendump $(BUILD_DIR)/smoke32-curl-socks5.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-curl-socks5.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-curl-socks5.ppm
	@test -s $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'hello-through-socks5' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'GET / HTTP/1.1' $(BUILD_DIR)/curl-socks5-received.log
	@grep -aq 'dest=example.com:80' $(BUILD_DIR)/curl-socks5-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-curl-socks5.ppm and $(BUILD_DIR)/serial32-curl-socks5.log"

smoke32-tor-curl: all32
	@echo "=> Persistent Tor + curl smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-curl.ppm $(BUILD_DIR)/serial32-tor-curl.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log 'entering terminal' 30; printf 'tor on\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log 'persistent Tor mode ON' 245; printf 'curl http://api.ipify.org/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 60; echo 'screendump $(BUILD_DIR)/smoke32-tor-curl.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-curl.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-curl.ppm
	@test -s $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq 'persistent Tor mode ON' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-tor-curl.log
	@echo "=> Persistent Tor + curl smoke PASSED"
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-curl.ppm and $(BUILD_DIR)/serial32-tor-curl.log"

smoke64-net: all64
	@echo "=> Network boot smoke test: 64-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp64-received.log $(BUILD_DIR)/serial64-net.log
	@python3 scripts/tcp_smoke_server.py $(BUILD_DIR)/tcp64-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial64-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'net neighbors\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-tcp-from-mrhakos64 | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke64-net.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial64-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke64-net.ppm
	@test -s $(BUILD_DIR)/serial64-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial64-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial64-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial64-net.log
	@grep -aq 'hello-tcp-from-mrhakos64' $(BUILD_DIR)/tcp64-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke64-net.ppm and $(BUILD_DIR)/serial64-net.log"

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
	@python3 scripts/make_usb.py $(BUILD_DIR)/mrhakos-usb.img $(LONGBOOT_ELF) $(KERNEL_ELF) $(if $(SB_FILES),$(UEFI_SIGNED),$(UEFI_LOADER)) $(shell sed -n 's/.*MRHAKOS_VERSION "\(.*\)"/\1/p' $(SRC_DIR)/libc/include/kernel.hpp) $(if $(SB_FILES),$(BUILD_DIR)/mrhakos.cer)

# The same as a file that also starts from a CD, for virtual machines and for releases.
release-iso: usb-image
	@python3 scripts/make_iso.py $(BUILD_DIR)/mrhakos-usb.img $(BUILD_DIR)/mrhakos.iso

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

$(IMAGE_FILE): $(BOOT_BIN) $(KERNEL_PACK) check-sizes32 $(wildcard firmware/*)
	@echo "=> Creating final disk image: $@"
	@truncate -s $(DISK_IMAGE_SIZE_BYTES) $@
	@dd if=$(BOOT_BIN) of=$@ bs=$(SECTOR_SIZE) count=1 conv=notrunc status=none
	@dd if=$(KERNEL_PACK) of=$@ bs=$(SECTOR_SIZE) seek=1 conv=notrunc status=none
	@if [ -d firmware ] && [ "$$(ls -A firmware 2>/dev/null)" ]; then \
		python3 scripts/embed_firmware.py $@ firmware; \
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
		python3 scripts/embed_firmware.py $@ firmware; \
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

$(KERNEL_ELF): $(OBJS)
	@echo "=> Linking kernel ELF: $@"
	@$(LD) $(LDFLAGS) -o $@ $^

$(KERNEL_BIN): $(KERNEL_ELF)
	@echo "=> Converting to flat binary: $@"
	@$(OBJCOPY) -O binary $< $@

$(KERNEL_PACK): $(KERNEL_BIN) scripts/pack_kernel.py $(SRC_DIR)/boot/unpack.asm $(SRC_DIR)/boot/unlzma.cpp
	@echo "=> Packing: $@"
	@python3 scripts/pack_kernel.py $(KERNEL_ELF) $(KERNEL_BIN) $@ 32

$(KERNEL64_PACK): $(KERNEL64_BIN) scripts/pack_kernel.py $(SRC_DIR)/boot/unpack.asm $(SRC_DIR)/boot/unlzma.cpp
	@echo "=> Packing: $@"
	@python3 scripts/pack_kernel.py $(KERNEL64_ELF) $(KERNEL64_BIN) $@ 64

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
vpath %.cpp $(SRC_DIR)/kernel $(SRC_DIR)/libc $(SRC_DIR)/boot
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
WIFI_FIRMWARE := $(wildcard firmware/WIFI_*.bin firmware/iwlwifi-*-*.ucode firmware/iwlwifi-*.pnvm)
WIFI_FIRMWARE := $(filter-out firmware/iwlwifi-1000-5.ucode,$(WIFI_FIRMWARE))
$(LONGBOOT_OBJ): $(LONGBOOT_ASM) $(KERNEL64_BIN) $(WIFI_FIRMWARE) scripts/pack_wifi.py
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling Multiboot2 long-mode bootstrap (embeds $(KERNEL64_BIN)): $<"
	@python3 scripts/pack_wifi.py $(BUILD_DIR)/wifi-pack.bin $(WIFI_FIRMWARE)
	@$(AS) -DKERNEL64_BIN='"$(KERNEL64_BIN)"' -DWIFI_PACK='"$(BUILD_DIR)/wifi-pack.bin"' -f elf32 $< -o $@

# The UEFI loader is a Windows-style program that contains the same two files.
$(UEFI_LOADER): $(SRC_DIR)/boot/uefi_loader.cpp $(LONGBOOT_OBJ)
	@echo "=> Building the UEFI loader: $<"
	@clang++ -target x86_64-unknown-windows -std=c++17 -Os -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -mno-red-zone -mgeneral-regs-only -Wall -Wextra \
		-DKERNEL64_BIN='"$(KERNEL64_BIN)"' -DWIFI_PACK='"$(BUILD_DIR)/wifi-pack.bin"' -c $< -o $(BUILD_DIR)/uefi_loader.o
	@lld-link /nologo /subsystem:efi_application /entry:efi_main /out:$@ $(BUILD_DIR)/uefi_loader.o

# Copy the firmware of MediaTek MT7921/MT7922 and Intel cards from this computer.
# It belongs to MediaTek and Intel and is not part of this project. Files that are
# already in firmware/ stay as they are.
WIFI_FIRMWARE_DIR ?= /lib/firmware
INTEL_NAMES := 3160-17 7260-17 7265-17 7265D-29 3168-29 8000C-36 8265-36 9000-pu-b0-jf-b0-46 9260-th-b0-jf-b0-46 cc-a0-77 \
	Qu-b0-hr-b0-77 Qu-b0-jf-b0-77 Qu-c0-hr-b0-77 Qu-c0-jf-b0-77 QuZ-a0-hr-b0-77 QuZ-a0-jf-b0-77 \
	so-a0-gf-a0-77 so-a0-gf4-a0-77 so-a0-hr-b0-77 so-a0-jf-b0-77 ty-a0-gf-a0-77
WIFI_NAMES := $(addprefix mediatek/,WIFI_MT7922_patch_mcu_1_1_hdr.bin WIFI_RAM_CODE_MT7922_1.bin WIFI_MT7961_patch_mcu_1_2_hdr.bin WIFI_RAM_CODE_MT7961_1.bin) \
	$(INTEL_NAMES:%=intel/iwlwifi/iwlwifi-%.ucode) $(patsubst %,intel/iwlwifi/iwlwifi-%.pnvm,so-a0-gf-a0 so-a0-gf4-a0 ty-a0-gf-a0)
wifi-firmware:
	@mkdir -p firmware; for f in $(WIFI_NAMES); do n=$${f##*/}; p=$(WIFI_FIRMWARE_DIR)/$$f; [ -s firmware/$$n ] && continue; \
		[ -f $$p ] || [ -f $$p.zst ] || [ -f $$p.xz ] || p=$(WIFI_FIRMWARE_DIR)/$$n; \
		if [ -f $$p ]; then cp $$p firmware/$$n; \
		elif [ -f $$p.zst ]; then zstd -dqf $$p.zst -o firmware/$$n; \
		elif [ -f $$p.xz ]; then xz -dc $$p.xz > firmware/$$n; \
		else echo "   $$n is not in $(WIFI_FIRMWARE_DIR); get the linux-firmware package"; continue; fi; \
		echo "=> firmware/$$n"; done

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
