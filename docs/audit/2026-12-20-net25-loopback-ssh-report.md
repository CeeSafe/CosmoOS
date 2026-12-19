# NET-25: ssh and scp to the system's own sshd over loopback end, 2026-12-20

NET-25 (2026-11-19, roadmap 1.3 R3): OpenSSH's `scp` from the target to
its own sshd over 127.0.0.1 stalled at 0%, and on CI (run 44620425095,
AArch64) the target's `ssh` to its own sshd printed the command's output
and then neither `sshd-session` nor `ssh` exited. `test-ports` left both
out.

## Finding

On main they end. A probe in `test-ports` step s (2026-12-20, main
`3424b37f` with #601's install fix) ran the target's `ssh` to its own
sshd: output and status 0, sshd's log `Disconnected from user root
127.0.0.1`, no session left behind (`ps`, `/proc/net/tcp`: only the
listener).

Not bisected. Since NET-25 was filed, loopback TCP and the socket layer
changed under it: `setsockopt` with TCP's options (#587, `ea3a30c5`),
`shutdown(SHUT_WR)` after a non-blocking connect sending its FIN
(`46890969`, which ssh's non-blocking connect meets), and the accept
queue's (NET-28, NET-29, NET-30). The second is the likeliest.

Getting there needed #601 first: every install had failed at the ESP copy
since #588 (`Result out of range`), so `test-ports` stopped before it.

## What changed

| Change | Where |
|---|---|
| Step s: the target's own key authorized; its `ssh` to its own sshd (`loop-ok`, status 0) and `/usr/bin/scp` of 200000 bytes there and back, compared; each in `timeout 90`, so a hang fails as 124 | `tests/boot/ports_test.py` |
| Step s's row | `docs/pkg/testing.md` |

## Tests

On the mini, `make SELFTEST=0 BUILD=debug test-ports` at `d23c5df4`:

| Run | Result |
|---|---|
| x86-64, three runs | `test-ports: PASS` each, step s with loopback ssh and scp |
| AArch64, one run | `test-ports: PASS`, the same |

## Not done

- The cause is not pinned to a commit.
- CI's AArch64 hang was intermittent; four passes do not rule it out.
  The 90 s timeout makes a recurrence a failure that names it.
