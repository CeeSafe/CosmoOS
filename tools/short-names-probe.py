#!/usr/bin/env python3
"""Prove LX-43 and LX-44: a Linux program's listing lost short names, and
ended at a full buffer in /proc (docs/audit/2026-12-23-short-names-report.md).

    short-names-probe.py [--old | --old-proc] [--arch x86_64|aarch64] [--smp 4]
                         [--tree REV]

One debug boot of `make test`, whose `lxcalls` lists a directory of 300 names of
one to three digits in buffers of five sizes:
  fixed  each name is told once.
  --old  the kernel's part of both fixes is taken back and their test kept: names
         are missing, and `lxcalls` fails in that part and no other.
  --old-proc
         only the second fix is taken back: every name of the directory is told, and
         nothing of /proc/self/fd where the buffer is too small for all of it.

The boot runs in a throwaway worktree; its log stays under
out/short-names-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
NAMES = "getdents64: a listing gives every short name"
PROC = "vfs: a full buffer does not end a listing of /proc"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--old", action="store_true")
    how.add_argument("--old-proc", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "old-proc" if a.old_proc else "fixed"
    work = ROOT / "out" / "short-names-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"snp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for subject in [PROC, NAMES] if a.old else [PROC] if a.old_proc else []:
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{subject}' reachable from {a.tree}")
            patch = subprocess.check_output(
                ["git", "-C", str(ROOT), "show", "--format=", sha, "--", "kernel-services", "compat"])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        ok_parts = set(re.findall(r"^lxcalls: (\w+) ok\r?$", said, re.M))
        names = "lxcalls: FAIL others == 2 && wrong == 0" in said
        proc = "lxcalls: FAIL others == 2 && once == OPEN" in said
        others = {"copy", "size", "names", "wait", "sched", "memory", "caps", "socket"} <= ok_parts
        ok = others and (names, proc, "list" in ok_parts) == (a.old, a.old or a.old_proc, mode == "fixed")
        seen = ("no verdict" if not others else "every name was told once" if "list" in ok_parts else
                " and ".join(["names were missing"] * names + ["open files were missing"] * proc))
        if not others:
            seen += f" (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
