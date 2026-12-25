#!/usr/bin/env python3
"""Prove that a connected datagram socket did not say where it sends from
(NET-10; docs/audit/2026-12-23-ipv6-addresses-report.md).

    udp-name-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                      [--tree REV] [--fix REV]

One debug boot, with a self-test of the probe's own before net-tcpverdict. A
datagram socket is connected to a port of the loopback, and asked for its name:
  fixed  127.0.0.1 and a port, as on Linux.
  --old  0.0.0.0 and no port. A C library's getaddrinfo then took the
         machine's IPv6 address for a match of every name's, and put IPv6
         first on a network where it leads nowhere.

--old boots the commit before the fix. The boot's log stays under
out/udp-name-probe/<arch>-<mode>. Exit 0 when the mode shows what it should,
else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "network: a connected datagram socket says where it sends from"
FLOOR = "kernel-services/network/nettest_floor.c"
TABLE = "kernel/core/selftest.c"
ROW = '    { "net-tcpverdict",'
PROBE = """
bool selftest_udp_name_probe(const char **reason);
bool selftest_udp_name_probe(const char **reason)
{
    struct socket *s = NULL;
    struct netaddr peer = { .family = COSMO_AF_INET, .port = 9, .v4 = IPV4_ADDR(127, 0, 0, 1) }, me = { 0 };
    if (ksock_create(COSMO_AF_INET, COSMO_SOCK_DGRAM, 0, &s) != 0 || ksock_connect(s, &peer) != 0 ||
        ksock_getsockname(s, &me) != 0) {
        *reason = "the probe's own socket";
        return false;
    }
    kinfo("UDPNAME: address %08x, a port %d", ntohl(me.v4), me.port != 0);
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
    work = ROOT / "out" / "udp-name-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    rev = a.tree
    if a.old:
        sha = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not sha:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev = sha + "^"
    tree = Path(tempfile.mkdtemp(prefix=f"un-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = text.replace(ROW, '    { "udp-name-probe",   selftest_udp_name_probe },\n' + ROW)
        (tree / TABLE).write_text(text[:table] + "\nbool selftest_udp_name_probe(const char **reason);" + text[table:])
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"UDPNAME: address ([0-9a-f]{8}), a port (\d)", said)
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and m.groups() == (("00000000", "0") if a.old else ("7f000001", "1"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
