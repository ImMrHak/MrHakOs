# From the sources to the kernel: compile, link, pack.
#
# An object is called after its source: string.cpp becomes string.o for the 32-bit kernel and
# string64.o for the 64-bit one. vpath finds the source in its folder.

vpath %.cpp $(SRC_DIRS)
vpath %.asm $(SRC_DIR)/kernel

# Anything may have changed the layout of a struct, a flag or a table.
$(OBJS) $(X64_OBJS) $(CAGE_OBJS): $(HEADERS) $(PARTS) Makefile $(wildcard mk/*.mk)
$(BOOT_BIN) $(BOOT64_BIN): mk/config.mk
$(BUILD_DIR)/cage64.o: $(CAGE_FILE)

# --- 64-bit objects (clang/lld x86_64) -------------------------------------
$(BUILD_DIR)/%64.o: %.cpp
	@mkdir -p $(@D)
	@echo "=> Compiling C++ (64-bit): $<"
	@$(X64_CXX) $(X64_CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%64.o: %64.asm
	@mkdir -p $(@D)
	@echo "=> Assembling (64-bit): $<"
	@$(AS) -f elf64 $< -o $@

# --- 32-bit objects (i686) -------------------------------------------------
$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p $(@D)
	@echo "=> Compiling C++ (32-bit): $<"
	@$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.asm
	@mkdir -p $(@D)
	@echo "=> Assembling (32-bit): $<"
	@$(AS) -f elf32 $< -o $@

# --- The closed program ----------------------------------------------------
$(CAGE_DIR)/%.o: %.cpp
	@mkdir -p $(@D)
	@echo "=> Compiling C++ (closed program): $<"
	@$(X64_CXX) $(CAGE_CXXFLAGS) -c $< -o $@
$(CAGE_DIR)/browser.elf: $(CAGE_OBJS) $(SRC_DIR)/cage/program.ld
	@$(X64_LD) -pie --no-dynamic-linker --gc-sections -z norelro -T $(SRC_DIR)/cage/program.ld -o $@ $(CAGE_OBJS)
$(CAGE_FILE): $(CAGE_DIR)/browser.elf scripts/build/pack_cage.py scripts/build/pack_kernel.py
	@python3 scripts/build/pack_cage.py $< $@

# --- The part of the browser that is written in JavaScript ------------------
$(BUILD_DIR)/dom.o $(CAGE_DIR)/dom.o: $(BUILD_DIR)/dom/ready
$(BUILD_DIR)/dom/ready: $(sort $(wildcard $(SRC_DIR)/browser/dom/*.js)) scripts/build/strip_scripts.py
	@python3 scripts/build/strip_scripts.py $(BUILD_DIR)/dom $(filter %.js,$^)
	@touch $@

# --- Linking and packing ---------------------------------------------------
LDFLAGS  := -T $(SRC_DIR)/kernel/linker.ld -nostdlib
X64_LDFLAGS := --gc-sections -T $(SRC_DIR)/kernel/linker64.ld -nostdlib

$(KERNEL_ELF): $(OBJS)
	@echo "=> Linking kernel ELF: $@"
	@$(LD) $(LDFLAGS) -o $@ $^

$(KERNEL_BIN): $(KERNEL_ELF)
	@echo "=> Converting to flat binary: $@"
	@$(OBJCOPY) -O binary $< $@

$(KERNEL_PACK): $(KERNEL_BIN) scripts/build/pack_kernel.py $(SRC_DIR)/boot/unpack.asm $(SRC_DIR)/boot/unlzma.cpp
	@echo "=> Packing: $@"
	@python3 scripts/build/pack_kernel.py $(KERNEL_ELF) $(KERNEL_BIN) $@ 32

$(KERNEL64_PACK): $(KERNEL64_BIN) scripts/build/pack_kernel.py $(SRC_DIR)/boot/unpack.asm $(SRC_DIR)/boot/unlzma.cpp
	@echo "=> Packing: $@"
	@python3 scripts/build/pack_kernel.py $(KERNEL64_ELF) $(KERNEL64_BIN) $@ 64

$(KERNEL64_ELF): $(X64_OBJS)
	@echo "=> Linking 64-bit kernel ELF: $@"
	@$(X64_LD) $(X64_LDFLAGS) -o $@ $^

$(LONGBOOT_ELF): $(LONGBOOT_OBJ) $(LONGBOOT_LD)
	@echo "=> Linking Multiboot2 long-mode bootstrap: $@"
	@$(LD) -m elf_i386 -T $(LONGBOOT_LD) -o $@ $(LONGBOOT_OBJ)

$(KERNEL64_BIN): $(KERNEL64_ELF)
	@echo "=> Converting 64-bit to flat binary: $@"
	@$(X64_OBJCOPY) -O binary $< $@


$(BOOT_BIN): $(BOOT_SRC)
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling bootloader: $<"
	@$(AS) -DKERNEL_SECTORS=$(KERNEL_SECTORS_32) -f bin $< -o $@

$(BOOT64_BIN): $(BOOT64_SRC)
	@mkdir -p $(BUILD_DIR)
	@echo "=> Assembling 64-bit bootloader: $<"
	@$(AS) -DKERNEL_SECTORS=$(KERNEL_SECTORS_64) -f bin $< -o $@
