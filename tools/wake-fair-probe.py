#!/usr/bin/env python3
"""Prove that a woken thread does not wait for a tick beside an equal (SMP-14;
docs/audit/2026-12-30-wake-preempt-fair-report.md).

    wake-fair-probe.py [--old] [--arch x86_64|aarch64] [--smp 2] [--tree REV]

One debug boot of `make test`. Its self-test `sched-wake-fair` wakes a thread
that sleeps between short turns, from one that always wants to run, 50 times.
  fixed  at least 40 of the wakes run the sleeper at once, and the boot passes.
  --old  a wake interrupts only for a better level: the self-test fails.

The boot runs in a throwaway worktree; its log stays under
out/wake-fair-probe/<arch>-<mode>. Exit 0 when the mode shows what it should,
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
SOURCE = "kernel/scheduler/sched.c"
LINE = "sched_wake_preempts(rq, t, clock_now_ns());\n"
TEST = "sched-wake-fair"


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(LINE) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where a wake decides")
    source.write_text(text.replace(LINE, "rq->current == rq->idle || t->priority < rq->current->priority;\n"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=2)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "wake-fair-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"wfp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        ran = re.search(r"sched-wake-fair: (\d+) of (\d+) wakes ran the sleeper at once", said)
        if a.old:
            ok = [f[0] for f in failed] == [TEST] and ran is not None and int(ran.group(1)) < 40
        else:
            ok = TEST in passed and not failed and rc == 0
        seen = f"{ran.group(0) if ran else 'no wakes'}; " + ("; ".join(" ".join(f).strip() for f in failed) or
                                                               f"{len(passed)} self-tests passed, make said {rc}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
