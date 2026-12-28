#!/usr/bin/env python3
"""Prove that a guest's bad MSR value stopped the host (backlog VIRT-16; --star: VIRT-21).

The VMX backend loads the guest's SYSCALL MSRs, KERNEL_GS_BASE and TSC_AUX into the CPU before each entry. A value the
CPU refuses was a #GP in the kernel. QEMU's nested virtualization is AMD's, whose VMLOAD refuses nothing, so this probe
boots under Hyper-V with nested VT-x, as tools/hyperv-vmx-run.sh does: run it in WSL on such a host, from the
repository's root. x86-64 only: AArch64 has no MSRs.

Both modes build a throwaway worktree of --tree and boot it once. The fixed mode passes when hv-guest-msr is ok and no
self-test fails. --old reverses the fix commit's change to the kernel (the test stays), and passes when the kernel
panics with a #GP before hv-guest-msr ends.

    tools/guest-msr-probe.py [--star] [--old] [--tree HEAD] [--dir 'D:\\CosmoOS\\hyperv'] [--name CosmoOS-C1] [--cpus 2]

Logs stay under out/guest-msr-probe/<mode>. Exit 0: proven; 1: not.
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
SUBJECT = "hv: MSR and XCR0 values the CPU refuses are the guest's #GP"
SOURCES = ["kernel-services/virtualization/msr.cee", "kernel/arch/x86_64/vmx.c", "kernel/arch/x86_64/svm.c",
           "kernel/include/arch/hv_backend.h"]
STAR_SUBJECT = "hv: a STAR that an Intel CPU refuses is the guest's #GP too"
STAR_SOURCES = ["kernel-services/virtualization/msr.cee", "kernel/arch/x86_64/vmx.c"]
PANIC = "KERNEL PANIC: unhandled exception 13 (#GP general protection)"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", action="store_true")
    parser.add_argument("--star", action="store_true", help="VIRT-21's fix, not VIRT-16's")
    parser.add_argument("--tree", default="HEAD", help="commit with the proof and fix")
    parser.add_argument("--dir", default="C:\\cosmoos-hyperv", help="hyperv-vmx-run.sh's --dir")
    parser.add_argument("--name", default="CosmoOS-VMX", help="hyperv-vmx-run.sh's --name")
    parser.add_argument("--cpus", default="2")
    args = parser.parse_args()

    subject, sources = (STAR_SUBJECT, STAR_SOURCES) if args.star else (SUBJECT, SOURCES)
    mode = ("star-" if args.star else "") + ("old" if args.old else "fixed")
    work = ROOT / "out" / "guest-msr-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), args.tree], check=True)
    try:
        if args.old:
            sha = fixprobe.fix_commit(args.tree, subject)
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--"] + sources)
            if not patch.strip():
                raise RuntimeError(f"fix commit {sha} changes none of {sources}")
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
        failed = re.findall(r"^SELFTEST: \S+\s+\.\.\. FAIL", log, re.M)
        passed = re.search(r"^SELFTEST: hv-guest-msr\s+\.\.\. ok", log, re.M) is not None
        before = re.search(r"^SELFTEST: hv-guest-mtrr\s+\.\.\. ok", log, re.M) is not None   # the test before it
        if args.old:
            proof = rc != 0 and before and PANIC in log and not passed and not failed
        else:
            proof = (rc == 0 and passed and not failed and "SELFTEST: PASS" in log and "KERNEL PANIC" not in log
                     and "skipped: no backend" not in log)
        print(f"PROBE: {'PASS' if proof else 'FAIL'} arch=x86_64 mode={mode} ({work})")
        if not proof:
            print(f"  hyperv-vmx-run exit={rc}; logs={result},{serial}")
        return 0 if proof else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)], check=True)


if __name__ == "__main__":
    sys.exit(main())
