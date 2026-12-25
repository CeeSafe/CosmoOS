#!/usr/bin/env python3
"""Prove that a closed listener could still have its port (NET-38; docs/audit/2026-12-25-listener-close-report.md).

    listener-close-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

A network worker that has queued a connection wakes the listener's socket after it dropped the lock, and holds the
socket till then. The probe makes each of them 20 ms late in letting go, boots a release image and runs lxmsg, whose
part `share` closes a listener and binds its port again at once:
  fixed  the port is free, and each part of lxmsg passes.
  --old  the bind is refused.

--old has socket.cee and socket.h as they were before the fix, and all else as it is. The boot's log stays under
out/listener-close-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "network: a listener's port is free when it is closed"
FILES = ("kernel-services/network/socket.cee", "kernel/include/kernel/socket.h")
STEP = "    wakeHold(s);\n"
LATE = STEP + "    if (Ptr.toBorrow(s as *socket).kind == SOCK_STREAM) {\n        probe_late(20000000);\n    }\n"
SLEEP = """@header("kernel/thread.h")
extern "C" {
    @cname("thread_sleep_ns")
    fn probe_late(ns: u64);
}

"""
BEFORE = "// ---- Wake references ----\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "listener-close-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lc-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = subprocess.check_output(["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings",
                                           f"--grep={SUBJECT}", a.tree], text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}")
            subprocess.run(["git", "-C", str(tree), "checkout", "-q", sha + "^", "--", *FILES], check=True)
        source = tree / FILES[0]
        text = source.read_text()
        if text.count(STEP) != 1 or text.count(BEFORE) != 1:
            sys.exit(f"{FILES[0]}: the wake reference is not where the probe looks for it")
        source.write_text(text.replace(STEP, LATE).replace(BEFORE, SLEEP + BEFORE))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        sys.path.insert(0, str(ROOT / "tests" / "boot"))
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        boot = Boot("lxmsg", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work),
                    {"QEMU_ARCH": a.arch, "QEMU_SMP": str(a.smp)}, 300)
        try:
            boot.wait_prompt("the prompt")
            said = boot.run("/boot/tests/linux/lxmsg")
        finally:
            boot.kill()
        failed = re.findall(r"^lxmsg: FAIL (\S.*?)\s*$", said, re.M)
        refused = len(failed) == 1 and failed[0].startswith("sc3(LX_bind, n, &at, sizeof(at)) == 0")
        passed = re.search(r"^lxmsg: ok\s*$", said, re.M) is not None
        ok = refused if a.old else passed and not failed
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: "
              f"{'; '.join(failed) or ('every part passed' if passed else 'no verdict')} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
