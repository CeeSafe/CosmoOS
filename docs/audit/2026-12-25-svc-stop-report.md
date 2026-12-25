# A stopped service has ended

2026-12-25, branch `svc-stop`. Backlog USR-17.

## Before and after

Before: `svc stop` sent SIGTERM to the service and returned at once. `svc restart` then started the
new one beside the old one, which was still ending and still had the port and the files.

After: `svc stop` returns when the service has ended.

## How it showed

CI, PR #661 at `64ef8686` (job 159879963489, `ports test (aarch64)`): `svc stop valkey && svc start
valkey`, then a wait for an answer, then two reads of what was stored, and one of them failed. The job
kept no more than that. Two faults in `svc` fit, and both are mended:

- Valkey saves its data on SIGTERM. For that long, the new server finds port 6379 in use, and the old
  one still answers a `ping`, though not the read after it.
- `svc start` gave a service 200 ms to be up, and failed after that. A busy machine can need as long to
  start the supervisor.

## What changed

- `svc stop` waits until the service is gone, or is a zombie whose parent has not asked yet. A service has
  30 seconds; then it gets SIGKILL and `svc` says so. systemd gives 90 seconds and Docker 10.
- `svc start` waits 10 seconds at the most. It returns, as before, as soon as the service is up or its
  supervisor has given up.

## Tests

- `rc.test`, in every boot test: a service that takes a second to end has ended when `svc stop` returns.
- `tools/svc-stop-probe.py`: the same, with `--old` for `svc` as it was, which returns before that.

## Validation

- Whole boots with four CPUs under QEMU, with `rc.test`'s new step: x86-64 199.0 s, ARM64 249.6 s.
- `make host-test` passes. The C analyser (clang 19) has nothing to say of `svc.c`.
- `tools/svc-stop-probe.py` on x86-64: the stop returned and the service had ended; with `--old` the stop
  returned and it had not.
- The packages test on ARM64 needs CI: it isn't run here.
