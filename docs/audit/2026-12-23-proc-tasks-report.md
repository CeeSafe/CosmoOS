# A program's threads and memory by name (2026-12-23)

Backlog LX-41, and a defect in `/proc`'s listing found beside it.

## Why

- A debugger that attaches to a running program looks in `/proc/<pid>/task` for
  its other threads. `top -H`, `ps -L` and `htop` list them there, and glibc's
  `pthread_setname_np` writes `/proc/self/task/<tid>/comm` to name a thread that
  is not the caller. None of it existed.
- gdb turns address randomisation off so that a program is at the same place in
  each run, and was refused.
- **A listing of `/proc` had 256 processes at most.** `ps`, `top` and `pgrep`
  did not see the rest. It also kept its place by position in the process table,
  so for each process that ended between two reads, one that was still there was
  passed over: `pkill` could miss its target. Since the process limits were
  raised, a machine can well have more.

## What changed

- `/proc/<pid>/task/<tid>` and `/proc/thread-self`. `stat`, `status` and `comm`
  are the thread's, everything else is the process's.
- `comm` can be written by a thread of the process.
- `/proc/<pid>/mem`, for the process itself and for a tracer while the thread is
  stopped: whom `process_vm_readv` serves.
- `personality(ADDR_NO_RANDOMIZE)`.
- `/proc` and `task` are listed in the order of their numbers, an entry's place
  follows from its number, and all of them are told.

## Decisions

- **`mem` asks at every read, not at the open.** Linux ties the open file to the
  memory it had then. Here nothing holds another process's memory, so there is
  nothing to tie to, and a descriptor that outlives its right reads nothing.
- **A tracer only.** Linux lets a process that might trace another read its
  memory while it runs. That needs a walk of a live process's page tables by
  somebody else, which this kernel does nowhere.
- **A regular file may have the VFS's per-file hooks.** They were for devices
  and pipes. The two files that use them keep their position and pass by the page
  cache.

## Tests

- `test_procfs`: four new tests that say what is expected (threads, names,
  memory, and 5,000 processes listed a few at a time while others end), and the
  random walk goes through the new directories.
- `lxtask`, in every boot test: `threads`, `memory`, `layout`, `crowd`. It passes
  on Linux 6.18.
- `tools/proc-listing-probe.py` proves the listing against the one it replaces:
  with it, `crowd` fails.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 189.0 s, ARM64 236.7 s. `make host-test` passes.
- `tools/proc-listing-probe.py` passes, and shows the old listing with `--old`.
- The analyser has nothing new to say on either architecture.

## Gaps

- `/proc/<tid>` for a thread that is not its process's first does not resolve;
  on Linux it does, unlisted.
- A stopped thread that is traced shows `S`, not Linux's `t`.
- `children`, `smaps`, `syscall`, `wchan` and `personality` are not there.
