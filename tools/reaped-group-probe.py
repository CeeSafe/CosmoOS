#!/usr/bin/env python3
"""Prove that a process that was waited for is found by nobody any more, by its group and its user neither
(docs/audit/2026-12-24-pkg-build-report.md, "Review").

    reaped-group-probe.py [--old] [--arch x86_64|aarch64]

A process stays on the kernel's list until the last reference to it goes, a moment after `waitpid` has told of it. In
that moment `kill(pid, 0)` found nobody, as it should, and `kill(-group, 0)` and `kill(-1, 0)` found the dead process:
`lxns` failed on it in one of GitHub's boots. The self-test `process-reaped` holds the reference and looks.
  fixed  a debug boot in which the self-test passes
  --old  the same with the walks as they were: it fails

The boot runs in a throwaway worktree; its log stays under out/reaped-group-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WALK = "kernel/process/process.c"
HERE = "{ return !__atomic_load_n(&p->reaped, __ATOMIC_ACQUIRE); }"
BEFORE = "{ (void)p; return true; }"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "reaped-group-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"rgp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), "HEAD"], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            text = (tree / WALK).read_text()
            if text.count(HERE) != 1:
                sys.exit(f"{WALK}: not there exactly once: {HERE!r}")
            (tree / WALK).write_text(text.replace(HERE, BEFORE))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        r = re.search(r"^SELFTEST: process-reaped +\.\.\. (ok|FAIL.*)", said, re.M)
        ok = r is not None and ("found[0] != p" in r.group(1) if a.old else r.group(1).startswith("ok"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {r.group(1)[:160] if r else 'no verdict'} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
