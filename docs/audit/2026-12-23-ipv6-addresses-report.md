# IPv6 addresses, routes and routers (2026-12-23)

The second part of backlog NET-10, which it closes. Before this unit an
interface had one IPv6 address, its link-local one, and a packet for anywhere
else had no route. A network with IPv6 alone could not be used at all, and on
one with both the machine was IPv4's.

## What changed

- `addr6.cee` is new: the addresses, routes and name servers an interface has
  beyond its own link, where each came from and when it ends. It asks for
  routers, takes what an advertisement says, and asks the link about an address
  before it is used.
- `ipv6.cee` takes its route, next hop and source address from it, `nd.cee`
  answers for every address and says so to a host that is asking about one of
  ours, and `tcp.cee` cuts its segments for the link MTU a router named.
- `/dev/net/tapctl` is at version 10: one command gives or takes an address or
  a route, or turns the listening on and off, and the snapshot ends with a
  section for all of it.
- `ip` shows and changes it, and is CeeSafe. What it prints of IPv4 is what the
  C printed, byte for byte, on 3 million random snapshots and command lines.
- `netcfg` writes the name servers routers name into `/etc/resolv.conf`.
- `/proc/net/if_inet6` lists every address, and `/proc/net/ipv6_route` is new.

The design and its bounds: `docs/kernel-services/network/design.md`, "IPv6
addresses, routes and routers".

## Decisions

- **On by default**, for the interfaces DHCP configures. That is what every
  other system does, and the firewall judges IPv6 since NET-5: a rule without
  an address covers both families, so a machine that was closed stays closed.
  `ip -6 addr auto off` turns it off, or `opt/cosmo/ipv6` from the start.
- **The interface's half of an address comes from its MAC**, as its link-local
  one does. It can be told apart on every network it visits. Temporary
  addresses, which hide that, are in NET-32.
- **The link-local address is used while it is asked about.** Waiting would
  hold every boot for a second, and a second card of the same number is a fault
  to report rather than to live with.
- **A by-hand address is asked about too**, so a typing mistake does not take
  another machine off the network.
- **Neighbour unreachability detection is not here.** An entry ages out after
  20 minutes as before. NET-32 has it.

## A download that waited

CI's `test-pkg-net` took 291 s with this unit and 59 s without. On QEMU's
network the machine has a site-local IPv6 address, and the way behind it leads
nowhere on a host without IPv6. `cosmo-fetch` waited 30 s for the IPv6 address of
ceesafe.github.io, and then took the IPv4 one.

musl's `getaddrinfo` avoids that by RFC 6724's rules: it connects a datagram
socket to each address, asks `getsockname`, and puts first an address that matches
its own end, so not a global one from a site-local end. CosmoOS answered `::`,
which matches everything. Now (`udp_connect`, `udp_local`):

- a connected datagram socket that was bound to no address says the one its
  datagrams leave from, and has a port, as on Linux;
- `connect` is refused with `ENETUNREACH` when there is no way to the peer.

This also mends the usual way for a program to learn its own address, which
gave `0.0.0.0`.

## Tests

- `test_udp` "connect and name", `test_socket` "no way to a peer", `lxtest`'s
  connected datagram socket, and in `test-net-login` step n a name with an address
  of each family, which is reached over IPv4 first: 0.3 s, and 30.3 s before.
  `tools/udp-name-probe.py` shows the old answer.

- `test_addr6`: the whole of IPv6 real, the registry and Ethernet the test's.
  Solicitations and their times, an advertisement's every option, what is not
  a router's, lives and the two-hour rule, duplicates, next hops and sources,
  changes by hand, turning it off, and a link full of false routers.
- `test_ip`, `test_netcfg` "netcfg routers", `test_procnet` "procnet inet6",
  `test_tap` "tapctl ipv6 network". The digests of `test_tap`, `test_procfs`
  and `test_nd` changed, and each gives its old one with the new parts switched
  off.
- `net-addr6`: the same in the running system, on a link of the test's own.
- `make test-net-login` step n: QEMU's own router and neighbour, a file over
  IPv6 where the host has it, and everything `ip` changes.
- `tools/ipv6-addresses-probe.py`: before this unit a router's word changes
  nothing.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 199.5 s, ARM64 243.8 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- The user guide's commands pass on x86-64 (`tests/guide/run_guide.py`), without the page on networking, which needs the internet.
- `tools/ipv6-addresses-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
