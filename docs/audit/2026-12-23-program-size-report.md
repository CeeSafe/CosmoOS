# Large programs, and limits by the memory there is, 2026-12-23

The fourth unit of the list of gaps the owner asked to have fixed on
2026-12-23. Not a roadmap milestone. Backlog MEM-11. It stands on the
`linux-devices` unit.

## Finding

- Exec and spawn read the whole program into kernel memory and refused one
  over 16 MiB with an `-ENOEXEC` that nothing logged. A static clang (79 to
  84 MB) and lld (47 to 50 MB) did not run, and every exec cost its file's
  size in memory and time.
- The first process's limits, which all others inherit, were constants: 2 GiB
  of addresses, 1 GiB or less of memory, 128 processes for a user and 1,024
  open files, on a machine of any size. A runtime that reserves addresses
  (Go, Java, a sanitizer) met the first, a server the last.

## What changed

| Change | Where |
|---|---|
| Only the ELF header, the program headers, the interpreter's path and the notes are read into the kernel | `kernel/process/execread.cee` (new), `spawn.c` |
| A segment that is written to is copied from the page cache into the process; a read-only one is mapped, as before | `kernel/process/elf.c` |
| The first process's limits, by the memory there is | `kernel/process/limits.cee` (new; the calls that read and set limits moved there from `process.c`) |
| Open files have a limit and a maximum, as on Linux | `limits.cee`, `compat/linux/lxident.cee` |
| A handle table of up to 65,536 slots; the search for a free one starts at the lowest that may be free | `kernel/object/handle.cee` |
| `/proc/self/fd`, `/dev/fd`, `close_range` and `poll` with as many | `procfs.cee`, `procmore.cee`, `lxio.cee`, `lxmore.cee`, `lxpoll.cee` |
| Address space that was never touched is given back a table at a time, not in 128 KiB steps with a TLB shootdown each | `kernel/memory/vmm.c` |
| `lxbig`, a Linux program run by rc.linux | `tests/linux/lxbig.c` |

## Proof

`lxbig` makes a program of 40 MiB, whose code is at its end, and runs it;
touches both ends of 8 GiB of addresses; opens 3,000 descriptors and polls
the last. The same binary passes on Linux (6.x, x86-64).

Its 8 GiB showed the third finding. `munmap` queried two million pages and shot
down 65,536 chunks for the two that were touched: on AArch64 under QEMU, with
four CPUs, that took minutes, and `test-smp4` ran out of its time.
`vm-teardown-absent` counts the shootdowns.

Real programs, on a release image installed to a disk (x86-64, 3 GiB, four CPUs,
under TCG), the files as Ubuntu 24.04 or their makers ship them:

| Program | Its file | What it did |
|---|---|---|
| GitHub's `gh` 2.89, Go | 40 MB | says its version |
| clang 19.1.1 and `ld.lld` | libraries of 129 and 70 MB | compile and link a program |
| `ceesafec` 0.95 | 17 MB | checks a source file |
| Node 22.24 | 125 MB | starts and runs JavaScript, then aborts where V8 first compiles some: it asks for memory that is writable and executable at once, which this kernel refuses everybody (W^X) |

The program that clang and lld made did not start: lld links one that is not
position-independent at 2 MiB, below the 4 MiB where a program's addresses began.
Both are units of their own, later.

## Not done

- A program file over 4 GiB is refused.
- The native `poll` still takes 1,024 entries at most; Linux's takes as many
  as a process may have files.
- `RLIMIT_AS` and the others keep one value for soft and hard.

## Validation

Under TCG:

| What | x86-64 | AArch64 |
|---|---|---|
| `make test-smp4` | PASS, 235.1 s | PASS, 296.5 s |
| the programs above | as said | not run |

`make host-test` and `check-docs` pass, and `cee-share`'s gate against
`f3364261`, `origin/main` and `linux-devices`. Real hardware has not run it.
