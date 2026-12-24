#!/usr/bin/env python3
"""Prove LX-46: on ARM64 a program that read the processor's counter itself was ended by a SIGILL
(docs/audit/2026-12-24-user-counter-report.md).

    user-counter-probe.py [--old] [--smp N] [--tree REV]

lxtimer's part "counter" runs in a debug boot.
  fixed   it passes.
  --old   CNTKCTL_EL1 keeps user programs out, as it did: the first read ends lxtimer.

A debug image is built in a throwaway worktree and booted until lxtimer has spoken; the logs stay under
out/user-counter-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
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
SETS = re.compile(r"    WRITE_SYSREG\(cntkctl_el1, 2\);[^\n]*\n")
SAID = re.compile(r"^lxtimer: (counter ok|share ok|FAIL[^\n]*)", re.M)
ENDED = re.compile(r"'lxtimer' undefined instruction at [^\n]*")


def changed(text: str) -> str:
    text, n = SETS.subn("    WRITE_SYSREG(cntkctl_el1, 0);\n", text)
    if n != 1:
        sys.exit("timer.c: the line this probe changes is not there once")
    return text


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("aarch64",), default="aarch64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "user-counter-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"counter-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            timer = tree / "kernel" / "arch" / "aarch64" / "timer.c"
            timer.write_text(changed(timer.read_text()))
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
                text = boot.read_text(errors="replace") if boot.exists() else ""
                found = ENDED.search(text) or SAID.search(text)
            if run.poll() is None:
                os.killpg(run.pid, signal.SIGTERM)
                run.wait()
        if boot.exists():
            shutil.copy(boot, work)
        ok = found is not None and found.group(0) != "lxtimer: counter ok" if a.old else \
            found is not None and found.group(0) == "lxtimer: counter ok"
        said = found.group(0) if found else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {said} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
