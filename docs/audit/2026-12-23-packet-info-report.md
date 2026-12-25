# What came with a datagram, and what became of one (2026-12-23)

Backlog NET-34. **No program with glibc could resolve a name.** Its resolver sets
`IP_RECVERR` on the socket it asks through and gives up when the option is refused
(`setsockopt` answered `ENOPROTOOPT`). On Linux the same `getent` fails the same way
when that one answer is put in its place with `strace`. musl's resolver does not
ask, which is why Alpine's programs and the native ones never showed it.

The option is one of a family that was missing whole.

## What changed

- **What came with a datagram**: `IP_PKTINFO`, `IP_RECVTTL`, `IP_RECVTOS`,
  `IPV6_RECVPKTINFO`, `IPV6_RECVHOPLIMIT`, `IPV6_RECVTCLASS`, `SO_TIMESTAMP`,
  `SO_TIMESTAMPNS`. A name server, a DHCP server or a QUIC server on the wildcard
  address learns which of its addresses it was asked at.
- **What one message asks**: its source and interface, its limit, its class
  (`sendmsg`'s `IP_PKTINFO`, `IP_TTL`, `IP_TOS` and IPv6's three).
- **What failed**: `IP_RECVERR`, `IPV6_RECVERR` and `recvmsg` with `MSG_ERRQUEUE`:
  the packet's own bytes, where it was going, who said what of it. `traceroute` and
  `tracepath` are made of this.
- **How large packets are treated**: `IP_MTU_DISCOVER` and `IPV6_MTU_DISCOVER`, all
  six ways, and `IP_MTU` and `IPV6_MTU`. QUIC finds the way's width by it.
- **A fault of its own, fixed on the way**: every whole IPv4 datagram said that no
  router may cut it, and the router's answer that it was too large was read for TCP
  only. So a UDP datagram that fitted the first link and not a later one was lost
  each time, and the program heard nothing. The answer now counts for a UDP socket
  that is there, as it did for IPv6's, and the next ones are cut to fit.

The design is in the
[network's](../kernel-services/network/design.md) "What came with a datagram, and
what was said of one that failed", with invariant N36.

## Decisions

- **A native program is refused these options.** It has no control messages, so an
  option that took would tell it nothing.
- **A connected program that did not ask hears of "too large" only if it asked not
  to be cut** (`IP_PMTUDISC_DO` and up). Linux tells it by default too; here the
  next datagram simply goes in pieces.
- **One way out.** A message that names an interface other than its route's is
  `ENETUNREACH`, where Linux would look for a route by that one.

## Tests

- `test_udp`, `test_ipv4` and `test_ipv6` keep the digests of the C they replaced.
  New in them and in `test_mbuf` and `test_socket`: what is noted of a datagram,
  what one message asks, every ICMP error with the bytes it quotes, the six ways of
  treating a large packet, and the queue's bound.
- `lxdgram`, in every boot test. On Linux 6.18 its IPv4 parts pass; the three about
  IPv6 were not run there, since the machine at hand has no IPv6, and follow what
  Linux's source does.

## Defects that the tests found in it

- An IPv4 error quoted eight bytes after the header, as RFC 792 had it, so a program
  that asked for its errors was given an empty datagram back when the refusal came from
  this machine. `lxdgram`, "failed", in its first whole boot. It quotes up to 548 bytes
  now, as Linux does and as IPv6's errors did already.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 206.0 s, ARM64 239.6 s. `make host-test` and `make test-net-login` pass, and `make fuzz` with 50,000 inputs for each target.
- The analyser has nothing new to say on either architecture.

## Gaps

- The error queue is UDP's alone: TCP and raw sockets are refused `IP_RECVERR`.
- With an error, the address it came to (`IP_PKTINFO`) is left out.
- `IP_FREEBIND`, `SO_BINDTODEVICE`, `UDP_SEGMENT` and `UDP_GRO` are refused.
