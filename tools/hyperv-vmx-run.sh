#!/bin/bash
# hyperv-vmx-run.sh - Build CosmoOS x86-64, boot it in Hyper-V with nested VT-x, and check what only an Intel host
# runs: the VMX backend's guest self-tests and PCID (roadmap 1.2 C1; docs/kernel-services/virtualization/testing.md, "VMX on an Intel host").
#
# Run inside WSL on a Windows host with Hyper-V, from the repository's root, as a user whose Windows side may manage
# Hyper-V (an administrator, or a member of "Hyper-V Administrators"):
#
#   tools/hyperv-vmx-run.sh [--dir 'C:\cosmoos-hyperv'] [--name CosmoOS-VMX] [--cpus 2] [--memory GiB] [--no-build]
#       [--disk 'D:\x.vhdx']... [--dvd 'D:\x.iso'] [--until REGEX] [--timeout SECONDS] [--quiet SECONDS]
#
# Needs qemu-img (qemu-utils) in WSL. The image (out/x86_64-debug/cosmoos.img) is converted to a dynamic VHDX in
# --dir, which must be on a Windows drive; tools/hyperv-vmx-run.ps1 boots it and keeps COM1's log; the log, without
# carriage returns and colour codes, is out/x86_64-debug/hyperv-serial.log.
#
# Passes when the backend is VMX, every hv-* and asid-* self-test reports ok, PCID tags are on when the CPU offers
# them (asid: 12-bit tags) and the run reached the self-tests' verdict. Other failed self-tests are listed, not
# judged: six fail on Hyper-V generation 2, which has no PCI devices, PIT or NIC (docs/backlog.md: DRV-20, DRV-21,
# BLK-12, NET-27, USR-14); compare with that list before calling one new.
set -euo pipefail

dir='C:\cosmoos-hyperv'
name=CosmoOS-VMX
cpus=2
memory=''
build=1
until=''
timeout=''
quiet=''
disks=''
dvd=''
switch=''
spoof=''
while [ $# -gt 0 ]; do
    case "$1" in
        --dir) dir="$2"; shift 2 ;;
        --name) name="$2"; shift 2 ;;
        --cpus) cpus="$2"; shift 2 ;;
        --memory) memory="$2"; shift 2 ;;   # GiB, kept by the VM: a large guest of its own needs more
        --no-build) build=0; shift ;;
        --timeout) timeout="$2"; shift 2 ;;   # seconds the VM may run (400, or 600 with --until)
        --quiet) quiet="$2"; shift 2 ;;   # seconds without output that end the run (120)
        --until) until="$2"; shift 2 ;;   # a regular expression the run ends at, as well as the self-tests' verdict
        --disk) disks="${disks:+$disks,}$2"; shift 2 ;;   # a VHDX (Windows path) on the SCSI controller: storvsc (DRV-20)
        --dvd) dvd="$2"; shift 2 ;;   # an ISO (Windows path) in a SCSI DVD drive
        --switch) switch="$2"; shift 2 ;;   # a Hyper-V virtual switch to put a network adapter on: netvsc (DRV-22)
        --mac-spoofing) spoof=1; shift ;;   # that adapter may use other addresses than its own: a guest on the LAN (netns.md)
        *) echo "usage: $0 [--dir WINDOWS_DIR] [--name VM] [--cpus N] [--memory GiB] [--no-build] [--disk VHDX]... [--dvd ISO] [--switch NAME [--mac-spoofing]] [--until REGEX] [--timeout S] [--quiet S]" >&2; exit 2 ;;
    esac
done
[ -n "$until" ] && [ -z "$timeout" ] && timeout=600
command -v powershell.exe >/dev/null || { echo "hyperv-vmx-run: run this inside WSL on the Hyper-V host" >&2; exit 2; }
command -v qemu-img >/dev/null || { echo "hyperv-vmx-run: needs qemu-img (apt install qemu-utils)" >&2; exit 2; }

out=out/x86_64-debug
wdir=$(wslpath -u "$dir")
mkdir -p "$wdir" "$out"   # $out for the build's log, before a first build makes it
if [ "$build" = 1 ]; then
    make -j"$(nproc)" ARCH=x86_64 image > "$out/hyperv-build.log" 2>&1 || { tail -30 "$out/hyperv-build.log"; exit 1; }
fi
echo "hyperv-vmx-run: at $(git log --oneline -1 | cut -c1-80)"

ps1() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w "$wdir/hyperv-vmx-run.ps1")" "$@" 2>&1 | tr -d '\r'; }
cp tools/hyperv-vmx-run.ps1 "$wdir/"
# The VM must be off before its disk is replaced: the script turns it off first, so stop it through a short run.
powershell.exe -NoProfile -Command "Stop-VM -Name '$name' -TurnOff -Force -ErrorAction SilentlyContinue" >/dev/null 2>&1 || true
# The old disk goes first: written over by WSL, one has come out with wrong bytes from the same place on every time.
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$out/cosmoos.img" "$out/cosmoos.vhdx"
for try in 1 2 3 4; do
    rm -f "$wdir/cosmoos.vhdx"
    cp --sparse=never "$out/cosmoos.vhdx" "$wdir/cosmoos.vhdx" && sync && cmp "$out/cosmoos.vhdx" "$wdir/cosmoos.vhdx" && break
    [ "$try" != 4 ] || { echo "FAIL the disk's copy in $dir is not what was copied" >&2; exit 1; }
done
rm -f "$out/cosmoos.vhdx"
ps1 -Vhdx "$dir\\cosmoos.vhdx" -Log "$dir\\serial.log" -Name "$name" -Cpus "$cpus" ${memory:+-MemoryGB "$memory"} ${until:+-Until "$until"} ${timeout:+-TimeoutSec "$timeout"} ${quiet:+-QuietSec "$quiet"} \
    ${disks:+-Disks "$disks"} ${dvd:+-Dvd "$dvd"} ${switch:+-Switch "$switch"} ${spoof:+-MacSpoofing}

log="$out/hyperv-serial.log"
tr -d '\r' < "$wdir/serial.log" | sed 's/\x1b\[[0-9;]*[A-Za-z]//g' | grep -av '^\s*$' > "$log" || true
echo "hyperv-vmx-run: $(wc -l < "$log") lines in $log"

bad=0
verdict=$(grep -a -E -m1 'SELFTEST: (PASS|FAIL) \(' "$log" || true)
[ -n "$verdict" ] || { echo "FAIL the self-tests did not finish"; bad=1; }
grep -aq 'hv: backend vmx' "$log" && echo "ok   backend: $(grep -a -m1 'hv: backend' "$log" | sed 's/.*hv: //')" \
    || { echo "FAIL the hypervisor backend is not VMX"; bad=1; }
hv=$(grep -a -c 'SELFTEST: hv-' "$log" || true)
hvbad=$(grep -a 'SELFTEST: \(hv\|asid\)-' "$log" | grep -av '\.\.\. ok' || true)
if [ -n "$hvbad" ]; then echo "FAIL hv-/asid- self-tests:"; echo "$hvbad"; bad=1; else echo "ok   $hv hv-* self-tests and the asid-* ones"; fi
if grep -aq 'pcid=1 invpcid=1' "$log"; then
    if grep -aq "user-tables: a program's view" "$log"; then
        echo "ok   no PCID tags: the CPU needs page tables of the programs' own (docs/kernel/security/speculation.md)"
    else
        grep -aq 'asid: 12-bit tags' "$log" && echo "ok   PCID tags on (12-bit)" || { echo "FAIL the CPU has PCID and INVPCID but tags are off"; bad=1; }
    fi
else
    echo "note the CPU offers no PCID+INVPCID: the asid-* tests skipped"
fi
others=$(grep -a '\.\.\. FAIL' "$log" | grep -av 'SELFTEST: \(hv\|asid\)-' || true)
[ -z "$others" ] || { echo "other failures (see the header for the Hyper-V-only ones):"; echo "$others"; }
echo "hyperv-vmx-run: ${verdict:-no verdict}"
exit $bad
