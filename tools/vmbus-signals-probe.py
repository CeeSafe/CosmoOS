#!/usr/bin/env python3
"""Prove that the VMBus driver signalled the host for every packet
(DRV-43; docs/audit/2026-12-28-vmbus-signals-report.md).

    vmbus-signals-probe.py [--old] [--tree REV]

Builds and runs tests/host/test_vmbus, whose simulated Hyper-V counts signals.
  fixed  it passes: 64 frames that wait in the ring take one signal.
  --old  a signal goes out with every packet, and "signals" fails.

Hyper-V exists for this driver on x86-64 only, and no CI machine has one, so
no machine is booted; tools/hyperv-vmbus-test.sh is the test on a real one.
The build is in a throwaway worktree. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "drivers/vmbus/vmbus.cee"
NEW = "    if (!masked && read == write) {\n        signal(ch.connection);\n    }\n"
OLD = "    let _ = masked;\n    let _ = read;\n    signal(ch.connection);\n"
FAILS = "net()->signals == before + 1"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="vsp-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            text = (tree / FILE).read_text()
            if text.count(NEW) != 1:
                sys.exit(f"{FILE}: anchor not found exactly once: {NEW!r}")
            (tree / FILE).write_text(text.replace(NEW, OLD))
        make = "gmake" if sys.platform == "darwin" else "make"
        test = tree / "out" / "x86_64-debug" / "host" / "test_vmbus"
        built = subprocess.run([make, "-C", str(tree), "-j2", "ARCH=x86_64", "BUILD=debug", str(test)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the test does not build:\n{built.stdout[-2000:]}")
        run = subprocess.run([str(test)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        said = next((ln.strip() for ln in run.stdout.splitlines() if FAILS in ln), "no signal too many")
        ok = (run.returncode != 0 and FAILS in said) if a.old else (run.returncode == 0 and FAILS not in said)
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={'old' if a.old else 'fixed'}: {said}, exit {run.returncode}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
