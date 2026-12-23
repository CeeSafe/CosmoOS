# Timers of a program's own, and watching files

2026-12-23, branch `linux-events`. Backlog LX-28, LX-36 and LX-37.

## Before and after

| | Before | After |
|---|---|---|
| `timer_create` (C libraries' timers, Go's CPU profiler) | `-ENOSYS` | up to 1,024 timers a process, each with its signal, on wall, monotonic or CPU time |
| A thread's CPU clock by its id (`pthread_getcpuclockid`) | `-EINVAL` | read, and timers run on it |
| `inotify` (editors, build tools, `tail -f`) | `-ENOSYS`: they poll or fail | Linux's events, in Linux's order, with names |

## How they hold to Linux

Both tests were written against a Linux 6.18 kernel first and run there
unchanged. Three orders came from it and not from the manual page: a file
that replaces another hears of its own move before the replaced one hears
that it is gone; a removed file or directory is told that it is gone before
its parent's watchers are told of the entry, while everything else reaches
the directory's watchers first; and a file's last name taken away is an
attribute change until its last close.

## Where they differ

- A signal number holds one pending instance here. Linux queues one per
  timer; here a second timer's signal waits for the first to be taken. Each
  arrives, up to 64 ms later than it could while others hold the number.
- An absolute time of day is fixed when it is set. A clock set later does
  not move the timer, as with a timerfd.
- A directory's watchers hear of a file by the name it was opened by last,
  or found by since something was first watched. Linux knows each open's own
  name; the two differ for a file with two names.
- Not told: a program read to be run, and nothing at all to native
  programs, which have no call for it.

## Tests

`lxtimer` and `lxwatch` (`tests/linux/`, run by rc.linux) pass on Linux 6.18
and here. The whole four-CPU boot passes on x86-64 and AArch64 under QEMU's
emulation, and the host tests pass. The commit that merged
`server-housekeeping`'s corrected platform test came after them and touches
no code that a boot runs.
