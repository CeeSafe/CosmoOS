# A masked processor answers a shootdown

2026-12-26, branch `masked-shootdown`, on `fork-window`. Backlog SMP-10.

## Before and after

Before: on x86-64 a processor answered a TLB shootdown in the interrupt alone. One whose
interrupts were masked for over a second stopped the kernel: `TLB shootdown ... acknowledged
by 2 of 3 CPUs`. After: it answers where it is, while it clears or copies a page, writes to the
console or waits for a spinlock. And the processors that wait no longer keep a sleeping one from waking, as they
did under QEMU.

## The fault

`fork-window` moved the clearing of many pages out from under the locks, and what is left
is one page at a time: a fault on new memory, a copy on write, a page of a file. Under QEMU
without hardware virtualization even one page took 1.03 s in one build of three. No other
processor can answer for this one, and the one that waits is right to give up on a
processor that is stuck: the two could not be told apart.

And a processor that waits with its interrupts masked for the lock which the slow one holds
was as silent as that one.

With both answered BusyBox was built three times more, a late answer only written to the
log. One shootdown still waited 1.07 s, 187 more than 50 ms. The processor that was late
was idle, had its interrupts on, and answered a sample at once. It had slept, and could not
wake: under QEMU without hardware virtualization a sleeping processor needs the emulator's
one global lock to take its interrupt, and `pause`, the hint of a processor that waits,
takes and gives back that same lock each time (`do_pause`, and the loop around
`tcg_cpus_exec`). The waiting processors did so a million times a second.

A small program was started again and again from six shells for a minute, on four
processors, beside ten busy processes on the host, three times each:

| | shootdowns over 50 ms | programs started |
|---|---|---|
| a hint at every look | 11, 15 and 15 | 532, 512 and 424 |
| a hint at every 128th look, after the first 128 | 0, 2 and 1 | 657, 587 and 611 |

Then two boots beside six busy processes on the host stopped, one of them with all of the above in. The watchdog of a
self-test had fired, and its report is written from the timer's interrupt: a line for each of 1300 threads that had
exited and waited for the reaper. Two processors had no tick for 8 s. The reaper, which frees their stacks, shot
down, and after a second gave up on the processor that wrote about them.

## The fix

[The design](../kernel/smp/design.md) §3, "With interrupts masked". A shootdown has a
number, and a processor's answer is the number that it answered, for the interrupt comes
all the same, later. The second that a shootdown waits is unchanged, and so is its report.

What could rely on masked interrupts to keep a translation alive was looked for: the page
tables are read under the space's lock, and an unmap edits them under it before it shoots
down (SMP8), so nothing does.

`arch_cpu_relax_long` is the wait of a shootdown and of a spinlock: past the first 128 looks
the hint comes only every 128th time. On hardware the reads between cost no more than a hint.
A waiter for a spinlock tries to take it only when it has seen it free.

The console answers after each line, whoever writes with interrupts masked. The report names 16 threads that have
exited and counts the rest.

## Tests

- `shootdown-masked`: a shootdown is over while another processor clears pages, while it writes
  to the console, and while it waits for a lock, with interrupts masked throughout.
- `tools/masked-shootdown-probe.py`: with `--old` the poll does nothing, and the first part fails.
- `lockup-sample` failed once beside another machine: a sample waits 5 ms for a processor, and on a busy host 2 of 100
  went unanswered, with the old wait and the new one alike. It and `lockup-sample-irqoff` ask up to ten times.
- `tools/tlb-shootdown-diag-probe.py`: a processor that does not answer is still reported.
- Whole boots with four CPUs under QEMU: x86-64 278.7 s, ARM64 355.5 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`; `tools/masked-shootdown-probe.py`, where `--old` fails `shootdown-masked` and nothing else; `tools/tlb-shootdown-diag-probe.py`.
- A boot beside six busy processes on the host, which had stopped the kernel in each of two boots, came to the end of its self-tests, with one such report of 1612 exited threads. Four tests that measure time failed under that load.
- The analyser has nothing new to say on either architecture.

## Gaps

- Other long work with interrupts masked still answers nobody: a small object that is
  cleared as it is allocated, a pipe's copy, one line that a console draws.
