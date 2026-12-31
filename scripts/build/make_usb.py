#!/usr/bin/env python3
"""Build a USB stick image that starts in legacy BIOS and in UEFI mode.

    make_usb.py OUTPUT LONGMODE_ELF KERNEL32_ELF UEFI_LOADER VERSION [CERTIFICATE.cer]

With a certificate the loader has to be signed by its key. Then the image also starts with
Secure Boot, by way of shim (secureboot/), once its owner has allowed that certificate.

Needs grub-mkimage (GRUB with the i386-pc and x86_64-efi platforms), mtools and
mkfs.vfat. No root, no mounting. GRUB_DIR names another GRUB module directory.
Write the result to a stick with scripts/write_usb.py.
"""
import os
import shutil
import subprocess
import sys
import tempfile

SECTOR = 512
START = 2048            # first sector of the FAT partition
SLOT = 96 * 2048         # of the partition; src/storage/install.cpp knows this size and these places
SECTORS = START + SLOT  # whole image; an update needs as much room again behind it
MODULES = ("part_msdos part_gpt fat normal configfile multiboot2 video video_fb echo sleep boot ls "
           "reboot halt test font minicmd search search_fs_file cpuid keystatus").split()

# There is nothing to choose: the menu stays hidden and picks the kernel for the
# processor. It shows when Shift is held (BIOS), or after Esc in the UEFI loader.
# `boot` stands in the entries because gfxpayload is forgotten after them.
MENU = """set default=0
set timeout_style=hidden
set timeout=0
if [ "$grub_platform" = efi ]; then set timeout_style=menu; set timeout=5; fi
if keystatus --shift; then set timeout_style=menu; set timeout=-1; fi
if [ "$grub_platform" = efi ]; then set way=mrhakos.uefi; else set way=mrhakos.bios; fi
if cpuid -l; then set kernel=new64; else set kernel=new32; fi
menuentry "MrHakOS" {
 multiboot2 /boot/$kernel.elf $way mrhakos.from=stick
 set gfxpayload=auto
 boot
}
menuentry "MrHakOS, safe start (no USB, no network, simple screen)" {
 multiboot2 /boot/$kernel.elf mrhakos.nousb mrhakos.nonet mrhakos.nogpu mrhakos.nopad mrhakos.nokeep mrhakos.noacpi $way mrhakos.from=stick
 set gfxpayload=1024x768x32,auto
 boot
}
"""


def main():
    if len(sys.argv) not in (6, 7):
        sys.exit(__doc__)
    out, kernels = sys.argv[1], dict(zip(("new64", "new32"), sys.argv[2:4]))
    grub = os.environ.get("GRUB_DIR", "/usr/lib/grub")
    missing = [t for t in ("grub-mkimage", "mcopy", "mkfs.vfat") if not shutil.which(t)]
    missing += [p for p in ("i386-pc", "x86_64-efi") if not os.path.isdir(f"{grub}/{p}")]
    if missing:
        sys.exit("missing: " + ", ".join(missing) + " (packages grub, mtools and dosfstools)")
    major, minor = map(int, sys.argv[5].split("."))
    with tempfile.TemporaryDirectory() as t:
        os.makedirs(f"{t}/tree/EFI/BOOT")
        os.makedirs(f"{t}/tree/boot/grub")
        for name, path in kernels.items():
            shutil.copy(path, f"{t}/tree/boot/{name}.elf")
        open(f"{t}/tree/boot/grub/grub.cfg", "w").write(MENU)
        open(f"{t}/early", "w").write("search --no-floppy --set=root --file /boot/new64.elf\n"
                                      "set prefix=($root)/boot/grub\nconfigfile /boot/grub/grub.cfg\n")

        def image(platform, target, extra):
            subprocess.run(["grub-mkimage", "-d", f"{grub}/{platform}", "-O", platform, "-c", f"{t}/early",
                            "-p", "/boot/grub", "-o", target, *MODULES, *extra], check=True)

        # The loader reads there where it lies; the installer changes the word (markPlace in install.cpp).
        open(f"{t}/tree/boot/place.txt", "w").write("mrhakos.from=stick\n")
        if len(sys.argv) == 7:
            here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "secureboot")
            shutil.copy(f"{here}/shimx64.efi", f"{t}/tree/EFI/BOOT/BOOTX64.EFI")
            shutil.copy(f"{here}/mmx64.efi", f"{t}/tree/EFI/BOOT/mmx64.efi")
            shutil.copy(sys.argv[4], f"{t}/tree/EFI/BOOT/grubx64.efi")
            shutil.copy(sys.argv[6], f"{t}/tree/mrhakos.cer")
        else:
            shutil.copy(sys.argv[4], f"{t}/tree/EFI/BOOT/BOOTX64.EFI")
        image("x86_64-efi", f"{t}/tree/EFI/BOOT/GRUBFULL.EFI", ["efi_gop"])
        if os.path.isdir(f"{grub}/i386-efi"):
            image("i386-efi", f"{t}/tree/EFI/BOOT/BOOTIA32.EFI", ["efi_gop"])
        image("i386-pc", f"{t}/core", ["biosdisk", "vbe"])

        fat = f"{t}/fat"
        with open(fat, "wb") as f:
            f.truncate((SECTORS - START) * SECTOR)
        subprocess.run(["mkfs.vfat", "-F", "32", "-s", "2", "-n", "MRHAKOS", "-i", f"4D48{major * 100 + minor:04X}", "-h", str(START), fat],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["mcopy", "-s", "-i", fat, *(f"{t}/tree/{n}" for n in sorted(os.listdir(f"{t}/tree"))), "::/"], check=True)

        # The boot sector loads the sector after it, which loads the rest of
        # GRUB from the free space before the partition.
        boot = bytearray(open(f"{grub}/i386-pc/boot.img", "rb").read())
        core = open(f"{t}/core", "rb").read()
        if len(boot) != SECTOR or int.from_bytes(boot[0x5C:0x64], "little") != 1 or len(core) > (START - 1) * SECTOR:
            sys.exit("this GRUB version has another boot sector layout")
        boot[0x66:0x68] = b"\x90\x90"  # as grub-install does for hard disks
        boot[440:446] = os.urandom(4) + b"\0\0"
        entry = b"\x80\xfe\xff\xff\x0c\xfe\xff\xff" + START.to_bytes(4, "little") + (SECTORS - START).to_bytes(4, "little")
        boot[446:512] = entry.ljust(64, b"\0") + b"\x55\xaa"
        with open(out, "wb") as f:
            f.write(boot + core)
            f.seek(START * SECTOR)
            with open(fat, "rb") as src:
                shutil.copyfileobj(src, f)
    print(f"=> {out}: write it with `sudo python3 scripts/write_usb.py /dev/sdX {out}`")


main()
