# What is typed ahead stays

2026-12-25, branch `type-ahead`. Backlog USR-18.

## Before and after

Before: keys that somebody typed while a command was ending could be lost. A shell reads
single keys while it edits a command, and gives the terminal back to whole lines while the
command runs. Each such change dropped what was queued: a command typed a moment before
the prompt went missing, or only its first letters did, though the screen had shown them.

After: what is queued stays, as on Linux, and whoever reads next gets it.

## How it was found

CI's `test-ports` failed on x86-64 in three pull requests at the end of its tmux stage: the
test waits for tmux's `[exited]`, types `tmux ls; echo tmux-gone=$?`, and no such line
came. The first time I took it for tmux's server, which ends a moment after its client.
With ten seconds for that it failed again. A loop of the same stage on one machine failed
at the 22nd time, and the session's text showed it:

    [exited]
    tmux ls; echo tmux-gone=$?
    ~ #

The kernel had echoed the line before the shell's prompt was there, and the shell never got
it. tmux's server had ended as it should.

## The fault

`tty_set_termios` emptied the queue when `ICANON` changed. The queue holds lines with their
terminators in one mode and bare bytes in the other, and the page called dropping it "the
only honest option". It is what `TCSAFLUSH` asks for; BusyBox's shell and tmux ask for
`TCSANOW`, and Linux keeps the queue then.

## How it is done

`reshape` in `kernel/tty/tty.c` rewrites the queue in place, under the terminal's lock:

- To single keys: the lines without their `^D` marks, then the line under edit. (Linux gives a NUL for the mark.)
- To lines: records at the newlines. What follows the last newline can be read at once, as
  after a `^D`. Linux makes one record of all of it; here a read still ends at a newline.
- A full queue has no room for that last mark: its last byte goes, and is counted.

`TCSETSF` still drops the queue, and so does the end of a session.

## Tests

- `tty-ldisc`: lines, a `^D` record and a line under edit across a change; bytes back into
  lines; there and back; a full queue.
- `lxpty`: the same through the system calls of a Linux program, with `TCSETSF` too. The
  same steps on Linux 6.18 give the same answers.
- `tools/type-ahead-probe.py`: `lxpty` on this kernel, and with `--old` on one that drops
  the queue, where it fails at the first line typed ahead.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 254.4 s, ARM64 385.7 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test` passes.
- `tools/type-ahead-probe.py`, on both architectures: `lxpty` passes, and with `--old` it fails at the first line typed ahead.
- The tmux stage of `test-ports`, 80 times on one x86-64 machine: each time the command typed after `[exited]` ran.
