#!/usr/bin/env python3
"""Prove that a killed process could say that it ended well (docs/audit/2026-12-25-kill-status-report.md).

    kill-status-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

The kernel notes the signal that ends a process, and the status that it leaves. The process's threads look at the
first without a lock and end with the second. The probe puts 1 ms between the two, boots a release image and runs
lxtrace, whose part `stranger` kills 20 children that are running:
  fixed  the status first: each part of lxtrace passes.
  --old  the signal first, as it was: a child is told as one that ended with status 0.

The boot's log stays under out/kill-status-probe/<arch>-<mode>. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
STATUS = "    p->exit_status = 128 + sig;\n"
SIGNAL = "    __atomic_store_n(&p->kill_sig, sig, __ATOMIC_RELEASE);\n"
REST = "    for (uint64_t end = clock_now_ns() + 1000000; clock_now_ns() < end;)\n        arch_cpu_relax();\n"
KILLED = "sc2(NR_kill, c, 9) == 0 && next(c) == 9"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "kill-status-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ks-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        source = tree / "kernel" / "process" / "process.c"
        text = source.read_text()
        if text.count(STATUS + SIGNAL) != 1:
            sys.exit(f"{source.name}: the two writes are not where the probe looks for them")
        source.write_text(text.replace(STATUS + SIGNAL, SIGNAL + REST + STATUS if a.old else STATUS + REST + SIGNAL))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600, check=True)
        sys.path.insert(0, str(ROOT / "tests" / "boot"))
        os.environ["QEMU_ARCH"] = a.arch
        from install_test import Boot
        boot = Boot("lxtrace", str(tree / "out" / f"{a.arch}-release" / "cosmoos.img"), str(work),
                    {"QEMU_ARCH": a.arch, "QEMU_SMP": str(a.smp)}, 300)
        try:
            boot.wait_prompt("the prompt")
            said = boot.run("/boot/tests/linux/lxtrace")
        finally:
            boot.kill()
        failed = re.findall(r"^lxtrace: FAIL (\S.*?)\s*$", said, re.M)
        wrong = any(f.startswith(KILLED) for f in failed)
        passed = re.search(r"^lxtrace: ok\s*$", said, re.M) is not None
        ok = wrong if a.old else passed and not failed
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: "
              f"{'; '.join(sorted(set(failed))) or ('every part passed' if passed else 'no verdict')} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
