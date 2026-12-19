# NET-28: a closing listener resets a handshake's last ACK, 2026-12-19

`net-nonblock` failed in some x86-64 debug builds and not in others,
always at "each queued client is reset when its listener closes", at its
5 s bound. A build with `i8042-retry` (#594) failed it 4 of 4; main passed;
either half of #594 passed; #594 with logging lines in the test passed.
Nothing in i8042 runs during the test: the failure followed the build.

## The cause

`tcp_close` on a listener sets its backlog to 0 ("no child joins the queue
from here") and resets its queued children 16 a pass, unlocking the
listener between passes; the listener is ended with the last pass.

The ACK that completes a handshake creates the child (`listenInput`); the
SYN cache creates nothing. A client is connected once the SYN-ACK arrives,
and its ACK goes through the receive path's per-CPU queues, so with two
CPUs it can reach the listener while `tcp_close` is between passes. There
it met `nr_queued >= backlog` (0 >= 0) and was dropped: "accept queue full:
the client retransmits". A client with nothing to send never sends that
ACK again: it stayed established, and nothing ended it.

An ACK that arrives before the close joins the queue and is reset with it;
one that arrives after finds no pcb and is reset. Only the window between
passes, which exists when more than 16 children are queued, lost it. How
often a build met it depended on timing, which moved with the build.

## Scope and baseline

Branch `net28-close-race` from main at `066653ba` (#593).

## What changed

| Change | Where |
|---|---|
| A listener with a backlog of 0 is closing (`listen` turns 0 into 1): a handshake's ACK that reaches it is reset, and its SYN cache entry retired | `kernel-services/network/tcp.cee`, `listenInput` |
| `net-nonblock` also runs eight rounds of 40 clients whose listener closes once half are through; every client must see its connection end within 5 s | `kernel-services/network/nettest_tcp.cee` |

CeeSafe only; no C changed.

## Tests

On the mini, `make ARCH=x86_64 BUILD=debug QEMU_SMP=2 test` (QEMU, TCG).

| Run | Result |
|---|---|
| main + the test, without the fix (`ca1e1a4f`) | FAIL: `net-nonblock`, "each queued client is reset when its listener closes" (5120 ms) |
| main + the test + the fix (`011d15ef`) | `boot-test: PASS` |
| #594 (`i8042-retry`) + the fix | `boot-test: PASS`; `net-nonblock` ok (126 ms); i8042 finds keyboard and pointer |
| #594 without the fix, earlier | FAIL 4 of 4, the same check |
| Hyper-V (VMX) self-tests at `011d15ef`, `tools/hyperv-vmx-run.sh` | `SELFTEST: PASS` (541); `net-nonblock` ok (180 ms) |

The failing run is the original 40-client check, not one of the new
rounds: adding the rounds moved the build into the failing timing on its
own. It fails without the fix and passes with it.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- A listener whose queue is full outside a close still drops the
  completing ACK and relies on the client to retransmit, which a client
  with nothing to send does not; the SYN cache sends no SYN-ACK again.
  Filed as NET-29.
- AArch64 was not booted.
