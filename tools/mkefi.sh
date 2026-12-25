#!/bin/sh
# Makes assets/boot/efi.img, the UEFI start of the disc and of installed disks: a small FAT file system with GRUB as EFI/BOOT/BOOTX64.EFI
# (boot/efi/start.cfg is inside it) and the file TOS.CFG (boot/efi/tos.cfg) that it obeys. TOS.CFG has 32 KB in one piece, filled up with empty lines;
# kernel/core/diskboot.c finds it by its first bytes and writes its own.
#   tools/mkefi.sh [DIR]    DIR: GRUB's x86_64-efi modules (Debian and Ubuntu: package grub-efi-amd64-bin). Needs grub-mkimage, mkfs.vfat and mtools.
set -e
cd "$(dirname "$0")/../boot/efi"
D=${1:-/usr/lib/grub/x86_64-efi}
T=$(mktemp -d)
mkdir -p "$T/boot/grub"
cp start.cfg "$T/boot/grub/grub.cfg"
tar cf "$T/mem.tar" --format=ustar --owner=0 --group=0 --mtime=@1700000000 -C "$T" boot/grub/grub.cfg
grub-mkimage -d "$D" -O x86_64-efi -o "$T/BOOTX64.EFI" -p '(memdisk)/boot/grub' -m "$T/mem.tar" \
    memdisk tar part_msdos part_gpt fat iso9660 normal configfile search search_fs_file regexp multiboot test all_video efi_gop
{ cat tos.cfg; yes '' | head -c 32768; } | head -c 32768 > "$T/TOS.CFG"
rm -f efi.img
export SOURCE_DATE_EPOCH=1700000000 MTOOLS_SKIP_CHECK=1
truncate -s 1440K efi.img
mkfs.vfat -F 12 -n TOS-EFI -i 705E0F1 --invariant efi.img >/dev/null
mcopy -i efi.img "$T/TOS.CFG" ::TOS.CFG
mmd -i efi.img ::EFI ::EFI/BOOT
mcopy -i efi.img "$T/BOOTX64.EFI" ::EFI/BOOT/BOOTX64.EFI
ls -l "$T/BOOTX64.EFI" efi.img
mv efi.img ../../assets/boot/efi.img
rm -rf "$T"
