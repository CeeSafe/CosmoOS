# What a server needs beside its programs: the clock, jobs, logs, accounts

2026-12-23, branch `server-housekeeping`.

## Before and after

| | Before | After |
|---|---|---|
| The clock | set at boot and by hand; it drifts, and `ntpd` could only set it once | `ntpd` as a service keeps it in step, slewing it |
| Scheduled jobs | none | `crond` as a service, a table per account |
| The system log | in the kernel's 32 KiB ring, gone at a reboot | `/var/log/messages`, five megabytes at most, with the kernel's messages |
| Accounts | root; another by editing three files | `adduser`, `addgroup`, `deluser`, `delgroup` |

## The clock

`adjtimex` was missing, so nothing could slew the clock. The wall clock is
now a line with a rate as well as an offset
([design](../kernel/timer/design.md#steering-the-wall-clock)), and the rate
follows Linux's loop, so daemons made for Linux find what they expect.

The host test is a machine whose counter is wrong by a known amount and a
client that gives offsets good to a tenth of a millisecond:

| The counter's error | An offset every | In the last quarter, within | The frequency learned |
|---|---|---|---|
| 80 ppm fast | 32 s | 58 us | -79.98 ppm |
| 80 ppm fast | 64 s, the timer 10 ms late | 58 us | -79.99 ppm |
| 200 ppm slow | 16 s, the timer 3 ms late | 66 us | +200.07 ppm |

The clock's code moved from `timer.c` to `wallclock.cee` with it, and
`syslogd` from C to CeeSafe.

## Two services are not started by themselves

- **ntpd**, because it asks someone else's server. The file names
  pool.ntp.org, whose rules ask a product that uses it by default to
  arrange a zone of its own first; that is the project's to do.
- **crond**, because there is nothing for it to run until someone writes a
  table.

Each is one `cp` and one `svc start`, on the guide's new page.

## What it does not do

- Leap seconds, and writing the hardware clock back while in step
  (`hwclock -w` does it).
- The last lines before a panic are not in the file: nothing runs to write
  them.
- `crontab` is root's to use, for any account: nothing here is setuid.

## Tests

Under TCG:

| What | x86-64 | AArch64 |
|---|---|---|
| `make test-smp4` | PASS, 267.0 s | PASS, 278.1 s |
| `test-net-login`, on an installed release image | PASS, 169.4 s | not run |

`test-net-login`'s step that asks a public server for the time was not run:
the machine it ran on has no way to one. The step beside it, against a server
of the test's own a day ahead, passes.

`make host-test` and `check-docs` pass, and `cee-share`'s gate against
`f3364261`, `origin/main` and `program-size`. Real hardware has not run it.
