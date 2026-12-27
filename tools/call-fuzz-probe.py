#!/usr/bin/env python3
"""Random Linux system calls against the kernel, in a virtual machine (tests/linux/lxfuzz.c).

    call-fuzz-probe.py [--arch x86_64|aarch64] [--build release|debug|debug-noselftest] [--first N] [--seeds N]
                       [--calls N] [--uid N] [--threads N]

Boots the image that `make image` left for that architecture and build (debug-noselftest is BUILD=debug SELFTEST=0: that
kernel checks itself more), and has lxfuzz make --calls calls for each of --seeds seeds, as a user or with --uid 0 as
root, in one thread or several. Exit 0 when the kernel lives, 1 when it stops or no longer answers: the last seed is
named then, and `lxfuzz SEED 1 CALLS UID 1 v` in such a machine prints each call before it is made. The logs stay under
out/call-fuzz-probe/<arch>.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "boot"))
BATCH = 50


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--build", choices=("release", "debug", "debug-noselftest"), default="release")
    ap.add_argument("--first", type=int, default=1)
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--calls", type=int, default=1500)
    ap.add_argument("--uid", type=int, default=1000)
    ap.add_argument("--threads", type=int, default=1, help="of each child, at most 8")
    a = ap.parse_args()
    built = ROOT / "out" / f"{a.arch}-{a.build}" / "cosmoos.img"
    if not built.exists():
        sys.exit(f"{built} is not there: make ARCH={a.arch} BUILD={a.build.replace('-noselftest', ' SELFTEST=0')} image")
    work = ROOT / "out" / "call-fuzz-probe" / a.arch
    work.mkdir(parents=True, exist_ok=True)
    image = work / "cosmoos.img"
    shutil.copyfile(built, image)
    os.environ["QEMU_ARCH"] = a.arch
    from install_test import Boot, Fail
    b = Boot("fuzz", str(image), str(work), {"QEMU_SMP": "2"}, 300)
    said = ""
    try:
        b.wait_prompt("the first prompt")
        b.per_command(600)
        for first in range(a.first, a.first + a.seeds, BATCH):
            n = min(BATCH, a.first + a.seeds - first)
            said = b.run(f"/boot/tests/linux/lxfuzz {first} {n} {a.calls} {a.uid} {a.threads}")
            if not re.search(r"^lxfuzz: done\s*$", said, re.M):
                raise Fail(f"lxfuzz did not end: {said[-300:]!r}")
            print(f"call-fuzz: seeds {first} to {first + n - 1}: " + ", ".join(re.findall(r"^lxfuzz: (ended .*?)\s*$", said, re.M)),
                  flush=True)
    except Fail as e:
        text = b.text()
        seeds, stop = re.findall(r"^lxfuzz: seed (\d+)", text, re.M), re.search(r"^KERNEL PANIC: .*$", text, re.M)
        print(f"call-fuzz: FAIL within ten seeds from {seeds[-1] if seeds else a.first}: "
              f"{stop.group(0).strip() if stop else e} (log in {work})")
        return 1
    finally:
        b.kill()
    print("call-fuzz: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
