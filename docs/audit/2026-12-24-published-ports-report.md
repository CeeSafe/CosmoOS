# Published ports: the report

2026-12-24, branch `published-ports`. The last of the fourth step to running ordinary
containers: images.

## Before and after

Before: `podman run -p 8080:80` failed, because Podman's network tool hands its rules to a
program called `nft`, which was not there. A port could be led to a guest by hand, and then the
machine's own programs did not reach it.

After: the port answers, from outside and on the machine itself, for everybody or for the
machine alone. Podman runs containers from ordinary images with no setting of its own changed.

## What changed

- **[A published port](../kernel-services/network/netns.md)**: a connection that a program of
  the machine's makes to one goes to the guest itself, and a port can be for 127.0.0.1 alone.
- **[`nft`](../userland/design.md)**, 811 lines of CeeSafe: it reads the rules that Netavark
  writes, puts in force those that publish a port, writes down those that the machine follows by
  itself, and refuses any other, whole document and all.
- `/etc/hosts`, which a container's own is made from.

## An independent reading

A second reading of the unit found four points. Each is changed and has a test:

1. `nft` went by what it had written down. A container that went without a word left its rules there, though the kernel
   had dropped its forwards with its network: the same port asked for again was taken for published and led nowhere, and
   taking the old rule away took the port from whoever had it since. It asks the kernel first now.
2. It took rules of any table, and a chain whose policy is to drop, though it reads them as Netavark means them. A table
   other than `netavark`, such a chain, and a port that is led on only for some are refused.
3. A program bound to 127.0.0.1 that connects to a published port sent from that address, which no guest answers.
4. The answers to a datagram socket that is connected to a published port came from the guest's address, not from the one
   that was asked for; and a connect that failed changed what `getpeername` says.

The review of the pull request found two more, each with a test since:

5. `nft` took a `daddr 127.0.0.1` in the rule that leads to a container's chain and did not count it for the rule that
   publishes there. Netavark says it in both. It counts now whenever every way to a chain asks for it.
6. A datagram socket bound to 127.0.0.1 that connects to a published port could get the address and port that another
   socket has, and that one's answers. The connect is refused with `EADDRINUSE`.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 232.5 s, ARM64 284.4 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- The commands of the guide's pages, on an x86-64 release image.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- A port on one address of the machine's (`-p HOSTIP:...`), networks isolated from each other,
  and a container that reaches another by the machine's published port do not work.
- 16 published ports on the machine.
- No container tool is in the package repository.
