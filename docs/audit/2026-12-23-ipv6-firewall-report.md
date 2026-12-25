# The firewall judges IPv6, 2026-12-23

The first of three units that take IPv6 past the link (backlog NET-10). It
comes first so that no address is reachable before a rule can cover it.

## Before

The firewall (`fw.cee`) has four chains, and `ipv4.cee` was the only one to
ask them. On IPv6:

- `vmctl filter policy host world drop` closed the host's ports to IPv4 and
  left them open to anyone on the link by its link-local address;
- a guest, whose way to the host is refused by default, reached every IPv6
  listener of the host's from its tap;
- a rule against what the host sends held for IPv4 only.

`tools/ipv6-firewall-probe.py` shows the first two:

| | a datagram past the host's default of `DROP` | a guest's, to the host |
|---|---|---|
| `--old`, x86-64 and AArch64 | delivered | delivered |
| fixed, x86-64 and AArch64 | refused | refused |

## What changed

The design is in `docs/kernel-services/network/design.md` ("IPv6" under the
firewall). In short:

- `fw.cee` keeps addresses as 128 bits, IPv4's as `::ffff:a.b.c.d`, so there is
  one matcher, one rule list and one flow table for both families.
- `ipv6.cee` asks the INPUT chain for a guest's tap, the host chain for a real
  link and the OUTPUT chain for what the host sends, with the same outcomes as
  IPv4's: refused, delivered quiet, or `-EPERM` to the sender.
- A rule with no address judges both families. **This widens existing rules**:
  a host with `drop tcp any any 22` refuses IPv6's port 22 too now, which is
  what the rule says.
- Router and neighbour discovery, and ICMPv6 errors inward, pass no rule.
- A source that is a group, or an address that is a mapped IPv4 one, is refused
  from the wire (RFC 4291, 2.7; RFC 4942, 2.2). The recorded digest of
  `test_ipv6` changed with that and nothing else: it is the old one with the
  two checks taken out.
- An echo from a link-local neighbour is answered on the interface it came by.
  It went out by the default one, whoever's link that was; `net-firewall6`'s
  own link found it.
- netctl is version 9: `FILTER6_ADD`, `FILTER6_DEL` and an IPv6 section at the
  end of the snapshot. The sections before it are byte for byte what they were,
  but for the version (shown with `test_tap`'s old digest).
- `vmctl filter add host world tcp 2001:db8::/32 any 22 accept` and the rest of
  its commands take IPv6 addresses and `icmp6`. The network commands moved from
  C to `userland/system/vmnet.cee`. 3 million random command lines and 80,000
  random snapshots gave the same commands and the same text as the C, with one
  difference meant: a command line that is wrong exits 2, as every other one of
  vmctl's does, where some exited 1.

## Not in this unit

- The IPv6 of a guest beyond the host: none is forwarded.
- A rule of a guest's with an IPv6 address.
- Extension headers: a datagram with one is dropped as an unknown protocol, as
  before, so nothing passes a rule by hiding behind one. The next unit reads
  them.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 239.0 s, ARM64 295.5 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- `tools/ipv6-firewall-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
