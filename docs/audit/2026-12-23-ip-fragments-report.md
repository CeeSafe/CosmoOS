# IPv4 fragments: the report (2026-12-23)

Branch `ip-fragments`. Backlog NET-9's first half: a UDP or ICMP datagram
longer than the link used to be refused on the way out (`-EMSGSIZE`) and
dropped on the way in. Large DNS answers, `ping -s 4000`, and any UDP
program that trusts the network to carry 64 KiB found out.

## What changed

- **In:** `kernel-services/network/ipfrag.cee`, reassembly. Every
  fragment for this host, or on an interface that forwards, goes there
  before the firewall, NAT or a transport looks at it.
- **Out:** `ipv4.cee`'s `outputOn` cuts what the interface, or a smaller
  path MTU learnt, cannot take whole. TCP still gets `-EMSGSIZE`.
- **ARP** parks a whole list of fragments while a neighbour is resolved,
  where a second packet used to replace the first.
- **Forwarding** cuts a reassembled datagram again, and answers a DF one
  that the next link cannot take with "fragmentation needed" (RFC 1191).
- **The DNS proxy** takes messages up to 4,096 bytes; a longer one is
  dropped, not cut.

**A packet's marks go with its start.** `m_pullup` and `m_prepend` left the
broadcast, multicast, checksum and firewall marks on the buffer that had been
the first. Nothing reached it while a frame came in one buffer. A datagram put
together from fragments does: with a first fragment of eight bytes the TCP
header is in two buffers, TCP joins them after the host's chain has marked the
packet as refused, and a listener would have answered what the firewall said
to drop. The marks are carried now (`mbuf.cee`, `PACKET_MARKS`; `test_mbuf`,
"mbuf marks").

## Bounds

Sixteen datagrams, 64 fragments each, thirty seconds: two megabytes of
clusters at the worst, and the oldest one yields. Overlaps, a second end,
data past the end, a middle fragment of an odd length and anything past
65,535 bytes drop their datagram.

One thing stays as it was. A "fragmentation needed" that quotes a UDP
datagram is not believed, because nothing in it proves that we sent the
datagram, so UDP over a path narrower than the link still depends on the
sender using smaller datagrams.

## Tests

- `test_ipv4` "fragments" (host, ASan and UBSan): 204 datagrams from
  1,481 to 65,515 bytes out, each packet's header checked, and back in
  shuffled with repeats; a smaller path; the checksum finished before the
  cut; ARP pending and failing; no memory at each step; every malformed
  case above; both sides of each bound; forwarding with and without DF;
  and no buffer left over.
- `test_ipv4`'s digest moved from the C's. With fragments dropped as they
  are counted and long datagrams refused, the new code gives the C's
  digest, so nothing else changed.
- `net-fragments` (in the kernel): datagrams out through a tap device and
  back in reverse order, and one with a fragment lost.
- `net-output` and `net-hoststate` used a 2,000-byte datagram as one that
  is refused; they use 65,520 bytes now.

## Validation

- Whole boots on four processors, all self-tests, the Linux tests and the shell's script: pass on
  x86-64 (545 self-tests, 244.4 s) and ARM64 (535, 288.4 s).
- `make host-test`; `check-docs`; the C line count against `main`, the branch below and v1.1.3: pass.
- The static analyser on `ipfrag`, `ipv4`, `arp` and `mbuf`, both processors: nothing new.
