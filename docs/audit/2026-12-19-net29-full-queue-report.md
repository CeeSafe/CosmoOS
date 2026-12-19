# NET-29: a full accept queue leaves a SYN unanswered, 2026-12-19

Found with NET-28 (#595). A listener answered every SYN, whether or not
its accept queue had room, and dropped the ACK that completed a
handshake once the queue was full, "so the client retransmits". A client
with nothing to send never does, and the SYN cache answers a SYN once:
under load (an accept slower than arrivals, or a small backlog) every
further client believed itself connected and had nothing on this side. A
protocol where the server speaks first (ssh) hung until the client gave
up.

## Scope and baseline

Branch `net29-full-queue` from main at `09228879` (#594).

## What changed

| Change | Where |
|---|---|
| A SYN that finds the accept queue full goes unanswered, as Linux leaves it: the client's SYN retransmit, backing off from 1 s, gets it in once an accept has made room | `kernel-services/network/tcp.cee`, `listenInput` |
| A SYN that reaches a closing listener (backlog 0) is reset at once, as the closed port answers it a moment later | same |
| A completing ACK that finds the queue full (it filled after the SYN-ACK) is reset and its SYN cache entry retired; NET-28's closing-listener case is the same check | same |
| `net-nonblock`: a listener with a backlog of one and one client queued; a second client's SYN goes unanswered, and the client gets in once the first is accepted | `nettest_tcp.cee` |
| `net-accept-order` (debug builds' ACK hold): a client's last ACK is held until a second client fills the queue; delivered then, the first client is reset | `nettest_accept.cee` |
| `test_tcp`'s digest: the histories' listeners that never accept send other frames | `tests/host/test_tcp.c` |
| The design's two paragraphs on a full queue | `docs/kernel-services/network/design.md` |

CeeSafe only in the kernel; the test's digest comment is the only C.

## Tests

On the mini.

| Run | Result |
|---|---|
| QEMU `make ARCH=x86_64 BUILD=debug QEMU_SMP=2 test`, the tests without the fix (`d430d420`) | FAIL: `net-accept-order` "a handshake completing at a full accept queue is reset"; `net-nonblock` "a SYN to a full accept queue goes unanswered" |
| The same with the fix, a closing listener's SYN unanswered (`dba8d51a`) | every self-test ok, but `net-nonblock` 9378 ms, past its 8 s budget: NET-28's rounds waited a second each for SYN retransmits |
| The same with a closing listener's SYN reset (`6e85841e`) | `boot-test: PASS`; `net-nonblock` 1642 ms, `net-accept-order` 95 ms |
| `test_tcp` (host) on main / with the fix | digest `0x62a476ae9c5d6fbd` / `0x3799ad4bcf171c0b`; nothing else differs, no leak; recorded |
| `test_tcp` with the digest recorded (`5283e795`) | `host-test: PASS` |
| Hyper-V (VMX) self-tests, `tools/hyperv-vmx-run.sh` (`5283e795`) | `SELFTEST: PASS` (541); `net-nonblock` 1144 ms, `net-accept-order` 88 ms |

`make host-test` as a whole stops at `test_socket`'s link on main too
(`tcp_setopt`, `tcp_getopt` undefined since `ea3a30c5`): filed as
TEST-35. `test_tcp` was built and run on its own.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- No SYN-ACK retransmission from the SYN cache: a completing ACK lost on
  the way is still the client's to recover (its data, or its
  connection's timeout). The queue-full case no longer depends on it.
- AArch64 was not booted.
