#!/usr/bin/env python3
"""Prove that a guest is told its TSC's rate in CPUID leaf 0x15 (backlog VIRT-14).

Only an Intel host whose TSC runs at one rate tells its guests, and QEMU's emulation is not one (its nested
virtualization is AMD's), so this probe boots under Hyper-V with nested VT-x, as tools/hyperv-vmx-run.sh does: run it
in WSL on such a host, from the repository's root. x86-64 only: AArch64 has no CPUID.

Both modes build a throwaway worktree of --tree and boot it once. The fixed mode passes when hv-guest-leaves is ok
on a host that the self-test itself finds is to tell its guests. --old reverses the fix commit's change to
cpuid.cee (the whole of it; the test stays): the guest then finds no leaf 0x15 where the test requires one, and the
probe passes when hv-guest-leaves fails with exactly that.

    tools/cpuid-tsc-probe.py [--old] [--tree HEAD] [--dir 'D:\\CosmoOS\\hyperv'] [--name CosmoOS-C1] [--cpus 2]

Logs stay under out/cpuid-tsc-probe/<mode>. Exit 0: proven; 1: not; 2: this host tells its guests nothing (not Intel,
or no constant TSC), so nothing can be proven here.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

import fixprobe

ROOT = fixprobe.ROOT
SUBJECT = "cpuid: a guest is told its TSC's rate (leaf 0x15)"
SOURCE = "kernel-services/virtualization/cpuid.cee"
TOLD = "selftest: hv-leaves: this host's guests are told their TSC's rate (CPUID leaf 0x15)"
NOT_TOLD = "selftest: hv-leaves: this host's guests are not told their TSC's rate"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", action="store_true")
    parser.add_argument("--tree", default="HEAD", help="commit with the proof and fix")
    parser.add_argument("--dir", default="C:\\cosmoos-hyperv", help="hyperv-vmx-run.sh's --dir")
    parser.add_argument("--name", default="CosmoOS-VMX", help="hyperv-vmx-run.sh's --name")
    parser.add_argument("--cpus", default="2")
    args = parser.parse_args()

    mode = "old" if args.old else "fixed"
    work = ROOT / "out" / "cpuid-tsc-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), args.tree], check=True)
    try:
        if args.old:
            sha = fixprobe.fix_commit(args.tree, SUBJECT)
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", SOURCE])
            if not patch.strip():
                raise RuntimeError(f"fix commit {sha} does not change {SOURCE}")
            subprocess.run(["git", "-C", str(tree), "apply", "-R", "--index"], input=patch, check=True)
        result = work / "run.result"
        with result.open("w") as output:
            rc = subprocess.run(["tools/hyperv-vmx-run.sh", "--dir", args.dir, "--name", args.name, "--cpus",
                                 args.cpus], cwd=tree, stdin=subprocess.DEVNULL, stdout=output,
                                stderr=subprocess.STDOUT).returncode
        serial = work / "hyperv-serial.log"
        made = tree / "out" / "x86_64-debug" / "hyperv-serial.log"
        if made.exists():
            shutil.copyfile(made, serial)
        log = serial.read_text(errors="replace") if serial.exists() else ""
        if NOT_TOLD in log:
            print(f"PROBE: this host tells its guests nothing: nothing to prove here ({serial})")
            return 2
        # The run ends as soon as the verdict's first words are in the log, so the verdict's line is not whole there:
        # the tests that failed are counted from their own lines.
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL: (.*?) \(\d+ ms\)$", log, re.M)
        proof = TOLD in log
        if args.old:
            proof = proof and rc != 0 and 'hv-leaves: console "MVNASfTR", expected "MVNASFTR"' in log and \
                failed == [("hv-guest-leaves", "the guest printed something else")] and "SELFTEST: FAIL" in log
        else:
            proof = proof and rc == 0 and not failed and "SELFTEST: PASS" in log and \
                re.search(r"^SELFTEST: hv-guest-leaves\s+\.\.\. ok", log, re.M) is not None
        print(f"PROBE: {'PASS' if proof else 'FAIL'} arch=x86_64 mode={mode} ({work})")
        if not proof:
            print(f"  hyperv-vmx-run exit={rc}; logs={result},{serial}")
        return 0 if proof else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)], check=True)


if __name__ == "__main__":
    sys.exit(main())
