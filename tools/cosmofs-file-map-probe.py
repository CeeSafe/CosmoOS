#!/usr/bin/env python3
"""Prove a cosmofs file is not stopped at the runs a list holds (CFS-40,
format version 16, invariant CF35).

    cosmofs-file-map-probe.py [--old] [--arch x86_64|aarch64] [--tree REV] [--before REV]

An inode's map was a list of at most CFS_MAX_EXTENTS (4096) runs, loaded
whole for every change: a file written in more separate pieces than that
was refused -EFBIG at the write (CF33), so a sparse image or a virtual
machine's disk could not be a cosmofs file. From version 16 the map is
made a tree when it would pass the list's runs.

The probe runs the debug boot's self-test `cosmofs-map-tree`: 1500 pages,
each a run of its own, written to one file, written over, read back
after a remount, checked, scrubbed, cut, grown and emptied. The leaves
and the index blocks are the format's own; the list holds 256 runs by
the one seam the test uses (a list's change costs as much as the list
has runs, and filling the format's 4096 took 13 s of a debug boot),
and everything the test calls was there before the tree was.

  fixed  the self-test passes, and says how many runs the file had.
  --old  the tree as it was when the test was added and the map was
         still a list (the commit that added the test, found by its
         subject, or --before REV), in a throwaway worktree: the
         self-test fails at the write that would pass the list.

Logs stay under out/cosmofs-file-map-probe/<arch>-<mode>. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "cosmofs: a self-test of a file of more runs than a list holds (CFS-40)"
TEST = "cosmofs-map-tree"
REFUSED = "each of 1500 pages, a run of its own, is written and committed"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--before", help="the commit with the test and a list for a map (default: found by its subject)")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "cosmofs-file-map-probe" / f"{a.arch}-{mode}"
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
    tree = Path(tempfile.mkdtemp(prefix=f"cfm-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
