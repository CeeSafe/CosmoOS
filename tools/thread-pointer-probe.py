#!/usr/bin/env python3
"""Prove that a thread pointer that is no address stopped the kernel (backlog SEC-29).

x86-64 loads a thread's pointer into MSR_FS_BASE, where an address that is not canonical is a #GP in the kernel. Three
calls took one unchecked: SYS_thread_create, Linux's clone with CLONE_SETTLS, and a ptrace that sets registers. QEMU's
emulated CPU takes any value, so this probe boots under Hyper-V, as tools/hyperv-vmx-run.sh does: run it in WSL on such
a host, from the repository's root. x86-64 only: AArch64's register takes any value.

Every mode builds a throwaway worktree of --tree and boots it once, on to tptest. The fixed mode passes when lxtest,
lxtrace and tptest do. --old reverses one of the fix commit's three checks (the tests stay), and passes when the kernel
panics with a #GP as it writes that test's address to MSR_FS_BASE. The first such call ends the run: clone's fork and
POKEUSER, which share their check with a thread's clone and SETREGSET, are not shown on their own.

    tools/thread-pointer-probe.py [--old thread|clone|ptrace] [--tree HEAD] [--dir 'D:\\CosmoOS\\hyperv']
        [--name CosmoOS-C1] [--cpus 2]

Logs stay under out/thread-pointer-probe/<mode>. Exit 0: proven; 1: not.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import fixprobe

ROOT = fixprobe.ROOT
SUBJECT = "syscall: a thread pointer that is no address is refused"
PANIC = "KERNEL PANIC: unhandled exception 13 (#GP general protection)"
WRITE = "RCX=00000000c0000100 RDX=0000000080000000\n"   # WRMSR to MSR_FS_BASE, of the high half of the tests' address
# What each check is in, the last line before its test, and the first after it (rc.linux runs before thrtest and tptest).
OLD = {"clone": ("compat/linux/lxproc.cee", "SELFTEST: PASS", "LINUXTEST: PASS"),
       "ptrace": ("compat/linux/lxptrace.cee", "lxtrace: calls ok", "lxtrace: memory ok"),
       "thread": ("kernel/syscall/threads.cee", "THREADTEST: PASS", "TPTEST: PASS")}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", choices=sorted(OLD))
    parser.add_argument("--tree", default="HEAD", help="commit with the proof and fix")
    parser.add_argument("--dir", default="C:\\cosmoos-hyperv", help="hyperv-vmx-run.sh's --dir")
    parser.add_argument("--name", default="CosmoOS-VMX", help="hyperv-vmx-run.sh's --name")
    parser.add_argument("--cpus", default="2")
    args = parser.parse_args()

    mode = f"old-{args.old}" if args.old else "fixed"
    work = ROOT / "out" / "thread-pointer-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"refusing to overwrite nonempty probe output {work}")
    tree = Path(tempfile.mkdtemp(prefix="worktree-", dir=work))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), args.tree], check=True)
    try:
        if args.old:
            sha = fixprobe.fix_commit(args.tree, SUBJECT)
            source = OLD[args.old][0]
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", source])
            if not patch.strip():
                raise RuntimeError(f"fix commit {sha} does not change {source}")
            subprocess.run(["git", "-C", str(tree), "apply", "-R", "--index"], input=patch, check=True)
        result = work / "run.result"
        with result.open("w") as output:
            rc = subprocess.run(["tools/hyperv-vmx-run.sh", "--dir", args.dir, "--name", args.name, "--cpus", args.cpus,
                                 "--until", "TPTEST: (PASS|FAIL)|SHTEST: (PASS|FAIL)", "--timeout", "900"],
                                cwd=tree, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT).returncode
        serial = work / "hyperv-serial.log"
        made = tree / "out" / "x86_64-debug" / "hyperv-serial.log"
        if made.exists():
            shutil.copyfile(made, serial)
        log = serial.read_text(errors="replace") if serial.exists() else ""
        if args.old:
            _, before, after = OLD[args.old]
            proof = all(line in log for line in (before, PANIC, WRITE)) and after not in log
        else:
            proof = rc == 0 and "KERNEL PANIC" not in log and all(
                line in log for line in ("SELFTEST: PASS", "LINUXTEST: PASS", "lxtrace: ok", "TPTEST: PASS"))
        print(f"PROBE: {'PASS' if proof else 'FAIL'} arch=x86_64 mode={mode} ({work})")
        if not proof:
            print(f"  hyperv-vmx-run exit={rc}; logs={result},{serial}")
        return 0 if proof else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)], check=True)


if __name__ == "__main__":
    sys.exit(main())
