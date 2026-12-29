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
It has no test of its own; the same function is what a take rests on under SVM.

## Tests

- `hv-mem-changes` (`guest_changes.S`): the exact sets of known writes, then a copy that follows a guest writing at random on
  another CPU for 300 rounds by the sets alone. At the end it is the guest's memory.
- `vmmtest`: the calls as a program makes them, the refusals, and a set whose buffer cannot be written.
- `test_hv`, `test_vmx`: a leaf's right taken and given, under both formats.
- `tools/guest-changes-probe.py`: without the note of the kernel's writes, or without the flush, `hv-mem-changes` fails and
  nothing else does.

## Validation

