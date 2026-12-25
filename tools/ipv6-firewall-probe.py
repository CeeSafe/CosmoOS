#!/usr/bin/env python3
"""Prove NET-5: the firewall did not look at IPv6
(docs/audit/2026-12-23-ipv6-firewall-report.md).

    ipv6-firewall-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                           [--tree REV] [--fix REV]

One debug boot, with a self-test of the probe's own before net-tcpverdict. A
UDP socket is bound to a port on every address, and a datagram for the link's
IPv6 address is handed to ipv6_input three times: on a link of the test's own
with no rule, on it again with the host's default for what the world sends set
to DROP, and on a guest's tap, whose way to the host is refused by default:
  fixed  the first arrives, the other two do not.
  --old  all three arrive.

--old boots the commit before the fix. The boot's log stays under
out/ipv6-firewall-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
SUBJECT = "network: the firewall judges IPv6"
FLOOR = "kernel-services/network/nettest_floor.c"
TABLE = "kernel/core/selftest.c"
ROW = '    { "net-tcpverdict",'
PROBE = """
static int fp_transmit(struct netif *nif, struct mbuf *m) { (void)nif; m_freem(m); return 0; }
static void fp_release(struct netif *nif) { (void)nif; }

static int fp_arrives(struct netif *nif, struct socket *s)
{
    struct mbuf *m = m_getcl();
    if (m == NULL)
        return -1;
    uint8_t *p = m->data;
    memset(p, 0, 52);
    p[0] = 0x60;
    p[5] = 12;
    p[6] = IPPROTO_UDP;
    p[7] = 64;
    p[8] = 0xfe;
    p[9] = 0x80;
    p[23] = 0x99;
    memcpy(p + 24, &nif->ip6_ll, 16);
    static const uint8_t udp[8] = { 0x1f, 0x90, 7601 >> 8, 7601 & 0xff, 0, 12, 0, 0 };
    memcpy(p + 40, udp, 8);
    uint32_t sum = 12 + IPPROTO_UDP;
    for (unsigned i = 8; i < 52; i += 2)
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    p[46] = (uint8_t)(~sum >> 8);
    p[47] = (uint8_t)~sum;
    m->len = 52;
    m->pkt.len = 52;
    ipv6_input(nif, m);
    uint8_t got[8];
    return ksock_recvfrom(s, got, sizeof(got), NULL) == 4;
}

bool selftest_ipv6_fw_probe(const char **reason);
bool selftest_ipv6_fw_probe(const char **reason)
{
    static const struct netif_ops ops = { .transmit = fp_transmit, .release = fp_release };
    static struct netif link;
    static const uint8_t mac[6] = { 0x02, 0x4e, 0x36, 0, 0, 0x37 };
    memcpy(link.name, "fp0", 4);
    memcpy(link.mac, mac, 6);
    link.mtu = 1500;
    link.flags = NETIF_UP | NETIF_NODEFAULT;
    link.ops = &ops;
    struct socket *s;
    struct netaddr any = { .family = 10, .port = 7601 };
    struct tap *t = tap_create("fpt", IPV4_ADDR(10, 99, 0, 1), IPV4_ADDR(255, 255, 255, 0), mac);
    if (netif_register(&link) != 0 || t == NULL || ksock_create(10, 2, 0, &s) != 0 || ksock_bind(s, &any) != 0) {
        *reason = "the probe's own setup";
        return false;
    }
    ksock_set_nonblock(s, true);
    netif_set_masquerade(tap_netif(t), true);
    int open = fp_arrives(&link, s);
    fw_policy_set(FW_HOST_GUEST_IP, FW_DIR_FROM_UPLINK, FW_DROP);
    int dropped = fp_arrives(&link, s);
    fw_policy_set(FW_HOST_GUEST_IP, FW_DIR_FROM_UPLINK, FW_ACCEPT);
    int guest = fp_arrives(tap_netif(t), s);
    kinfo("FW6PROBE: with no rule %d, past a default of drop %d, from a guest %d", open, dropped, guest);
    ksock_put(s);
    tap_destroy(t);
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
    work = ROOT / "out" / "ipv6-firewall-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    rev = a.tree
    if a.old:
        sha = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not sha:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev = sha + "^"
    tree = Path(tempfile.mkdtemp(prefix=f"fw6-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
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
        text = text.replace(ROW, '    { "ipv6-fw-probe",   selftest_ipv6_fw_probe },\n' + ROW)
        (tree / TABLE).write_text(text[:table] + "\nbool selftest_ipv6_fw_probe(const char **reason);" + text[table:])
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        m = re.search(r"FW6PROBE: with no rule (-?\d), past a default of drop (-?\d), from a guest (-?\d)", said)
        seen = m.group(0) if m else f"no verdict (see {work / 'run.log'})"
        ok = m is not None and m.groups() == (("1", "1", "1") if a.old else ("1", "0", "0"))
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
