# TCP_CORK

2026-12-24, branch `tcp-cork`. Backlog NET-36.

## Before and after

Before: nginx from Ubuntu's packages, with the configuration it comes with, accepted a
request on CosmoOS and closed the connection without an answer. Its log said
`setsockopt(TCP_CORK) failed (92: Protocol not available)`.

After: it answers, from the package's own configuration, in a container and out of it a page comes
back each time.

## Cause

`tcp_nopush on` is in the `nginx.conf` that Debian and Ubuntu install. nginx then sets
`TCP_CORK` before the head of an answer and clears it after the file, so that both leave in
full segments. CosmoOS refuses an option it does not have (nothing is taken and then
ignored), and nginx takes that as a broken connection. The tests here run nginx with a
configuration of their own, which does not ask for it.

## What changed

- `tcp.cee`: with the cork on, the last bytes queued stay back while they are less than a
  segment. They go when the option is cleared, `TCP_NODELAY` is set, the connection is
  closed or shut down, more fills the segment, or 200 ms have passed since they began to
  wait. 200 ms is Linux's bound.
- No new timer: the delayed acknowledgement's runs the same output path, and is started for
  what is left of the 200 ms when no acknowledgement is owed.
- `getsockopt` reads the option back, and an accepted connection has its listener's.

A connection that never sets the option takes one more test of a flag for each segment that
is not full.

## Validation

- `net-nonblock`'s new part, on both processors: what a cork holds goes when the cork goes, when
  `TCP_NODELAY` is set, and after 200 ms when nothing else asks.
- `lxtest`: what a web server does around a file, as a Linux program: the option read back, the
  head and the body in one piece, a cork that is forgotten, and a close that does not wait.
- `tools/tcp-cork-probe.py` on x86-64 with four processors: with the option refused the
  self-test fails where it sets it, and with no bound on the wait it fails there. With the change
  it passes.
- nginx from an Ubuntu image, with the package's own configuration, answers each request.
- Whole boots on four processors, all self-tests, the Linux tests and the shell's script: pass
  on x86-64 (242.3 s) and ARM64 (275.9 s).
- `make host-test`; `check-docs`; the static analyser on both processors, with nothing new;
  the C line count against `main` and v1.1.3: pass.
