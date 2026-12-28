#!/usr/bin/env python3
"""Prove that a USB ring which ran dry gave back a packet that was still waiting
(DRV-42; docs/audit/2026-12-27-usb-underrun-report.md).

    usb-underrun-probe.py [--old] [--arch x86_64|aarch64] [--tree REV] [--image IMG]

Runs the sound test, which begins some forty sounds on QEMU's USB speakers.
  fixed  no packet comes back with an error, and the test passes.
  --old  every event is taken for the word of the packet it points at: about
         one beginning in eight gives one back with "completion code 14", and
         the test fails.

The release image is built in a throwaway worktree, or is IMG. The run's logs
stay under out/usb-underrun-probe/<arch>-<mode>. Exit 0 when the mode shows
what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TEST = "tests/boot/sound_test.py"
FILE = "drivers/usb/xhci_ep.cee"
CODES = "    code != RING_UNDERRUN && code != RING_OVERRUN && code != STOPPED"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--image", type=Path)
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "usb-underrun-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"uup-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            text = (tree / FILE).read_text()
            if text.count(CODES) != 1:
                sys.exit(f"{FILE} has changed: the probe no longer knows its codes")
            (tree / FILE).write_text(text.replace(CODES, "    code != STOPPED"))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            if a.image is None:
                subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                                f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                               stderr=subprocess.STDOUT, timeout=3600, check=True)
            image = work / "cosmoos.img"
            shutil.copy(a.image or tree / "out" / f"{a.arch}-release" / "cosmoos.img", image)
            run = subprocess.run([sys.executable, str(tree / TEST), "--image", str(image), "--workdir", str(work / "sound")],
                                 env={**os.environ, "QEMU_ARCH": a.arch}, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True, timeout=1200)
            log.write(run.stdout)
            image.unlink()
        said = (re.findall(r"^test-sound: (?:PASS|FAIL).*", run.stdout, re.M) or ["nothing"])[-1][:200]
        ok = (run.returncode != 0 and "completion code 14" in said) if a.old else run.returncode == 0
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {said}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
