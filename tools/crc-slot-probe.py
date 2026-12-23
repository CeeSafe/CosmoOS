#!/usr/bin/env python3
"""Prove TEST-29: a checksum slows down where its data and its table share a
slot of QEMU's software TLB (docs/audit/2026-12-23-main-checks-report.md).

    crc-slot-probe.py [--old] [--arch aarch64|x86_64] [--smp 1] [--tree REV]
                      [--fix REV]

One debug boot times crc32c over each page of up to eight 4 MiB blocks held
at once, so that some page has the table's slot whatever size QEMU gave the
TLB, which it changes as it goes (1,024 slots a block, and blocks that lie
together take different ones); each page's time is its best of five, and the
block whose slowest page stands out most is told:
  fixed  the slowest page takes less than --bound (4) times the median: two
         evictions a word still cost something (2.3 and 2.6 were seen).
  --old  it takes more (8.5 to 10): each byte's read and the table's evict
         each other.

--old reverse-applies the fix commit in a throwaway worktree. The boot's
log stays under out/crc-slot-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "crc32c: the data read eight bytes at a time"
TEST = "kernel-services/vfs/vfstest_base.cee"
ANCHOR = """    if (!(crc32c_update(a, c("6789\\0") as *void, 4) == 0xE3069283)) {"""
MEASURE = """    let times = kmalloc(1024 * 4, 0) as *mut u32; // each page's best
    var blocks = [0 as *mut u8; 8];
    var held: usize = 0;
    while (held < 8) {
        let pages = kmalloc(1024 * 4096, 0) as *mut u8;
        if (pages.isNull()) {
            break;
        }
        blocks[held] = pages;
        held += 1;
    }
    if (held == 0 || times.isNull()) {
        return failed(reason, "SLOTPROBE: no memory\\0");
    }
    let best = SliceMut.fromRaw(times, 1024);
    var sum: u32 = 0;
    var median: u64 = 1;
    var slowest: u64 = 0;
    for (b in 0..held) {
        let pages = blocks[b];
        let _ = memset(pages as *mut void, 0x5a, 1024 * 4096);
        best.fill(0xFFFFFFFFu32);
        for (round in 0..5) {
            for (n in 0usize..1024) {
                let began = clock_now_ns();
                sum = sum ^ crc32c(pages.add(n * 4096) as *void, 4096);
                let took = truncate<u32>(clock_now_ns() - began);
                best[n] = if (took < best[n]) took else best[n];
            }
            sched_watchdog_kick();
        }
        for (i in 1usize..1024) { // by insertion: the median, and the slowest last
            var k = i;
            while (k > 0 && best[k - 1] > best[k]) {
                let t = best[k];
                best[k] = best[k - 1];
                best[k - 1] = t;
                k -= 1;
            }
        }
        if ((best[1023] as u64) * median > slowest * (best[512] as u64)) {
            median = best[512] as u64;
            slowest = best[1023] as u64;
        }
        kfree(pages as *mut void);
    }
    var buffer: [u8; 160] = [0; 160];
    var line = TextWriter.create(mut buffer[..]);
    line.text("SLOTPROBE: median ");
    line.decimal(median);
    line.text(" ns, slowest ");
    line.decimal(slowest);
    line.text(" ns a page (");
    line.decimal(held as u64);
    line.text(" blocks, ");
    line.decimal(sum as u64);
    line.text(")");
    KernelLog.send(LogLevel.Info, line);
    kfree(times as *mut void);
"""
DECLS = {
    "clock_now_ns": "fn clock_now_ns() -> u64;",
    "sched_watchdog_kick": "fn sched_watchdog_kick();",
    "memset": "fn memset(p: *mut void, c: i32, n: usize) -> *mut void;",
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("aarch64", "x86_64"), default="aarch64")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--bound", type=float, default=4.0)
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "crc-slot-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"csp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        if text.count(ANCHOR) != 1:
            sys.exit(f"{TEST}: anchor not found exactly once")
        text = text.replace(ANCHOR, MEASURE + ANCHOR)
        have = set(re.findall(r"^    fn (\w+)\(", text, re.M))
        for name, decl in DECLS.items():
            if name not in have:
                text = text.replace('extern "C" {\n', f'extern "C" {{\n    {decl}\n', 1)
        for header in ("kernel/sched.h", "kernel/timer.h"):
            if f'"{header}"' not in text:
                text = text.replace("@header(\n", f'@header(\n    "{header}",\n', 1)
        (tree / TEST).write_text(text)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        m = re.search(r"SLOTPROBE: median (\d+) ns, slowest (\d+) ns", boot.read_text(errors="replace") if boot.exists() else "")
        if m is None:
            print(f"PROBE: FAIL arch={a.arch} mode={mode}: no verdict (see {work / 'run.log'})")
            return 1
        times = int(m.group(2)) / int(m.group(1))
        ok = (times < a.bound) == (not a.old)
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: a page's checksum takes "
              f"{m.group(1)} ns, the slowest's {m.group(2)}, {times:.1f} times ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
