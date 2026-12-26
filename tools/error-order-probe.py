#!/usr/bin/env python3
"""Prove that a program is told once of a datagram that failed, however late the socket's own error comes
(docs/audit/2026-12-24-page-isolation-report.md, "Found by the checks").

    error-order-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test` whose kernel spends 5 to 20 ms between the two halves of telling a UDP socket of an ICMP error:
the record for `MSG_ERRQUEUE`, which makes the socket ready, and the socket's pending error:
  fixed  the pending error is there first: `lxdgram` passes, as does everything else.
  --old  the record is there first: the program takes it, and is then told the same error again by `SO_ERROR`.

The boot runs in a throwaway worktree; its log stays under
out/error-order-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
UDP = "kernel-services/network/udp.cee"
NOTE = """    if (!sock.isNull()) {
        sock_note_error(sock, word); // before the record, which makes the socket ready: SO_ERROR may be asked next (N21)
    }
"""
WAKE = "    sock_wake(sock);\n    sock_wake_unref(sock);\n    return true;\n"
WAIT = "    let until = clock_now_ns() + 5000000;\n    while (clock_now_ns() < until) {}\n"


# A program that waits is woken for the record, and the wait ends when it has taken it: the error comes right behind.
TAKEN = "while (mbufq_len(borrow mut Ptr.toBorrowMut(pcb).errq as *mut mbufq) > 0 && "


def swap(tree: Path, name: str, old: str, new: str) -> None:
    text = (tree / name).read_text()
    if text.count(old) != 1:
        sys.exit(f"{name} has changed: the probe no longer knows where to change it")
    (tree / name).write_text(text.replace(old, new))


def slow(tree: Path, old: bool) -> None:
    if old:
        swap(tree, UDP, NOTE, "")
        swap(tree, UDP, WAKE, "    sock_wake(sock);\n" + WAIT.replace("5000000", "20000000").replace("while (", TAKEN) +
             "    sock_note_error(sock, word);\n" + WAKE)
    else:
        swap(tree, UDP, NOTE, NOTE + WAIT)
    if "fn clock_now_ns" not in (tree / UDP).read_text():
        swap(tree, UDP, "    fn sock_note_error(", "    fn clock_now_ns() -> u64;\n    fn sock_note_error(")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "error-order-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"eor-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        lines = re.findall(r"^lxdgram: (?:FAIL .*|ok)$", said, re.M)
        ok = bool(passed) and not failed and (
            any("SO_ERROR" in line for line in lines) if a.old else lines == ["lxdgram: ok"])
        seen = "; ".join(["".join(f).strip() for f in failed] + lines) or "no answer"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
