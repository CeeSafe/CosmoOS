#!/usr/bin/env python3
"""Prove that two processors that write to the audit log at once stopped the
kernel (SEC-28; docs/audit/2026-12-27-audit-clock-report.md).

    audit-clock-probe.py [--old] [--tree REV]

Builds and runs tests/host/test_audit, whose clock steps back between two
records, as it does for a processor that read it before another one's record.
  fixed  it passes.
  --old  the time between the two is computed below zero, and the check that
         every CeeSafe subtraction has ends the test; in the kernel that is a
         panic.

The code is the same on every architecture, so no machine is booted. The build
is in a throwaway worktree. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "kernel/process/audit.cee"
OLD = (("now.saturatingSub(t.at) < AGAIN_NS", "now - t.at < AGAIN_NS"),
       ("now.saturatingSub(g.filled) / REFILL_NS", "(now - g.filled) / REFILL_NS"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="acp-", dir=ROOT / "out"))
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
        test = tree / "out" / "x86_64-debug" / "host" / "test_audit"
        built = subprocess.run([make, "-C", str(tree), "-j2", "ARCH=x86_64", "BUILD=debug", str(test)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the test does not build:\n{built.stdout[-2000:]}")
        run = subprocess.run([str(test)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        said = next((ln.strip() for ln in run.stdout.splitlines() if "overflow" in ln), "no overflow")
        ok = (run.returncode != 0 and "audit.cee" in said) if a.old else (run.returncode == 0 and said == "no overflow")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={'old' if a.old else 'fixed'}: {said}, exit {run.returncode}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
