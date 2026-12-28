#!/usr/bin/env python3
"""Prove TEST-45: a pipe was freed while the release of its other end was still
waking the reader or the writer, and a zero went into whatever had the memory
by then (docs/audit/2026-12-28-pipe-close-report.md).

    pipe-close-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                        [--tree REV]

One debug boot of `make test`, whose `ipc-pipe` stops one side's release, a
pipe's or a FIFO's, before its wake and runs the other side's from start to end:
  fixed  the ring stays until the stopped release has gone on, and it passes.
  --old  the fix is taken back and its tests kept: the ring is gone under the
         stopped release, and `ipc-pipe` fails.

The boot runs in a throwaway worktree; its log stays under
out/pipe-close-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
# The commits that --old takes back, the newest first.
SUBJECTS = ("pipe: the hold of a release is in debug builds alone",
            "pipe: a release that is still waking the other side keeps the ring",)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "pipe-close-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"pcp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for subject in SUBJECTS if a.old else ():
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{subject}' reachable from {a.tree}")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "kernel"])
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
        wrong = re.search(r"^.*pipe: the ring stays until .*$", said, re.M)
        passed = all(re.search(rf"^SELFTEST: {t} +\.\.\. ok", said, re.M) for t in ("ipc-pipe", "ipc-fifo"))
        passed = passed and re.search(r"^SELFTEST: PASS", said, re.M) is not None
        ok = wrong is not None if a.old else passed
        seen = wrong.group(0).strip() if wrong else "ipc-pipe and ipc-fifo passed" if passed else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
