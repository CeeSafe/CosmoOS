#!/usr/bin/env python3
"""Prove NET-36: TCP_CORK was refused, so nginx with its distribution's settings closed every connection
(docs/audit/2026-12-24-tcp-cork-report.md).

    tcp-cork-probe.py [--old refused|forever] [--arch x86_64|aarch64] [--smp N] [--tree REV]

The kernel's self-test net-nonblock runs in a debug boot.
  fixed          a cork holds back less than a segment until it is cleared, TCP_NODELAY asks, or 200 ms are over.
  --old refused  the option is unknown, as it was: the test fails where it sets it.
  --old forever  no timer ends a cork: what a program forgot never leaves, and the test fails there.

A debug image is built in a throwaway worktree and booted until the test has spoken; the logs stay under
out/tcp-cork-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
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
SETS = "opt == TCPOPT_CORK) {\n        pb.opts ="
TIMER = "    if (holds && !pb.delack_pending) {"
SAID = re.compile(r"check failed: net-nonblock: [^\n]*|SELFTEST: net-nonblock +\.\.\. ok")
WANT = {None: "... ok", "refused": "sends when the cork goes", "forever": "for 200 ms and no longer"}


def changed(text: str, old: str) -> str:
    edits = {"refused": (SETS, SETS.replace("TCPOPT_CORK", "-1")), "forever": (TIMER, TIMER.replace("holds", "false"))}
    if old is None:
        return text
    was, now = edits[old]
    if text.count(was) != 1:
        sys.exit(f"tcp.cee: the text this probe changes is not there once: {was!r}")
    return text.replace(was, now)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", choices=("refused", "forever"))
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = f"old-{a.old}" if a.old else "fixed"
    work = ROOT / "out" / "tcp-cork-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"tcp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        tcp = tree / "kernel-services" / "network" / "tcp.cee"
        tcp.write_text(changed(tcp.read_text(), a.old))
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
        ok = found is not None and WANT[a.old] in found.group(0)
        said = found.group(0) if found else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {said} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
