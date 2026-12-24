# Two self-tests' sums with TCP's sequence numbers, 2026-12-23

Backlog NET-33. One of GitHub's boots (the AArch64 entropy check of an unrelated
change) stopped with `ceesafe panic: integer overflow at
kernel-services/network/nettest_tcp.cee:819:38`, in `net-tcp-rfc5961`.

## Finding

TCP's sequence numbers begin at a random 32-bit number and wrap. The stack adds to
them with `wrappingAdd`. Two self-tests used `+` and `-`, which CeeSafe checks and
which stop the kernel when the result does not fit:

| Test | Sum | It stops when the connection's number is |
|---|---|---|
| `net-tcp-rfc5961` | `rcvNxt + 1000`, `rcvNxt + 10` | in the last 1,000 |
| `net-tcp-rfc5961` | `sndNxt + 100000` | in the last 100,000 |
| `net-icmp-limit` | `seq - 5000` | in the first 5,000 |

Together that is about one boot in 40,000. The two numbers do not depend on each
other, on the processor or on anything a change does, so any boot test can meet it.

## What changed

The four sums wrap. Nothing outside the self-tests changes: a search of the
network code for sequence numbers in plain sums found these four.

## Proof

`tools/tcp-test-wrap-probe.py` makes every connection of a debug boot begin just
below 2^32, at both ends, and the client of `net-icmp-limit` at 100. So the whole
boot's TCP, not only the two tests, passes the place where the numbers wrap:

| | the boot |
|---|---|
| `--old`, x86-64 and AArch64 | stops in `net-tcp-rfc5961`, "integer overflow" |
| fixed, x86-64 and AArch64 | passes |

## Validation

The four boots above ran whole, with every self-test, under QEMU's emulation. The
host tests pass, `check-docs` passes and no tree gains a line of C. The change is
to two self-tests and a tool, so the release image and the installed-system tests
were left to CI.
