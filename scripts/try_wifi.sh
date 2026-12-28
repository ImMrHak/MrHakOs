#!/bin/bash
# Lend this computer's MediaTek Wi-Fi card to MrHakOS in QEMU, in this terminal.
#   sudo scripts/try_wifi.sh [PCI-ADDRESS]
# The card is given back to Linux when QEMU ends (Ctrl+A, then X).
set -eu
cd "$(dirname "$0")/.."
image=${IMAGE:-bin/mrhakos64.img}
die() { echo "$*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run it with sudo"
card=${1:-$(lspci -Dn | awk '$3 ~ /^14c3:(0616|7922|7961|0608)$/ {print $1; exit}')}
[ -n "$card" ] || die "no MediaTek MT7921/MT7922 card found"
sys=/sys/bus/pci/devices/$card
[ -e "$sys/iommu_group" ] || die "the IOMMU is off; enable it (VT-d / AMD-Vi) in the firmware settings"
others=
for d in "$sys"/iommu_group/devices/*; do # bridges in the group do not matter
    [ "$(basename "$d")" = "$card" ] || [[ $(cat "$d/class") == 0x0604* ]] || others+=" $(basename "$d")"
done
[ -z "$others" ] || die "the card shares its IOMMU group with: $others"
for net in "$sys"/net/*; do
    [ -e "$net" ] || continue
    [ "$(cat "$net/operstate")" != up ] || die "$(basename "$net") is in use; disconnect Wi-Fi first"
done
old=$(basename "$(readlink -f "$sys/driver" 2>/dev/null)" 2>/dev/null || true)
back() {
    echo > "$sys/driver_override"
    echo "$card" > /sys/bus/pci/drivers/vfio-pci/unbind 2>/dev/null || true
    echo "$card" > /sys/bus/pci/drivers_probe
    echo "Card $card given back to ${old:-Linux}."
}
trap back EXIT
modprobe vfio-pci
echo vfio-pci > "$sys/driver_override"
[ -z "$old" ] || echo "$card" > "$sys/driver/unbind"
echo "$card" > /sys/bus/pci/drivers_probe
echo "Type: sudo wifiscan      then: sudo wificonnect \"NAME\"      Ctrl+A X ends."
qemu-system-x86_64 -enable-kvm -cpu host -m 1024 -snapshot -drive "file=$image,format=raw,if=ide" \
    -nic none -device "vfio-pci,host=$card" -display none -serial mon:stdio -no-reboot
