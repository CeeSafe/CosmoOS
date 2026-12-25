#!/usr/bin/env python3
"""Prove that directories nested deep stopped the kernel
(VFS-18; docs/audit/2026-12-25-deep-dirs-report.md).

    deep-dirs-probe.py [--old] [--arch x86_64|aarch64] [--smp 1]
                       [--tree REV]

One debug boot runs tests/linux/lxtest.c, which makes 400 directories, each in
the one before, in a ramfs, and unmounts it:
  fixed  the program passes, and the boot goes on.
  --old  the kernel stops there, out of stack.

--old puts the recursion back in a throwaway worktree. The boot's log stays
under out/deep-dirs-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD = (
    ("kernel-services/vfs/ramfs.cee", "            dir = child; // it goes when it is empty\n",
     "            releaseTree(child);\n            unname(child);\n"),
)
OK = r"^LINUXTEST: PASS"
STOP = r"^KERNEL PANIC: "


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "deep-dirs-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"dd-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for name, new, old in OLD if a.old else ():
            text = (tree / name).read_text()
            if text.count(new) != 1:
                sys.exit(f"{name}: anchor not found exactly once: {new.strip()!r}")
            (tree / name).write_text(text.replace(new, old))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        text = ""
        if boot.exists():
            shutil.copy(boot, work)
            text = boot.read_text(errors="replace").replace("\r", "")
        passed, stopped = (bool(re.search(k, text, re.M)) for k in (OK, STOP))
        good = stopped and not passed if a.old else passed and not stopped
        seen = "the kernel stops" if stopped else "lxtest passes" if passed else "lxtest says nothing"
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
