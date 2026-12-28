# A vCPU's whole state, 2026-12-28

Branch `vcpu-state`, from main after `guest-star`. Backlog VIRT-5, for x86. Scope: two system calls with which a VM engine
saves a guest and restores it into a new VM. The engine's own suspend, and the devices' state, are not CosmoOS's.

## What was missing

`SYS_vcpu_regs` gives the registers an owner works with. An engine could not save the FPU's registers, XCR0, the MSRs,
the MTRRs, the debug registers, an event cut short, the local APIC with its timers and the SynIC, or the guest's TSC.

## The decisions

- Records of 64-bit words, opaque to their owner and versioned, not a structure in the UAPI.
- A record is checked whole and then taken, or refused and nothing changed. The kernel loads parts of it into the CPU
  itself (WRMSR, XSETBV, XRSTOR), and the owner is not trusted: the checks are those a guest's own instructions have
  (VIRT-16).
- The guest's TSC goes on from where it was, by an offset that is one for the VM. VMX uses TSC offsetting for it.
- Another host is refused unless its CPU has every feature that a guest is shown, and the same TSC rate within 250 in a
  million.
- No new C: the register check that both backends had becomes one in CeeSafe, and so does `sys_vcpu_irq`.

Design: `docs/kernel-services/virtualization/design.md`, "A vCPU's whole state".

## Older defects that this mends

- Under SVM `SYS_vcpu_regs` gave SS's own DPL, and a set takes the privilege level from there. AMD's SYSRET changes the
  level and not SS, so a guest saved in user mode after one could go on in kernel mode. The level is now read from where
  the CPU keeps it.
- Under VMX a failed entry was taken for a launch, after which the vCPU could not be entered again. That did not matter
  while such a vCPU was dead for good; a restored state can bring it back.
- Under SVM, in QEMU, a refused VMRUN writes the host's own values into the VMCB and clears V_INTR_MASKING. A good state
  given to that vCPU then ran with the host CPU's interrupts off, for seconds. The bit is now set before every entry.
- A segment base that is not canonical was taken, and SVM's VMLOAD puts it into the CPU. It is refused.
- `vcpu_create` left a vCPU's APIC behind when its index was taken.

## Tests

- `hv-guest-state` (`guest_state.S`): a guest saved in the middle of an IN, its VM made again, and restored.
- `hv-state-refused`: records that no guest has, and that no accepted one stops the host.

Both call the kernel's functions; there is nothing on main for them to fail on, since the calls are new.

The tests found three defects that the review by reading had not: a STAR that stopped the host (VIRT-21, its own unit),
the interrupts above, and the vector last offered to the guest, which VMX's part of the record had and a restore did not.

## Validation

- Hyper-V with nested VT-x on an Intel i7-8700B: every self-test passes (558), `hv-guest-state` in 348 ms and
  `hv-state-refused` in 2.4 s.
- `make BUILD=debug test` in QEMU for x86-64 (nested SVM) and AArch64: passed. `make host-test`: passed.
- These ran on VIRT-21's branch before its merge; main has the same code since (its last commit changed no generated C).
- `check-docs.py` and the `cee-share.py` gate pass.
- Not run: the full matrix, by the owner's rule for these units.

## Review

An independent reading found no accepted record that faults or hangs the host, gives away its memory or reaches another
VM. It found the SVM privilege level, the failed launch, features missing from the comparison of hosts, MXCSR's MM bit
refused, a wrong errno and an order of saving that was not said; all are mended. It also found the tests too weak: they
now check that a refused record changes nothing, that the timer fires when it is due and not before, and the APIC's words.

## Gaps

- Not tested: a guest in protected or long mode, at CPL 3 (so the SVM mend above has no test), with PAE paging, with an
  INS or MMIO read half answered, and a second vCPU; the calls' handles, rights and copies. The engine's suspend will use
  them.
- Not tested: a restore on another host.
- SVM keeps no DR0-DR3 (VIRT-19). PDPTEs on a CR0 write under VMX, by reading only (VIRT-20). AArch64 has none of this.
- SVM ran in QEMU only. There a vCPU whose entry was refused shows the host's RIP to its owner (`SYS_vcpu_regs`);
  whether a CPU does so is not known.
