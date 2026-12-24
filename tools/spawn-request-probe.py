#!/usr/bin/env python3
"""Prove SEC-14: SYS_spawn read its request twice and used flags it had not
checked (docs/audit/2026-12-24-spawn-once-report.md).

    spawn-request-probe.py [--old] [--tree REV] [--fix REV]

Builds and runs tests/host/test_spawn_request, where the caller's memory
changes after each read of it.
  fixed  every byte of the request is read once, and the child gets the flags
         that were checked.
  --old  the kernel's part of the fix is taken back and its test kept: a byte
         is read twice, and the test fails.

The code is the same on every architecture, so no machine is booted. The build
is in a throwaway worktree. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "syscall: a spawn request is read once"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="srp-", dir=ROOT / "out"))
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
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "kernel"])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        make = "gmake" if sys.platform == "darwin" else "make"
        test = tree / "out" / "x86_64-debug" / "host" / "test_spawn_request"
        built = subprocess.run([make, "-C", str(tree), "ARCH=x86_64", "BUILD=debug", str(test)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the test does not build:\n{built.stdout[-2000:]}")
        run = subprocess.run([str(test)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        ok = run.returncode == 0 if not a.old else (run.returncode != 0 and "g_reads[at]" in run.stdout)
        seen = next((ln.strip() for ln in run.stdout.splitlines() if "FAIL " in ln), "every byte is read once")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={'old' if a.old else 'fixed'}: {seen.replace(str(tree) + '/', '')}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
