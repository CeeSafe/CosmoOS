#!/usr/bin/env python3
"""Prove that a seek in /dev/null was refused (LX-48;
docs/audit/2026-12-26-null-seek-report.md).

    null-seek-probe.py [--old] [--arch x86_64|aarch64] [--tree REV]

Builds and runs tests/host/test_vfs, which seeks in a device that is always at
its start, and in one that is not.
  fixed  it passes.
  --old  every device file refuses the seek, and the test's check of it fails.

The test is built in ARCH's tree and runs on this computer, so no machine is
booted; `lxdev` seeks on both in the whole boots. The build
is in a throwaway worktree. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "kernel-services/vfs/vfs_file.cee"
OLD = (("if (chr.isNull() || !Ptr.toBorrow(chr).rewinds) {", "if (true) {"),)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="nsp-", dir=ROOT / "out"))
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
        test = tree / "out" / f"{a.arch}-debug" / "host" / "test_vfs"
        built = subprocess.run([make, "-C", str(tree), "-j2", f"ARCH={a.arch}", "BUILD=debug", str(test)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the test does not build:\n{built.stdout[-2000:]}")
        run = subprocess.run([str(test)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        said = next((ln.strip() for ln in run.stdout.splitlines() if "FAIL" in ln), "no check failed")
        ok = (run.returncode != 0 and "seek" in said) if a.old else (run.returncode == 0 and said == "no check failed")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={'old' if a.old else 'fixed'}: {said}, exit {run.returncode}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
