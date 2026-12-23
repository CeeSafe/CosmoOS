#!/usr/bin/env python3
"""Prove BLK-13: a completion that resubmitted the block layer's waiting bio
raced the device's removal into a driver whose queue was gone
(docs/audit/2026-12-23-blk-drain-removal-report.md).

    blk-drain-removal-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                               [--tree REV] [--fix REV]

One debug boot, with a test of the probe's own put before
blk-unregister-drain. A device takes two bios, and a third waits. A thread on
another CPU completes the first, and the driver's submit, called with the
third by that completion, stays until blk_unregister has returned (at most
50 ms) and then refuses it, as a driver does whose slot another CPU has just
taken. The driver is then gone, and its remove completes the second:
  fixed  the unregister waits for the submit to end, and the third bio
         completes with -ENODEV.
  --old  the unregister returns while the submit is inside the driver, and
         the last completion gives the third bio to the driver that has gone
         (virtio-blk: a null virtqueue, and the kernel's page fault).

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/blk-drain-removal-probe/<arch>-<mode>. Exit 0 when the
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
SUBJECT = "block: a completion's drain is inside the driver like any submitter"
TEST = "kernel/device/devtest.c"
PLACE = "bool selftest_blk_unregister_drain(const char **reason)\n"
CALL = "    bool r = selftest_blk_unregister_drain_pinned(reason);\n"
PROBE = """
struct dp {
    struct blkdev bd;
    struct bio *held[2];
    volatile unsigned nheld, armed, parked, left, returned, done, gone, after;
    int status[3];
};

static int dp_submit(struct blkdev *bd, struct bio *bio)
{
    struct dp *d = bd->priv;
    if (d->gone) {
        d->after++;
        return -EIO;
    }
    if (__atomic_exchange_n(&d->armed, 0u, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&d->parked, 1u, __ATOMIC_RELEASE);
        uint64_t until = clock_now_ns() + 50000000ull;
        while (!__atomic_load_n(&d->returned, __ATOMIC_ACQUIRE) && clock_now_ns() < until)
            sched_yield();
        __atomic_store_n(&d->left, 1u, __ATOMIC_RELEASE);
        return -EAGAIN;
    }
    if (d->nheld == 2)
        return -EAGAIN;
    d->held[d->nheld++] = bio;
    return 0;
}

static void dp_release(struct blkdev *bd) { (void)bd; }
static void dp_done(struct bio *bio) { *(int *)bio->arg = bio->status; }

static void dp_complete(struct dp *d, int status)
{
    struct bio *b = d->held[0];
    d->held[0] = d->held[1];
    d->nheld--;
    bio_complete(b, status);
}

static void dp_completer(void *arg)
{
    struct dp *d = arg;
    dp_complete(d, 0);
    __atomic_store_n(&d->done, 1u, __ATOMIC_RELEASE);
}

static bool drain_probe(const char **reason)
{
    static struct dp d;
    static const struct blkdev_ops ops = { .submit = dp_submit, .release = dp_release };
    static struct bio bios[3];
    unsigned cpu = other_cpu_for_blk();
    void *buf = kmalloc(512, 0);
    CHECK(cpu != arch_cpu_id() && buf != NULL);
    d.bd.ops = &ops;
    d.bd.sector_size = 512;
    d.bd.capacity = 8;
    d.bd.max_sectors = 8;
    d.bd.priv = &d;
    CHECK(blk_register(&d.bd, "dp") == 0);
    for (unsigned i = 0; i < 3; i++) {
        d.status[i] = 1;
        bios[i] = (struct bio){ .dev = &d.bd, .nsectors = 1, .dir = BIO_READ, .buf = buf, .done = dp_done,
                                .arg = &d.status[i] };
        CHECK(blk_submit(&bios[i]) == 0);
    }
    __atomic_store_n(&d.armed, 1u, __ATOMIC_RELEASE);
    struct thread *t = thread_create_on(dp_completer, &d, "drainprobe", SCHED_PRIO_DEFAULT, CPUMASK_OF(cpu));
    CHECK(t != NULL);
    CHECK(wait_flag_blk(&d.parked, 1000));
    blk_unregister(&d.bd);
    unsigned inside = !__atomic_load_n(&d.left, __ATOMIC_ACQUIRE);
    __atomic_store_n(&d.returned, 1u, __ATOMIC_RELEASE);
    CHECK(wait_flag_blk(&d.done, 1000));
    thread_join(t);
    d.gone = 1;
    while (d.nheld > 0)
        dp_complete(&d, -EIO);
    kinfo("DRAINPROBE: inside at the return %u, given to a driver that was gone %u, statuses %d %d %d", inside, d.after,
          d.status[0], d.status[1], d.status[2]);
    blkdev_put(&d.bd);
    kfree(buf);
    return true;
}

"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "blk-drain-removal-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"bdr-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = (tree / TEST).read_text()
        if text.count(PLACE) != 1 or text.count(CALL) != 1:
            sys.exit(f"{TEST}: anchor not found exactly once")
        (tree / TEST).write_text(text.replace(PLACE, PROBE + PLACE).replace(CALL, "    drain_probe(reason);\n" + CALL))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"DRAINPROBE: inside at the return (\d), given to a driver that was gone (\d+), statuses .*", said)
        seen = m.group(0).strip() if m else f"no verdict (see {work / 'run.log'})"
        want = ("1", "1", "0 -5 -5") if a.old else ("0", "0", "0 -5 -19")
        ok = m is not None and (*m.groups(), seen.partition("statuses ")[2]) == want
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
