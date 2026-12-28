#!/usr/bin/env python3
"""Prove DRV-45's defect: a table of the firmware's could use up the
kernel's stack (docs/audit/2026-12-29-stack-check-report.md).

    aml-nesting-probe.py [--old] [--tree REV] [--fix REV]

In a throwaway worktree, runs test_aml's "aml nesting": a device whose
address is a field in its own PCI settings, and a bank's register in a bank,
eight times over.
  fixed  the test passes.
  --old  the interpreter without the fix: the sanitizer reports a stack
         overflow.

--old reverse-applies the fix commit's change to the interpreter; the test
stays. The log stays under out/aml-nesting-probe/<mode>.log. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "acpi: a table cannot nest the interpreter without end"
SOURCE = "drivers/acpi/aml.cee"


def git(*args: str) -> str:
    return subprocess.check_output(["git", "-C", str(ROOT), *args], text=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix", metavar="REV", help="the fix commit")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "aml-nesting-probe"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"aml-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = a.fix or git("log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], text=True, check=True,
                           input=git("show", "--format=", sha, "--", SOURCE))
        binary = tree / "out" / "x86_64-debug" / "host" / "test_aml"
        make = "gmake" if sys.platform == "darwin" else "make"
        built = subprocess.run([make, "-C", str(tree), "-j4", str(binary)], stdin=subprocess.DEVNULL,
                               capture_output=True, text=True, timeout=1800)
        if built.returncode != 0:
            sys.exit(f"test_aml did not build:\n{(built.stdout + built.stderr)[-2000:]}")
        run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=600,
                             env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        said = run.stdout + run.stderr
        (work / f"{mode}.log").write_text(said)
        passed = re.search(r"^aml nesting\s+ok$", said, re.M) is not None and run.returncode == 0
        overflow = "stack-overflow" in said and "ceeF_numberAt" in said
        print(f"  aml nesting: {'ok' if passed else 'stack overflow' if overflow else 'neither'}")
        ok = overflow if a.old else passed
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={mode} ({work / (mode + '.log')})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
