#!/usr/bin/env python3
"""Prove the two Linux personality defects the ceessh unit fixed (LX-30, LX-31).

    ceessh-linux-probe.py [--old] [--arch x86_64|aarch64] [--tree REV]

LX-30: a socket call on an open descriptor that is no socket was -EBADF, not
-ENOTSOCK, so a runtime that sends first and writes when told so (CeeSafe's
File.write) could write to no file. LX-31: the temporary mask of a ppoll that
no signal ended stayed until the next signal, whose handler then returned to
it. The probe boots a debug build and judges lxtest (tests/linux/lxtest.c)
by its own lines.

  fixed  `LINUXTEST: PASS` and no failed check.
  --old  the fixes' kernel sources reverse-applied in a throwaway worktree,
         the checks kept: exactly the checks in OLD fail.

The verdict is lxtest's alone; `make test`'s exit status is printed, since a
machine can fail the boot test for reasons of its own (DRV-25).

Logs stay under out/ceessh-linux-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# The fix commits by subject, and the source in each that the old behaviour is restored in.
FIXES = (
    ("lxsock: a socket call on something else than a socket is ENOTSOCK", "compat/linux/lxsock.cee"),
    ("syscall: a stale signal mask of ppoll's is not put back by a later call", "kernel/syscall/syscall.cee"),
)
OLD = (
    "LINUXTEST: FAIL sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && (oset & usr1) != 0 (0)",
    "LINUXTEST: FAIL sc6(LX_sendto, nf, nfb, 1, 0, 0, 0) == -88 (0)",
    "LINUXTEST: FAIL sc6(LX_recvfrom, nf, nfb, 1, 0, 0, 0) == -88 (0)",
    "LINUXTEST: FAIL sc3(LX_bind, nf, nfb, 16) == -88 (0)",
    "LINUXTEST: FAIL sc3(LX_listen, nf, 1, 0) == -88 (0)",
)


def git(*args, **kw):
    return subprocess.run(["git", "-C", str(ROOT), *args], check=True, capture_output=True, **kw).stdout


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "ceessh-linux-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        sys.exit(f"refusing to overwrite nonempty probe output {work}")
    # A short path: the boot's sockets live under its output directory.
    tree = Path(tempfile.mkdtemp(prefix=f"clp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    git("worktree", "add", "--detach", str(tree), a.tree)
    try:
        if a.old:
            for subject, source in FIXES:
                sha = git("log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}", a.tree, text=True).strip()
                if not sha:
                    sys.exit(f"no commit '{subject}' reachable from {a.tree}")
                patch = git("show", "--format=", sha, "--", source)
                subprocess.run(["git", "-C", str(tree), "apply", "-R", "--index"], input=patch, check=True)
        make = "gmake" if sys.platform == "darwin" else "make"
        out = tree / "out" / "d"
        with (work / "make-debug.log").open("w") as log:
            rc = subprocess.run([make, "-C", str(tree), "-j8", f"ARCH={a.arch}", f"OUT={out}", "test"],
                                stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, timeout=1800,
                                start_new_session=True).returncode
        boot = out / "boot-test.log"
        serial = boot.read_text(errors="replace") if boot.exists() else ""
        (work / "boot-test.log").write_text(serial)
        lines = [ln.rstrip() for ln in serial.splitlines()]
        fails = [ln for ln in lines if ln.startswith("LINUXTEST: FAIL ") and not re.match(r"LINUXTEST: FAIL \(\d+", ln)]
        if a.old:
            ok = sorted(fails) == sorted(OLD) and f"LINUXTEST: FAIL ({len(OLD)} checks)" in lines
        else:
            ok = not fails and "LINUXTEST: PASS" in lines
        seen = f"{len(fails)} failed checks" + ("" if ok else f": {fails}")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {seen}; make test exit {rc} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
