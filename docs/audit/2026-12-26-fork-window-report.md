# Pages are cleared before the locks

2026-12-26, branch `fork-window`. Backlog MEM-18.

## Before and after

Before: on four processors under QEMU, an installed CosmoOS that built BusyBox with GNU make
stopped after three to five minutes in six of eight builds: `TLB shootdown ... acknowledged
by 2 of 3 CPUs`. After: three such builds of three ran to their end, in 10 to 11 minutes.
(For these the kernel wrote a late answer to its log in place of stopping. One shootdown in
the three waited 1.03 s, for a processor that cleared a single page: `masked-shootdown`, the
unit after this one, is about that.)

## The fault

`vm_space_fork` copies the parent's page tables with both spaces' locks held and interrupts
off. Each table that the child needs was allocated and cleared there, one by one as the copy
came to it. `vm_kernel_alloc` did the same with the pages of a populated region: a thread's
stack, and the 49 pages that hold a new program's arguments, for each `execve`. So did a
populated region of a user space. A processor that masks its interrupts for over a second is
one that a TLB shootdown gives up on, and the kernel stops.

On a real processor clearing a page takes under a microsecond. QEMU without hardware
virtualization is slower at one thing: each store to a page of which it has translated code
looks through all of that code. The pages of a program that is gone are such pages, and
builds end thousands of programs. [The record](../testing/flakes.md) has what the processors
and QEMU's threads were doing.

These four were found by counting. For two minutes of a build, every page that was cleared or
copied with interrupts off was counted with its callers. The fork was fixed by then; the program's
arguments led the list with 27,979 pages of some 80,000. All the others are one page at a
time.

## The fix

`pages_clear` puts cleared pages on a list, before a lock is taken; `page_cleared_take` takes
one off it under the lock (`kernel/memory/mmutables.cee`, for both architectures). A
populated region takes its pages from there. A space counts its page tables, and a fork sets
as many aside for the child. What is not needed is given back. Without memory for all of
them, a fork makes the tables as it needs them and a populated region fails, both as before.
The second that a shootdown waits is unchanged.

## Tests

- `vm-fork`: none of the child's tables was cleared under the locks, and none is left over.
- `vm-populate`: of three populated regions' 192 pages, fewer than 64 are cleared with
  interrupts off (`pmm_stats.cleared_masked`), and all are zero.
- `tools/fork-window-probe.py`: with `--old` both clear under the locks, and both tests fail.
- Whole boots with four CPUs under QEMU: x86-64 269.0 s, ARM64 342.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`; `tools/fork-window-probe.py` on both, where `--old` fails `vm-fork` and `vm-populate` and nothing else.
- The analyser has nothing new to say on either architecture.

## Gaps

- The page table entries themselves are still copied with interrupts off, for as long as the
  parent has pages (`docs/kernel/memory/design.md` 8.5).
- A page fault still clears a page and up to three tables under the space's lock, and a pipe
  copies up to a page under its own.
