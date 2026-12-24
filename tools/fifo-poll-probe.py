#!/usr/bin/env python3
"""Prove VFS-17: a named pipe's reader that did not wait for a writer was told of the end of the file before the first one
came (docs/audit/2026-12-24-fifo-poll-report.md).

    fifo-poll-probe.py [--old] [--arch x86_64|aarch64] [--smp N] [--tree REV]

The kernel's self-test ipc-fifo runs in a debug boot.
  fixed   the reader is not ready until a writer has come.
  --old   the open forgets that no writer was there, as it did: the test fails where it asks.

A debug image is built in a throwaway worktree and booted until the test has spoken; the logs stay under
out/fifo-poll-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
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
KEEPS = "    open.unwritten = counts.writers == 0;\n"
SAID = re.compile(r"SELFTEST: ipc-fifo +\.\.\. (ok|FAIL[^\n]*)")


def changed(text: str) -> str:
    if text.count(KEEPS) != 1:
        sys.exit(f"fifo.cee: the text this probe changes is not there once: {KEEPS!r}")
    return text.replace(KEEPS, "    open.unwritten = false;\n")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "fifo-poll-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"fifo-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            fifo = tree / "kernel" / "ipc" / "fifo.cee"
            fifo.write_text(changed(fifo.read_text()))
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
        ok = found is not None and (found.group(1) == "ok") != a.old
        said = found.group(0) if found else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {said} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
