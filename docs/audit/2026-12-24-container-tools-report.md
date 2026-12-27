# What container tools set and ask: the report

2026-12-24, branch `container-tools`. Backlog LX-45 opened. Of the fourth step to running
ordinary containers: images.

## Before and after

Before: `podman run` stopped at small things around the network and the mounts. Its network
helper writes settings of single interfaces that were not there, asks for interface 1 and means
the loopback, and sets the range of groups that may ping. Its storage makes a folder shared.

After: it gets through all of them, and each setting does what it says or is refused.

## What changed

- **[Settings of one interface](../kernel-services/network/netns.md)**,
  `/proc/sys/net/ipv4/conf/INTERFACE/`: `rp_filter` drops what comes from a sender that the
  interface is not the way to, `arp_notify` tells the neighbours of a new address, and
  `forwarding` says what `net.ipv4.ip_forward` does.
- **The loopback is interface 1** to the programs of every network.
- **Ping without a privilege**: sockets for echo requests alone, for the groups that
  `net.ipv4.ping_group_range` names. Nobody, until somebody says otherwise.
- **`MS_SHARED`** is 0 and written to the log once, and nothing is shared: LX-45.
- A file opened again through `/proc/self/fd/N` has the file's name, not the link's.

## An independent reading

A second reading of the unit found one point, which is changed and has a test: a network took any number of ping sockets,
and the search for an identifier that none has went through all of them for each one tried, with interrupts off. Once all
the odd ones were taken it never ended, so whoever may ping could stop the machine. A network has 1024 at most of each
family now, and one pass finds an identifier.

(This report used to name the firewall and a bridge guest's answers. That is in the unit on the containers' networks.)

## Validation

- Whole boots with four CPUs under QEMU: x86-64 217.0 s, ARM64 288.8 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- `rp_filter` of `all` cannot be set, so each interface is told by itself.
- `IP_RECVERR` and `IP_RETOPTS` are not on ping sockets: iputils' `ping` says so and goes on.
