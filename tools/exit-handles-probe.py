#!/usr/bin/env python3
"""Prove that a program which waited for another finds the other's handles closed
(docs/audit/2026-12-24-exit-handles-report.md).

    exit-handles-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test` in which an ending process rests for 20 ms before it
closes its handles, as a busy machine makes it rest now and then, and the parent looks
for the exit without waiting to be woken, as one that arrives late does.
  fixed  the exit is told after the handles are closed: LOCKTEST and the self-test
         exit-space-order pass.
  --old  the handles closed after the exit was told: LOCKTEST finds that "an ended
         process kept its lock".

The boot runs in a throwaway worktree; its log stays under out/exit-handles-probe/<arch>-<mode>.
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
CLOSE = """    /* The handles too: whoever learns of the exit finds its locks given
     * up, its ports free and its pipes at their end (P40). */
    handle_table_destroy(&p->handles);
"""
REST = "    if (strcmp(p->name, \"locktest\") == 0)\n        thread_sleep_ms(20);\n    handle_table_destroy(&p->handles);\n"
AFTER = """    if (was_session_leader)
        tty_session_exit(leaving_sid);
"""
WAITS = "waitpid(holder, borrow mut status as *mut i32, 0) } != holder"
LOOKS = "polled(holder, borrow mut status as *mut i32) } != holder"
POLLED = """/// waitpid that asks again and again rather than sleeping until it is told.
/// Safety: as waitpid.
unsafe fn polled(pid: i32, status: *mut i32) -> i32 {
    var got = waitpid(pid, status, NO_WAIT);
    while (got == 0) {
        let _ = usleep(100);
        got = waitpid(pid, status, NO_WAIT);
    }
    return got;
}

/// Safety: crt0's call; `argv` has `argc` NUL-terminated strings.
"""


def edit(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{path.name}: the text this probe changes is not there once: {old!r}")
    path.write_text(text.replace(old, new))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "exit-handles-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"exit-handles-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        process = tree / "kernel" / "process" / "process.c"
        edit(process, CLOSE, "" if a.old else REST)
        if a.old:
            edit(process, AFTER, AFTER + REST)
        test = tree / "userland" / "system" / "locktest.cee"
        edit(test, WAITS, LOOKS)
        edit(test, "/// Safety: crt0's call; `argv` has `argc` NUL-terminated strings.\n", POLLED)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        kept = "LOCKTEST: FAIL" in said and "an ended process kept its lock" in said
        passed = re.search(r"^LOCKTEST: PASS", said, re.M) is not None
        order = re.search(r"^SELFTEST: exit-space-order +\.\.\. (ok|FAIL)", said, re.M)
        ordered = order.group(1) if order else "absent"
        ok = kept and ordered == "FAIL" if a.old else passed and ordered == "ok"
        seen = "the lock was kept" if kept else "the lock was given up" if passed else "no verdict"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={mode} arch={a.arch} smp={a.smp}: {seen}, "
              f"exit-space-order {ordered} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
