#!/usr/bin/env python3
"""Prove LX-25: a signal that every living thread of a program blocks killed the program
when a thread of it had just ended (docs/audit/2026-12-24-dead-threads-report.md).

    dead-threads-probe.py [--old] [--arch x86_64|aarch64] [--tree REV]

A thread that has ended stays on its process's list until the reaper frees it, and the
threads that wait for it are woken before that. Here the reaper waits 20 ms before it
frees a thread whose process lives on, so that the list always has the dead one. `lxtest`,
a Linux program of every boot test, then blocks signal 12 and sends it to itself just
after it has waited for a thread.
  fixed  the signal stays pending, and lxtest ends with 0.
  --old  a leaving thread keeps its mask, as before: lxtest dies of signal 12.

A release image is built in a throwaway worktree and booted once; the logs stay under
out/dead-threads-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FREES = "        spin_unlock_irqrestore(&g_reap_lock, s);\n        if (n == NULL)\n            continue;\n"
MASK = "    self->sig_blocked = ~0ull;\n"


def edit(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{path.name}: the text this probe changes is not there once: {old!r}")
    path.write_text(text.replace(old, new))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "dead-threads-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"dtp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        edit(tree / "kernel" / "scheduler" / "thread.c", FREES, FREES +
             "        struct process *of = container_of(n, struct thread, rq_link)->proc;\n"
             "        if (of != NULL && of->nr_live > 0)\n            thread_sleep_ns(20000000);\n")
        if a.old:
            edit(tree / "kernel" / "process" / "process.c", MASK, "")
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, check=True, timeout=3600)
        os.environ["QEMU_ARCH"] = a.arch
        sys.path.insert(0, str(tree / "tests" / "boot"))
        from install_test import Boot
        b = Boot("probe", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work), {"QEMU_SMP": "4"}, 300)
        try:
            b.wait_prompt("the first prompt")
            said = b.status("/boot/tests/linux/lxtest", "lxtest-status")
        finally:
            b.kill()
        found = re.search(r"^lxtest-status=(\d+)", said, re.M)
        status = int(found.group(1)) if found else -1
        ok = status == (140 if a.old else 0)
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: lxtest ended with {status}"
              f"{', killed by signal 12' if status == 140 else ''} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
