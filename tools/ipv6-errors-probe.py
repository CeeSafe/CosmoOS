#!/usr/bin/env python3
"""Prove that IPv6 took no fragments and sent no errors (NET-10;
docs/audit/2026-12-23-ipv6-errors-report.md).

    ipv6-errors-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV] [--fix REV]

One debug boot, with a self-test of the probe's own before net-tcpverdict. A
UDP socket is bound to a port on every address, on a link of the test's own
whose transmit counts what the host sends. A datagram for it is handed to
ipv6_input in two fragments, and then one for a port nobody has:
  fixed  the first arrives, the second is answered with one packet.
  --old  neither.

--old boots the commit before the fix. The boot's log stays under
out/ipv6-errors-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SUBJECT = "network: IPv6's errors, path MTU, extension headers and fragments"
FLOOR = "kernel-services/network/nettest_floor.c"
TABLE = "kernel/core/selftest.c"
ROW = '    { "net-tcpverdict",'
PROBE = """
static int ep_sent;
static int ep_transmit(struct netif *nif, struct mbuf *m) { (void)nif; ep_sent++; m_freem(m); return 0; }
static void ep_release(struct netif *nif) { (void)nif; }

/* Bytes [start, end) of a UDP datagram of 24 to `port`, behind a fragment header unless it is all of it. */
static void ep_give(struct netif *nif, uint16_t port, unsigned start, unsigned end)
{
    struct mbuf *m = m_getcl();
    if (m == NULL)
        return;
    uint8_t all[40 + 24] = { 0x60, 0, 0, 0, 0, 24, IPPROTO_UDP, 64, 0xfe, 0x80 };
    all[23] = 0x99;
    memcpy(all + 24, &nif->ip6_ll, 16);
    const uint8_t udp[8] = { 0x1f, 0x90, (uint8_t)(port >> 8), (uint8_t)port, 0, 24, 0, 0 };
    memcpy(all + 40, udp, 8);
    uint32_t sum = 24 + IPPROTO_UDP;
    for (unsigned i = 8; i < sizeof(all); i += 2)
        sum += ((uint32_t)all[i] << 8) | all[i + 1];
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    all[46] = (uint8_t)(~sum >> 8);
    all[47] = (uint8_t)~sum;
    uint8_t *p = m->data;
    memcpy(p, all, 40);
    unsigned at = 40;
    if (end - start != 24) {
        const uint8_t f[8] = { IPPROTO_UDP, 0, 0, (uint8_t)(start | (end != 24)), 0, 0, 0, 5 };
        p[6] = 44;
        memcpy(p + 40, f, 8);
        at = 48;
    }
    memcpy(p + at, all + 40 + start, end - start);
    p[5] = (uint8_t)(at - 40 + end - start);
    m->len = at + end - start;
    m->pkt.len = m->len;
    ipv6_input(nif, m);
}

bool selftest_ipv6_errors_probe(const char **reason);
bool selftest_ipv6_errors_probe(const char **reason)
{
    static const struct netif_ops ops = { .transmit = ep_transmit, .release = ep_release };
    static struct netif link;
    static const uint8_t mac[6] = { 0x02, 0x4e, 0x36, 0, 0, 0x38 };
    memcpy(link.name, "ep0", 4);
    memcpy(link.mac, mac, 6);
    link.mtu = 1500;
    link.flags = NETIF_UP | NETIF_NODEFAULT;
    link.ops = &ops;
    struct socket *s;
    struct netaddr any = { .family = 10, .port = 7602 };
    if (netif_register(&link) != 0 || ksock_create(10, 2, 0, &s) != 0 || ksock_bind(s, &any) != 0) {
        *reason = "the probe's own setup";
        return false;
    }
    ksock_set_nonblock(s, true);
    uint8_t got[32];
    ep_give(&link, 7602, 0, 24);
    bool plain = ksock_recvfrom(s, got, sizeof(got), NULL) == 16;
    ep_give(&link, 7602, 0, 16);
    ep_give(&link, 7602, 16, 24);
    bool pieces = ksock_recvfrom(s, got, sizeof(got), NULL) == 16;
    ep_sent = 0;
    ep_give(&link, 7603, 0, 24);      /* its answer waits for the neighbour: a solicitation leaves */
    kinfo("EP6PROBE: whole %d, in fragments %d, packets sent for a closed port %d", plain, pieces, ep_sent);
    ksock_put(s);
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
    work = ROOT / "out" / "ipv6-errors-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    rev = a.tree
    if a.old:
        sha = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not sha:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev = sha + "^"
    tree = Path(tempfile.mkdtemp(prefix=f"ep6-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = text.replace(ROW, '    { "ipv6-err-probe",  selftest_ipv6_errors_probe },\n' + ROW)
        (tree / TABLE).write_text(text[:table] + "\nbool selftest_ipv6_errors_probe(const char **reason);" + text[table:])
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"EP6PROBE: whole (\d), in fragments (\d), packets sent for a closed port (\d+)", said)
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and m.groups() == (("1", "0", "0") if a.old else ("1", "1", "1"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
