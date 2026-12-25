# What a socket's packets carry, and how much waits for a datagram socket (2026-12-23)

The last of backlog LX-8: `IP_TTL`, `IP_TOS`, `IPV6_UNICAST_HOPS`,
`IPV6_TCLASS`, and a datagram socket's `SO_RCVBUF` and `SO_SNDBUF`.

## Why

- `traceroute` sets a packet's TTL. SSH, NTP, DNS servers and anything that
  asks a network for a class of service set its TOS. All were refused.
- A UDP socket held 64 datagrams, whatever their size. A name server or a QUIC
  server that was busy for a moment lost the rest, and could not ask for more:
  `SO_RCVBUF` was refused. In the other direction, 64 datagrams of 64 KiB are
  4 MiB for one socket that nobody reads.

## What changed

- The four options, on TCP, UDP and raw sockets, with Linux's ranges and
  defaults. IPv4's two on an IPv6 socket too, for what it sends to IPv4.
- A UDP socket's queue is bounded by the memory its packets hold, 212,992 bytes
  before the program says, which is Linux's number. A one-byte datagram holds a
  whole buffer, so that is about 90 of them.
- A forwarded datagram keeps its TOS. It was written 0.
- A datagram to a port nobody has on `127.0.0.1` draws an ICMP error like one
  to any other address. It drew none, so a program that asked a local server
  that was not running waited for its own time limit; `ECONNREFUSED` tells it
  at once now, as Linux does. `lxmsg` found it.
- The boot-time allocator, `kernel/memory/bootmem.c`, is CeeSafe now and does
  what it did, except that a call after its end stops a release build's boot
  too: a change may not add to the C still to be converted, and this one adds
  to headers.

## Decisions

- **Marks travel on the packet**, not as arguments of `ipv4_output`: the queue,
  the fragments and the firewall between the socket and the header need not
  know.
- **`SO_SNDBUF` of a datagram socket reads back and does nothing else.** A
  datagram goes to the interface in the call that sends it; none waits in the
  socket.
- **A raw socket keeps its 64 messages until `SO_RCVBUF` is set.**

## Tests

- `test_inet`: every value of every option. `test_ipv4`, `test_ipv6`: the
  headers of whole packets and of every fragment. `test_tcp_link`: every
  segment both ends of a connection send, 300 MB of them, carries its own end's
  marks, from the answer to the SYN on. `test_mbuf`: the bound.
- `test_udp`'s digest changed; with the bound of 64 put back it is the old one.
- `lxmsg`: `marks` reads the headers back through a raw socket, and `queue`
  counts what waits. Both pass on Linux 6.18.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 192.0 s, ARM64 242.7 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- The analyser has nothing new to say on either architecture.

## Gaps

- `IP_RECVTTL`, `IP_RECVTOS`, `IP_PKTINFO`, `IP_RECVERR`, `IP_MTU_DISCOVER` and
  multicast are refused.
- A unix socket's `SO_SNDBUF` and `SO_RCVBUF` are refused: its buffers have one
  size.
