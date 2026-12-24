# Routes by hand and from a lease, 2026-12-23

A unit of the list of gaps the owner asked to have fixed on 2026-12-23. Not a
roadmap milestone. Backlog NET-12, and NET-13 in part.

## Finding

The kernel knew two kinds of route, each interface's subnet and one default.
`route add` and `arp -s` failed with `ENOTTY`, so a machine that reaches a
second network through another router could not be told so. The DHCP client
did not ask for the routes a server hands out (option 121), which some clouds
use to name even the router. And `/etc/resolv.conf` was written once at boot:
a lease renewed with other name servers left the machine asking the old ones.

## What changed

| Change | Where |
|---|---|
| 32 added routes, the longest prefix first, dropped with their interface | `kernel-services/network/ipv4.cee` |
| Neighbours set by hand: they do not age, change or make room | `kernel-services/network/arp.cee` |
| `SIOCADDRT`, `SIOCDELRT`, `SIOCSARP`, `SIOCDARP`, `SIOCGARP` | `compat/linux/netioctl.cee` |
| Option 121 asked for, read, and kept as long as the lease | `kernel-services/network/dhcp.cee` |
| Added routes in `/proc/net/route` and the control snapshot; `ATF_PERM` in `/proc/net/arp` | `procnet.cee`, `tap.cee`, `ip.c` |
| `netcfg` in CeeSafe, with `--watch`, a service | `userland/system/netcfg.cee`, `userland/etc/svc/netcfg` |

`design.md`, "Routes added by hand" and "The DHCP client", says how each
works. The network's recorded digests are the ones from before: the tests of
the parts that changed fold in what they folded, and the new behaviour has
cases of its own (`added routes`, `arp set`, `dhcp routes`, `test_netcfg`).

## What is not done

- Metrics: with a gateway on two interfaces the first registered is used.
- `ip route add`: CosmoOS's `ip` only shows, and there is no netlink.
- The rest of NET-13: the address probe and DECLINE, INIT-REBOOT, RELEASE.
- A name server that changes is noticed within 30 seconds, by polling.

## Validation

On this code (after the first three, only `ip`'s word for a route, tests and
documents changed):

| Check | Result |
|---|---|
| `make host-test`, with the sanitizers | pass |
| `make test QEMU_SMP=4`, x86-64 | pass, 208.1 s |
| Both architectures built | pass |
| `make test-net-login`, x86-64, without its step that needs the internet | pass, 125.8 s |

That last test found `ip r` calling a route added by hand `proto dhcp` when it
goes through the lease's router: only the default route is the lease's now.

The AArch64 boot was last run with the units above this one, and passed. The
checks of the pull request run it on this branch.
