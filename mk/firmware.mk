# Copy the firmware of MediaTek MT7921/MT7922 and Intel cards from this computer.
# It belongs to MediaTek and Intel and is not part of this project. Files that are
# already in firmware/ stay as they are.
WIFI_FIRMWARE_DIR ?= /lib/firmware
INTEL_NAMES := 3160-17 7260-17 7265-17 7265D-29 3168-29 8000C-36 8265-36 9000-pu-b0-jf-b0-46 9260-th-b0-jf-b0-46 cc-a0-77 \
	Qu-b0-hr-b0-77 Qu-b0-jf-b0-77 Qu-c0-hr-b0-77 Qu-c0-jf-b0-77 QuZ-a0-hr-b0-77 QuZ-a0-jf-b0-77 \
	so-a0-gf-a0-77 so-a0-gf4-a0-77 so-a0-hr-b0-77 so-a0-jf-b0-77 ty-a0-gf-a0-77
WIFI_NAMES := $(addprefix mediatek/,WIFI_MT7922_patch_mcu_1_1_hdr.bin WIFI_RAM_CODE_MT7922_1.bin WIFI_MT7961_patch_mcu_1_2_hdr.bin WIFI_RAM_CODE_MT7961_1.bin) \
	$(patsubst %,intel/ibt-%.sfi,11-5 12-16 17-0-1 17-16-1 19-0-4 20-0-3 20-1-4) \
	$(INTEL_NAMES:%=intel/iwlwifi/iwlwifi-%.ucode) $(patsubst %,intel/iwlwifi/iwlwifi-%.pnvm,so-a0-gf-a0 so-a0-gf4-a0 ty-a0-gf-a0)
wifi-firmware:
	@mkdir -p firmware; for f in $(WIFI_NAMES); do n=$${f##*/}; p=$(WIFI_FIRMWARE_DIR)/$$f; [ -s firmware/$$n ] && continue; \
		[ -f $$p ] || [ -f $$p.zst ] || [ -f $$p.xz ] || p=$(WIFI_FIRMWARE_DIR)/$$n; \
		if [ -f $$p ]; then cp $$p firmware/$$n; \
		elif [ -f $$p.zst ]; then zstd -dqf $$p.zst -o firmware/$$n; \
		elif [ -f $$p.xz ]; then xz -dc $$p.xz > firmware/$$n; \
		else echo "   $$n is not in $(WIFI_FIRMWARE_DIR); get the linux-firmware package"; continue; fi; \
		echo "=> firmware/$$n"; done
