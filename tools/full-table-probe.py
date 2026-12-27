#!/usr/bin/env python3
"""Prove that a self-test asked a second time for what it had just seen
(TEST-49; docs/audit/2026-12-27-full-table-report.md).

    full-table-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                        [--tree REV] [--fix REV]

One debug boot. `virtio-remove-inflight` keeps a disk's completions on the
ring and waits until more bios are out than the disk's table holds. The probe
has the disk's handler take one bio just before that, and completes it as soon
as the test has seen the full table, before another bio comes:
  fixed  the test goes on with what it saw, and passes.
  --old  it counts once more, finds one too few and fails.

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/full-table-probe/<arch>-<mode>. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "selftest: virtio-remove-inflight asks once whether the table is full"
TEST = "kernel/device/devtest.c"
DRIVER = "drivers/virtio/virtio_blk.c"
EDITS = (
    # The handler: once the test asks for it (1), it keeps the next bio it takes off the ring for the test (2).
    (DRIVER, "static unsigned vblk_done(struct virtqueue *vq, unsigned budget)\n",
     "extern volatile unsigned g_late;\nextern struct bio *g_late_bio;\nextern int g_late_status;\n"
     "static unsigned vblk_done(struct virtqueue *vq, unsigned budget)\n"),
    (DRIVER, "        bio_complete(bio, status);\n    }\n    vblk_note_pops(vb, vq, popped);\n",
     "        if (vb->bd.capacity == 8192 && g_late == 1) {\n"
     "            g_late_bio = bio;\n            g_late_status = status;\n"
     "            __atomic_store_n(&g_late, 2u, __ATOMIC_RELEASE);\n            continue;\n        }\n"
     "        bio_complete(bio, status);\n    }\n    vblk_note_pops(vb, vq, popped);\n"),
    # The submitter: from then until the check (3) it sends no more than one bio over the full table.
    (TEST, "static void rm_submitter_main(void *arg)\n",
     "volatile unsigned g_late;\nstruct bio *g_late_bio;\nint g_late_status;\nEXPORT_SYMBOL(g_late);\n"
     "EXPORT_SYMBOL(g_late_bio);\nEXPORT_SYMBOL(g_late_status);\n"
     "static unsigned rm_outstanding(const struct rm_submitter *s);\n\nstatic void rm_submitter_main(void *arg)\n"),
    (TEST, "        struct rm_bio *rb = &s->pool[next];\n        next = ",
     "        if (g_late == 2 && (g_late_bio == NULL || rm_outstanding(s) > 64)) {\n"
     "            sched_yield();\n            continue;\n        }\n"
     "        struct rm_bio *rb = &s->pool[next];\n        next = "),
    (TEST, "    if (held) {\n        /* Nothing", "    if (held) {\n        g_late = 1;\n"
     "        for (uint64_t u = clock_now_ns() + 1000000000ull; g_late != 2 && clock_now_ns() < u;)\n"
     "            sched_yield();\n        /* Nothing"),
)
# The test, once it has seen the full table: the bio is completed now.
WINDOW = """        if (g_late == 2) {
            struct bio *late = g_late_bio;
            g_late_bio = NULL;
            bio_complete(late, g_late_status);
            kinfo("LATEPROBE: %u out, the table holds %u, after a completion", rm_outstanding(&s), nr_slots);
        }
"""
CHECKS = ("        RM_CHECK(rm_order_ok(&s) && full);\n",
          "        RM_CHECK(rm_order_ok(&s));\n        RM_CHECK(rm_outstanding(&s) > nr_slots);\n")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "full-table-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ftp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        check = CHECKS[a.old]
        for name, what, by in (*EDITS, (TEST, check, WINDOW + check + "        g_late = 3;\n")):
            text = (tree / name).read_text()
            if text.count(what) != 1:
                sys.exit(f"{name}: not there exactly once: {what!r}")
            (tree / name).write_text(text.replace(what, by))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"LATEPROBE: 64 out, the table holds 64, .*", said)
        r = re.search(r"^SELFTEST: virtio-remove-inflight \.\.\. (ok|FAIL.*)", said, re.M)
        seen = f"{m.group(0).strip() if m else 'no late completion'}; {r.group(1)[:90] if r else 'no verdict'}"
        as_told = r is not None and ("rm_outstanding" in r.group(1) if a.old else r.group(1).startswith("ok"))
        ok = m is not None and as_told
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
