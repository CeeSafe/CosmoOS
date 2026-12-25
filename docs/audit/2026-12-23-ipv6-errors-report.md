# IPv6's errors, path MTU, extension headers and fragments (2026-12-23)

The first part of backlog NET-10 (IPv6 beyond the link). Before this unit IPv6
answered a neighbour and nothing else: a datagram behind any extension header
was dropped, so was every fragment; nothing told a sender that a port was
closed; what routers said was thrown away; and a datagram longer than the link
was refused to the program that sent it.

## What changed

- `netparse.cee` reads the headers after the fixed one (`netparse_ipv6_chain`)
  and says one of three things: go on (with the transport and its place),
  drop, or tell the sender (with the code and the place RFC 4443 wants).
- `ipv6.cee` asks it before the firewall, hands fragments to `ipfrag.cee`, and
  cuts a datagram that the link or the path cannot take.
- `ipfrag.cee` serves both families with one piece of code and a table each.
- `icmp6.cee` is new: echo and the dispatch of neighbour discovery moved there
  from `ipv6.cee`, with the errors sent, the errors received and the path MTU
  cache beside them.
- UDP answers a datagram for a port nobody has. TCP takes its segment size
  from the cache. Neighbour discovery parks a datagram's fragments together.

The design and its bounds: `docs/kernel-services/network/design.md`, "IPv6's
headers, errors and sizes".

## Decisions

- **An error counts only when its quote could be ours**: our address, and for
  TCP a segment in flight, for UDP a socket that is there. A stranger who
  guesses all of that can bring a path down to 1,280 bytes for ten minutes.
- **No error past the firewall.** A packet the host's chain refuses draws
  nothing, however it is malformed, or a scan would find the host by its
  complaints.
- **The headers before a fragment header are left out of the whole.** They were
  for each fragment, and have been obeyed.
- **Thirty seconds, not sixty.** RFC 8200's sixty is the longest a fragment may
  wait. IPv4's bound serves both.
- **No "reassembly time exceeded"** is sent, for IPv4 or IPv6.

## Not in this unit

- Addresses and routes beyond the link, and router discovery: the rest of
  NET-10, next.
- Redirects, which are ignored, and flow labels, which are sent as zero.

## Tests

- `test_ipv6`: "ipv6 headers", "ipv6 errors", "ipv6 path mtu" and "ipv6
  fragments", each by hand against the packets that go out. Its digest changed,
  and with the new parts switched off is the old one.
- `test_udp`: IPv6's port unreachable quotes what arrived; its digest is as it
  was. `test_ipv4` holds the shared reassembly to its old digest.
- `net-icmp6`: the same in the running system, on a link of the test's own.
- `tools/ipv6-errors-probe.py`: before this unit a datagram in two fragments is
  lost and a closed port says nothing.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 203.2 s, ARM64 264.3 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- `tools/ipv6-errors-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
