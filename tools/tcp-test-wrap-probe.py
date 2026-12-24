#!/usr/bin/env python3
"""Prove NET-33: two self-tests did sums with TCP's sequence numbers that stop
the kernel when they pass 2^32, which about one boot in 40,000 meets.

    tcp-test-wrap-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV] [--fix REV]

One debug boot in which every connection begins just below 2^32, at both ends,
so that all of the boot's TCP passes it within its first 256 bytes; but the
client of net-icmp-limit begins at 100, since that test counts down:
  fixed  the boot passes, whole.
  --old  "integer overflow" in net-tcp-rfc5961, and the kernel stops.

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/tcp-test-wrap-probe/<arch>-<mode>. Exit 0 when the mode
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
SUBJECT = "net-tcp-rfc5961, net-icmp-limit: a sequence number wraps"
TCP = "kernel-services/network/tcp.cee"
EDITS = (
    ("    pb.iss = truncate<u32>(random_u64());\n",
     "    pb.iss = if (pb.remote.port == 6026) 100u32 else 0xffff_ff00;\n"),
    ("            eb.iss = truncate<u32>(random_u64());\n", "            eb.iss = 0xffff_ff80;\n"),
)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "tcp-test-wrap-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ttw-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = (tree / TCP).read_text()
        for place, to in EDITS:
            if text.count(place) != 1:
                sys.exit(f"{TCP}: anchor not found exactly once")
            text = text.replace(place, to)
        (tree / TCP).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            rc = subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                                 f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL,
                                stdout=log, stderr=subprocess.STDOUT, timeout=3600).returncode
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        stop = re.search(r"KERNEL PANIC: [^\r\n]*", said)
        passed = [t for t in ("net-tcp-rfc5961", "net-icmp-limit") if re.search(rf"SELFTEST: {t} +\.\.\. ok", said)]
        if a.old:
            ok = stop is not None and "integer overflow" in stop.group(0) and not passed
        else:
            ok = rc == 0 and stop is None and len(passed) == 2
        seen = f"{stop.group(0) if stop else 'no panic'}; ok: {', '.join(passed) or 'neither'}; make test's exit {rc}"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
