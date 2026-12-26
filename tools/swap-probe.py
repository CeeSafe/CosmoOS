#!/usr/bin/env python3
"""Show what swap is for (MEM-10; docs/kernel/memory/design.md, section 10).

    swap-probe.py [--old] [--arch x86_64|aarch64] [--build debug|release]
                  [--memory MIB] [--need MIB]

A machine of 256 MiB runs one program that writes 512 MiB of memory and reads
all of it back twice (`lxswap need`, tests/linux/lxswap.c):
  fixed  with a 1 GiB disk to swap to: the program finds every page as it left
         it, and the shell still starts programs afterwards.
  --old  with the disk there and not swapped to, which is what a kernel
         without swap has: the program does not finish.

It boots this tree's image, which `make` must have built, with the console on
the terminal; the logs stay under out/swap-probe/<arch>-<mode>. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "boot"))
from install_test import Boot, Fail  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--build", choices=("debug", "release"), default="debug")
    ap.add_argument("--memory", type=int, default=256)
    ap.add_argument("--need", type=int, default=512)
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "swap-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    image = work / "cosmoos.img"
    shutil.copyfile(ROOT / "out" / f"{a.arch}-{a.build}" / "cosmoos.img", image)
    disk = work / "swap.img"
    with disk.open("wb") as f:
        f.truncate(1 << 30)
    env = {"QEMU_ARCH": a.arch, "QEMU_MEM": f"{a.memory}M", "QEMU_DISKS": "boot", "QEMU_EXTRA":
           f"-drive if=none,id=swap,format=raw,file={disk} -device virtio-blk-pci,drive=swap,serial=cosmo-test-swap"}
    b = Boot("swap", str(image), str(work), env, 300)
    try:
        b.wait_prompt("the first prompt")
        b.per_command(1500)
        t0 = time.monotonic()
        out = b.run(f"/boot/tests/linux/lxswap need {a.need}{'' if a.old else ' swap'}")
        took = time.monotonic() - t0
        done = re.search(r"^lxswap: need ok$", out, re.M) is not None
        after = "spawn-ok" in b.run("ls / > /dev/null && echo spawn-ok")
        swaps = b.run("cat /proc/swaps; grep -i swap /proc/meminfo")
        b.kill()
    except Fail as e:
        b.kill()
        print(f"PROBE: FAIL arch={a.arch} mode={mode}: {e} ({work})")
        return 1
    ok = done != a.old and after
    seen = f"{a.need} MiB on a {a.memory} MiB machine {'came back whole' if done else 'did not fit'} in {took:.0f} s"
    print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {seen}; "
          f"{'programs start after it' if after else 'no program starts after it'} ({work})")
    if not a.old:
        print("\n".join(ln for ln in swaps.splitlines() if "wap" in ln or "/dev/" in ln))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
