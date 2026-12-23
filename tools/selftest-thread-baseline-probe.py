#!/usr/bin/env python3
"""Prove TEST-18: a self-test whose first line counts the machine's threads
counted one the test before it had joined and the reaper had not freed yet,
and failed 200 ms later because the count was one below that
(docs/testing/flakes.md, "sched-restore-loop: the thread count not back").

    selftest-thread-baseline-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                                      [--tree REV] [--fix REV]

One debug boot in which the reaper takes 20 ms over `wt-waker`, the thread
wait-timeout joins as its last act, so the test after it, mutex, starts
meanwhile; and threads_settle looks after 100 ms, when the reaper has mutex's
own threads too (a look before that can see the count pass the one it wants
on its way down, which is why the failure was rare):
  fixed  the runner waits for the reaper first, and mutex passes.
  --old  mutex counts wt-waker, and fails with one thread fewer than that.

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/selftest-thread-baseline-probe/<arch>-<mode>. Exit 0 when
the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "selftest: a test starts when the threads of the one before are gone"
REAPER = "kernel/scheduler/thread.c"
PLACE = "        thread_put(list_entry(n, struct thread, rq_link));\n"
SLOW = """        if (strcmp(list_entry(n, struct thread, rq_link)->name, "wt-waker") == 0)
            thread_sleep_ms(20);
"""
TESTS = "kernel/scheduler/schedtest.c"
SETTLE = "static bool threads_settle(unsigned expected)\n{\n"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "selftest-thread-baseline-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"stb-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        for name, place, to in ((REAPER, PLACE, SLOW + PLACE), (TESTS, SETTLE, SETTLE + "    thread_sleep_ms(100);\n")):
            text = (tree / name).read_text()
            if text.count(place) != 1:
                sys.exit(f"{name}: anchor not found exactly once")
            (tree / name).write_text(text.replace(place, to))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        said = said.partition("SELFTEST: wait-timeout ")[2]
        m = re.search(r"SELFTEST: mutex +\.\.\. (ok|FAIL: check failed: threads_settle\(before\)[^\n]*)", said)
        n = re.search(r"threads_settle: (\d+) threads after 200 ms, expected (\d+)", said[:m.start()] if m else "")
        seen = (m.group(1) if m else f"no verdict (see {work / 'run.log'})") + (f", {n.group(0)}" if n else "")
        if a.old:
            ok = m is not None and m.group(1) != "ok" and n is not None and int(n.group(1)) == int(n.group(2)) - 1
        else:
            ok = m is not None and m.group(1) == "ok" and n is None
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: mutex {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
