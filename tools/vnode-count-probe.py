#!/usr/bin/env python3
"""Prove that a disk's node in /dev, which comes and goes a moment after the disk, fails no test that counts
vnodes (docs/audit/2026-12-26-vnode-count-report.md).

    vnode-count-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test` whose thread `devnodes` takes 200 ms longer to notice a change, and whose
`cosmofs-replay` starts half a second late, when the node of the test before is gone for certain:
  fixed  it passes: it waits for the nodes before it counts.
  --old  it does not wait: it counts the node of the disk that it has just removed, and fails, and no other test.

The boot runs in a throwaway worktree; its log stays under
out/vnode-count-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
NODES = "kernel-services/vfs/disknodes.cee"
TEST = "kernel-services/filesystem/cosmofs/cosmofscrash.cee"
WAIT = "    disk_nodes_settle();"


def swap(tree: Path, name: str, old: str, new: str, times: int = 1) -> None:
    text = (tree / name).read_text()
    if text.count(old) != times:
        sys.exit(f"{name} has changed: the probe no longer knows where to change it")
    (tree / name).write_text(text.replace(old, new))


def slow(tree: Path, old: bool) -> None:
    swap(tree, NODES, "        let taken = ASKED.load();\n", "        let taken = ASKED.load();\n        unsafe { thread_sleep_ns(200000000); }\n")
    swap(tree, NODES, "    fn wait_floor_until_timeout(", "    fn thread_sleep_ns(ns: u64);\n    fn wait_floor_until_timeout(")
    swap(tree, TEST, "    fn disk_nodes_settle();\n", "    fn disk_nodes_settle();\n    fn thread_sleep_ns(ns: u64);\n")
    swap(tree, TEST, '    "kernel/blk.h", "kernel/vfs.h",', '    "kernel/blk.h", "kernel/wait.h", "kernel/vfs.h",')
    if old:
        swap(tree, TEST, WAIT, "    ", 2)
    swap(tree, TEST, "    let vnodes0 = vfs_vnode_count();\n", "    thread_sleep_ns(500000000);\n    let vnodes0 = vfs_vnode_count();\n")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "vnode-count-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"vnc-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        slow(tree, a.old)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            rc = subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                                 f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                                stderr=subprocess.STDOUT, timeout=3600).returncode
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        passed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. ok", said, re.M)
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL(.*)$", said, re.M)
        test = "cosmofs-replay"
        ok = [f[0] for f in failed] == [test] and "vnodes0" in failed[0][1] if a.old else (
            test in passed and not failed and rc == 0)
        # The failures wanted are those of a run that went to its end: a panic or a timeout beside them is another fault.
        ok = ok and (not a.old or f"SELFTEST: FAIL (1 of " in said)
        seen = "; ".join(" ".join(f).strip() for f in failed) or f"{len(passed)} self-tests passed, make said {rc}"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
