#!/usr/bin/env python3
"""Prove that a socket's receive did not hear what one call asked of it
(docs/audit/2026-12-23-linux-sockets-report.md).

    lx-msg-flags-probe.py [--old] [--arch x86_64|aarch64] [--smp 1]
                          [--tree REV]

  look  recv(MSG_PEEK) on a TCP or UDP socket took the bytes: a server that
        looks at a request before it reads it lost its beginning.
  now   recv(MSG_DONTWAIT) on one waited until something came.

One debug boot runs tests/linux/lxmsg.c, whose `peek` part asks both:
  fixed  it says ok, and so does the whole program.
  --old  the look fails, and the program then waits where it asked not to,
         so the boot ends by its time limit.

--old drops the two flags again on their way to TCP and UDP, in a throwaway
worktree. The boot's log stays under out/lx-msg-flags-probe/<arch>-<mode>.
Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD = (
    ("compat/linux/lxsock.cee", "    return ksock_recv(s, tmp as *mut void, want, naMut(fp), how, oflags);\n",
     "    return ksock_recv(s, tmp as *mut void, want, naMut(fp), how & LX_MSG_TRUNC, oflags);\n"),
)
PEEK_OK, ALL_OK = r"^lxmsg: peek ok$", r"^lxmsg: ok$"
LOOK_FAILS = r"^lxmsg: FAIL .*PEEK"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "lx-msg-flags-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lmf-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for name, new, old in OLD if a.old else ():
            text = (tree / name).read_text()
            if text.count(new) != 1:
                sys.exit(f"{name}: anchor not found exactly once: {new.strip()!r}")
            (tree / name).write_text(text.replace(new, old))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        text = ""
        if boot.exists():
            shutil.copy(boot, work)
            text = boot.read_text(errors="replace").replace("\r", "")
        has = {k: bool(re.search(k, text, re.M)) for k in (PEEK_OK, ALL_OK, LOOK_FAILS)}
        if a.old:
            good = has[LOOK_FAILS] and not has[PEEK_OK] and not re.search(r"^lxmsg: (wait|trunc) ok$", text, re.M)
            seen = "the look takes the bytes, and the program waits on" if good else f"not the old failure: {has}"
        else:
            good = has[PEEK_OK] and has[ALL_OK] and not has[LOOK_FAILS]
            seen = "lxmsg passes" if good else f"lxmsg does not pass: {has}"
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
