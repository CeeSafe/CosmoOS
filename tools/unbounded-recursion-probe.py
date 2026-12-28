#!/usr/bin/env python3
"""Prove BLK-16 and NET-41: the block layer's drain of waiting bios, and TCP's
cutting anew after its interface's MTU fell, took a piece of the stack for
each bio and each fall (docs/audit/2026-12-28-unbounded-recursion-report.md).

    unbounded-recursion-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                                 [--tree REV] [--fix REV REV]

Two parts, in a throwaway worktree:
  host   test_blk's blk_drain_depth_complete, blk_drain_depth_refuse and
         blk_drain_again, and test_tcp_link's tcp-link-mtu-falls.
  boot   one debug boot of the architecture, with a test of the probe's own
         put before blk-unregister-drain: 16 flushes wait, and the driver
         completes each inside its submit. It prints the stack between the
         first one's done and the last one's.
  fixed  the four host tests pass, and the boot says 0 bytes.
  --old  the four fail, and the boot says more than 0.

--old reverse-applies the two fix commits' changes to the kernel's sources;
the tests stay. The logs stay under out/unbounded-recursion-probe/<arch>-<mode>.
Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECTS = ("tcp: sendBatch and tcp_send are loops",
            "block: the pending queue's drain goes round and never nests in itself")
SOURCES = ("kernel/block/blk.cee", "kernel/include/kernel/blk.h", "kernel-services/network/tcp.cee")
HOST = {"test_blk": ("blk_drain_depth_complete", "blk_drain_depth_refuse", "blk_drain_again"),
        "test_tcp_link": ("tcp-link-mtu-falls",)}
TEST = "kernel/device/devtest.c"
PLACE = "bool selftest_blk_unregister_drain(const char **reason)\n"
CALL = "    bool r = selftest_blk_unregister_drain_pinned(reason);\n"
PROBE = """
#define UR_BIOS 17
static struct bio *ur_first;
static uintptr_t ur_frame[UR_BIOS];
static unsigned ur_done_count;

static int ur_submit(struct blkdev *bd, struct bio *bio)
{
    (void)bd;
    if (ur_first == NULL) {
        ur_first = bio;
        return 0;
    }
    bio_complete(bio, 0);
    return 0;
}

static void ur_release(struct blkdev *bd) { (void)bd; }

static void ur_done(struct bio *bio)
{
    *(uintptr_t *)bio->arg = (uintptr_t)__builtin_frame_address(0);
    ur_done_count++;
}

static bool recursion_probe(const char **reason)
{
    static struct blkdev bd;
    static const struct blkdev_ops ops = { .submit = ur_submit, .release = ur_release };
    static struct bio bios[UR_BIOS];
    bd.ops = &ops;
    bd.sector_size = 512;
    bd.capacity = 8;
    bd.max_sectors = 8;
    bd.timeout_ns = UINT64_MAX;
    CHECK(blk_register(&bd, "ur") == 0);
    for (unsigned i = 0; i < UR_BIOS; i++) {
        bios[i] = (struct bio){ .dev = &bd, .dir = BIO_FLUSH, .done = ur_done, .arg = &ur_frame[i] };
        CHECK(blk_submit(&bios[i]) == 0);
        __atomic_store_n(&bd.recovering, 1u, __ATOMIC_SEQ_CST);   /* the rest wait */
    }
    __atomic_store_n(&bd.recovering, 0u, __ATOMIC_SEQ_CST);
    bio_complete(ur_first, 0);
    kinfo("RECURSIONPROBE: %u done, %u bytes of stack from the first that waited to the last", ur_done_count,
          (unsigned)(ur_frame[1] - ur_frame[UR_BIOS - 1]));
    blk_unregister(&bd);
    blkdev_put(&bd);
    return true;
}

"""


def git(*args: str) -> str:
    return subprocess.check_output(["git", "-C", str(ROOT), *args], text=True)


def host(tree: Path, make: str, work: Path, old: bool) -> bool:
    """Whether each of the four host tests passes (fixed) or fails (--old)."""
    out = tree / "out" / "x86_64-debug" / "host"
    good = True
    with (work / "host.log").open("w") as log:
        subprocess.run([make, "-C", str(tree), "-j4", *(str(out / t) for t in HOST)], stdin=subprocess.DEVNULL,
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=1800)
    for binary, tests in HOST.items():
        run = subprocess.run([str(out / binary)], capture_output=True, text=True, timeout=600,
                             env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        said = run.stdout + run.stderr
        (work / f"{binary}.log").write_text(said)
        for name in tests:
            m = re.search(rf"^{re.escape(name)}\s.*?(ok|FAIL)$", said, re.S | re.M)
            verdict = m.group(1) if m else "not run"
            good &= verdict == ("FAIL" if old else "ok")
            print(f"  host {name}: {verdict}")
    return good


def boot(tree: Path, make: str, work: Path, a: argparse.Namespace) -> bool:
    """Whether the boot's own test took no stack for a waiting bio (fixed), or some (--old)."""
    text = (tree / TEST).read_text()
    if text.count(PLACE) != 1 or text.count(CALL) != 1:
        sys.exit(f"{TEST}: anchor not found exactly once")
    (tree / TEST).write_text(text.replace(PLACE, PROBE + PLACE).replace(CALL, "    recursion_probe(reason);\n" + CALL))
    with (work / "run.log").open("w") as log:
        subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                        f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                       stderr=subprocess.STDOUT, timeout=3600)
    path = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
    said = path.read_text(errors="replace") if path.exists() else ""
    if said:
        shutil.copy(path, work)
    m = re.search(r"RECURSIONPROBE: (\d+) done, (\d+) bytes", said)
    print(f"  boot {a.arch}: {m.group(0) if m else 'no verdict (see ' + str(work / 'run.log') + ')'}")
    return m is not None and m.group(1) == "17" and (int(m.group(2)) > 0) == a.old


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix", nargs=2, metavar="REV", help="the two fix commits, the later first")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "unbounded-recursion-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ur-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            for i, subject in enumerate(SUBJECTS):
                sha = a.fix[i] if a.fix else git("log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}",
                                                 a.tree).strip()
                if not sha:
                    sys.exit(f"no commit '{subject}' reachable from {a.tree}; name both with --fix")
                subprocess.run(["git", "-C", str(tree), "apply", "-R"], text=True, check=True,
                               input=git("show", "--format=", sha, "--", *SOURCES))
        make = "gmake" if sys.platform == "darwin" else "make"
        ok = host(tree, make, work, a.old)
        ok = boot(tree, make, work, a) and ok
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
