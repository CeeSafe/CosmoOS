#!/usr/bin/env python3
"""Prove that the gap which `make test-sound` heard was its player's (TEST-47;
docs/audit/2026-12-27-sound-writes-report.md).

    sound-writes-probe.py [--old] [--arch x86_64|aarch64] [--tree REV] [--image IMG]

Runs the sound test with a player that is always late with its second write, by
40 ms, as a busy machine makes it once in a while.
  fixed  the first write holds 64 KiB, as `dd bs=64k` has it: no gap, and the
         test passes.
  --old  it holds 4 KiB, as cat's: the test hears a gap and fails.

The release image is built in a throwaway worktree, or is IMG. The run's logs
stay under out/sound-writes-probe/<arch>-<mode>. Exit 0 when the mode shows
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
PLAY = 'PLAY = "dd bs=64k of=/dev/dsp if="\n'
FILES = "    files = {\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--image", type=Path)
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "sound-writes-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"swp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        text = (tree / TEST).read_text()
        if text.count(PLAY) != 1 or text.count(FILES) != 1:
            sys.exit(f"{TEST} has changed: the probe no longer knows its player")
        size = "4096" if a.old else "65536"
        late = f"(dd bs={size} count=1; sleep 0.04; dd bs={size}) < $1 > /dev/dsp\n"
        text = text.replace(PLAY, 'PLAY = "/bin/sh /tmp/play "\n').replace(FILES, f'{FILES}        "play": {late.encode()!r},\n')
        (tree / TEST).write_text(text)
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
        gap = "sounds from the USB speakers" in said or "in a piece" in said or re.search(r"heard \d+ sounds", said) is not None
        ok = (run.returncode != 0 and gap) if a.old else run.returncode == 0
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {said}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
