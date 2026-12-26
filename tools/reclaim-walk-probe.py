#!/usr/bin/env python3
"""Prove that evicting a page from a full page cache walked the whole cache (MEM-16;
docs/audit/2026-12-26-reclaim-walk-report.md).

    reclaim-walk-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

The probe boots a release image with 512 MiB, so a page cache of up to 128, and reads a file of 224 MiB from a disk: the
first 96 MiB while the cache has room, and the last 48 when it is full and each page read evicts one.
  fixed  the last part is read at no less than the speed of the first: a page is there already.
  --old  the victim is looked for on the whole list, with interrupts off, as it was: slower than the first.

The boot's log stays under out/reclaim-walk-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
FOUND = "        let entry = Ptr.toBorrow(e as *pc_entry);\n        let refs = Ptr.toBorrow("
WALKED = """        var node = List.first(lru as *list_node);
        while (!node.isNull() && node != lruOf(e)) {
            node = List.next(lru as *list_node, node);
        }
        if (node.isNull()) { // never; without a use of `node` the C compiler leaves the walk out
            lruToHead(e);
        }
"""
MIB, PART = 224, 16      # the file's size, and what one dd reads
DISK = 512


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "reclaim-walk-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"rw-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        source = tree / "kernel-services" / "vfs" / "pagecache.cee"
        text = source.read_text()
        if text.count(FOUND) != 1:
            sys.exit(f"{source.name}: the victim is not taken where the probe looks for it")
        if a.old:
            source.write_text(text.replace(FOUND, WALKED + FOUND))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        disk = work / "data.img"
        with disk.open("wb") as f:
            f.truncate(DISK << 20)
        sys.path.insert(0, str(ROOT / "tests" / "boot"))
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        extra = f"-drive if=none,id=dd,format=raw,file={disk} -device virtio-blk-pci,drive=dd"
        boot = Boot("read", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work),
                    {"QEMU_ARCH": a.arch, "QEMU_SMP": str(a.smp), "QEMU_MEM": "512M", "QEMU_EXTRA": extra}, 600)
        rates = []
        try:
            boot.wait_prompt("the prompt")
            boot.per_command(900)
            dev = re.search(rf"^(\S+)\s+-\s+{DISK * 2048}\s", boot.run("cosmo-install --list"), re.M).group(1)
            made = boot.status(f"mkfs.cosmofs {dev} && mkdir -p /mnt/d && mount -t cosmofs /dev/{dev} /mnt/d && "
                               f"dd if=/dev/zero of=/mnt/d/big bs=1048576 count={MIB} && sync && umount /mnt/d && "
                               f"mount -t cosmofs /dev/{dev} /mnt/d", "made")
            if not re.search(r"^made=0$", made, re.M):
                sys.exit(f"the file could not be made: {made[-300:]}")
            boot.run("sleep 99999 < /mnt/d/big &")   # a file that nothing has open keeps no pages
            for at in range(0, MIB, PART):
                t0 = time.monotonic()
                boot.run(f"dd if=/mnt/d/big of=/dev/null bs=1048576 count={PART} skip={at}")
                rates.append(PART / (time.monotonic() - t0))
        finally:
            boot.kill()
            disk.unlink()
        room = sorted(rates[:96 // PART])[96 // PART // 2]
        full = sorted(rates[-(48 // PART):])[48 // PART // 2]
        ok = full < room * 0.9 if a.old else full >= room
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {room:.1f} MiB/s while the "
              f"cache has room, {full:.1f} when it is full ({' '.join(f'{r:.0f}' for r in rates)}; {work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
