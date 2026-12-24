#!/usr/bin/env python3
"""Prove MEM-15: a range was free for the next mmap before munmap had taken its pages away, and a fork that met a file
mapping half made halted the machine (docs/audit/2026-12-24-unmap-claim-report.md).

    unmap-claim-probe.py [--old unmap|fork] [--arch x86_64|aarch64] [--smp N] [--tree REV]

The kernel's self-test munmap-race runs in a debug boot in which a mapping of a file whose place the kernel chooses
waits a millisecond between its claim and its end.
  fixed        no place that mmap gives out has a page in it, and the forks beside the file mappings go through.
  --old unmap  a region is unlinked before its pages are taken down, as it was: the
               next owner of the place finds them there.
  --old fork   the file mapping does not hold the space's replace_lock, as it did not: the fork's assertion fails.

A debug image is built in a throwaway worktree and booted until the test has spoken; the logs stay under
out/unmap-claim-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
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
UNLOCK = "        spin_unlock_irqrestore(&space->lock, s);\n"
TAKE = "        user_range_teardown(space, r->base, r->size, false);\n        s = spin_lock_irqsave(&space->lock);\n"
UNLINK = ("        struct vm_region *next = list_entry(r->link.next, struct vm_region, link);\n"
          "        list_remove(&r->link);\n")
LINKED = "    if (placed) {\n        /* Linked: drop the claim, and faults may install from here. */\n"
HOLD = "        mutex_lock(&space->replace_lock);   /* until the claim is gone: a fork meets none (M57) */\n"
HELD = "mutex_unlock(&space->replace_lock);\n"
SAID = re.compile(r"munmap-race: .*: (\d+) old pages in them, (\d+) calls refused|(assertion failed: [^\n]*QUIESCED[^\n]*)")


def edited(text: str, old: str, new: str) -> str:
    if text.count(old) != 1:
        sys.exit(f"vmm.c: the text this probe changes is not there once: {old!r}")
    return text.replace(old, new)


def changed(text: str, old: str) -> str:
    text = edited(text, LINKED, LINKED + "        thread_sleep_ns(1000000);\n")
    if old == "unmap":
        text = edited(text, UNLOCK + TAKE + UNLINK, UNLINK + UNLOCK + TAKE)
    if old == "fork":
        start = text.index(HOLD)
        end = text.index("        *placed = base;\n", start)
        text = text[:start] + text[start:end].replace(HOLD, "").replace(HELD, ";\n") + text[end:]
    return text


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", choices=("unmap", "fork"))
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = f"old-{a.old}" if a.old else "fixed"
    work = ROOT / "out" / "unmap-claim-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ucp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        vmm = tree / "kernel" / "memory" / "vmm.c"
        vmm.write_text(changed(vmm.read_text(), a.old))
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
        if a.old == "fork":
            ok = found is not None and found.group(3) is not None
        else:
            ok = found is not None and found.group(1) is not None and (int(found.group(1)) > 0) == (a.old == "unmap")
        said = found.group(0) if found else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {said} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
