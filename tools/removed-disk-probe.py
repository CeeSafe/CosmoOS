#!/usr/bin/env python3
"""Prove that a mirror's copy whose disk was pulled out could count as broken
(BLK-15; docs/audit/2026-12-27-removed-errors-report.md).

    removed-disk-probe.py [--old] [--tree REV]

Builds and runs tests/host/test_pool, where the driver of a disk that is gone
answers -EIO to a read, a write and a flush.
  fixed  the copy is MISSING each time, and the test passes.
  --old  it is FAULTED at the flush and ONLINE at the others, and the test
         fails.

The code is the same on every architecture, so no machine is booted. The build
is in a throwaway worktree. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "kernel-services/storage/pool.cee"
OLD = (("=> if (rc != 0 && goneOf(bd)) -ENODEV else rc;", "=> rc;"),)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="rdp-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            text = (tree / FILE).read_text()
            for new, old in OLD:
                if text.count(new) != 1:
                    sys.exit(f"{FILE}: anchor not found exactly once: {new!r}")
                text = text.replace(new, old)
            (tree / FILE).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        test = tree / "out" / "x86_64-debug" / "host" / "test_pool"
        built = subprocess.run([make, "-C", str(tree), "-j2", "ARCH=x86_64", "BUILD=debug", str(test)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the test does not build:\n{built.stdout[-2000:]}")
        run = subprocess.run([str(test)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        wrong = run.stdout.count("POOL_COPY_MISSING")
        ok = (run.returncode != 0 and wrong == 9) if a.old else run.returncode == 0
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={'old' if a.old else 'fixed'}: {wrong} of 9 pulled disks not MISSING, "
              f"exit {run.returncode}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
