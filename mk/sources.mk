# Which files are built, and with which flags.
#
# A new .cpp file needs nothing here: put it into a folder of src/ and it is part of both
# kernels. Its name has to be unique in the whole project, as all objects lie in bin/.
# The names below are file names without folder and ending.

# Every folder with sources; headers are found in all of them: #include <name.hpp>
SRC_DIRS  := $(sort $(patsubst %/,%,$(dir $(wildcard $(SRC_DIR)/*/*.?pp $(SRC_DIR)/*/*/*.?pp $(SRC_DIR)/*/*.inc))))
ALL_NAMES := $(basename $(notdir $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.cpp))))

# ---- Files that do not belong to every version ----
# The UEFI loader is a program of its own; the last two are drafts of drivers that nothing uses.
NOT_KERNEL := uefi_loader wireless_brcm wireless_iwlwifi
# Only in the closed program of the 64-bit system (src/cage/README.md).
CAGE_ONLY := program decoders
# The kernel's side of that program. 32-bit systems have no such program.
ONLY_64 := cage helper
# In the 32-bit kernel, but on 64-bit systems only in the closed program.
ONLY_32 := idt browser privacy css layout dom wasm js_parse js_compile js_vm js_num js_lib js_regex js_text js_async js_data svg webp pdf jbig2 jpeg2000 tune h264 aac player

# entry comes first: the boot sector looks for the signature at the start.
OBJS := $(patsubst %,$(BUILD_DIR)/%.o,entry isr $(filter-out $(NOT_KERNEL) $(CAGE_ONLY) $(ONLY_64),$(ALL_NAMES)))
X64_OBJS := $(patsubst %,$(BUILD_DIR)/%64.o,entry isr wake $(filter-out $(NOT_KERNEL) $(CAGE_ONLY) $(ONLY_32),$(ALL_NAMES)))

# ---- Flags for all ----
INCLUDES := $(SRC_DIRS:%=-I%)
# Every object depends on all headers: one built with an old header would disagree with the
# others about the layout of a struct. Building is quick, so there is no finer tracking.
HEADERS := $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.hpp))
PARTS := $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.inc))
COMMON_CXXFLAGS := -ffreestanding -fwrapv -Os -nostdlib -fno-exceptions -fno-rtti -fcheck-new -Wall -Wextra -Wno-unused-const-variable $(INCLUDES)
CXXFLAGS := $(COMMON_CXXFLAGS)
X64_CXXFLAGS := -target x86_64-elf -D__x86_64__ $(COMMON_CXXFLAGS) -ffunction-sections -fdata-sections -mno-red-zone -mgeneral-regs-only -Wno-new-returns-null

# ---- Files with flags of their own ----
# What mostly waits for people or the network is built for size only.
SMALL := jbig2 more_letters letters address cage helper fence jukebox reader shot stick aml power keep settings touch touch_i2c touch_acpi bluetooth gpu drives install unix apps code pkg play sound browser onion ed25519 html image privacy shell coreutils nettools users system top editor terminal torcmd text dns web inet tls x509 procfs usb acpi cpu firmware wireless iwlwifi mt7922 unlzma wireless_ath9k wireless_rtlwifi wireless_ralink
# These may use the registers for floating point and vectors; nothing else may, as interrupts do
# not save them for the kernel. See docs/ARCHITECTURE.md.
DRAWS := jpeg2000 tune svg pdf color motion
FILMS := h264 aac
SCRIPTS := dom js_parse js_compile js_vm js_num js_lib js_regex js_text js_async js_data wasm
# What a page keeps busy, and what draws the desktop.
QUICK := linux linux_mem css layout js_vm wasm js_text js_regex ui vga desktop splash chime motion erase land
# What reads data from strangers checks its stack before it returns: see fault.cpp.
WARY := jbig2 jpeg2000 letters address cage helper tune image webp svg pdf h264 aac html css dom wasm js_regex js_num web tls x509 dns inet tor onion pkg wifi_link wifi_sta usb network install drives keep aml stick touch_acpi bluetooth

$(SMALL:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -Oz

$(DRAWS:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS := $(filter-out -mgeneral-regs-only,$(X64_CXXFLAGS)) -Os -fno-math-errno
$(DRAWS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(DRAWS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -Os -fno-math-errno
$(BUILD_DIR)/pdf.o: CXXFLAGS += -Oz

$(FILMS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(FILMS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -O2 -fno-math-errno

$(SCRIPTS:%=$(BUILD_DIR)/%.o): CXX := $(filter-out -mgeneral-regs-only,$(CXX)) -msse2
$(SCRIPTS:%=$(BUILD_DIR)/%.o): CXXFLAGS += -Oz

$(QUICK:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -O2
$(QUICK:%=$(BUILD_DIR)/%.o): CXXFLAGS += -O2

$(WARY:%=$(BUILD_DIR)/%64.o): X64_CXXFLAGS += -fstack-protector-strong -mstack-protector-guard=global
$(WARY:%=$(BUILD_DIR)/%.o): CXXFLAGS += -fstack-protector-strong -mstack-protector-guard=global

# ---- The closed program (src/cage) ----
# The browser and the decoders of the 64-bit system: the same sources as in the 32-bit kernel,
# built to lie anywhere, and joined to one piece that cage.cpp carries.
CAGE_DIR := $(BUILD_DIR)/cage
CAGE_FILE := $(CAGE_DIR)/browser.pack
CAGE_NAMES := program decoders pdf jbig2 jpeg2000 browser html css layout dom js_parse js_compile js_vm js_num js_lib js_regex js_text js_async js_data wasm svg image webp h264 aac color paint letters tune player privacy web tls x509 revocation aead crypto pubkey address tor_verify text string heap
CAGE_QUICK := jbig2 jpeg2000 css layout js_vm js_text js_regex wasm paint image webp h264 aac color string heap
CAGE_OBJS := $(CAGE_NAMES:%=$(CAGE_DIR)/%.o)
CAGE_CXXFLAGS := -target x86_64-elf -D__x86_64__ -DCAGE $(COMMON_CXXFLAGS) -fPIE -fvisibility=hidden -ffunction-sections -fdata-sections -fno-math-errno -Wno-new-returns-null -fno-asynchronous-unwind-tables -fstack-protector-strong -mstack-protector-guard=global
$(filter-out $(CAGE_QUICK:%=$(CAGE_DIR)/%.o),$(CAGE_OBJS)): CAGE_CXXFLAGS += -Oz
$(CAGE_QUICK:%=$(CAGE_DIR)/%.o): CAGE_CXXFLAGS += -O2
$(CAGE_DIR)/program.o $(CAGE_DIR)/string.o: CAGE_CXXFLAGS += -fno-stack-protector
$(BUILD_DIR)/cage64.o: X64_CXXFLAGS += -DCAGE_FILE='"$(CAGE_FILE)"'
