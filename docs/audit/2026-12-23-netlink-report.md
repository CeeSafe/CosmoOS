# Netlink (2026-12-23)

Backlog LX-7. Programs made for Linux ask the kernel for the network's interfaces,
addresses and routes over a socket of family `AF_NETLINK`, and here there was none:
Ubuntu's `ip` ended with "Cannot open netlink socket", Go's `net.Interfaces` and
musl's `getifaddrs` failed, and a program that waits for the network to come up
could not be told.

## What changed

- `kernel-services/network/netlink.cee`: the sockets. A netlink socket is a
  datagram socket with its own addresses, so all of receiving is shared with UDP.
- `kernel-services/network/rtnetlink.cee`: `NETLINK_ROUTE`. Links, addresses,
  routes and neighbours are read as dumps, one link and one route are looked up,
  and links, addresses, routes and IPv4 neighbours are changed.
- News for listeners is the difference of two copies of the network's state, so a
  change is told whoever makes it: `ip`, `ifconfig`, `netcfg`, DHCP, a router, a
  guest's interface. With no listener a change costs one load.

The design is in the [network design](../kernel-services/network/design.md),
"Netlink", the rule is N35.

| | Before | After |
|---|---|---|
| `socket(AF_NETLINK, ...)` from a Linux program | `EAFNOSUPPORT` | a socket for `NETLINK_ROUTE` |
| Ubuntu's `ip addr`, `ip route`, `ip link set`, `ip monitor` | an error | work |
| `ip` of the image | reads, by `netctl` | the same |

## Tests

- `lxnetlink`, in every boot test, and on Linux 6.18 in a network of its own.
- `test_netlink` (host), under the address sanitizer: 60,000 messages with bytes
  changed at random among them.
- `test_linux`'s digest is recorded again: family 16 is a socket address now.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 195.6 s, ARM64 238.8 s. `make host-test` and `make test-net-login` pass.
- The guide's pages pass against the release image on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- An interface has one IPv4 address: a second is `EOPNOTSUPP`, and `ip addr
  replace` puts another in its place.
- One table, no rules, no metric (one given is taken without effect), no local
  table in a dump.
- IPv6 neighbours are listed and not changed, and no news of neighbours is told.
- A new kind of link (`ip link add`) is `EOPNOTSUPP`, and so is a new name or MAC.
- No `NETLINK_GET_STRICT_CHK` and no words with an error, only its number.
- Only `NETLINK_ROUTE`: no `ss`, no `udev` events, no netfilter.
