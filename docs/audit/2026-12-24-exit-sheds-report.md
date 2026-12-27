# A large program's end: the report (2026-12-24)

Branch `exit-sheds`. Backlog SMP-8. Found while containers ran: the kernel's log said now and
then that a program stood ready for one to four seconds "behind 'reaper'". On 2026-12-27 it ended a
boot of the pull request for a container's network (ARM64, `test-chaos`, on GitHub): `soft lockup:
cpu 0 running 'reaper' for 10000 ms`, while a few hundred small programs of `lxcgroup` ended at
once, each with its address space for the reaper to take down (`user_range_teardown`).

## Before and after

Before: when a program had ended, the reaper gave its memory back and closed its files. That is
one kernel thread for the whole machine, before every program in the order in which threads run.
While it was at a large program's pages, nothing else ran on its processor, and every other end
of a thread waited.

After: the program's own last thread does it, before it goes. It is one of many then, takes
turns with the others, and two programs that end do so side by side.

Measured on x86-64 in QEMU (emulated, 2 processors, 1.5 GB) with a program of 300 MB that ends
beside four threads that never rest, three rounds each:

| | before | after |
|---|---|---|
| the longest that one of the four stood still | 1,111, 1,074 and 1,055 ms | 29, 25 and 32 ms |
| from the end to the parent's `wait` | 1,101, 1,066 and 1,039 ms | 3,551, 3,535 and 3,594 ms |

The second line is the price of taking turns: the program that ends gets its share of two
processors that six threads want.

## What changed

- `process_shed` in `kernel/process/process.c`: the address space, the program's file, the
  handles and the working directory go, in the order they did, before anyone can learn of the
  end. The last thread to leave waits until the others are released, since one of them may stand
  on the same address space still; `exec` waits so too.
- A thread whose process has no space runs on the kernel's own tables
  (`kernel/arch/*/context.c`).
- The reaper does the same for a process that never had a thread run, and finds nothing to do
  for all others.

## What it could change for programs

- Closing a file on the way out runs with the program's own rights now, as `close` does, and not
  with the kernel's.
- What waits in a close and can be interrupted by a signal is, at the end of a program that was
  killed. Linux does the same.

## Tests

- `process-user` asks after its many programs how often the reaper found memory to give back:
  never. `exit-space-order`, `elf-txtbsy` and the lock test hold the order (P34, P40).
- `tools/exit-sheds-probe.py`: with `--old` that test fails.

## Validation

- With the part above it, a container's network: whole boots with four processors under QEMU
  (x86-64 217.2 s, ARM64 281.1 s) and under the migrator that moves threads about (`test-chaos`,
  x86-64 222.0 s, ARM64 285.9 s). On that slower host the time limits of the self-tests and of the
  boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `tools/exit-sheds-probe.py` and `tools/exit-handles-probe.py`, both modes, x86-64, on
  2026-12-24: as they should.
- The host tests; the analyser on both architectures: nothing new.
