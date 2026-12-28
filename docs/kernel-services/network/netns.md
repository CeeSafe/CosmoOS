# Networks of their own

A set of processes can have a network of its own: its own interfaces,
addresses, routes, ports and firewall, Linux's network namespaces. It is
what a container has, and what joins it to the machine's: a pair of
interfaces whose ends are in two networks, and a bridge.
`kernel-services/network/netns.cee` has the networks and
`kernel-services/network/netdev.cee` the interfaces that are only
software. Added on 2026-12-24 (`container-network`; backlog SEC-10).

## A network

A network is a number. The machine's is 0, and everything that was there
before is in it. There are 127 others at most; a number is not used again
for 2^25 networks, so one that outlives its network by mistake finds
nothing, not another's.

What there is one of for each network is found by its number:

- an **interface** is in one (`netif.net`), and its name is unique there.
  Its index is unique on the machine, as in older Linux, but for the
  loopback's: programs see that as 1 in every network, for some tools ask
  for interface 1 and not for `lo` (`netif_index_shown`);
- a **socket** is in the one its maker acted in, for good
  (`socket.netns`); a connection that a listener accepts is in the
  listener's. Ports, connections and raw sockets are looked up by network
  and address, so two networks can have a server on one port;
- a **packet** has the network of the interface it came by, or of the
  socket that sends it (`pkt.net`). Routing, path MTUs, neighbours,
  addresses and fragments follow from the interface, so there is no table
  for each network, only entries that say which they belong to;
- a **thread** is in one (`thread.netns`), as on Linux, where one thread
  of a program can enter another network and its others stay. A process
  that starts is in its maker's thread's. A program that is executed stays
  in the network of the thread that executed it.

A network has a `lo` of its own, down until somebody sets it up, and the
firewall's rules and flows of its own (`fw.cee`), of the machine's own
kind: what comes in from outside, and what goes out. Forwarding, address
translation, port forwards and taps are the machine's alone.

It lasts while anything holds it: a thread in it, a socket of it, an open
file of `/proc/PID/ns/net` or a mount of that file, and a TCP connection
that its program has closed and that still has something to send
(`OPT_HOLDS` in `tcp.cee`), so that the last words of a container arrive.
A process that has exited is in none, whether or not somebody has waited
for it. When nothing holds it a thread of the kernel takes its interfaces
apart: a pair goes with its other end, a bridge goes, and a device comes
back to the machine, as `devN` when its name is taken there.

## Interfaces that are only software

**A pair** (`veth`): what is sent on one end is received by the other, as
if by a cable. Both have to be up. Either end goes with the other.

**A bridge**: an Ethernet switch, whose ports are ends of pairs, taps and
network cards, and which is an interface of the machine's itself. It learns by which port it heard
an address, and forgets it after five minutes, or when the port leaves; a
frame for an address it does not know goes to all ports. It has 32 ports,
for a network has no more interfaces, and does not guard against loops
(no spanning tree).

**A network card as a port** has to take frames for others' addresses: its
driver has `promisc` in its `netif_ops`, which the bridge turns on for as
long as the card is a port. `igb` and `netvsc` have it; a card without it is
refused with `-EOPNOTSUPP`. The card keeps the machine's address, lease and
routes, unlike on Linux, where they have to be moved to the bridge: the
machine itself is on the bridge by the card. What it sends out by the card
goes to the port that has the address, and what comes for the card's own
address goes to the machine. So the machine's own network does not stop
when a card becomes a port or ceases to be one. While the bridge is down the
card works as if it were no port.

Nothing is nested on the way. Each interface that a frame passes puts it
into the receive queue of a processor, as a driver does.

The checksums of what this machine sends are not looked at again, since
nothing on the way can have changed them. What came in by a device and
goes on to a container is only trusted when that device said that it had
looked.

## A virtual machine on a card's network

`/dev/net/port` gives a guest a place on a network that the machine is on:
an address of its own from that network's DHCP server, reachable from there,
with no translation. A program opens it (privilege `device`) and writes one
line (privilege `net`), the card's or a bridge's name and the guest's
hardware address:

    eth0 52:54:00:12:34:56

Then each write is one frame of the guest's and each read one for it, whole,
as on `/dev/net/tap`. Closing it unplugs the guest.

- For a card the kernel makes a bridge, `br-eth0`, with the first guest, and
  takes it away with the last. A card that somebody made a port already is
  used as it is, and so is a bridge that is named.
- Nothing a guest sends is taken for the machine's own: when somebody takes
  the bridge away, its frames go nowhere.
- A frame from another address than the guest's is dropped: a guest is not
  somebody else on the network. Nothing else is filtered, and the firewall
  has no part in it, for the frames do not pass the machine's IP: a guest
  there is as open to that network as a machine beside this one.
- A wireless card would not do: an access point takes one address from each
  station.
- Under a hypervisor the card's own switch has to let other addresses pass:
  in Hyper-V, "MAC address spoofing" of the virtual machine's adapter.

| error | |
|---|---|
| `-EINVAL` | the line is not a name and one station's address |
| `-ENODEV` | no such interface |
| `-EOPNOTSUPP` | the card's driver has no `promisc`, or it is neither a card nor a bridge |
| `-EADDRINUSE` | the address is the card's, the bridge's or another guest's there |
| `-EPERM` | without the privilege, or from a network that is not the machine's |
| `-ENOTCONN` | a read before the line |
| `-ENETUNREACH` | a write after somebody took the bridge away |

## Out to the world

`net.ipv4.ip_forward` (`/proc/sys/net/ipv4/ip_forward`) is off until
somebody writes 1, and is the machine's. While it is on, whoever is on the
subnet of one of the machine's bridges is a *guest* as a virtual machine
on its tap is (`design.md`, "Forwarding"): what a guest sends goes on
under the machine's address, by the firewall's `forward` rules. To the
machine itself a guest gets as far as a virtual machine does: names
(port 53) and `ping`, and what a rule allows (`vmctl filter`).

The machine reaches its bridges' guests as well, and what they answer
comes in, as from the world: UDP and `ping` by the flow that the machine
opened, TCP by the connection that is there (`design.md`, "The host
chain"). A virtual machine's tap has no such thing: there the machine asks
nothing.

The rules belong to the bridge's subnet, of two that overlap to the smaller
one, for as long as the machine forwards for it. They go, with every port
forward to that subnet, when the bridge goes, its address changes or
`ip_forward` is turned off. Writing what is there already changes nothing.

## Settings of one interface

`/proc/sys/net/ipv4/conf/` has a directory for each interface of the
reader's network, and `all` and `default` before them. Writing one needs
the `net` privilege.

| | |
|---|---|
| `rp_filter` | whom it believes. 1: a datagram is dropped unless what answers its sender would leave by this interface; 2: unless there is a way to the sender at all; 0, the start: anyone |
| `arp_notify` | 1: it says to its neighbours that it has its address, when it gets one or comes up, so that they forget who had it before |
| `forwarding`, `route_localnet` | what `net.ipv4.ip_forward` says; writing something else is `-EINVAL`, for the machine forwards as a whole |

`all` and `default` read 0 and cannot be written.

## Ping without a privilege

`socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)`, and the same of IPv6, is a
socket for echo requests alone. It has an identifier, which `getsockname`
gives as its port and `bind` can choose; the kernel puts it and the
checksum in what is sent, and gives the socket only the replies that have
it, without an IP header. It is for the groups that
`net.ipv4.ping_group_range` names, two numbers, in each network its own:
`1 0`, nobody, until somebody holding `net` says otherwise. Not even root
gets one without, as on Linux; root has raw sockets. A network has at most
1024 of them for each of the two protocols; one more is `ENOMEM`.

## A published port

A port of the machine's can lead to a guest's (`nat_pf_add`, `design.md`,
"Inbound port forwarding"), and since 2026-12-24 (`published-ports`):

- **The machine's own programs reach it too**, by 127.0.0.1 or an address
  of the machine's. Their `connect` goes to the guest itself, with the
  address that the guest answers to, also when the socket was bound to
  127.0.0.1, whose port it keeps (a datagram socket is refused with
  `EADDRINUSE` when another one has that address and port); `getpeername`, and `recvfrom` of a
  datagram, say what was asked for (`nat_pf_dialled`, `socket.dialled`). A
  datagram that is sent without a
  `connect` is not led on.
- **One can be for the machine alone** (`nat_pf_publish`, `here` in
  `struct cosmo_netctl`): it is found by a program that asks for 127.0.0.1
  and by nothing that comes in from outside.

There are 16 of them on the machine. A guest does not reach another
through a published port, only by its own address.

Docker and Podman set this up with rules of nftables or iptables, which
CosmoOS does not have. `nft` is a program here that takes the rules that
Podman's network tool writes, and puts in force the ones that publish a
port ([userland design](../../userland/design.md), "nft").

## By which calls

| Linux's | |
|---|---|
| `clone`, `unshare` with `CLONE_NEWNET` | a new one; needs the `sys_admin` privilege, as every namespace |
| `setns`, `/proc/PID/ns/net`, `/proc/PID/task/TID/ns/net` | enter one, know it, hold it |
| `RTM_NEWLINK` with `veth` or `bridge` | make an interface; `IFLA_NET_NS_PID`, `IFLA_NET_NS_FD` say where, in the peer's attributes too |
| `RTM_SETLINK`, `RTM_NEWLINK` | up, down, MTU, name (while down), bridge (`IFLA_MASTER`), another network |
| `RTM_DELLINK` | take a pair or a bridge away |

`/proc/net`, `/sys/class/net`, netlink's lists and news, the interface
`ioctl`s and `/dev/net/tapctl` show the network of whoever reads.

An interface that goes to another network is down there and has lost its
addresses, routes and bridge, as on Linux, but where the same message says
that it is up. One that may not go stays as it is: a loopback, a bridge and
a virtual machine's tap are their network's own (`EINVAL`), and so is one
whose name is taken there (`EEXIST`).

## Not here

- IPv6 for the containers behind the machine: there is no forwarding of
  it. A pair and a bridge carry it, and each network has its own
  link-local addresses.
- Abstract `AF_UNIX` names belong to a root directory here and not to a
  network. Containers have both of their own.
- `vlan`, `macvlan`, `dummy` and the other kinds of link; more settings of
  an interface than the four above, and any of IPv6's; user namespaces, so it takes a
  privilege (SEC-22).

## Invariants

- **NS1** An interface, a socket and a packet have a network from their
  first moment on. A packet is only received by a socket of its network.
- **NS2** Nothing is found by a number that is not the network's: a lookup
  of an interface, an address, a port or a route takes the network and
  compares it.
- **NS3** Whoever has a network's number holds the network, or has a
  holder of it that cannot end meanwhile.
- **NS4** An interface goes, moves, or becomes or stops being a port by
  one at a time (`netif_change_begin`), so that a port's bridge is there
  while it is one.
- **NS5** An interface's name is unique in its network, and can be a file's
  name, without a space or a colon. No network has more than 32, but the
  machine for the devices that come back to it.

## Tests

`tests/host/test_netdev.c` runs the files themselves on the host: a pair,
a bridge that learns and forgets, networks made, joined and ended, and
each allocation failing; and a card as a port: who hears what, what a
refusal leaves, and the bridge that comes with the first guest and goes with
the last. `test_netport.c` has `/dev/net/port`'s line, frames and refusals;
`test_igb.c` and `test_vmbus.c` the drivers' `promisc`, over restarts too.
`userland/tests/porttest.cee` is a guest itself: by DHCP, ARP and `ping` on
the first card's real network, and beside a second one. The boot test needs
it to pass with `QEMU_NIC=igb`. The older network tests ask every lookup for the
network it was given; `test_fw.c` has two firewalls that differ, and
`test_netlink.c` the links' messages and two networks' news.
`tests/linux/lxnet.c` does what a container tool does, in the system:
nine parts, listed at its top.
