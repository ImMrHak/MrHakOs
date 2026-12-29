# Third-party material

The [LICENSE](LICENSE) of MrHakOS does not cover these. They belong to their owners and keep their own terms.

| What | Where | Terms |
|---|---|---|
| Intel Wi-Fi firmware | `firmware/iwlwifi-*`, and in the built images | [Intel](licenses/intel-wifi-firmware.txt) |
| Broadcom Wi-Fi firmware | `firmware/brcmfmac*`, and in the built images | [Broadcom](licenses/broadcom-wifi-firmware.txt) |
| MediaTek Wi-Fi firmware | only in built images, when `make wifi-firmware` added it | [MediaTek](licenses/mediatek-wifi-firmware.txt) |
| Adwaita Sans, as drawn letters | `src/libc/font_web.inc`, `font_more.inc` | [SIL Open Font License 1.1](licenses/adwaita-sans.txt) |
| IBM Plex Sans, as drawn letters | `src/libc/font.inc`, `font_ui.inc` | [SIL Open Font License 1.1](licenses/ibm-plex-sans.txt) |
| Noto Sans Arabic, Hebrew and Tifinagh, as drawn letters | `src/libc/font_more.inc` | [SIL Open Font License 1.1](licenses/noto-sans.txt) |
| DejaVu Sans Mono, as drawn letters | `src/libc/font.inc`, `font_web.inc` | [Bitstream Vera and others](licenses/dejavu-sans-mono.txt) |
| GRUB | in ISO images made with `make iso` or `make grubiso` | [GNU GPL 3 or later](https://www.gnu.org/software/grub/) |
| Programs installed with `pkg` | downloaded from Alpine Linux, not part of this repository | each its own |
