# IPv6 sockets that serve IPv4, and shared ports (2026-12-23)

Backlog LX-8's rest that servers ask for, and what the 2.0 roadmap left out of
its socket-option unit: "dual-stack IPv6 sockets".

## Why

A program that listens on `::` means everybody. Node's `listen(port)` does it,
Java opens every socket as an IPv6 one, and Go's `Listen` asks for both. On
Linux one such socket serves IPv4 too. Here it served IPv6 alone and said
nothing: the program ran, and no IPv4 client reached it. Setting `IPV6_V6ONLY`
to 0 was refused.

`SO_REUSEPORT`, by which nginx, HAProxy and Envoy give each worker a listener
of its own, was refused as well. And a server that was started again could not
have its port while one old connection lived.

## What changed

- The question "may these two hold one port?" has one answer for TCP, UDP and
  NAT, in `inet.cee`; so has "whose is what arrives?".
- `IPV6_V6ONLY` 0, `SO_REUSEPORT`, and a datagram socket's `SO_REUSEADDR`.
- A listener's children do not hold its port against the next listener.
- `BLAKE2b` is ported to CeeSafe, at the C's speed.

## Decisions

- **A dual socket's IPv4 side is IPv4 all the way.** Its connections have IPv4
  control blocks; the socket layer translates addresses at its edge. The other
  way, mapped addresses inside TCP and UDP, would touch every checksum, route
  and firewall lookup.
- **The native ABI keeps 1 as the default.** Its programs bind both families
  today, and a second bind would fail.
- **`SO_REUSEADDR` keeps reading 1 on TCP.** What it asks for is always so.
- **A flow keeps its listener as long as the set of listeners stays.** When one
  closes, its queued connections are reset, as on Linux without a program to
  choose.

## Tests

- `test_inet`: the conflict rule and the order, for every pair of six addresses
  and every flag, against the sets of addresses that they stand for.
- `test_udp`: 8,000 flows over four sharing sockets, each within a tenth of its
  quarter, and each flow at one socket; a dual socket.
- `test_socket`: the translation. Its digest changed by the names that IPv6
  sockets give IPv4 senders, and by nothing else.
- `lxmsg`: `both` and `share`, over real sockets in every boot. `share` passes
  on Linux. The Linux at hand has no IPv6, so `both` was not compared with one.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 200.9 s, ARM64 252.1 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- The analyser has nothing new to say on either architecture.

## Gaps

- A dual socket's IPv4 connections are listed in `/proc/net/tcp`. Linux lists
  them in `/proc/net/tcp6`, mapped.
- LX-8 lists what `setsockopt` still refuses.
