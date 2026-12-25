#!/usr/bin/env python3
"""Prove that a listing of /proc missed processes
(docs/audit/2026-12-23-proc-tasks-report.md).

    proc-listing-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                          [--tree REV]

One debug boot of `make test`, whose `lxtask` starts 300 processes and lists
/proc a few entries at a time while some of them end:
  fixed  each that stays is told once.
  --old  the listing takes the first 256 again and keeps its place by position
         in the process table: lxtask's `crowd` fails, and only that part.

The boot runs in a throwaway worktree; its log stays under
out/proc-listing-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SOURCE = "kernel-services/filesystem/procfs/procfs.cee"
# What rootReaddir did with the processes, between these two lines of it.
FIRST = "    // Room for a few that start between the count and the list.\n"
LAST = "/// The room a listing leaves for processes or threads that start while it is made.\n"
OLD = """    let most: u32 = 256;
    let pids = kmalloc(most as usize * 4, 0) as *mut u32;
    if (pids.isNull()) {
        return -ENOMEM;
    }
    var total = process_list_visible(pids, most);
    if (total > most) {
        total = most;
    }
    let listed = Slice.fromRaw(pids as *u32, total as usize);
    var rc: i32 = 0;
    var i = truncate<u32>(pos.read() - ROOT_FIRST);
    while (i < total) {
        var name: [u8; 12] = [0; 12];
        let id = listed[i as usize];
        let n = digitsOf(id as u64, mut name[..]);
        rc = emit(cb, arg, borrow name as *[u8; 12] as *CChar, n, procIno(id, PROC_PID_DIR), VNODE_DIR);
        if (rc != 0) {
            break;
        }
        pos.write(pos.read() + 1);
        i += 1;
    }
    kfree(pids as *mut void);
    return rc;
}

"""


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(FIRST) != 1 or text.count(LAST) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where its listing is")
    source.write_text(text[:text.index(FIRST)] + OLD + text[text.index(LAST):])


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "proc-listing-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"plp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            take_back(tree)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        parts = re.findall(r"^lxtask: (\w+) ok\s*$", said, re.M)
        wrong = re.findall(r"^lxtask: FAIL (.+?)\s*$", said, re.M)
        missed = len(wrong) == 1 and wrong[0].startswith("missed == 0")
        want = ["threads", "memory", "layout"] + ([] if a.old else ["crowd"])
        ok = parts == want and (missed if a.old else not wrong)
        seen = "; ".join(wrong) or ("ok: " + ", ".join(parts) if parts else f"no verdict (see {work / 'run.log'})")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
