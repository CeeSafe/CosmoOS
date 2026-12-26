#!/usr/bin/env python3
"""Prove that a Linux program could not open a directory with O_PATH (LX-47; docs/audit/2026-12-25-linux-o-path-report.md).

    o-path-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

Boots a release image and runs lxpath, which walks from the root by one directory at a time:
  fixed  each part passes.
  --old  the first open is refused.

--old has lxconv.cee as it was before the fix, and all else as it is. The boot's log stays under
out/o-path-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "linux: a directory opened with O_PATH"
FILES = ("compat/linux/lxconv.cee",)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "o-path-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"op-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = subprocess.check_output(["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings",
                                           f"--grep={SUBJECT}", a.tree], text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}")
            subprocess.run(["git", "-C", str(tree), "checkout", "-q", sha + "^", "--", *FILES], check=True)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        sys.path.insert(0, str(ROOT / "tests" / "boot"))
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        boot = Boot("lxpath", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work),
                    {"QEMU_ARCH": a.arch, "QEMU_SMP": str(a.smp)}, 300)
        try:
            boot.wait_prompt("the prompt")
            said = boot.run("/boot/tests/linux/lxpath")
        finally:
            boot.kill()
        failed = re.findall(r"^lxpath: FAIL (\S.*?)\s*$", said, re.M)
        refused = bool(failed) and failed[0].startswith("dir >= 0")
        passed = re.search(r"^lxpath: ok\s*$", said, re.M) is not None
        ok = refused if a.old else passed and not failed
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: "
              f"{'; '.join(failed) or ('every part passed' if passed else 'no verdict')} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
