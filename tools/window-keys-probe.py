#!/usr/bin/env python3
"""Prove TEST-54: the check of a Linux program's window pressed a key when the
program had said that its window was shown, and the desktop, which hears that
later, gave the key to the window before it
(docs/audit/2026-12-29-steady-tests-report.md).

    window-keys-probe.py [--old] [--built DIR] [--lxwin FILE] [--tree REV]

tests/desktop/linux_test.py's check `window`, whose second program's words
come to the desktop a fifth of a second late, from a throwaway worktree:
  fixed  each key waits until the window that it is for has the keyboard.
  --old  the wait is taken back: the first window gets the key that pastes,
         and "the first one's words" don't come.

DIR has the desktop's programs as `make test-desktop-host` builds them
(out/test-desktop-host), and FILE is tests/linux/lxwin.c built; run that
target first. A Linux program runs on a Linux computer of its own
architecture, so this shows the architecture of the computer that it runs
on. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import platform
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "test-desktop-host: a key waits until the window has the keyboard"   # what --old takes back


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--built", type=Path, default=ROOT / "out" / "test-desktop-host")
    ap.add_argument("--lxwin", type=Path,
                    default=ROOT / "out" / f"{platform.machine()}-release" / "tests" / "linux" / "lxwin.elf")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    for needed in (a.built / "cosmo-desktop", a.lxwin):
        if not needed.exists():
            sys.exit(f"no {needed}: run make BUILD=release test-desktop-host first")
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"wkp-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        if a.old:
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "tests/desktop"])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        done = subprocess.run([sys.executable, str(tree / "tests" / "desktop" / "linux_test.py"), str(a.lxwin.resolve()),
                               str(a.built.resolve() / "cosmo-desktop"), str(a.built.resolve() / "fonts"), "window"],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
        lost = "AssertionError: the first one's words: not after" in done.stdout
        ok = lost if a.old else done.returncode == 0
        seen = "the first window got the key" if lost else "each window got its keys" if done.returncode == 0 else done.stdout
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={platform.machine()} mode={mode}: {seen}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
