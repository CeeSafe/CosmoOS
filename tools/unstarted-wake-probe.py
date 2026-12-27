#!/usr/bin/env python3
"""Prove that a wake leaves a thread alone that has not started (docs/audit/2026-12-27-unstarted-wake-report.md).

    unstarted-wake-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test`. Its self-test `sched-wake-unstarted` wakes a thread that is made and on no
processor's queue yet, as a signal to a process that is being forked does:
  fixed  the wake does nothing, and the thread runs once it is started.
  --old  the kernel stops at the assertion that stood there.

The boot runs in a throwaway worktree; its log stays under out/unstarted-wake-probe/<arch>-<mode>. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "kernel/scheduler/sched.c"
CHECK = "        if (cpu < 0) return false;"
ASSERTION = "        KASSERT(cpu >= 0);"
TEST = "sched-wake-unstarted"


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(CHECK) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where a wake looks for the thread's processor")
    source.write_text(text.replace(CHECK, ASSERTION))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "unstarted-wake-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"uwp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            take_back(tree)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            rc = subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                                 f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                                stderr=subprocess.STDOUT, timeout=3600).returncode
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        passed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. ok", said, re.M)
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL(.*)$", said, re.M)
        stopped = re.search(r"^KERNEL PANIC: assertion failed: cpu >= 0 .*sched_wake.*$", said, re.M)
        if a.old:
            ok = stopped is not None and not failed and TEST not in passed and rc != 0
        else:
            ok = TEST in passed and not failed and rc == 0
        seen = stopped.group(0) if stopped else "; ".join(" ".join(f).strip() for f in failed) or (
            f"{len(passed)} self-tests passed, make said {rc}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
