#!/usr/bin/env python3
"""Prove TEST-55: `lockup-sample` looked at the CPU of its spinner just as a
thread of the kernel's had it, and failed (AArch64 CI, 2026-12-29: the block
layer's timeout thread; docs/audit/2026-12-29-steady-tests-report.md).

    lockup-passer-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV]

One debug boot, up to the end of the lockup tests, of a kernel into which this
probe puts such a thread: it is above the spinner on the spinner's CPU, and
has it until the first sample is over.
  fixed  the test sees that the sample isn't the spinner's, samples again, and
         passes.
  --old  the fix is taken back, and the test fails at the line that failed
         in CI.

The boot runs in a throwaway worktree; its log stays under
out/lockup-passer-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "lockup-sample: another thread that has the spinner's CPU for a moment is looked past"   # what --old takes back
FILE = "kernel/core/lockuptest.c"

# What the probe puts in, in both modes: (the text before it, it).
EDITS = (
    ("/* The CPU whose watch target is `k`: the inverse of the rule, by search. */\n", None, """\
static volatile bool passing;
static void passer_main(void *arg)
{
    (void)arg;
    for (passing = true; passing;)
        arch_cpu_relax();
}

"""),
    ("        lockup_print_samples(*m);\n", "        passing = false;\n", None),
    ("""    CHECK(t != NULL);

    uint64_t t0;
    cpumask_t m = 0;
""", """    struct thread *p = thread_create_on(passer_main, NULL, "lockup-passer", SCHED_PRIO_DEFAULT - 1, CPUMASK_OF((unsigned)k));
    CHECK(p != NULL);
    while (!passing)
        arch_cpu_relax();
    kprintf("PASSER: it has cpu %d\\n", k);
""", None),
    ("""    if (ok)
        lockup_print_samples(m);
""", """    passing = false;
    thread_join(p);
""", None),
)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "lockup-passer-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lpp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        if a.old:
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", FILE])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        text = (tree / FILE).read_text()
        for anchor, after, before in EDITS:
            if anchor not in text:
                sys.exit(f"{FILE}: not found: {anchor!r}")
            at = text.index(anchor)   # the first: lockup-sample is the first test of the file
            text = text[:at] + (before or "") + anchor + (after or "") + text[at + len(anchor):]
        (tree / FILE).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        common = [make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                  f"PORTS_CACHE={ROOT / '.cache' / 'ports'}"]
        with (work / "build.log").open("w") as log:
            subprocess.run([*common, "image"], stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True)
        env = dict(os.environ, QEMU_ARCH=a.arch, QEMU_SMP=str(a.smp))
        boot = work / "boot.log"
        with boot.open("wb") as log:
            p = subprocess.Popen([str(tree / "scripts" / "qemu-run.sh"), str(tree / "out" / f"{a.arch}-debug" / "cosmoos.img")],
                                 stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, env=env, start_new_session=True)
            end = time.monotonic() + 600
            said = ""
            while time.monotonic() < end and p.poll() is None:
                said = boot.read_text(errors="replace")
                if re.search(r"^SELFTEST: lockup-quiet ", said, re.M):
                    break
                time.sleep(1)
            if p.poll() is None:
                os.killpg(p.pid, signal.SIGTERM)
                p.wait()
        verdict = re.search(r"^SELFTEST: lockup-sample +\.\.\. (.*)$", said, re.M)
        word = verdict.group(1).strip() if verdict else f"no verdict (see {boot})"
        placed = re.search(r"^PASSER: it has cpu \d+", said, re.M) is not None
        rest = [ln for ln in re.findall(r"^SELFTEST: lockup-.*$", said, re.M) if "FAIL" in ln and "lockup-sample  " not in ln]
        ok = placed and not rest and (word.startswith("FAIL: check failed: in_fn(pc") if a.old else word.startswith("ok"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {word}{' ' + rest[0] if rest else ''} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
