#!/usr/bin/env python3
"""Prove that data written over data is written back without a sync (CFS-47, CF38;
docs/audit/2026-12-31-cosmofs-data-writeback-report.md).

    cosmofs-data-writeback-probe.py [--old | --one-clock] [--arch x86_64|aarch64] [--smp 2] [--tree REV]

One debug boot of `make test`. Its self-test `cosmofs-writeback-data` writes
over data in a file that stays open: on a mount with no write-back thread yet,
with one at rest, and beside a file that is synced all the time.
  fixed        each is committed by the thread, and the boot passes.
  --old        the thread looks only at the open transaction: the self-test fails.
  --one-clock  the data's age is read from the transaction's clock: it fails.

The boot runs in a throwaway worktree; its log stays under
out/cosmofs-data-writeback-probe/<arch>-<mode>. Exit 0 when the mode shows what
it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "kernel-services/filesystem/cosmofs/cosmofs_core.cee"
CLOCK = "    let since = dataSince(fs);\n"
DUE = "    if (f.failed != 0) {\n        return false;\n    }\n    let interval"
TEST = "cosmofs-writeback-data"


def take_back(tree: Path, mode: str) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(CLOCK) != 1 or text.count(DUE) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where the thread decides")
    if mode == "old":
        text = text.replace(DUE, DUE.replace("f.failed != 0", "f.failed != 0 || f.first_dirty_ns == 0"))
    source.write_text(text.replace(CLOCK, "    let since = f.first_dirty_ns;\n"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--old", action="store_const", const="old", dest="mode", default="fixed")
    how.add_argument("--one-clock", action="store_const", const="one-clock", dest="mode")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=2)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = a.mode
    work = ROOT / "out" / "cosmofs-data-writeback-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"cdw-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if mode != "fixed":
            take_back(tree, mode)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            rc = subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                                 f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                                stderr=subprocess.STDOUT, timeout=3600).returncode
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        passed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. ok", said, re.M)
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL(.*)$", said, re.M)
        if mode != "fixed":
            ok = [f[0] for f in failed] == [TEST]
        else:
            ok = TEST in passed and not failed and rc == 0
        seen = "; ".join(" ".join(f).strip() for f in failed) or f"{len(passed)} self-tests passed, make said {rc}"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
