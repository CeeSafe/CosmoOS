# A container's network

2026-12-24, branch `container-network`. Backlog SEC-10, SEC-23 and NET-17
narrowed. The third of four steps to running ordinary containers, after
its own view (`container-view`) and its limits (`container-limits`).

## Before and after

| | Before | After |
|---|---|---|
| `CLONE_NEWNET` in `clone`, `unshare`, `setns` | `EINVAL` | a network of its own |
| `/proc/PID/ns/net` | one number for all | each network's, for each thread; it can be held and entered |
| Kinds of interface | devices, `lo`, a virtual machine's tap | and pairs (`veth`) and bridges |
| `RTM_NEWLINK` | up, down, MTU | and made, named, moved, joined; `RTM_DELLINK` |
| `net.ipv4.ip_forward` | not there | the machine forwards for its bridges |
| Two servers on one port | refused | one in each network |
| An interface's name | 7 characters | 15, as on Linux |

## How it is done

[Networks of their own](../kernel-services/network/netns.md) has it all.

A network is a number that an interface, a socket and a packet carry. The
other way, a table of each kind for each network, would have changed every
file's data and made the machine without containers pay for it; here a
lookup compares one more word.

A pair and a bridge put each frame into the receive queue, as a driver
does. A frame from a container to the world passes that queue three times,
and never runs on a stack that another one began.

## Found on the way

- The control channel built its records in room for 128 bytes and its
  lists in 512, and its IPv6 lists had their own idea of how many there
  may be. With longer names each was too small. `test_tap`, and the check
  at the place itself, found all three.
- `ip` and `/sys/class/net` copied a name by its old length, which the
  language's check of a slice's length stopped; `test_ip` and
  `test_sysfs` found them.
- A port that left a bridge while the bridge was taken away could have
  read the bridge after it was freed, and one that joined then would have
  stayed a port of nothing. Found by reading; the changes to one interface
  are now one at a time (NS4).

## An independent reading

On 2026-12-26 the whole change was read by somebody who had not written it,
who found the following. None had shown in a test; each has one now, but
where it says otherwise.

| Found | Now |
|---|---|
| With `ip_forward` on, what a container answered to the machine was dropped by the machine's own firewall | an answer comes in: by the flow that the machine opened, or the connection that is there |
| A frame from a device that went on to a container counted as checked, though nobody had looked at its checksum | the device's word goes with it, or whoever gets it looks |
| An interface was taken down and lost its addresses before it was known whether it could go to another network: `ip link set lo netns X` ended the machine's loopback | first asked, then done |
| A loopback, a bridge or a virtual machine's tap could be moved | `EINVAL` |
| The thread that ends networks could try for ever to bring a device back whose names were all taken | it goes on to the next name, and the machine has room for its own |
| A port forward outlived the bridge that it led to, and so could lead to whoever got that address next | it goes with the subnet's rules |
| Writing 1 to `ip_forward` again threw away the rules set since; so did a second bridge on an overlapping subnet | nothing changes when nothing has; each subnet has its own |
| A connection closed as a container ended lost what it still had to send | it holds its network until it is done |
| A list of networks could count one that was being made, and never let go of it | both under one lock; no test |
| An interface with a new name kept its old one in the lists of IPv6's addresses | they follow it |
| A name that no interface can have, or one of 16 letters, was taken when one was made, the latter as no name | `EINVAL`, and `ERANGE` as on Linux |
| "To that network, and up" in one message left it down | it is up there |
| A process that nobody had waited for kept its network and its interfaces | it is in none |
| A page named another privilege than the one asked for | corrected |

GitHub's reviewer found four more on 2026-12-27:

| Found | Now |
|---|---|
| A pair that was told to go while it was being made could be freed under whoever made it | it goes when it is whole; no test |
| An end without a name could be given the one that the other end asked for, and then there was no pair | the next that is free; `test_netlink` |
| A server that closed with connections waiting in a container's network sent their resets by the machine's | by its own; `lxnet` (`own`) |
| `/proc` could still find a thread's network when the thread's hold on it was gone | the thread leaves the list first; no test |

## Validation

- `test_netdev` (new, host): pairs, a bridge that floods, learns, forgets
  and forwards, networks made, joined, moved between and ended, 127 at
  once, and each allocation failing, with `netif.cee`, `netns.cee`,
  `netdev.cee` and `loopback.cee` themselves.
- `test_netlink`: the links' messages, and two networks' lists and news.
  `test_fw`: two firewalls. `test_procfs`: a thread's `ns`, and who may
  write `ip_forward`.
- Every older network test, whose stand-ins now ask for the network. The
  digests of ARP, IPv4, IPv6, TCP, UDP, DHCP, the firewall, NAT,
  interfaces and `/proc/net` are what they were; the control channel's is
  recorded again, for every record with a name is longer.
- `lxnet` (new), nine parts, in the system.

- Whole boots with four CPUs under QEMU: x86-64 236.7 s, ARM64 306.3 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The guide's commands, and 50,000 runs of every fuzz target.
- The analyser has nothing new to say on either architecture.

## Gaps

- IPv6 is not forwarded, so a container behind the machine has it only on
  its bridge (NET-17).
- Container tools set up address translation and port forwards with
  nftables or iptables, which are not here. The machine translates for its
  bridges by itself, and a port forward is `vmctl`'s.
- A bridge does not guard against loops, and a device cannot be a port.
- No user namespaces (SEC-22). An overlay filesystem and the rest that an
  ordinary image asks for are the next step.
