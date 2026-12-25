#!/usr/bin/env python3
"""Prove that IPv6 took no address from a router (NET-10;
docs/audit/2026-12-23-ipv6-addresses-report.md).

    ipv6-addresses-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV] [--fix REV]

One debug boot, with a self-test of the probe's own before net-tcpverdict. A
router's advertisement of a network is handed to ipv6_input on a link of the
test's own that configures itself:
  fixed  the host has an address in it, not at once but once the link has been
         asked, and a way to its neighbours there.
  --old  it has neither, ten seconds later.

--old boots the commit before the fix. The boot's log stays under
out/ipv6-addresses-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SUBJECT = "network: IPv6 addresses, routes and router discovery"
FLOOR = "kernel-services/network/nettest_floor.c"
TABLE = "kernel/core/selftest.c"
ROW = '    { "net-tcpverdict",'
PROBE = """
static int ap_transmit(struct netif *nif, struct mbuf *m) { (void)nif; m_freem(m); return 0; }
static void ap_release(struct netif *nif) { (void)nif; }

bool selftest_ipv6_addresses_probe(const char **reason);
bool selftest_ipv6_addresses_probe(const char **reason)
{
    static const struct netif_ops ops = { .transmit = ap_transmit, .release = ap_release };
    static struct netif link;
    static const uint8_t mac[6] = { 0x02, 0x4e, 0x36, 0, 0, 0x39 };
    memcpy(link.name, "ap0", 4);
    memcpy(link.mac, mac, 6);
    link.mtu = 1500;
    link.flags = NETIF_UP | NETIF_NODEFAULT;
    link.ops = &ops;
    struct mbuf *m;
    if (netif_register(&link) != 0 || (m = m_getcl()) == NULL) {
        *reason = "the probe's own setup";
        return false;
    }
    netif_set_up(&link, false);
    link.flags |= NETIF_AUTOCONF;     /* only now: registering one of those asks a DHCP server too */
    netif_set_up(&link, true);

    /* A router's advertisement of 2001:db8:4e39::/64, on the link and for addresses, valid for an hour. */
    uint8_t ra[40 + 48] = { 0x60, 0, 0, 0, 0, 48, IPPROTO_ICMPV6, 255, 0xfe, 0x80 };
    static const uint8_t prefix[24] = { 3, 4, 64, 0xc0, 0, 0, 0x0e, 0x10, 0, 0, 0x0e, 0x10, 0, 0, 0, 0, 0x20, 1, 0x0d, 0xb8, 0x4e, 0x39 };
    ra[23] = 0x99;
    ra[24] = 0xff, ra[25] = 2, ra[39] = 1;
    ra[40] = 134;
    memcpy(ra + 56, prefix, sizeof(prefix));
    uint32_t sum = 48 + IPPROTO_ICMPV6;
    for (unsigned i = 8; i < sizeof(ra); i += 2)
        sum += ((uint32_t)ra[i] << 8) | ra[i + 1];
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    ra[42] = (uint8_t)(~sum >> 8);
    ra[43] = (uint8_t)~sum;
    memcpy(m->data, ra, sizeof(ra));
    m->len = sizeof(ra);
    m->pkt.len = sizeof(ra);
    ipv6_input(&link, m);

    struct in6_addr mine = link.ip6_ll, near;
    memcpy(&mine, ra + 72, 8);
    near = mine;
    near.s6_addr[15] ^= 1;
    bool before = netif_owns_ipv6(&mine);
    for (unsigned i = 0; i < 100 && !netif_owns_ipv6(&mine); i++)
        thread_sleep_ns(100000000);
    struct netif *way = ipv6_route(&near);
    kinfo("AP6PROBE: used at once %d, used %d, a way to its network %d", before, netif_owns_ipv6(&mine), way == &link);
    if (way != NULL)
        netif_put(way);
    netif_unregister(&link);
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
    work = ROOT / "out" / "ipv6-addresses-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    rev = a.tree
    if a.old:
        sha = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not sha:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev = sha + "^"
    tree = Path(tempfile.mkdtemp(prefix=f"ap6-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = text.replace(ROW, '    { "ipv6-addr-probe",  selftest_ipv6_addresses_probe },\n' + ROW)
        (tree / TABLE).write_text(text[:table] + "\nbool selftest_ipv6_addresses_probe(const char **reason);" + text[table:])
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"AP6PROBE: used at once (\d), used (\d), a way to its network (\d)", said)
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and m.groups() == (("0", "0", "0") if a.old else ("0", "1", "1"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
