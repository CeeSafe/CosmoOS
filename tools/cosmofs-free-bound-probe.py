#!/usr/bin/env python3
"""Prove a cosmofs transaction frees a bounded number of blocks (CFS-41,
invariant CF36).

    cosmofs-free-bound-probe.py [--old] [--arch x86_64|aarch64] [--tree REV] [--before REV]

The blocks a transaction frees wait in a list until its root is on disk,
8 bytes a block. Nothing bounded the list: a file of 2 GiB deleted, cut
short or written over in one transaction made one of 4 MiB, the most the
kernel allocates in one piece, and every block freed after that was
leaked with a line each on the console. Now a transaction that holds
g_cosmofs_txn_frees frees (65536) is committed where the file's state is
whole, a cut frees in steps of half as many logical blocks, and an inode
a mount finds with no name is released the same way.

The probe runs the debug boot's self-test `cosmofs-free-bound`, which
lowers the bound to 32 (the one seam: 65536 blocks are 256 MiB, and a
debug boot under emulation writes about 1 MiB a second) and counts the
commits that 192 pages written over, a cut of 96, a delete of 96, six
small files deleted in a row and the mount after a drop with 176
unlinked and open take, and the frees the
open transaction holds after each. Its expectations are the bound's: so
many frees cannot fit fewer transactions.

  fixed  the self-test passes, and says the commits each took.
  --old  the tree as it was when the test was added and nothing bounded
         the list (the commit that added the test, found by its subject,
         or --before REV), in a throwaway worktree: the self-test fails
         at the pages written over, which took one commit.

Logs stay under out/cosmofs-free-bound-probe/<arch>-<mode>. Exit 0 when
the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "cosmofs: a self-test of the frees a transaction holds (CFS-41)"
TEST = "cosmofs-free-bound"
REFUSED = "192 pages written over, each freeing a block, take at least"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--before", help="the commit with the test and no bound (default: found by its subject)")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "cosmofs-free-bound-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        sys.exit(f"refusing to overwrite nonempty probe output {work}")
    rev = a.tree
    if a.old:
        rev = a.before or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not rev:
            sys.exit(f"no commit with the subject {SUBJECT!r} in {a.tree}: name it with --before")
    # A short path: the boot's sockets live under its output directory.
    tree = Path(tempfile.mkdtemp(prefix=f"cfb-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), rev], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        make = "gmake" if sys.platform == "darwin" else "make"
        out = tree / "out" / "o"
        args = [make, "-C", str(tree), "-j8", f"ARCH={a.arch}", f"OUT={out}",
                f"BB_DIR={ROOT / 'out' / f'busybox-{a.arch}'}", f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"]
        with (work / "make.log").open("w") as log:
            rc = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                timeout=3600, start_new_session=True).returncode
        serial = out / "boot-test.log"
        if serial.exists():
            shutil.copy(serial, work / "boot-test.log")
        text = serial.read_text(errors="replace") if serial.exists() else ""
        line = re.search(rf"^SELFTEST: {re.escape(TEST)} +\.\.\. (ok|FAIL).*$", text, re.M)
        info = re.search(rf"^\[ INFO\] selftest: {re.escape(TEST)}: .*$", text, re.M)
        if a.old:
            ok = line is not None and line.group(1) == "FAIL" and REFUSED in line.group(0)
            seen = line.group(0) if line else f"the test did not run (make exit {rc})"
        else:
            ok = line is not None and line.group(1) == "ok" and info is not None
            seen = (f"{info.group(0)}; {line.group(0)}" if ok else
                    f"make exit {rc}; {line.group(0) if line else 'the test did not run'}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} rev={rev[:10]}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
