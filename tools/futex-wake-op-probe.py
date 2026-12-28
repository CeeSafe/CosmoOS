#!/usr/bin/env python3
"""Prove LX-51: futex had no FUTEX_WAKE_OP, which Qt's semaphores wake with
(docs/audit/2026-12-28-futex-wake-op-report.md).

    futex-wake-op-probe.py [--old | --apart] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV]

One debug boot of `make test`, whose `lxtest` changes words and wakes waiters
with it, and adds to one word from two threads:
  fixed  the program passes.
  --old  the kernel's part of the fix is taken back and its test kept: the
         call is "function not implemented", and the program fails.
  --apart  only the second commit is taken back, so that the call wakes on one
         word and then on the other: a waiter that is moved in between is
         found by neither wake, and the program fails.

The boot runs in a throwaway worktree; its log stays under
out/futex-wake-op-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
CALL = "linux: futex wakes on two words, and changes one of them in the same call"
TOGETHER = "futex: a wake on two words holds both buckets, so that a waiter moved between them is found"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    which = ap.add_mutually_exclusive_group()
    which.add_argument("--old", action="store_true")
    which.add_argument("--apart", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "apart" if a.apart else "fixed"
    work = ROOT / "out" / "futex-wake-op-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"fwp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for subject in (TOGETHER, CALL) if a.old else (TOGETHER,) if a.apart else ():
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
        refused = re.search(r"^LINUXTEST: FAIL sc6\(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP.*$", said, re.M)
        lost = re.search(r"^LINUXTEST: FAIL lost == 0.*$", said, re.M)
        passed = re.search(r"^LINUXTEST: PASS$", said, re.M) is not None
        wrong = refused if a.old else lost
        ok = wrong is not None and not passed if mode != "fixed" else passed
        seen = wrong.group(0) if wrong else "lxtest passed" if passed else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
