#!/usr/bin/env python3
"""Prove the faults that the review of pull requests 704 to 726 found, each by its test
(docs/audit/2026-12-26-review-kernel-report.md).

    review-fixes-probe.py [--old] [--only NAME[,NAME...]] [--arch x86_64|aarch64] [--tree REV]

  fixed  every test passes on the tree as it is.
  --old  each fix is undone by itself, and its own test must fail then.

The host tests need no machine. The faults marked `boot` below take a debug boot of `make test` each, and run only
when --only names them. Everything runs in a throwaway worktree; the logs stay under out/review-fixes-probe/<mode>.
Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]

# name: (the test, or "boot" and what a boot must print to have failed; [(file, as it is, as it was)])
FAULTS = {
    "repeat-taken": ("test_conterm", [(
        "kernel/tty/contty.cee",
        "        if (unsafe { input_taken() }) {\n",
        "        if (false) {\n")]),
    "wrap-waits": ("test_conterm", [(
        "kernel/core/fbscreen.cee",
        "fn lineDown(s: borrow mut fbcon_screen, raw: bool) {\n    s.cx = column(s);\n",
        "fn lineDown(s: borrow mut fbcon_screen, raw: bool) {\n")]),
    "tpm-threads": ("test_tpm", [(
        "drivers/acpi/tpm.cee",
        "    mutex_lock(borrow mut LOCK as *mut mutex);\n    let talk =",
        "    let talk ="), (
        "drivers/acpi/tpm.cee",
        "    talk.taken += n;\n    mutex_unlock(borrow mut LOCK as *mut mutex);\n",
        "    talk.taken += n;\n")]),
    "smbios-late": ("test_smbios", [(
        "drivers/acpi/smbios.cee",
        "    let pa = NOTED;\n",
        "    let pa = entryAddress(Ptr.toBorrow(bootinfo_get()).firmware_system_table);\n")]),
    "fork-tables": ("boot", r"^SELFTEST: vm-populate\s+\.\.\. FAIL: a fork sets page tables aside", [(
        "kernel/memory/vmm.c",
        "    return (uint32_t)MIN(n, (uint64_t)__atomic_load_n(&src->mmu.tables, __ATOMIC_RELAXED));\n",
        "    (void)n;\n    return __atomic_load_n(&src->mmu.tables, __ATOMIC_RELAXED);\n")]),
}


def run(tree: Path, log: Path, *args: str) -> int:
    with log.open("w") as out:
        return subprocess.run(["gmake" if sys.platform == "darwin" else "make", "-C", str(tree), "-j4", "BUILD=debug",
                               f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", *args], stdin=subprocess.DEVNULL, stdout=out,
                              stderr=subprocess.STDOUT, timeout=3600).returncode


def host(tree: Path, work: Path, name: str, test: str) -> bool:
    """Whether `test` passes; a test that does not build has shown nothing."""
    binary = tree / "out" / "x86_64-debug" / "host" / test
    if run(tree, work / f"{name}-build.log", "ARCH=x86_64", str(binary)) != 0:
        sys.exit(f"{name}: {test} does not build ({work / f'{name}-build.log'})")
    with (work / f"{name}.log").open("w") as out:
        return subprocess.run([str(binary)], stdout=out, stderr=subprocess.STDOUT, timeout=600).returncode == 0


def boot(tree: Path, work: Path, name: str, arch: str, failure: str) -> bool:
    """Whether the boot passes; one that fails in another way than `failure` has shown nothing."""
    rc = run(tree, work / f"{name}-run.log", f"ARCH={arch}", "QEMU_SMP=4", "test")
    log = tree / "out" / f"{arch}-debug" / "boot-test.log"
    said = log.read_text(errors="replace") if log.exists() else ""
    (work / f"{name}-boot.log").write_text(said)
    if rc != 0 and not re.search(failure, said, re.M):
        sys.exit(f"{name}: the boot failed in another way ({work / f'{name}-run.log'})")
    return rc == 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--only")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    names = a.only.split(",") if a.only else [n for n, f in FAULTS.items() if f[0] != "boot"]
    if any(n not in FAULTS for n in names):
        sys.exit(f"the faults are {', '.join(FAULTS)}")
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "review-fixes-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"rfp-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    good = True
    try:
        for name in names:
            test, *failure, edits = FAULTS[name]
            before = {}
            for path, is_, was in edits if a.old else []:
                text = (tree / path).read_text()
                if text.count(is_) != 1:
                    sys.exit(f"{path} has changed: the probe no longer knows how to undo {name}")
                before.setdefault(path, text)
                (tree / path).write_text(text.replace(is_, was))
            passed = boot(tree, work, name, a.arch, failure[0]) if test == "boot" else host(tree, work, name, test)
            for path, text in before.items():
                (tree / path).write_text(text)
            good = good and passed != a.old
            print(f"PROBE: {'PASS' if passed != a.old else 'FAIL'} {name} mode={mode}: "
                  f"{test} {'passes' if passed else 'fails'} ({work})", flush=True)
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
