#!/usr/bin/env python3
"""Prove that the C compiler leaves a device alone that it is told to write its output to (ports/tcc/devnull.patch).

    cc-devnull-probe.py [--old] [--arch x86_64|aarch64] [--tree REV]

On the live system root runs `cc -o /dev/null x.c`, as configure scripts do:
  fixed  /dev/null is the character device that it was.
  --old  the tree is built without the patch: a regular file stands in its place.

Builds the image of REV in a throwaway worktree and boots it; the logs stay
under out/cc-devnull-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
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
sys.path.insert(0, str(ROOT / "tests" / "boot"))
PATCH = "devnull.patch "


def look(image: Path, work: Path, arch: str) -> tuple[str, str]:
    """The first letter of `ls -l /dev/null` before and after the compiler, whose own status must be 0."""
    os.environ["QEMU_ARCH"] = arch
    from install_test import Boot
    b = Boot("cc", str(image), str(work), {"QEMU_SMP": "2"}, 300)
    try:
        b.wait_prompt("the first prompt")
        before = b.run("ls -l /dev/null")
        b.run("echo 'int main(void) { return 0; }' > /tmp/x.c")
        said = b.run("cc -o /dev/null /tmp/x.c && echo cc-ok")
        after = b.run("ls -l /dev/null")
    finally:
        b.kill()
    if not re.search(r"^cc-ok\s*$", said, re.M):
        sys.exit(f"the compiler failed: {said!r}")
    kind = [re.search(r"^([-a-z])[-rwxsStT]{9}.*/dev/null", t, re.M) for t in (before, after)]
    return tuple(k.group(1) if k else "?" for k in kind)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "cc-devnull-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"cdn-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            port = tree / "ports" / "tcc" / "tcc.mk"
            text = port.read_text()
            if text.count(PATCH) != 1:
                sys.exit("ports/tcc/tcc.mk has changed: the probe no longer knows how to leave the patch out")
            port.write_text(text.replace(PATCH, ""))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, check=True)
        image = work / "cosmoos.img"
        shutil.copy(tree / "out" / f"{a.arch}-release" / "cosmoos.img", image)
        before, after = look(image, work, a.arch)
        good = (before, after) == ("c", "-" if a.old else "c")
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: /dev/null was '{before}', and is '{after}' "
              f"after `cc -o /dev/null` ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
