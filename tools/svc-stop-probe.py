#!/usr/bin/env python3
"""Prove that `svc stop` returned before the service had ended (USR-17;
docs/audit/2026-12-25-svc-stop-report.md).

    svc-stop-probe.py [--old] [--arch x86_64|aarch64] [--smp 4] [--tree REV]

One debug boot of /etc/rc.test, which starts a service that takes a second to
end after SIGTERM, stops it, and reads what it wrote last:
  fixed  it is there.
  --old  it is not: the stop did not wait.

--old has `svc` as it was before the fix, and all else as it is. The boot's log
stays under out/svc-stop-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SUBJECT = "svc: a stopped service has ended"
SVC = "userland/system/svc.c"
STEP = "&& cat /tmp/shtest/slow.end > /tmp/shtest/svc.end || FAILS=1"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "svc-stop-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ss-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = subprocess.check_output(["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings",
                                           f"--grep={SUBJECT}", a.tree], text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}")
            subprocess.run(["git", "-C", str(tree), "checkout", "-q", sha + "^", "--", SVC], check=True)
        rc = tree / "userland/etc/rc.test"
        text = rc.read_text()
        if text.count(STEP) != 1:
            sys.exit("rc.test: the step is not there exactly once")
        rc.write_text(text.replace(STEP, '&& echo "SVCPROBE: stopped" && cat /tmp/shtest/slow.end && echo "SVCPROBE: it had ended"'))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        stopped = re.search(r"^SVCPROBE: stopped", said, re.M) is not None
        ended = re.search(r"^SVCPROBE: it had ended", said, re.M) is not None
        ok = stopped and ended != a.old
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: the stop returned {stopped}, "
              f"the service had ended {ended} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
