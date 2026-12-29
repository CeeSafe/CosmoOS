# Which pages of a guest's memory changed, 2026-12-29

Branch `vmm-dirty-pages`, from main `9c245b54`. Backlog VIRT-4, its first half, for x86. Scope: a system call that says which
pages of a VM's memory changed since it was last asked. The copying of a running guest to another host is its engine's.

## What was missing

An engine that moves a running guest copies its memory while it runs, and then again what changed meanwhile. It could not
learn what changed, and comparing all of the memory is as slow as copying it.

## The decisions

- One call, `SYS_vm_mem_changes`, with three operations: start, take, stop. A take gives the set and starts it again.
- Write protection, not the CPU's dirty bits: it works the same under EPT and NPT and on a CPU without EPT's A/D bits,
  and a take reads only the set and not every leaf. It costs an exit for the first write to a page in a round.
- The leaf says why it may not be written (bit 11, free to software in both formats), so that a page its owner made
  read-only still exits to its owner.
- The kernel's writes into the guest count. The owner's through its own mapping do not: the kernel does not see them.
- No new C. `svm_npt.c` and `vmx_ept.c` were one builder written twice; `nested.cee` is both. The two SPI calls of
  `hvsys.c` moved to `msi.cee`.

Design: `docs/kernel-services/virtualization/design.md`, "Changed pages"; invariant V20.

## An older defect that this mends

Under SVM an unmap returned while another vCPU could still be in the guest with the old translation, and the pages were
then given back. VMX sends INVEPT for this. SVM now makes each CPU the VM ran on leave the guest first. Found by reading.
`hv-mem-unmap` (`guest_unmap.S`) is its test: a guest counts in a page on another CPU while the page is taken away, and the
count must stand still from the call's return on. `tools/guest-changes-probe.py --old unmap` shows that it fails without the mend.

Under SVM an INT, INT3 or INTO whose delivery an exit cut short was injected with RIP still at the instruction, so that it
ran twice. A log makes such exits common: the push is the first write to the stack's page. It now runs again instead.

## Tests

- `hv-mem-changes` (`guest_changes.S`): the exact sets of known writes, then a copy that follows a guest writing at random on
  another CPU for 300 rounds by the sets alone. At the end it is the guest's memory.
- `vmmtest`: the calls as a program makes them, the refusals, and a set whose buffer cannot be written.
- `test_hv`, `test_vmx`: a leaf's right taken and given, under both formats.
- `tools/guest-changes-probe.py`: without the note of the kernel's writes, or without the flush, `hv-mem-changes` fails and
  nothing else does.

## Validation

With ceesafec 0.95.134, on this branch:

- Hyper-V with nested VT-x on an Intel i7-8700B: every self-test passes (561). `hv-mem-changes` followed the guest for 300 rounds
  and 4720 pages, none stale at the end.
- `make BUILD=debug test` in QEMU for x86-64 (nested SVM), with one CPU and two, and for AArch64: passed. `make host-test`:
  passed. `make analyze`: clean.
- Proofs that `hv-mem-changes` can fail: without the flush under Hyper-V; without the note of the kernel's writes, and with an INT
  injected, in QEMU. In each it alone failed. Without the flush it passes in QEMU, whose CPUs show no stale right.
- After the runs on VT-x a constant's declaration changed, so that AArch64 builds; x86's value is the same.
- Not run: the full matrix, by the owner's rule for these units.

## Review

An independent reading found no race between a take, a fault and the flush. It found the software interrupt above, and that a
write at a guest-physical address above 48 bits was taken for the page 48 bits below: that page could then be written and was
in no set. Both are mended and in `hv-mem-changes`.

## Gaps

- One log for a VM. A file's page given at two guest addresses is noted at the one written.
- A start and a stop hold the VM's lock for a walk of all its memory.
- SVM ran in QEMU only. AArch64 has no log.
- `hv-mem-changes` has no guest with paging; the page walker's writes of accessed and dirty bits are tested by CeeVM's engine
  with a Linux guest, not here.
