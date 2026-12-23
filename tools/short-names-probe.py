#!/usr/bin/env python3
"""Prove LX-43: a Linux program's listing lost short names
(docs/audit/2026-12-23-short-names-report.md).

    short-names-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                         [--tree REV] [--fix REV]

One debug boot of `make test`, whose `lxcalls` lists a directory of 300 names of
one to three digits in buffers of five sizes:
  fixed  each name is told once.
  --old  the kernel's part of the fix is taken back and its test kept: names are
         missing, and `lxcalls` fails in that part and no other.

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
SUBJECT = "getdents64: a listing gives every short name"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "short-names-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"snp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = a.fix or subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "kernel-services", "compat"])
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
        lost = re.search(r"^lxcalls: FAIL n == 0 && others == 2 && wrong == 0.*$", said, re.M)
        others = {"copy", "size", "names", "wait", "sched", "memory", "caps", "socket"} <= ok_parts
        ok = others and (("list" not in ok_parts and lost is not None) if a.old else "list" in ok_parts)
        seen = ("no verdict" if not others else "every name was told once" if "list" in ok_parts else "names were missing")
        if not others:
            seen += f" (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
