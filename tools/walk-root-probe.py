#!/usr/bin/env python3
"""Prove that a program in a chroot could get out of it
(SEC-3; docs/audit/2026-12-25-walk-root-report.md).

    walk-root-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                       [--tree REV]

One debug boot runs tests/linux/lxtest.c, one of whose children walks out of a
directory by `..` in its chroot, 5000 times, while its parent moves that
directory out of the chroot and in again:
  fixed  the child ends with 0: no walk reached the file outside.
  --old  it ends with 7: one did.

--old takes the question whether the walk is still inside out of the walk
again, in a throwaway worktree. The boot's log stays under
out/walk-root-probe/<arch>-<mode>. Exit 0 when the mode shows what it should,
else 1.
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
    ("kernel-services/vfs/vfs_walk.cee", "        if (lrc == 0 && confined(mut w) && !vfs_dir_still(w.seen)) {\n",
     "        if (false && lrc == 0 && confined(mut w) && !vfs_dir_still(w.seen)) {\n"),
)
OK = r"^LINUXTEST: PASS"
OUT = r"'lxtest' exited with status 7 "  # the kernel's line: the program's own may have another in the middle


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "walk-root-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"wr-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        inside, escaped = (bool(re.search(k, text, re.M)) for k in (OK, OUT))
        good = escaped and not inside if a.old else inside and not escaped
        seen = "a walk got out" if escaped else "no walk got out" if inside else "lxtest says neither"
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
