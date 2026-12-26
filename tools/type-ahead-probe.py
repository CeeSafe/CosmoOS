#!/usr/bin/env python3
"""Prove that a terminal's change of mode lost what was typed ahead (docs/audit/2026-12-25-type-ahead-report.md).

    type-ahead-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

The probe boots a release image and runs lxpty, which types into a pty, changes the slave's mode and then reads:
  fixed  each part of lxpty passes.
  --old  the kernel drops the queue at such a change, as it did: the first line typed ahead is gone.

The boot's log stays under out/type-ahead-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
KEEPS = "        reshape(t);\n"
DROPS = "        reshape(t), t->head = t->tail = t->used = t->lines = 0;\n"
LOST = "sc3(LX_ioctl, s, LX_FIONREAD, &q) == 0 && q == 6"



def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "type-ahead-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ta-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        source = tree / "kernel" / "tty" / "tty.c"
        text = source.read_text()
        if text.count(KEEPS) != 1:
            sys.exit(f"{source.name}: the change of mode is not where the probe looks for it")
        if a.old:
            source.write_text(text.replace(KEEPS, DROPS))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        sys.path.insert(0, str(ROOT / "tests" / "boot"))
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        boot = Boot("lxpty", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work),
                    {"QEMU_ARCH": a.arch, "QEMU_SMP": str(a.smp)}, 300)
        try:
            boot.wait_prompt("the prompt")
            said = boot.run("/boot/tests/linux/lxpty")
        finally:
            boot.kill()
        failed = re.findall(r"^lxpty: FAIL (\S.*?)\s*$", said, re.M)
        wrong = any(f.startswith(LOST) for f in failed)
        passed = re.search(r"^lxpty: ok\s*$", said, re.M) is not None
        ok = wrong if a.old else passed and not failed
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: "
              f"{'; '.join(sorted(set(failed))) or ('every part passed' if passed else 'no verdict')} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
