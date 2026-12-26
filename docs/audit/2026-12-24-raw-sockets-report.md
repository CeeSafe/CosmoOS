# ping over IPv6, and traceroute

2026-12-24, branch `raw-sockets`. Backlog NET-11 narrowed.

## Before and after

| | Before | After |
|---|---|---|
| `ping6 ::1`, `traceroute 1.1.1.1`, `traceroute6` | no such command, and no raw ICMPv6 socket | they work |
| `ping -I 10.0.2.15 10.0.2.2` | `bind: Operation not supported` | sent from that address |
| `IP_MULTICAST_IF`, which `ping -I` sets first | refused | an address of this host; a datagram to a group leaves from it |
| `ICMP_FILTER`, `ICMP6_FILTER` | refused | a socket is given the types it wants |

## How it is done

[The design, "Raw ICMP sockets"](../kernel-services/network/design.md). `raw.cee` keeps
one list for both families; a socket's two names and its filter are looked at under the
list's lock, before a copy is made. ICMPv6's checksum is filled in by the kernel, as
RFC 3542 has it.

`ping6`, `traceroute` and `traceroute6` are BusyBox's, chosen in its configuration.

## Validation

- `test_raw` gives the digest it gave before, 0x51770db96e3ebf5e, with the new code: what
  IPv4's `ping` relied on has not moved. Three new tests are of ICMPv6, names and filters.
- `test_socket`'s digest moved; with `bind` and `connect` refused again it is the old one.
  `test_ipv6`'s moved by the noted calls alone.
- Eight deliberate faults (a checksum with its bytes exchanged, messages of the other
  protocol, a filter read a word off, a sender not looked at, a stranger's address
  bound, a header in front of ICMPv6 and two in the socket's state) are each caught.
- `lxraw` passes on Linux 6.18 too, without its IPv6 parts, which that machine lacks.

- Whole boots with four CPUs under QEMU: x86-64 227.7 s, ARM64 292.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits. x86-64's first boot failed in `cosmofs-replay` alone, a fault of the test that `vnode-count` corrects.
- Passed as well: `make host-test`; `make fuzz`; the test of an installed system over the network; the guide's commands.
- The analyser has nothing new to say on either architecture.

## Found by the checks

The first version of this branch bound the socket and still refused `IP_MULTICAST_IF`, and
BusyBox's `ping -I` ends there. The scripted BusyBox test has the two steps for it, and it
had not been run here before the pull request; CI's run of it failed. The option is there now
(`test_socket`, `test_inet`, `lxraw`'s `group`), and `make test-busybox` was run.
A stranger's address is refused with BusyBox's words for it, so that step looks for those.

## Gaps

- Nothing sends IPv4 multicast onto a link yet: a group has no Ethernet address here.
  `IP_MULTICAST_IF` by an interface's number alone, and joining a group, are refused.
- `IP_HDRINCL` and other protocols (NET-11).
- A socket that is connected and not bound says it has no address of its own, where Linux
  names the one it would send from; `getpeername` answers where Linux says `ENOTCONN`.
- A link-local address is of the default interface only (NET-32).
