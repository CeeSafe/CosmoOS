# TCP over distance and loss, 2026-12-23

A unit of the list of gaps the owner asked to have fixed on 2026-12-23. Not a
roadmap milestone. Backlog NET-8, in part.

## Finding

A connection held 64 KiB each way and offered no window scale, so it carried
one buffer a round trip: 1.6 MB/s over 40 ms, on any line. One lost segment
was sent again after three duplicate ACKs; a second one lost with it cost a
timeout, 200 ms at least, and the window with it.

## What changed

| Change | Where |
|---|---|
| Rings of 64 KiB blocks that grow to 4 MiB, bounded for all connections together | `kernel-services/network/tcp_ring.cee` (new) |
| Sets of sequence numbers: what a receiver holds beyond a hole, what a sender's peer holds, and what to send again | `kernel-services/network/tcp_ranges.cee` (new) |
| Window scale and selective acknowledgement, offered, agreed and used; recovery without the timer; buffers that follow the network and the reader | `kernel-services/network/tcp.cee` |
| The two options read | `kernel-services/network/netparse.cee` |
| Out-of-order data kept in the receive ring; 32 packets were held before | `tcp.cee` |

`design.md`, "Buffers, windows and losses", says how each works.

Three things the work met in the old code, changed with it: a segment sent
twice could be timed (Karn's rule), a timeout's doublings stayed after
progress until the next sample, and the timer started again on every ACK,
duplicates included.

## Results

`tests/host/test_tcp_link.c` runs both versions; the table is in
`docs/kernel-services/network/testing.md`, "Over a link". Over 40 ms at
100 Mbit/s 1.6 MB/s became 11.0, at 1 Gbit/s and 20 ms 3.2 became 104.8, and
twenty segments lost in a row cost no timeout. Without distance or loss
nothing changed. One case is 7 % slower: a segment in a hundred that is 3 ms
late is taken for lost, as before, and the window it halves is a larger one.

Against Linux 6 (`tools/tcp-linux-peer.py`, 40 MB each way, every byte
checked), both options agreed in every case:

| | kB/s | frames lost | sent again | timeouts |
|---|---|---|---|---|
| CosmoOS sends, near | 73,270 | 0 | 0 | 0 |
| CosmoOS receives, near | 76,230 | 0 | 0 | 0 |
| CosmoOS sends, 40 ms | 42,314 | 0 | 0 | 0 |
| CosmoOS receives, 40 ms | 38,665 | 0 | 0 | 0 |
| CosmoOS sends, 40 ms, 1 in 1000 lost | 4,797 | 15 | 15 | 0 |
| CosmoOS receives, 40 ms, 1 in 1000 lost | 29,128 | 30 | 0 | 0 |
| CosmoOS sends, 10 ms, 1 in 100 lost | 1,542 | 274 | 272 | 7 |
| CosmoOS receives, 10 ms, 1 in 100 lost | 43,938 | 296 | 0 | 0 |

It found a defect of the first version: with the FIN out, a recovery sent
nothing more, and each hole of the tail waited for a timeout twice as long as
the last. Fixed, and in `test_tcp_link` ("20 of the last 30 lost").

## Not done

Timestamps, ECN, CUBIC, a sender's Nagle, and telling reordered from lost
(NET-8). QEMU's user-mode network, which the boot tests use, offers neither
option, so in a boot only loopback uses them.

## Validation

On this code (only documents changed after):

| Check | Result |
|---|---|
| `make host-test`, with the sanitizers | pass |
| `make test QEMU_SMP=4`, x86-64 | pass, 208.1 s |
| Both architectures built | pass |
| `tools/tcp-linux-peer.py`, against Linux's TCP | the table above |

The AArch64 boot was last run on an earlier version of this branch, with the
units above it, and passed. The checks of the pull request run it again.
