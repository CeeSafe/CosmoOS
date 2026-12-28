#!/usr/bin/env python3
"""Prove that a self-test took a network away while a connection in it still
had something to say (TEST-50; docs/audit/2026-12-27-full-table-report.md).

    lxnet-settled-probe.py [--old] [--arch x86_64|aarch64] [--tree REV]

Runs tests/linux/lxnet in a machine. Its server in a container is made to close
each connection 300 ms after the other side has, as on a busy machine.
  fixed  the test waits for the server's side to end, and passes.
  --old  the way to the container goes first. The connection waits for its
         last acknowledgement and holds the container's network, whose link
         the test wants gone: it fails there.

The release image is built in a throwaway worktree. The logs stay under
out/lxnet-settled-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
FILE = "tests/linux/lxnet.c"
LATE = ("        CHECK(sc3(LX_write, c, b, n) == n);\n    sc1(LX_close, c);\n",
        "        CHECK(sc3(LX_write, c, b, n) == n);\n    nap(300);\n    sc1(LX_close, c);\n")
WAIT = ("CHECK(ended(start(0, settled, theirs)) && publish(", "(void)settled;\n    CHECK(publish(")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "lxnet-settled-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lsp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        text = (tree / FILE).read_text()
        for what, by in (LATE, WAIT)[:1 + a.old]:
            if text.count(what) != 1:
                sys.exit(f"{FILE} has changed: not there exactly once: {what!r}")
            text = text.replace(what, by)
        (tree / FILE).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        image = work / "cosmoos.img"
        shutil.copy(tree / "out" / f"{a.arch}-release" / "cosmoos.img", image)
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        b = Boot("lxnet", str(image), str(work), {"QEMU_SMP": "2"}, 300)
        try:
            b.wait_prompt("the first prompt")
            b.per_command(200)
            out = b.status("/boot/tests/linux/lxnet", "lxnet")
        finally:
            b.kill()
            image.unlink()
        said = "; ".join(ln.strip() for ln in re.findall(r"^(lxnet: FAIL .*|lxnet=\d+)", out, re.M))
        ok = 'index_of("lxv1", 0) == 0' in said if a.old else said == "lxnet=0"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {said}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
