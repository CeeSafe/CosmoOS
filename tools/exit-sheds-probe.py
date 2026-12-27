#!/usr/bin/env python3
"""Prove SMP-8: the memory of a process that had ended was given back by the reaper, the one thread that all exits
wait for and that is before every program: a large one's kept a processor from the rest for seconds
(docs/audit/2026-12-24-exit-sheds-report.md).

    exit-sheds-probe.py [--old] [--arch x86_64|aarch64] [--smp N] [--tree REV]

The kernel's self-test process-user runs in a debug boot. It has many programs start and end, and asks then how
often the reaper found memory to give back.
  fixed  never: each program's last thread has done it.
  --old  the last thread leaves without, as it did: the self-test fails.

A debug image is built in a throwaway worktree and booted until the test has spoken; the logs stay under
out/exit-sheds-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
LEAVES = "    if (last)\n        process_last_leaves(p);\n"
SAID = re.compile(r"SELFTEST: process-user +\.\.\. (ok|FAIL)[^\n]*")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "exit-sheds-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"esp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        process = tree / "kernel" / "process" / "process.c"
        text = process.read_text()
        if text.count(LEAVES) != 2:
            sys.exit(f"{process.name}: the text this probe changes is not there twice: {LEAVES!r}")
        if a.old:   # the function stays in use, for the compiler
            text = text.replace(LEAVES, "    if (last && p->pid == 0)\n        process_last_leaves(p);\n")
            process.write_text(text)
        make = ["gmake" if sys.platform == "darwin" else "make", "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug",
                f"QEMU_SMP={a.smp}", f"PORTS_CACHE={ROOT / '.cache' / 'ports'}"]
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        with (work / "run.log").open("w") as log:
            subprocess.run([*make, "image"], stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True,
                           timeout=3600)
            run = subprocess.Popen([*make, "test"], stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                   start_new_session=True)
            found = None
            while found is None and run.poll() is None:
                time.sleep(2)
                found = SAID.search(boot.read_text(errors="replace")) if boot.exists() else None
            if run.poll() is None:
                os.killpg(run.pid, signal.SIGTERM)
                run.wait()
        if boot.exists():
            shutil.copy(boot, work)
        ok = found is not None and found.group(1) == ("FAIL" if a.old else "ok")
        said = found.group(0) if found else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {said} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
