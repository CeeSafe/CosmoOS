# Swap

2026-12-23, branch `swap`. Backlog MEM-10 closed, MEM-14 opened, MEM-6 narrowed
to compression and deduplication.

## Before and after

| | Before | After |
|---|---|---|
| Programs that together need more memory than the machine has | one of them ends | what they use least goes to a disk, and comes back when it is used |
| `swapon`, `swapoff` | `ENOSYS` | Linux's, for a disk or partition that `mkswap` has written |
| `/proc/swaps`, `SwapTotal`, `VmSwap`, `sysinfo` | absent, or 0 | what is there |
| `mlock`, `mlockall` | accepted, with nothing to lock against | the program's memory stays |

## How it is done

The design is [memory's, section 10](../kernel/memory/design.md): a page is first
taken out of the page tables and kept, and written to the disk only if nobody
asked for it meanwhile. So the kernel needs no *accessed* bit, and no page table
format changed. `kernel/memory/swap.cee` holds all of it. The page fault, `munmap`,
`fork` and the memory limit call it from `vmm.c`.

Everything written is encrypted with a key that is made at `swapon` and never
leaves memory, whether or not the root filesystem is encrypted.

Four functions moved from C to CeeSafe with it (`process_space_usage`,
`vm_user_mapped_pages_sum`, `vm_user_region_count`, `vm_user_range_mapped`, now
`kernel/memory/spacelook.cee`).

## Defects found on the way

- A fault on a page that was set aside while the fault had no lock could map
  fresh zeros over it. The fault looks again after it has its frame.
- `swapd` ran without end when memory was low and nothing could go.
- The first program that `test_swap` took through a fault at an address inside a
  page read the wrong slot; the fault now rounds the address itself.
- A program could not use more swap than its own limit allowed, and that limit is
  three quarters of the machine's memory unless changed: `tools/swap-probe.py`
  found that a program that needs twice the memory still ended. The limit now
  counts what is in memory, as its description always said, and a program that
  reaches it has its own pages sent out to make place.

None of the four was ever in a release.

## What it does not do

- Swap to a file, shared memory and tmpfs, reading ahead, priorities (MEM-14).
- **There is no `mkswap` or `swapon` command yet.** They need block device
  nodes, which the next unit brings. Until then a Linux program that makes the
  calls can swap to a disk made elsewhere.
- It has not run on a physical machine or a slow disk.

## Validation

`test_swap` runs the whole of `swap.cee` over simulated page tables, disks and
programs. Six faults were put into it on purpose. It catches five; the sixth, a
word read twice, does no harm where it stands. `test_procfs` covers the new
files.

- Whole boots with four CPUs under QEMU: x86-64 280.9 s, ARM64 413.2 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test` passes. `tools/swap-probe.py`: 512 MiB on a 256 MiB machine fit with swap, and with `--old` they don't.
- The analyser has nothing new to say on either architecture.
