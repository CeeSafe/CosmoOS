#!/usr/bin/env python3
"""Prove LX-9: mremap refused a mapping that has no room to grow where it is,
also with MREMAP_MAYMOVE (docs/audit/2026-12-28-mremap-move-report.md).

    mremap-move-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                         [--tree REV]

One debug boot of `make test`, whose `lxtest` grows a page with another
mapping behind it, and 512 MiB of which little was touched:
  fixed  both move, with what they held, and the program passes.
  --old  the kernel's part of the fix is taken back and its test kept: the
         first is refused, and the program fails.

The boot runs in a throwaway worktree; its log stays under
out/mremap-move-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
# The commits that --old takes back, the newest first.
SUBJECTS = ("linux: a mapping that moves keeps its turns, moves down from the end, and says when it could not",
            "linux: mremap moves a mapping that has no room to grow where it is")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "mremap-move-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"mmp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for subject in SUBJECTS if a.old else ():
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{subject}' reachable from {a.tree}")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "kernel", "compat"])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        wrong = re.search(r"^LINUXTEST: FAIL mv > 0 && mv != ba.*$", said, re.M)
        passed = re.search(r"^LINUXTEST: PASS$", said, re.M) is not None
        ok = wrong is not None and not passed if a.old else passed
        seen = wrong.group(0) if wrong else "lxtest passed" if passed else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
