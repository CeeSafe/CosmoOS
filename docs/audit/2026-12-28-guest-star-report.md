# A STAR that the CPU refuses, 2026-12-28

Branch `guest-star`, from main `bdb2edf4`. Backlog VIRT-21. Scope: what `2026-12-28-guest-msr-report.md` missed.

## The defect

VIRT-16's fix gave the MSRs that the VMX backend loads into the CPU a rule each, but for STAR, which was thought to take
any value. An Intel CPU refuses a STAR with a bit of its low half set. A guest that wrote one, or a restored state with
one, was a #GP in the kernel and a panic. `hv-state-refused` (VIRT-5, not in main yet) found it under Hyper-V, with a
record whose words are all ones; that report's review by reading had not.

Measured there, each bit of the host's own value flipped in turn (Intel i7-8700B, nested VT-x): STAR refuses bits 0 to
31 and no other, SFMASK and TSC_AUX bits 32 to 63 and no other, LSTAR what is not canonical.

## The decision

- `msrValid` refuses such a STAR on an Intel host. AMD's CPUs have a use for the low half, and take it.
- The rules are what a guest sees; they are no longer what the host's life hangs on. `x86_wrmsr_try` writes an MSR and
  says whether the CPU took it: `x86_trap_dispatch` goes on from a #GP at that one instruction. The VMX backend loads a
  guest's MSRs with it, and one that is refused is a failed entry: that vCPU is dead, its owner told (a FAIL exit whose
  `info2` is the MSR).
- No new C: the small functions that generic code asks a trap frame with go to CeeSafe (`trapframe.cee`).
- Not the exception table: its other user is the user copy, in which a #GP is a kernel bug that must stay a panic.

## Tests

- `hv-guest-msr`: the guest's STAR ("T"), and an `x86_wrmsr_try` that the CPU refuses.
- `tools/guest-msr-probe.py --star`, and `--old`, under Hyper-V with nested VT-x.

## Validation

- Hyper-V with nested VT-x on an Intel i7-8700B (`tools/guest-msr-probe.py --star`): fixed, every self-test passes;
  `--old`, the kernel panics with "unhandled exception 13 (#GP general protection)" in `hv-guest-msr`. After that run only
  the self-test's exemption for QEMU changed; with it the self-tests pass under Hyper-V again (556).
- `make BUILD=debug test` in QEMU for x86-64 (nested SVM, 556 self-tests) and AArch64: passed.
- `make host-test`: passed. `check-docs.py` and the `cee-share.py` gate pass.
- Not run: the full matrix, by the owner's rule for these units.

## Review

An independent reading found the recovery, the refused path and the moved accessors right. It asked for the MSR in the
failed entry's report, the self-test's own LSTAR put back if a CPU takes the bad one, the "T" check on a good value and
on bit 0, and a probe that does not take a boot without a backend for a pass; all are done.

## Gaps

- QEMU's emulated CPU takes an address that is not canonical, so there `x86_wrmsr_try` is only tried with a good one.
- The failed entry itself, a guest's MSR that the rules let through and the CPU does not, has no test: none is known.
- Whether an Intel CPU with no hypervisor under it refuses the same bits of STAR was not tested.
