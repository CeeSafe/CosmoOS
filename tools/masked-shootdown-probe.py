#!/usr/bin/env python3
"""Prove that a processor with interrupts masked answers a TLB shootdown
(docs/audit/2026-12-26-masked-shootdown-report.md).

    masked-shootdown-probe.py [--old] [--smp 4] [--tree REV]

One debug boot of `make test`, whose self-test `shootdown-masked` shoots down while
another processor clears pages, and waits for a lock, with interrupts masked:
  fixed  it is over before they come back.
  --old  arch_mmu_shootdown_poll does nothing: the self-test fails, and no other.
AArch64 waits for no processor, so there is nothing to take away there.

The boot runs in a throwaway worktree; its log stays under
out/masked-shootdown-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SOURCE = "kernel/arch/x86_64/mmu.c"
POLL = "    if (__atomic_load_n(&g_shootdown_targets, __ATOMIC_RELAXED) != 0 && "


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    if text.count(POLL) != 1:
        sys.exit(f"{SOURCE} has changed: the probe no longer knows where the poll is")
    source.write_text(text.replace(POLL, POLL.replace("!= 0", "== ~0ull")))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64",), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "masked-shootdown-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"msp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        test = "shootdown-masked"
        ok = [f[0] for f in failed] == [test] and "clears pages" in failed[0][1] if a.old else (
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
