#!/usr/bin/env python3
"""Prove that a host did not see a guest's #DB (backlog VIRT-22).

A guest's #DB and #AC did not exit, so an endless delivery of one kept the host's CPU. That is not shown here: on the old
kernel it could take the machine down. The guest first asks DR6 what a single step's #DB was, which under VMX only a host
that sees the #DB can tell; where it does not, the guest prints "s" and halts, before the endless part. Boots under
Hyper-V with nested VT-x, as tools/hyperv-vmx-run.sh does: run it in WSL on such a host, from the repository's root.

Both modes build a throwaway worktree of --tree and boot it once. The fixed mode passes when hv-guest-fault is ok and no
self-test fails. --old reverses the fix commit's change to the kernel (the test stays), and passes when hv-guest-fault
fails with "s", hv-guest-nmi fails too, and nothing else does.

    tools/guest-fault-probe.py [--old] [--tree HEAD] [--dir 'D:\\CosmoOS\\hyperv'] [--name CosmoOS-C1] [--cpus 2]

Logs stay under out/guest-fault-probe/<mode>. Exit 0: proven; 1: not.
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
SUBJECT = "hv: a guest's #DB and #AC come to the host, which gives them back"
SOURCES = ["kernel-services/virtualization/crwrite.cee", "kernel-services/virtualization/vlapic.cee",
           "kernel/arch/x86_64/vmx.c", "kernel/arch/x86_64/svm.c", "kernel/arch/x86_64/hv.c",
           "kernel/include/arch/hv_backend.h"]
SAW_NOT = 'hv-fault: console "s", expected'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", action="store_true")
    parser.add_argument("--tree", default="HEAD", help="commit with the proof and fix")
    parser.add_argument("--dir", default="C:\\cosmoos-hyperv", help="hyperv-vmx-run.sh's --dir")
    parser.add_argument("--name", default="CosmoOS-VMX", help="hyperv-vmx-run.sh's --name")
    parser.add_argument("--cpus", default="2")
    args = parser.parse_args()

    mode = "old" if args.old else "fixed"
    work = ROOT / "out" / "guest-fault-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), args.tree], check=True)
    try:
        if args.old:
            sha = fixprobe.fix_commit(args.tree, SUBJECT)
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--"] + SOURCES)
            if not patch.strip():
                raise RuntimeError(f"fix commit {sha} changes none of {SOURCES}")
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
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL", log, re.M)
        passed = re.search(r"^SELFTEST: hv-guest-fault\s+\.\.\. ok", log, re.M) is not None
        if args.old:
            proof = sorted(failed) == ["hv-guest-fault", "hv-guest-nmi"] and SAW_NOT in log and "KERNEL PANIC" not in log
        else:
            proof = rc == 0 and passed and not failed and "SELFTEST: PASS" in log and "KERNEL PANIC" not in log
        print(f"PROBE: {'PASS' if proof else 'FAIL'} arch=x86_64 mode={mode} ({work})")
        if not proof:
            print(f"  hyperv-vmx-run exit={rc}; logs={result},{serial}")
        return 0 if proof else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)], check=True)


if __name__ == "__main__":
    sys.exit(main())
