# A range is free only when its pages are gone

2026-12-24, branch `unmap-claim`. Backlog MEM-15, invariant M57.

## Before and after

Before: a program with threads could crash at its start on a machine with more than one
processor. Podman, started from memory with nothing else running, did in 9 of 25 starts on
`main`: `fatal error: unexpected signal`, or a fault at a small address. A Go program that
uses the C library did in 15 of 40.

After: 30 starts of Podman and 60 of the Go program, no crash.

## Cause

`vm_user_unmap` took the regions of the range off the space's list, let go of the lock and
then took the pages down, 32 at a time with the lock released between. The range was free
from the first step on. Another thread's `mmap(NULL, ...)` was given it and wrote to the
old pages, which were still there, and the rest of the teardown took them. The C library
maps a new thread's stack and thread block that way, so a new thread found both of them
zero.

`MAP_FIXED` had the same fault once and was repaired by keeping the range claimed (M40).
`mremap` and `shmdt` were written after that rule. Plain `munmap` was not looked at again.

Reading the other holders of a claim showed a second fault. A file mapping whose place the
kernel chooses is on the list, claimed, before it is whole. It did not hold
`replace_lock`, so a `fork` on another thread could meet the claimed region, and asserts
that it never does: the machine halted. No program was seen to do it.

## What changed

- `vm_user_unmap` (`kernel/memory/vmm.c`) holds `replace_lock`, claims the regions, takes
  each one's pages down while it is still on the list, and unlinks it after. It waits for
  whoever else holds a claim now, where it answered `-EBUSY`.
- `map_file` holds `replace_lock` from the insert of a placed region until its claim is gone.
- M57 is the rule: whoever claims a region holds `replace_lock`, and a range is free only
  when its pages are gone.

An access to a range that another thread is unmapping is tried again until the region has
gone, and then faults as before. A `munmap` now waits for a `fork` of the same program.

`vm_user_map_anon`'s way back out of a failed `VM_REGION_POPULATED` map also unlinks before
its teardown. Only the program loader and the signal trampoline ask for that, in a space
that nothing runs yet, so it stays as it is.

## Validation

- `munmap-race`, the new self-test: a thread maps and unmaps a megabyte while another asks
  for the place that its teardown comes to last. No page of the last owner was there in any
  run. It takes 1.1 s on x86-64 and 4.4 s on ARM64.
- `tools/unmap-claim-probe.py` on x86-64 with four processors: `--old unmap` finds 152 old
  pages in 195 maps, `--old fork` ends in `vm_space_fork`'s assertion, and with the change
  215 maps find none and no call is refused.
- Podman from memory: 30 starts of 30. A Go program that uses the C library: 60 of 60.
- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (215.4 s) and ARM64 (282.7 s).
- `make host-test`; `check-docs`; the static analyser on both processors, with nothing new;
  the C line count against `main` and v1.1.3: pass.
