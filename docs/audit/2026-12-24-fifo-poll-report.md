# A named pipe's first message

2026-12-24, branch `fifo-poll`. Backlog VFS-17.

## Before and after

Before: a program that opened a named pipe with `O_NONBLOCK` before anybody wrote to it, and
then polled for the first message, was told at once that the pipe was ready and closed. crun
waits that way for `crun start`: it read an empty message and started the container before it
was asked to.

After: poll says nothing until a writer has come. A writer that came and went without
writing still shows as the end of the file.

## Cause

`fifo_ready` asked only whether a writer is there now. Between the open and the first writer
the answer is no, which is the same as after the last one. Linux tells the two apart by
the count of the writers' opens that the reader's open remembers.

## What changed

- An open keeps whether a writer was there and the writers' generation of then.
  `fifo_ready` reports no hang-up while that generation has not moved.
- A `read` there still returns 0, as POSIX says.
- The self-test `ipc-fifo` and init's user-mode test had asked for the old answer. They ask
  for the new one.

## Validation

- `ipc-fifo`, init's user-mode test and `lxtest`, on both processors: before the first writer,
  with a writer there, with something to read, and after the last writer has gone.
- `tools/fifo-poll-probe.py` on x86-64 with four processors: with the old rule `ipc-fifo` fails at
  the first poll, and with the change it passes.
- crun in the system waits in `create` until `start`.
- Whole boots on four processors, all self-tests, the Linux tests and the shell's script: pass
  on x86-64 (231.5 s) and ARM64 (249.4 s).
- `make host-test`; `check-docs`; the static analyser on both processors, with nothing new;
  the C line count against `main` and v1.1.3: pass.
