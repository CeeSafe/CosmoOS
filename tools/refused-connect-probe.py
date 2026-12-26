#!/usr/bin/env python3
"""Prove that `init`'s test of a refused connection takes both answers that a non-blocking connect may give
(docs/audit/2026-12-24-usb-mouse-report.md, "Found by the checks").

    refused-connect-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test` whose kernel waits 20 ms in the first connect to a closed port, so that the refusal
is there before the call returns; the next connect is then a new attempt, and it does not wait:
  fixed  it passes.
  --old  the test wants the second connect to tell the first one's end: `process-user` fails, and nothing else.

The boot runs in a throwaway worktree; its log stays under
out/refused-connect-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOCKET = "kernel-services/network/socket.cee"
INIT = "userland/init/init.c"
CALL = "        rc = tcp_connect(Ptr.toBorrowMut(s).tcp, at);\n"
TEST = "(errno == ECONNREFUSED || (first == ECONNREFUSED && errno == EINPROGRESS))"


def swap(tree: Path, name: str, old: str, new: str) -> None:
    text = (tree / name).read_text()
    if text.count(old) != 1:
        sys.exit(f"{name} has changed: the probe no longer knows where to change it")
    (tree / name).write_text(text.replace(old, new))


def slow(tree: Path, old: bool) -> None:
    # nothing listens at 5998
    swap(tree, SOCKET, CALL, "        let fresh = tcpError(Ptr.toBorrowMut(s).tcp, LoadOrdering.Relaxed) == 0;\n" + CALL +
         "        if (fresh && Ptr.toBorrow(at).port == 5998) {\n"
         "            thread_sleep_ns(20000000);\n        }\n")
    swap(tree, SOCKET, "    fn netif_owns_ipv4(", "    fn thread_sleep_ns(ns: u64);\n    fn netif_owns_ipv4(")
    if old:
        swap(tree, INIT, TEST, "errno == ECONNREFUSED")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "refused-connect-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"rfc-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        slow(tree, a.old)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        passed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. ok", said, re.M)
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL(.*)$", said, re.M)
        test = "process-user"
        ok = [f[0] for f in failed] == [test] and "USERTEST: check failed: connect(refused" in said if a.old else (
            test in passed and not failed)
        seen = "; ".join(" ".join(f).strip() for f in failed) or f"{len(passed)} self-tests passed (see {work})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
