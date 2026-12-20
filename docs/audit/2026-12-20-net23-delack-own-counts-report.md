# NET-23: `net-tcp-delack` counts the client's own segments, 2026-12-20

NET-23 (2026-10-24, docs/testing/flakes.md): `net-tcp-delack` failed
`nor as a retransmission` once in an AArch64 `QEMU_SMP=4` debug boot, and
again in AArch64 `test-net-login`'s install boot under load. Its
`not before the timer could fire` check also failed once, under
`test-chaos`.

## Finding

The test timed the acknowledgement and checked for a retransmission with
`tcp_get_stats`, which is host-wide:

- **Timing.** It waited for the host-wide `segs_out` to grow by two (the
  data segment, then the acknowledgement). Any other pcb's segment in that
  window counts as one of the two. A late segment from an earlier test's
  connection (TIME_WAIT, a FIN or RST retransmitted) would end the wait
  before the timer's acknowledgement, and the delay check fails.
- **Retransmissions.** It compared the host-wide `retransmits` before and
  after. A retransmission by any other pcb fails it. The test just before,
  `net-lo-tcp`, logged three retransmits in the failing boot.

Neither failure is a defect in the delayed acknowledgement: the checks
before each failing one passed.

## What changed

| Change | Where |
|---|---|
| The client pcb's own `segs_in` times each acknowledgement: only the quiet server sends to it, and only acknowledgements | `kernel-services/network/nettest_lo.cee` (`ackReached`, `ownSegsIn`) |
| The client pcb's own `retransmits`, read atomically as `nettest_tcp_retransmits` does, replaces the host-wide count | the same (`ownRetransmits`) |
| `segsReached` and the unused `segsOut` removed | the same |

No kernel change.

## Tests

On the mini, at `1a83d8f7`:

| Run | Result |
|---|---|
| CeeSafe gate (`cee-share.py --gate origin/main`) | no new C |
| x86-64 debug `QEMU_SMP=2 make test` | `boot-test: PASS`; `net-tcp-delack` ok, the acknowledgement after 44 ms (`TCP_DELACK_NS` 40 ms) |
| AArch64 debug `QEMU_SMP=4 make test` (the sighting's configuration) | `boot-test: PASS`; `net-tcp-delack` ok, 44 ms |
| Hyper-V (`tools/hyperv-vmx-run.sh`), two runs | `SELFTEST: PASS` (541) each; `net-tcp-delack` 43 and 44 ms |

## Not done

- The original failures were not reproduced. They need another pcb's
  segment in a window of about 40 ms, which no test arranges, so the fix
  rests on the reading above rather than a provoked failure.
