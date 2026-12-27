#!/usr/bin/env python3
"""Prove that a chain of forks has one thread's share of a processor (SMP-12;
docs/audit/2026-12-27-fork-share-report.md).

    fork-chain-probe.py [--old] [--arch x86_64|aarch64] [--smp 1] [--tree REV]

One debug boot of `make test`, with one processor. Its self-test `sched-chain`
starts threads that each start the next, beside a thread that is always ready.
  fixed  at most half of the chain runs between two turns of that thread, and
         the boot passes, `lxcgroup` and its chain of processes too.
  --old  a new thread begins 5 ms ahead of all others: the whole chain runs in
         one stretch, and the self-test fails.

The boot runs in a throwaway worktree; its log stays under
out/fork-chain-probe/<arch>-<mode>. Exit 0 when the mode shows what it should,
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
LINE = "    t->vruntime = rq->fair_min + lead;\n"
TEST = "sched-chain"


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(LINE) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where a new thread gets its place")
    source.write_text(text.replace(LINE, "    (void)lead;\n"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "fork-chain-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"fcp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        most = re.search(r"sched-chain: at most (\d+) of (\d+) links in one stretch", said)
        if a.old:
            ok = [f[0] for f in failed] == [TEST] and most is not None and int(most.group(1)) * 2 > int(most.group(2))
        else:
            ok = TEST in passed and not failed and rc == 0 and "lxcgroup: ok" in said
        seen = f"{most.group(0) if most else 'no chain'}; " + ("; ".join(" ".join(f).strip() for f in failed) or
                                                               f"{len(passed)} self-tests passed, make said {rc}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
