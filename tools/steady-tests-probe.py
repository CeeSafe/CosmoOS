#!/usr/bin/env python3
"""Prove TEST-53: four tests failed main though the system had done what each
of them asks for (docs/audit/2026-12-29-steady-tests-report.md).

    steady-tests-probe.py [--old] [--arch x86_64|aarch64] [--image IMAGE]
                          [--tree REV]

The harness of a throwaway worktree, with the moments held still that main's
runs met by chance:
  a line   one boot of the release image: a program writes half a line, the
           kernel says that another program starts, and the rest comes. `need`
           looks for the whole line.
  a port   a hundred of free_port's, against the range from which the system
           gives a port to any connection that names none.
  a sound  test-sound's own lines about the first of the two sounds, on 36
           recordings of a whole one, in which the other begins and ends
           elsewhere each time.
  fixed  all three are read right.
  --old  the fixes are taken back: the line isn't found, the ports are ones
         that the system gives away, and a whole sound is "not 1.0 s".

Without --image, the image is this tree's release image of the architecture,
built if need be; the fixes are the host's alone, so both modes boot the same
one. The logs stay under out/steady-tests-probe/<arch>-<mode>. Exit 0 when
the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# The commits that --old takes back, the newest first.
SUBJECTS = ("tests: the check of the ports holds the ones that it says are taken",
            "test-sound: the longer of two sounds is measured on its own side",
            "tests: QEMU's ports are ones that the system gives to nobody",
            "tests: a line that the kernel's log cut in two is read whole")

# Runs beside the modules of the worktree, whichever they are; one line of words for each of the three.
SCRIPT = r'''
import math, os, struct, sys
tree, image, work = sys.argv[1:]
sys.path.insert(0, tree + "/tests/boot")
import nettest, sound_test
from install_test import Boot, Fail, need

b = Boot("probe", image, work, {}, 300.0)
try:
    b.wait_prompt("the first prompt")
    said = b.status("printf 'half a line, '; /bin/busybox true; echo 'and the rest'", "cut")
finally:
    b.kill()
assert "half a line, [ INFO] " in said.replace("\r", ""), "the kernel's line did not fall into the program's:\n" + said
try:
    need(said, r"^half a line, and the rest$", "the line")
    print("LINE right")
except Fail:
    print("LINE wrong: no line matching, though both halves are there")

low = 49152
if os.path.exists("/proc/sys/net/ipv4/ip_local_port_range"):
    low = int(open("/proc/sys/net/ipv4/ip_local_port_range").read().split()[0])
ports = [nettest.free_port() for _ in range(100)]
away = sum(p >= low for p in ports)
print("PORT " + ("right" if not away else f"wrong: {away} of 100 are ones that the system gives away"))

# The lines of test-sound about this sound, as that revision has them.
src = open(sound_test.__file__).read()
part = src[src.index("        alone, both, after = heard[2:5]"):src.index("        if alone[:2] != (900, 0)")]
part = "\n".join(line[8:] for line in part.split("\n"))
tones = (500, 700, 900, 1200, 1300, 1500, 1750, 2000, 2500, 3000)
wrong, words = 0, ""
for lead in (160, 480, 800):
    for bit in range(8, 104, 8):   # so much of the second one is in the pieces in which it begins and ends
        def s(f, n):
            return [int(sound_test.LOUD * math.sin(2 * math.pi * f * i / 48000)) for i in range(n)]
        first = s(700, 4800 + lead)
        left, right = first + s(900, 48000) + s(1500, 4800), first + [0] * 48000 + s(1500, 4800)
        begin = 4800 + 11 * sound_test.PIECE - bit
        right[begin:begin + 24000 + 2 * bit] = s(1300, 24000 + 2 * bit)
        path = work + "/heard.wav"
        with open(path, "wb") as f:
            f.write(b"data\0\0\0\0" + b"".join(struct.pack("<hh", a, c) for a, c in zip(left, right)))
        pieces = sound_test.hear(path, tones)
        names = dict(vars(sound_test), pieces=pieces, results=[], heard=[None] + sound_test.runs(pieces))
        try:
            exec(part, names)
        except Fail as e:
            wrong, words = wrong + 1, str(e)
print("SOUND " + ("right" if not wrong else f"wrong at {wrong} of 36 places: {words}"))
'''


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--image", type=Path)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "steady-tests-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    image = a.image
    if image is None:
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(ROOT), "-j4", f"ARCH={a.arch}", "BUILD=release", "image"],
                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True)
        image = ROOT / "out" / f"{a.arch}-release" / "cosmoos.img"
    shutil.copy(image, work / "cosmoos.img")   # a boot writes to it, and to the test disk beside it
    tree = Path(tempfile.mkdtemp(prefix=f"stp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha])
            subprocess.run(["git", "-C", str(tree), "apply", "-R", "-C1"], input=patch, check=True)
        env = dict(os.environ, QEMU_ARCH=a.arch, PYTHONDONTWRITEBYTECODE="1")
        done = subprocess.run([sys.executable, "-c", SCRIPT, str(tree), str(work / "cosmoos.img"), str(work)], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=900)
        (work / "run.log").write_text(done.stdout)
        want = "wrong" if a.old else "right"
        said = [ln for ln in done.stdout.splitlines() if ln.startswith(("LINE ", "PORT ", "SOUND "))]
        ok = len(said) == 3 and all(ln.split()[1].rstrip(":") == want for ln in said) and done.returncode == 0
        for ln in said:
            print(f"  {ln}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: "
              f"{'all three' if ok else 'not all three'} {want} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])
        (work / "cosmoos.img").unlink(missing_ok=True)


if __name__ == "__main__":
    sys.exit(main())
