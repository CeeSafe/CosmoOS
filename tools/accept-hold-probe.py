#!/usr/bin/env python3
"""Prove NET-31: net-accept-order's full-queue step raced its own checks
(docs/audit/2026-12-23-main-checks-report.md).

    accept-hold-probe.py [--old] [--arch x86_64|aarch64] [--rounds 300]
                         [--smp 4] [--tree REV] [--fix REV]

The step runs --rounds times in one debug boot, each on ports of its own,
with 5 ms put before its look at the first client:
  fixed  no round fails.
  --old  many do: a client is writable before the worker its flow hashes
         to has its last ACK ("its last ACK held"), and the FIN of an
         accepted socket already closed is taken for a reset ("not
         reset"), which the 5 ms makes all but certain.

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/accept-hold-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "nettest: net-accept-order waits for the held ACK, and looks for a reset before it closes"
TEST = "kernel-services/network/nettest_accept.cee"
CALL = """    if (!fullQueueAck(reason, 6006)) {
        return false;
    }
"""
LOOP = """    var bad: u32 = 0;
    for (k in 0u32..ROUNDS) {
        if (!fullQueueAck(reason, truncate<u16>(20000 + 2 * k as u64))) {
            bad += 1;
            ackRelease(0 as *mut void);
        }
        sched_watchdog_kick();
    }
    var buffer: [u8; 96] = [0; 96];
    var line = TextWriter.create(mut buffer[..]);
    line.text("HOLDPROBE: failed ");
    line.decimal(bad as u64);
    line.text(" of ROUNDS");
    KernelLog.send(LogLevel.Info, line);
    if (bad != 0) {
        return failed(reason, "HOLDPROBE\\0");
    }
"""
DEFER = """    if (!selftest_defer(ackRelease, 0 as *mut void)) {
        ackRelease(0 as *mut void);
        return failed(reason, "its release list was full\\0");
    }
    let a = stream();
    let b = stream();
"""
LOOK = {False: "    let whole = seenA && ", True: "    if (!seenA || (ksock_ready(a) & IO_HANGUP) != 0) {"}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--rounds", type=int, default=300)
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "accept-hold-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ahp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = a.fix or subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        text = (tree / TEST).read_text()
        for old, new in ((CALL, LOOP.replace("ROUNDS", str(a.rounds))), (DEFER, DEFER[DEFER.index("    let a"):]),
                         (LOOK[a.old], "    sleepMs(5);\n" + LOOK[a.old])):
            if text.count(old) != 1:
                sys.exit(f"{TEST}: anchor not found exactly once: {old[:60]!r}")
            text = text.replace(old, new)
        (tree / TEST).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        m = re.search(r"HOLDPROBE: failed (\d+) of (\d+)", boot.read_text(errors="replace") if boot.exists() else "")
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and (int(m.group(1)) == 0) == (not a.old)
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
