# Third-party material

The [LICENSE](LICENSE) of MrHakOS does not cover these. They belong to their owners and keep their own terms.

| What | Where | Terms |
|---|---|---|
| Intel Wi-Fi firmware | `firmware/iwlwifi-*`, and in the built images | [Intel](licenses/intel-wifi-firmware.txt) |
| Intel Bluetooth firmware | only in built images and releases, when `make wifi-firmware` added it (`ibt-*.sfi`) | [Intel](licenses/intel-bluetooth-firmware.txt) |
| Broadcom Wi-Fi firmware | `firmware/brcmfmac*`, and in the built images | [Broadcom](licenses/broadcom-wifi-firmware.txt) |
| MediaTek Wi-Fi firmware | only in built images and releases, when `make wifi-firmware` added it | [MediaTek](licenses/mediatek-wifi-firmware.txt) |
| Adwaita Sans, as drawn letters | `src/fonts/font_web.inc`, `font_more.inc` | [SIL Open Font License 1.1](licenses/adwaita-sans.txt) |
| IBM Plex Sans, as drawn letters | `src/fonts/font.inc`, `font_ui.inc` | [SIL Open Font License 1.1](licenses/ibm-plex-sans.txt) |
| Noto Sans Arabic, Hebrew and Tifinagh, as drawn letters | `src/fonts/font_more.inc` | [SIL Open Font License 1.1](licenses/noto-sans.txt) |
| DejaVu Sans Mono, as drawn letters | `src/fonts/font.inc`, `font_web.inc` | [Bitstream Vera and others](licenses/dejavu-sans-mono.txt) |
| Adobe Glyph List: names of letters | `src/media/pdf_tables.inc`, made by `scripts/generate/make_pdf_tables.py` | [BSD 3-Clause, Adobe](licenses/adobe-glyph-list.txt). The widths of the standard fonts in the same file were measured from the URW fonts, and the list was read from an installed Ghostscript; no letter shapes and no code of either are included |
| Numbers of the MP3 standard (ISO 11172-3, 13818-3) | `src/media/mp3_tables.inc`, made by `scripts/generate/make_mp3_tables.py` | Facts of the standard: codes, bands and the filter window. They were read from the installed libraries LAME and FFmpeg; no code of either is included |
| GRUB | in the ISO and USB images you build, and in `mrhakos.sys` of the releases | [GNU GPL 3 or later](https://www.gnu.org/licenses/gpl-3.0.html). Not changed by us. The releases use GRUB 2.16 as packaged by Arch Linux; source: [GRUB 2.16](https://gitlab.freedesktop.org/gnu-grub/grub/-/tree/grub-2.16), [package 2:2.16-1](https://gitlab.archlinux.org/archlinux/packaging/packages/grub/-/tree/2-2.16-1) |
| shim 16.1 and MokManager | `secureboot/`, and in signed images | [BSD 2-Clause, OpenSSL and others](licenses/shim.txt). The files of the Debian packages `shim-signed` 1.51~1+deb13u1 and `shim-helpers-amd64-signed`, not changed, so that the signatures stay valid; source: [shim 16.1](https://github.com/rhboot/shim/tree/16.1). This product includes software developed by the OpenSSL Project for use in the OpenSSL Toolkit (http://www.openssl.org/) and cryptographic software written by Eric Young (eay@cryptsoft.com) |
| Droid Sans Fallback, Twemoji | downloaded from Alpine Linux when a page needs these letters and the user agrees, not part of this repository | Apache 2.0; Twemoji graphics by Twitter, Inc and other contributors, [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/) |
| Programs installed with `pkg` | downloaded from Alpine Linux, not part of this repository | each its own |
