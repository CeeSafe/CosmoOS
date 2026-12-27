#!/usr/bin/env python3
"""Prove that a waiter that starts late fails no check of the self-test `waitqueue`
(docs/audit/2026-12-27-timer-sync-wait-report.md).

    late-waiter-probe.py [--tree REV] [--arch x86_64|aarch64]

A busy host may hold a processor on which a thread has just been made ready. Here both waiters spin for 60 ms before they
wait, and one that is woken does so again; the debug boot ends in a panic that names the test's result.
  HEAD                the test passes: it looks at the waiters, not at the clock.
  --tree 46799bb3a    before that, it gave them 5 ms, and fails.

The boot runs in a throwaway worktree; its log stays under out/late-waiter-probe/<arch>. Exit 0 when the test passes, 1
when it fails, 2 when there is no result.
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
TEST = "kernel/scheduler/schedtest.c"
SPIN = """    for (uint64_t late = clock_now_ns() + MS(60); clock_now_ns() < late;)
        arch_cpu_relax();
"""


def swap(tree: Path, old: str, new: str) -> None:
    text = (tree / TEST).read_text()
    if text.count(old) != 1:
        sys.exit(f"{TEST} has changed: the probe no longer knows where to change it")
    (tree / TEST).write_text(text.replace(old, new))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    a = ap.parse_args()
    work = ROOT / "out" / "late-waiter-probe" / a.arch
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lwp-{a.arch[:3]}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        swap(tree, "    wait_event(&wt->wq, wt->go != 0);\n    wt->woke++;\n",
             SPIN + "    wait_event(&wt->wq, wt->go != 0);\n" + SPIN + "    wt->woke++;\n")
        swap(tree, "bool selftest_waitqueue(const char **reason)\n{\n", """static bool late_waitqueue(const char **reason);
void panic(const char *fmt, ...);
bool selftest_waitqueue(const char **reason)
{
    bool ok = late_waitqueue(reason);
    panic("LATEPROBE: waitqueue=%u %s", ok, ok ? "" : *reason);
}

static bool late_waitqueue(const char **reason)
{
""")
        with (work / "build.log").open("w") as log:
            subprocess.run(["gmake" if sys.platform == "darwin" else "make", "-C", str(tree), "-j4", f"ARCH={a.arch}",
                            "BUILD=debug", f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], check=True,
                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        out = tree / "out" / f"{a.arch}-debug"
        env = dict(os.environ, COSMO_ARCH=a.arch, QEMU_ARCH=a.arch, QEMU_SMP="4")
        subprocess.run([sys.executable, str(tree / "tests/boot/run_boot_test.py"), "--expect-panic", "fault", "--timeout",
                        "180", "--image", str(out / "cosmoos.img"), "--log", str(work / "boot.log")], env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        said = (work / "boot.log").read_text(errors="replace") if (work / "boot.log").exists() else ""
        m = re.search(r"^KERNEL PANIC: LATEPROBE: waitqueue=([01]) ?(.*)$", said, re.M)
        if not m:
            print(f"PROBE: no result ({work})")
            return 2
        print(f"PROBE: waitqueue {'passes' if m.group(1) == '1' else 'fails: ' + m.group(2).strip()} arch={a.arch} tree={a.tree}")
        return 0 if m.group(1) == "1" else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
