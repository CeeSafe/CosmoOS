#!/usr/bin/env python3
"""Prove VIRT-10's cause: a guest's WFI that finds an interrupt pending does not exit
(docs/audit/2026-12-24-wfi-guests-report.md).

    wfi-guest-probe.py [--old] [--smp 4] [--tree REV]

One AArch64 debug boot of `make test` in which the self-test el2-guest-hvc runs its
guest's last WFI 2,000 times over instead of once, while a thread sends every CPU an
interrupt each 20 us. 400 divisions come before the WFI, in one translated block, so
that now and then an interrupt arrives in it: QEMU takes one between two blocks, and
the WFI ends this one.
  fixed  the guest goes back to its WFI: 2,000 exits, and the log says how many WFIs
         in between were no-ops (at least one, or the boot showed nothing).
  --old  the guest as it was, which spins after its WFI: the self-test never ends, and
         the watchdog says so.

The boot runs in a throwaway worktree; its log stays under out/wfi-guest-probe/<mode>.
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
WAIT = "1:  wfi\n    b 1b"
WORK = "    isb\n    mov x6, #7\n    .rept 400\n    sdiv x7, x5, x6\n    .endr\n"
FIXED = WORK + "1:  wfi\n    add x5, x5, #1\n    b 1b"
OLD = WORK + "    wfi\n1:  b 1b"
CHECKED = "    CHECK(regs.x[0] == 0x2B);                   /* the add after the HVC ran */\n"
PEST = """static volatile bool g_pest_done;
static void pest_main(void *arg)
{
    (void)arg;
    while (!g_pest_done) {
        for (unsigned c = 0; c < cpu_count(); c++)
            ipi_send(c, IPI_RESCHEDULE);
        udelay(20);
    }
    thread_exit(0);
}

"""
AGAIN = """    g_pest_done = false;
    struct thread *pest = thread_create(pest_main, NULL, "probe-pest", SCHED_PRIO_DEFAULT);
    CHECK(pest != NULL);
    regs.x[5] = 0;
    for (unsigned i = 0; i < 2000; i++) {
        regs.pc = LOAD_GPA + 7 * 4;   /* the isb before the divisions */
        CHECK(vcpu_set_regs(v, &regs) == 0);
        CHECK(vcpu_run(v, &x) == 0 && x.kind == COSMO_VM_EXIT_WFI);
        CHECK(vcpu_get_regs(v, &regs) == 0);
    }
    g_pest_done = true;
    CHECK(thread_join(pest) == 0);
    kinfo("probe: 2000 exits, %llu WFIs that did not wait", (unsigned long long)regs.x[5]);
"""


def edit(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{path.name}: the text this probe changes is not there once: {old!r}")
    path.write_text(text.replace(old, new))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "wfi-guest-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"wfi-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        edit(tree / "tests" / "hv" / "aarch64" / "guest_hvc.S", WAIT, OLD if a.old else FIXED)
        tests = tree / "kernel-services" / "virtualization" / "hvtest.c"
        edit(tests, CHECKED, CHECKED + AGAIN)
        edit(tests, "bool selftest_el2_guest_hvc(const char **reason)\n{", PEST + "bool selftest_el2_guest_hvc(const char **reason)\n{")
        edit(tests, "#include <kernel/hv.h>\n", "#include <kernel/hv.h>\n#include <kernel/ipi.h>\n#include <kernel/percpu.h>\n")
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", "ARCH=aarch64", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / "aarch64-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        counted = re.search(r"probe: 2000 exits, (\d+) WFIs that did not wait", said)
        hung = re.search(r"\[WATCHDOG\][^\n]*", said)
        # A self-test's line comes when it ends, and this one's never does.
        inside = "SELFTEST: el2-guest-wfi " in said and "SELFTEST: el2-guest-hvc " not in said
        if a.old:
            ok = inside and counted is None and hung is not None
        else:
            ok = counted is not None and int(counted.group(1)) > 0 and hung is None
        seen = counted.group(0) if counted else hung.group(0) if hung else f"no verdict (see {work / 'run.log'})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
