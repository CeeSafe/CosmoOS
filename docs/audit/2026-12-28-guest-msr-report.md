# MSR values that the CPU refuses, 2026-12-28

Branch `guest-msr-check`, from main `0ac2ad64`. Backlog VIRT-16. Scope: which values a guest may give the MSRs and the
XCR0 that the hypervisor's x86 backends load into the CPU. Found while VIRT-5 (a vCPU's whole state) was designed.
Why now: the owner chose VIRT-5 as the next unit, and it cannot be accepted without this. Its restore gives the kernel
these same MSRs from a record that the VM's owner wrote, so a bad record would stop the host in the same place.

## The defect (VIRT-16)

The VMX backend has no VMCS field for STAR, LSTAR, CSTAR, SFMASK, KERNEL_GS_BASE and TSC_AUX: it writes the guest's
values into the CPU before each entry (`vmx_be_vcpu_run`). `vcpu_emulate_msr` kept whatever a guest's WRMSR gave. A
value that the CPU refuses (an address that is not canonical, bits above 31 in SFMASK or TSC_AUX) was then a #GP in the
kernel, at an instruction with no fixup: a panic. Any guest's kernel could stop its host with one instruction.

The backend also took an XCR0 with a part of AVX-512 only, which XSETBV refuses in the same place; the SVM backend had
the whole rule.

## The decision

`msrValid` (`msr.cee`) says what the CPU takes, for both backends, before `arch_hv_vcpu_msr` keeps it; the guest gets
the #GP that a CPU gives it. An address is canonical at 48 bits, or at 57 on a CPU that has them (WRMSR goes by what the
CPU has, not by CR4.LA57). PAT, FS_BASE, GS_BASE and the SYSENTER addresses are checked with the others: a bad one failed
the VM's entry. `hv_xcr0_valid` is the one rule for XCR0, for both backends. XSETBV's index is ECX under VMX too, not RCX.

## Tests

- `hv-guest-msr` (`guest_msr.S`): eleven checks, each a value that is taken and one that is not, which must be one #GP
  and leave the first (TSC_AUX: only the bad one, VIRT-18). Its bad addresses are not canonical at 57 bits either.
- `tools/guest-msr-probe.py`, and `--old`, under Hyper-V with nested VT-x.

## Validation

- Hyper-V with nested VT-x on an Intel i7-8700B (`tools/guest-msr-probe.py`): fixed, every self-test passes; `--old`,
  the kernel panics with "unhandled exception 13 (#GP general protection)" in `hv-guest-msr`.
- `make ARCH=x86_64 BUILD=debug test` in QEMU (nested SVM): passed, 556 self-tests.
- `make ARCH=aarch64 BUILD=debug test`: passed, with the commit's first version; what changed after it is x86's alone.
- `make host-test`: passed. `check-docs.py` and the `cee-share.py` gate pass.
- Not run: the full matrix. The owner's rule for these units is the self-tests under Hyper-V and one QEMU boot test for
  what Hyper-V does not reach (SVM, AArch64).

## Review

An independent reading of the commit found no other value of a guest's or an owner's that the kernel loads unchecked.
It found that the test's first version would fail on a CPU with 57-bit addresses and checked PAT and XCR0 too little;
both are mended. It found two older defects, which are now VIRT-17 (EFER.LMA under VMX) and VIRT-18 (TSC_AUX under SVM).

## Gaps

- On SVM the TSC_AUX check passes whatever the rule is: that backend has no TSC_AUX (VIRT-18).
- Without AVX-512 on the host the check of its parts passes by the older rule. None of the test machines has it.
- Not run on a real CPU without a hypervisor under it.
