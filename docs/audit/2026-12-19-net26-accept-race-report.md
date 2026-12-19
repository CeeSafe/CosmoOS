# NET-26 and NET-30: net-accept-race fails instead of hanging, and a cached handshake at a full queue is admitted, 2026-12-19

NET-26: `net-accept-race` accepted its 64 connections with a blocking
`accept`, so a connection that never reached the listener hung the boot
instead of failing the test (seen once, one vCPU under Hyper-V,
2026-12-06).

With a deadline in place, the test failed under Hyper-V in one run of
three, on main's code since NET-29 (#596): `63 of 64 connections
accepted, the client's failures 1, the first 104` (`ECONNRESET`). That is
NET-30, NET-29's reset of a completing ACK at a full queue meeting packet
order across CPUs. Packets are handled by per-CPU workers, so one
client's last ACK can be handled after the next client's SYN: the SYN
finds room and is answered, the late ACK fills the queue, and the next
ACK finds it full and is reset. Before NET-29 that ACK was dropped and
its SYN cache entry kept, and the client's FIN completed the handshake
late; on main since NET-29 the test can hang as NET-26 describes.

## Scope and baseline

Branch `net26-race-deadline` from main at `21d4dd9a` (#599).

## What changed

| Change | Where |
|---|---|
| A completing ACK for a handshake the SYN cache answered is admitted even if the queue has filled since: there was room when it was answered. The queue passes the backlog by at most the cache's live entries. A cookie's handshake at a full queue, and any at a closing listener, are still reset (NET-30) | `kernel-services/network/tcp.cee`, `listenInput` |
| `net-accept-order`'s full-queue check (the held ACK delivered after a second client filled a backlog of one) expects both clients accepted, the first not reset | `nettest_accept.cee` |
| `net-accept-race` waits at most 5 s for each connection, with the counts and the client's first error on a miss (NET-26) | same |
| `ksock_wait_acceptable`: a wait on a listener's queue with a timeout, for that deadline | `kernel-services/network/socket.cee` |
| The design's two paragraphs on a full queue | `docs/kernel-services/network/design.md` |

The deadline's first version polled with 1 ms sleeps, which made the test
3 to 7 s under Hyper-V (17 ms on main): a sleep there is far longer, the
queue filled, and the client's SYNs waited for their 1 s retransmit.

CeeSafe only.

## Tests

On the mini.

| Run | Result |
|---|---|
| Hyper-V (VMX), the deadline alone (`3ca18e9c`), three runs | one `FAIL`: 63 of 64, the client's first error 104; two ok (5027, 5049 ms) |
| Hyper-V, main (`21d4dd9a`), two runs | ok, `net-accept-race` 17 and 16 ms |
| The client making one connection fewer, QEMU (`160b7ec9`) | `net-accept-race` FAIL in 5075 ms with "63 of 64": a failure, not a hang |
| QEMU `make ARCH=x86_64 BUILD=debug QEMU_SMP=2 test` (`160b7ec9`) | `boot-test: PASS`; `net-accept-race` 69 ms, `net-accept-order` 90 ms |
| Hyper-V, NET-30 with the polling deadline (`44d4bacb`), four runs | all `SELFTEST: PASS` (541), `net-accept-race` 3 to 7 s |
| Hyper-V (`160b7ec9`), four runs | all `SELFTEST: PASS` (541); `net-accept-race` 16, 15, 16 and 3026 ms |
| `make host-test` (`44d4bacb`) | PASS; `test_tcp`'s digest unchanged |

The 3026 ms run is a client whose SYN found the queue full, waiting out
two retransmits (1 s, 2 s): NET-29's rule, within the 8 s budget.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- No SYN-ACK retransmission from the SYN cache (NET-29's report); a
  cookie's handshake completing at a full queue is still reset.
- AArch64 was not booted.
