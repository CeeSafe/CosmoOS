#!/usr/bin/env python3
"""Prove that hv-mem-changes finds a page that changed and is in no set (backlog VIRT-4).

SYS_vm_mem_changes is new, so there is no old kernel to fail. Each --old mode takes away one thing that the
test asks for, in a throwaway worktree of --tree, and passes when hv-mem-changes, or the test named, fails there and no other self-test:

    --old note    the kernel's own writes into the guest are not noted (guestmem.c)
    --old flush   a take returns while a CPU still has the right to write that it took (vmx.c, svm.c)
    --old int     an INT whose push was logged is injected and not run again (svm.c: QEMU)
    --old unmap   an unmap returns while a CPU is in the guest with the old translation (svm.c: QEMU); hv-mem-unmap fails

Without --old the tree is booted as it is, and hv-mem-changes and every other self-test must pass. The boot is QEMU's
(nested SVM, two CPUs), or with --hyperv one under Hyper-V with nested VT-x, as tools/hyperv-vmx-run.sh does. QEMU's
emulated CPUs keep few translations, so `flush` is a proof under Hyper-V only.

    tools/guest-changes-probe.py [--old note|flush|int|unmap] [--tree HEAD] [--hyperv [--dir 'D:\\CosmoOS\\hyperv'] [--name CosmoOS-C1]]

Logs stay under out/guest-changes-probe/<mode>. Exit 0: proven; 1: not.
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
BREAKS = {
    "note": [("kernel-services/virtualization/guestmem.c", "        vm_changes_wrote(vm, gpa, len);\n", "        ;\n")],
    "flush": [("kernel/arch/x86_64/vmx.c", "gpa, op);\n    invalidate_vm(vm);\n", "gpa, op);\n"),
              ("kernel/arch/x86_64/svm.c", "gpa, op);\n    leave_all(vm);\n", "gpa, op);\n")],
    "int": [("kernel/arch/x86_64/svm.c", "        else if (!software)\n", "        else if (!software || cut)\n")],
    "unmap": [("kernel/arch/x86_64/svm.c", "    if (rc == 0)\n        leave_all(vm);\n    return rc;\n", "    return rc;\n")],
}
# The self-test that fails where a thing is taken away.
FAILS = {"unmap": "hv-mem-unmap"}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", choices=sorted(BREAKS))
    parser.add_argument("--tree", default="HEAD", help="commit to test")
    parser.add_argument("--hyperv", action="store_true")
    parser.add_argument("--dir", default="C:\\cosmoos-hyperv", help="hyperv-vmx-run.sh's --dir")
    parser.add_argument("--name", default="CosmoOS-VMX", help="hyperv-vmx-run.sh's --name")
    args = parser.parse_args()

    mode = args.old or "whole"
    work = ROOT / "out" / "guest-changes-probe" / (mode + ("-hyperv" if args.hyperv else ""))
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), args.tree], check=True)
    try:
        for name, old, new in BREAKS.get(mode, []):
            text = (tree / name).read_text()
            if text.count(old) != 1:
                raise RuntimeError(f"{name} has not one of the lines to take away")
            (tree / name).write_text(text.replace(old, new))
        command = (["tools/hyperv-vmx-run.sh", "--dir", args.dir, "--name", args.name, "--cpus", "2"] if args.hyperv else
                   [shutil.which("gmake") or "make", "-j8", "ARCH=x86_64", "BUILD=debug", "QEMU_SMP=2", "test"])
        result = work / "run.result"
        with result.open("w") as output:
            rc = subprocess.run(command, cwd=tree, stdin=subprocess.DEVNULL, stdout=output,
                                stderr=subprocess.STDOUT).returncode
        made = tree / "out" / "x86_64-debug" / ("hyperv-serial.log" if args.hyperv else "boot-test.log")
        log = made.read_text(errors="replace") if made.exists() else ""
        (work / "boot.log").write_text(log)
        failed = re.findall(r"^SELFTEST: (\S+)\s+\.\.\. FAIL", log, re.M)
        passed = re.search(r"^SELFTEST: hv-mem-changes\s+\.\.\. ok", log, re.M) is not None
        if args.old:
            proof = failed == [FAILS.get(mode, "hv-mem-changes")] and "KERNEL PANIC" not in log
        else:
            proof = rc == 0 and passed and not failed and "SELFTEST: PASS" in log and "KERNEL PANIC" not in log
        print(f"PROBE: {'PASS' if proof else 'FAIL'} arch=x86_64 mode={mode} ({work})")
        if not proof:
            print(f"  exit={rc} failed={failed}; logs={result},{work / 'boot.log'}")
        return 0 if proof else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)], check=True)


if __name__ == "__main__":
    sys.exit(main())
