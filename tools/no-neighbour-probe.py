#!/usr/bin/env python3
"""Prove that a connection to an address that nobody has was not told so
(NET-37; docs/audit/2026-12-25-no-neighbour-report.md).

    no-neighbour-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                          [--tree REV] [--fix REV]

One debug boot, with a self-test of the probe's own before net-tcpverdict. A
stream socket is connected to 10.0.2.77, an address of the test's network that
nobody has, and given 6 seconds:
  fixed  the connection ends with EHOSTUNREACH (-113) once ARP gives up.
  --old  it is still being opened.

--old boots the commit before the fix. The boot's log stays under
out/no-neighbour-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "network: whoever calls a neighbour that is not there is told"
FLOOR = "kernel-services/network/nettest_floor.c"
TABLE = "kernel/core/selftest.c"
ROW = '    { "net-tcpverdict",'
PROBE = """
bool selftest_no_neighbour_probe(const char **reason);
bool selftest_no_neighbour_probe(const char **reason)
{
    struct socket *s = NULL;
    struct netaddr peer = { .family = COSMO_AF_INET, .port = 9, .v4 = IPV4_ADDR(10, 0, 2, 77) };
    int err = 0;
    if (ksock_create(COSMO_AF_INET, COSMO_SOCK_STREAM, 0, &s) != 0) {
        *reason = "the probe's own socket";
        return false;
    }
    ksock_set_nonblock(s, true);
    int rc = ksock_connect(s, &peer);
    for (int i = 0; rc == -EINPROGRESS && err == 0 && i < 60; i++) {
        thread_sleep_ns(100000000ull);
        err = s->tcp->error;
    }
    kinfo("NOBODY: error %d, connect said %d", err, rc);
    ksock_put(s);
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
    work = ROOT / "out" / "no-neighbour-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    rev = a.tree
    if a.old:
        sha = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not sha:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev = sha + "^"
    tree = Path(tempfile.mkdtemp(prefix=f"nn-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), rev], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        with (tree / FLOOR).open("a") as floor:
            floor.write(PROBE)
        text = (tree / TABLE).read_text()
        if text.count(ROW) != 1:
            sys.exit(f"{TABLE}: anchor not found exactly once")
        table = text.rindex("\nstatic", 0, text.index(ROW))
        text = text.replace(ROW, '    { "no-neighbour-probe", selftest_no_neighbour_probe },\n' + ROW)
        (tree / TABLE).write_text(text[:table] + "\nbool selftest_no_neighbour_probe(const char **reason);" + text[table:])
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"NOBODY: error (-?\d+)", said)
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and m.group(1) == ("0" if a.old else "-113")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
