# Nobody at that address

2026-12-25, branch `no-neighbour`. Backlog NET-37.

## Before and after

Before: a program that connected to an address on its own network that nobody has heard nothing. ARP gave up after
three seconds and dropped the packet, and the program waited until its SYNs ran out or it lost patience itself:
30 seconds for `cosmo-fetch`. It was the same when a router or a firewall refused the connection by ICMP.

After: `connect` ends with `EHOSTUNREACH`, "Host is unreachable", when the neighbour is given up, and at once when the
network says so. Linux does both.

## What changed

- `arp.cee`, `nd.cee`: the pass that gives a neighbour up hands the datagram that waited to `icmp_send_unreach` or
  `icmpv6_send_error`. For this host's own the error comes back over the loopback, so a connected UDP socket,
  `IP_RECVERR` and `ping` learn it too. For one that was passed on it goes to its sender.
- `tcp.cee`: `tcp_error_notify` ends a connection in SYN_SENT with the errno of the ICMP error that quotes its SYN.
  Linux's table (`net_info_errno`) has the numbers. Any other segment's number, and any connection that stands,
  changes nothing.
- `ipv4.cee`: the errors that a router sends (time exceeded, no route, too large, and now no neighbour) carry this
  host's address towards the sender. They carried the address the packet was for, so each such hop of a
  `traceroute` through CosmoOS looked like the end of the way. No error answers an ICMP error or a later fragment.

## Not covered

- Only the last datagram for a neighbour waits, so only its sender is told; the others' SYNs ask again.
- A masqueraded guest's packet carries this host's address when it waits, so the guest is not told.
- A host firewall that drops by default drops a router's error too, as before; this host's own passes.

## Tests

- `test_arp` and `test_nd` ("nobody"): the sender of what waited is told once, after the third request and not
  before, of a fragmented datagram by its first piece; nobody is told when nothing waited.
- `test_tcp` ("tcp unreachable"), over the real IPv4 and ARP: four codes end an open with their errno; another
  number, another port and an unknown code do not; a connection that stands stays; and an address that nobody has
  ends one after 3 to 4 seconds.
- `test_ipv4`, `test_ipv6`: which connection an error is about, and with which errno. The digests of `test_ipv4` and
  `test_tcp` change with what is sent; with the new conditions taken out they are the old ones.
- `make test-net-login`, step n: `cosmo-fetch` to 10.0.2.77 and to an IPv6 address behind a router that is not
  there says "Host is unreachable" within 20 seconds.
- `tools/no-neighbour-probe.py`, with `--old` for the wait.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 230.2 s, ARM64 297.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- The installed system's network and login test on x86-64, without its step on the internet.
- The analyser has nothing new to say on either architecture.
