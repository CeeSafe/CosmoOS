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

@@VALIDATION@@
