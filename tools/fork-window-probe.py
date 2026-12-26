#!/usr/bin/env python3
"""Prove that a fork's page tables and a populated region's pages are cleared before a lock is taken
(docs/audit/2026-12-26-fork-window-report.md).

    fork-window-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of `make test`. Its self-test `vm-fork` asks the child's space how
many of its tables were cleared as they were needed, and `vm-populate` asks the
page allocator how many pages it cleared with interrupts off:
  fixed  none, and next to none.
  --old  both are cleared under the locks: the two fail, and no other self-test.

The boot runs in a throwaway worktree; its log stays under
out/fork-window-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SOURCE = "kernel/memory/vmm.c"
SET_ASIDE = "    mmu_tables_reserve(&dst->mmu, vm_fork_tables(src));\n"
CLEARED = "page_cleared_take(cleared)"
UNDER_THE_LOCK = "((void)cleared, pmm_alloc_page(PMM_FLAGS_ZERO))"
FIRST = r"        pages_clear\(&cleared, size / PAGE_SIZE, [A-Z_ |]*\);\n"


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if (text.count(SET_ASIDE), text.count(CLEARED), len(re.findall(FIRST, text))) != (1, 2, 2):
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where the pages are cleared")
    text = re.sub(FIRST, "        ;\n", text)
    source.write_text(text.replace(SET_ASIDE, "").replace(CLEARED, UNDER_THE_LOCK))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "fork-window-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"fwp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            take_back(tree)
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
        both = ["vm-fork", "vm-populate"]
        ok = sorted(f[0] for f in failed) == both and "late == 0" in dict(failed)["vm-fork"] if a.old else (
            set(both) <= set(passed) and not failed and rc == 0)
        # The failures wanted are those of a run that went to its end: a panic or a timeout beside them is another fault.
        ok = ok and (not a.old or f"SELFTEST: FAIL (2 of " in said)
        seen = "; ".join(" ".join(f).strip() for f in failed) or f"{len(passed)} self-tests passed, make said {rc}"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
