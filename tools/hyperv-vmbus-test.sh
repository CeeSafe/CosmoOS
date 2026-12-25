#!/bin/bash
# hyperv-vmbus-test.sh - DRV-20's and DRV-22's acceptance test: CosmoOS's VMBus storage (storvsc) and network
# adapter (netvsc) on Hyper-V generation 2 (drivers/vmbus/; docs/drivers/vmbus/).
#
# Run inside WSL on a Windows host with Hyper-V, from the repository's root, like tools/hyperv-vmx-run.sh (which it
# runs, with the same --dir, --name, --cpus, --memory and --no-build):
#
#   tools/hyperv-vmbus-test.sh [--dir 'D:\CosmoOS\hyperv'] [--name CosmoOS-C1] [--switch NAME] [--no-build] ...
#
# Three more drives go on the VM's SCSI controller beside the boot disk: a data disk and a CD image, each with
# random contents after a marker block ("COSMOOS VMBUS DATA"), and a scratch disk ("COSMOOS VMBUS SCRATCH"). The
# kernel (storvsc's harness check) logs the FNV-1a hash of the data disk's and the CD's first 4 MiB, and writes,
# flushes and reads back 256 KiB of the scratch disk. It passes when the boot disk's partition is found, both hashes
# are the files' own, the scratch check succeeds and the scratch VHDX holds the written pattern when read on this side.
#
# A network adapter goes on the virtual switch --switch names ("Default Switch", which answers DHCP, on a Windows
# client; a server has only the switches it was given). It passes when netvsc brings it up and DHCP answers over it.
set -u
dir='C:\cosmoos-hyperv'
name=CosmoOS-VMX
switch='Default Switch'
pass=()
while [ $# -gt 0 ]; do
    case "$1" in
        --dir) dir="$2"; pass+=("$1" "$2"); shift 2 ;;
        --name) name="$2"; pass+=("$1" "$2"); shift 2 ;;
        --cpus|--memory) pass+=("$1" "$2"); shift 2 ;;
        --switch) switch="$2"; shift 2 ;;
        --no-build) pass+=("$1"); shift ;;
        *) echo "usage: $0 [--dir WINDOWS_DIR] [--name VM] [--cpus N] [--memory GiB] [--switch NAME] [--no-build]" >&2; exit 2 ;;
    esac
done
wdir=$(wslpath -u "$dir")
mkdir -p "$wdir"
fail() { echo "FAIL $*"; echo "vmbus: FAIL"; exit 1; }

# The drives: 8 MiB each (the CD a whole number of 2048-byte sectors), the marker in the first 512 bytes.
make_marked() {   # make_marked FILE MARKER RANDOM(0|1)
    python3 - "$1" "$2" "$3" <<'EOF'
import os, sys
path, mark, rand = sys.argv[1], sys.argv[2].encode(), sys.argv[3] == "1"
size = 8 * 1024 * 1024
body = os.urandom(size) if rand else bytes(size)
open(path, "wb").write(mark + body[len(mark):])
EOF
}
fnv() {   # the FNV-1a 64 hash of a file's first 4 MiB, as the kernel prints it (%llx)
    python3 - "$1" <<'EOF'
import sys
h = 0xcbf29ce484222325
for b in open(sys.argv[1], "rb").read(4 * 1024 * 1024):
    h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
print(format(h, "x"))
EOF
}
make_marked "$wdir/vmbus-data.img" "COSMOOS VMBUS DATA" 1
make_iso() {   # make_iso FILE: a minimal ISO 9660 image of 8 MiB (Hyper-V refuses a DVD that is not one): the marker
              # in its system area (sectors 0-15), its descriptors and empty root directory, then random data
    python3 - "$1" <<'EOF'
import os, struct, sys
SECTOR, TOTAL = 2048, 4096
def both16(v): return struct.pack("<H", v) + struct.pack(">H", v)
def both32(v): return struct.pack("<I", v) + struct.pack(">I", v)
def dirent(extent, ident):
    rec = bytes([33 + len(ident), 0]) + both32(extent) + both32(SECTOR) + bytes(7) + bytes([2, 0, 0]) + both16(1) \
        + bytes([len(ident)]) + ident
    return rec + (b"\0" if len(rec) % 2 else b"")
img = bytearray(os.urandom(TOTAL * SECTOR))
img[:16 * SECTOR] = b"COSMOOS VMBUS DATA" + os.urandom(16 * SECTOR - 18)
pvd = bytearray(SECTOR)
pvd[0:7] = b"\x01CD001\x01"
pvd[8:40] = b" " * 32
pvd[40:72] = b"COSMOOS_VMBUS".ljust(32)
pvd[80:88] = both32(TOTAL)
pvd[120:124] = both16(1)
pvd[124:128] = both16(1)
pvd[128:132] = both16(SECTOR)
pvd[132:140] = both32(10)
pvd[140:144] = struct.pack("<I", 18)
pvd[148:152] = struct.pack(">I", 19)
root = dirent(20, b"\0")
pvd[156:156 + len(root)] = root
pvd[190:813] = b" " * 623
pvd[813:881] = (b"0" * 16 + b"\0") * 4
pvd[881] = 1
img[16 * SECTOR:17 * SECTOR] = pvd
img[17 * SECTOR:18 * SECTOR] = b"\xffCD001\x01" + bytes(SECTOR - 7)
img[18 * SECTOR:19 * SECTOR] = bytes([1, 0]) + struct.pack("<IH", 20, 1) + bytes(2) + bytes(SECTOR - 10)
img[19 * SECTOR:20 * SECTOR] = bytes([1, 0]) + struct.pack(">IH", 20, 1) + bytes(2) + bytes(SECTOR - 10)
entries = dirent(20, b"\0") + dirent(20, b"\1")
img[20 * SECTOR:21 * SECTOR] = entries + bytes(SECTOR - len(entries))
open(sys.argv[1], "wb").write(img)
EOF
}
make_iso "$wdir/vmbus-cd.iso"
make_marked "$wdir/vmbus-scratch.img" "COSMOOS VMBUS SCRATCH" 0
data_hash=$(fnv "$wdir/vmbus-data.img")
cd_hash=$(fnv "$wdir/vmbus-cd.iso")
powershell.exe -NoProfile -Command "Stop-VM -Name '$name' -TurnOff -Force -ErrorAction SilentlyContinue" >/dev/null 2>&1 || true
rm -f "$wdir/vmbus-data.vhdx" "$wdir/vmbus-scratch.vhdx"
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$wdir/vmbus-data.img" "$wdir/vmbus-data.vhdx" || fail "qemu-img"
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$wdir/vmbus-scratch.img" "$wdir/vmbus-scratch.vhdx" || fail "qemu-img"

tools/hyperv-vmx-run.sh "${pass[@]}" --until 'root: |KERNEL PANIC|ceesafe panic' \
    --disk "$dir\\vmbus-data.vhdx" --disk "$dir\\vmbus-scratch.vhdx" --dvd "$dir\\vmbus-cd.iso" --switch "$switch" > /dev/null 2>&1
log=out/x86_64-debug/hyperv-serial.log
[ -s "$log" ] || fail "no serial log"
grep -aE "vmbus:|storvsc:|netvsc:|dhcp: eth" "$log" | sed 's/^\[[^]]*\] //'

grep -aq "vmbus: connected, protocol" "$log" || fail "VMBus did not connect"
nic=$(grep -aoE "netvsc: channel [0-9]+ is eth[0-9]+, MAC [0-9a-f:]+, link up" "$log" | grep -oE "eth[0-9]+" | head -1)
[ -n "$nic" ] || fail "no network adapter with its link up"
grep -aqE "dhcp: $nic: bound to " "$log" || fail "no DHCP lease on $nic"
grep -aqE "part: sda1: sda partition 1" "$log" || fail "the boot disk's partition was not found"
grep -aqE "storvsc: [a-z0-9]+: data disk: 4 MiB read, FNV-1a $data_hash\$" "$log" || fail "the data disk's hash is not $data_hash"
grep -aqE "storvsc: LUN [0-9]+: CD-ROM sd[a-z]+, [0-9]+ blocks of 2048 bytes" "$log" || fail "no 2048-byte CD-ROM"
grep -aqE "storvsc: [a-z0-9]+: data disk: 4 MiB read, FNV-1a $cd_hash\$" "$log" || fail "the CD's hash is not $cd_hash"
grep -aqE "storvsc: [a-z0-9]+: scratch disk: 256 KiB written, flushed and read back" "$log" || fail "the scratch check failed"
qemu-img convert -f vhdx -O raw "$wdir/vmbus-scratch.vhdx" "$wdir/vmbus-scratch.img" || fail "qemu-img"
python3 - "$wdir/vmbus-scratch.img" <<'EOF' || fail "the scratch VHDX does not hold the written pattern"
import sys
d = open(sys.argv[1], "rb").read()
for r in range(4):
    at = (8 + r * 128) * 512
    want = bytes((i * 7 + r * 13 + (i >> 9)) & 0xFF for i in range(65536))
    sys.exit(1) if d[at:at + 65536] != want else None
EOF
echo "vmbus: PASS"
