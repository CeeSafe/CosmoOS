#!/usr/bin/env python3
"""Prove net_workers_barrier waits for the packets queued before it.

    net-barrier-packets-probe.py --arch x86_64|aarch64 [--old] [--tree REV]

A receive worker takes up to 64 packets and then its work items, and the
barrier was an item: a packet that came between the two was handled after
the barrier had returned. net-pf-clear failed so on one CPU ("translated
to the guest") once a woken thread could interrupt the worker that woke it
(SMP-14). net-barrier-packets (every debug boot) holds a
worker in an item while 70 packets are queued, and requires all of them
handled when the barrier returns. --old has the barrier's handler take no
packets, in a throwaway worktree: it fails every time. One CPU. Logs stay
under out/net-barrier-packets-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = 'kernel-services/network/netif.cee'
FIXED = '    takePackets(q, mbufq_len(q));\n'
OLD_LINES = ['net-barrier-packets: the barrier returned before a packet']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arch", required=True, choices=("x86_64", "aarch64"))
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / 'net-barrier-packets-probe' / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        sys.exit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            source = tree / SOURCE
            text = source.read_text()
            if text.count(FIXED) != 1:
                sys.exit(f"{SOURCE} has not the one line that --old takes out")
            source.write_text(text.replace(FIXED, ''))
        make = "gmake" if sys.platform == "darwin" else "make"
        serial = work / "boot.serial"
        with (work / "boot.result").open("w") as out:
            rc = subprocess.run([make, "-C", str(tree), f"ARCH={a.arch}", f"BOOT_LOG={serial}", "test"], env={**os.environ, "QEMU_SMP": "1"},
                                stdout=out, stderr=subprocess.STDOUT).returncode
        log = serial.read_text(errors="replace") if serial.exists() else ""
        hit = next((p for p in OLD_LINES if p in log), None)
        if a.old:
            ok = rc != 0 and hit is not None
            seen = f"it fails: {hit}" if hit else "no failure of the kind named"
        else:
            ok = rc == 0 and hit is None
            seen = "the boot passes" if ok else (f"it fails: {hit}" if hit else "the boot fails")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
