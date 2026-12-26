#!/bin/sh
# mkimage.sh OUTPUT.img BOOTX64.EFI kernel.elf boot.tar cmdline manifest [secureboot.cer]
#
# Build the boot disk: a GPT disk whose partition 1 is a FAT32 EFI System
# Partition holding the UEFI loader at the removable-media fallback path,
# the kernel where the loader expects it, the boot archive (init and
# boot-time kernel modules, see mkbootarchive.py), the command line
# \cosmo\cmdline and the signed manifest \cosmo\manifest over those three
# (mkmanifest.py; docs/boot/design.md, "Verified boot"). A seventh file is
# the certificate of the loader's own signature, \cosmo.cer (not in
# \cosmo, where an upgrade allows its own files only): a
# machine's firmware menu enrolls it from there ("Secure Boot"). Uses mtools and
# scripts/mkgpt.py, so no root or loop devices are needed on any host. The
# installer copies partition 1 byte for byte (roadmap M2, M5).
set -eu

out=$1
loader=$2
kernel=$3
archive=$4
cmdline=$5
manifest=$6
cert=${7:-}
here=$(cd "$(dirname "$0")" && pwd)

# 64 MiB is the smallest size mformat reliably formats as FAT32. The boot
# disk's ESP is that size: the installer copies it, and a debug build's
# files fit. MKIMAGE_ESP=fit makes it as large as the files need, 64 MiB
# at least: the installer ISO's disk (make iso), whose archive also holds
# the installed ESP (docs/boot/design.md, "The installer ISO"). The files,
# a sixteenth more for the FAT and the clusters' slack, and 4 MiB.
size_mib=64
if [ "${MKIMAGE_ESP:-}" = fit ]; then
    bytes=0
    for f in "$loader" "$kernel" "$archive" "$cmdline" "$manifest"; do
        bytes=$((bytes + $(wc -c < "$f")))
    done
    need=$(( (bytes + bytes / 16 + 4 * 1048576 + 1048575) / 1048576 ))
    [ "$need" -gt "$size_mib" ] && size_mib=$need
fi

# An upgrade holds two sets on the boot partition at once, and every installed system's is 64 MiB: from a set that is
# more than half of what is there nobody could upgrade. MKIMAGE_TWO_SETS (a release build) refuses one.
if [ -n "${MKIMAGE_TWO_SETS:-}" ]; then
    set_bytes=$(cat "$kernel" "$archive" "$cmdline" "$manifest" | wc -c)
    if [ "$set_bytes" -gt 31457280 ]; then
        echo "mkimage: a boot set of $set_bytes bytes: two do not fit on an installed system's 64 MiB boot partition" >&2
        exit 1
    fi
fi

esp="$out.esp.tmp"
rm -f "$esp"
dd if=/dev/zero of="$esp" bs=1048576 count=$size_mib status=none 2>/dev/null \
    || dd if=/dev/zero of="$esp" bs=1048576 count=$size_mib 2>/dev/null

# A fixed volume serial: the image is a function of its inputs.
mformat -i "$esp" -F -v COSMOOS -N 434f534d ::
mmd -i "$esp" ::/EFI ::/EFI/BOOT ::/cosmo
mcopy -i "$esp" "$loader" "::/EFI/BOOT/$(basename "$loader")"
mcopy -i "$esp" "$kernel" ::/cosmo/kernel.elf
mcopy -i "$esp" "$archive" ::/cosmo/boot.tar
mcopy -i "$esp" "$cmdline" ::/cosmo/cmdline
mcopy -i "$esp" "$manifest" ::/cosmo/manifest
[ -z "$cert" ] || mcopy -i "$esp" "$cert" ::/cosmo.cer

python3 "$here/mkgpt.py" "$out.tmp" "$esp"
rm -f "$esp"
mv "$out.tmp" "$out"
