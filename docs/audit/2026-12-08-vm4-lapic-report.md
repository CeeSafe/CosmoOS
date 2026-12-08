# Roadmap 2.0 VM4, second PR: the guest's local APIC in the kernel, 2026-12-08

VM4 is the x86 guest platform, split as the owner chose on 2026-12-07:
the guest's local APIC and its TSC-deadline timer in the kernel, in
CeeSafe, the IOAPIC, PIT, HPET, RTC and ACPI tables in CeeVM's engine.
#559 made x86 MMIO exits described, so a kernel device can take them;
this PR is the device: a local APIC per vCPU, for a VM that asks for it.

## Scope and baseline

Branch `vm4-lapic` from main at `3e45b973` (#559). The design is
`design.md`'s "The x86 guest platform", §3, written before the code.
New code is CeeSafe.

## What was added

| Piece | Where |
|---|---|
| `SYS_vm_irqchip` (118): before the first vCPU, each vCPU made after it gets an APIC; `-EBUSY` once one exists, `-ENOTSUP` off x86 | `vlapic.cee`, `native.cee`, `syscall.h` |
| The APIC's state (ID, APIC_BASE, TPR, SVR, LDR, DFR, ESR, ICR, six LVTs, the timer, IRR/ISR/TMR), under the vCPU's `irq_lock`; the host timer and the halt queue in `struct vcpu` | `vlapic.cee`, `kernel/hv.h` |
| xAPIC: the page at 0xFEE00000, claimed in the run loop for the vCPU that touches it, before the VM's devices; 32-bit register accesses | `vlapic.cee` (`vlapic_mmio`), `vcpu.c` |
| x2APIC: MSRs 0x800-0x8FF once APIC_BASE.EXTD is set (the 64-bit ICR, SELF_IPI, read-only and write-only registers #GP), APIC_BASE's legal transitions, TSC_DEADLINE | `vlapic.cee` (`vlapic_msr`), `msr.cee` |
| Delivery: injections and MSIs set IRR; the offer is the highest vector above PPR while SVR enables the APIC; the guest's acceptance moves it to ISR; EOI clears the highest ISR bit | `vlapic.cee`, `vintr.cee` |
| The timer: one-shot and periodic at 1 GHz over the divide configuration, the current count computed from the start; TSC-deadline at the host TSC's rate; the callback requests the LVT's vector, re-arms a periodic timer, wakes and nudges the vCPU | `vlapic.cee` |
| HLT waits in the kernel until there is something to offer, the owner's stop (seen within 10 ms) or a kill | `vlapic.cee` (`vlapic_halt`), `vcpu.c` |
| IPIs: fixed and lowest-priority, physical, logical (flat, cluster, x2APIC cluster) and the shorthands, delivered after the sender's lock is dropped | `vlapic.cee` |
| CPUID 1: APIC, x2APIC and TSC-deadline for a vCPU with an APIC | `cpuid.cee` |

A VM without the irqchip keeps the flat pending set: every existing
self-test and `vmmtest` runs as before.

Booting Linux in CeeVM's engine on this branch (VM4's acceptance, in
QEMU: Alpine's 7.3.7-virt kernel to a shell on hvc0 over virtio-pci)
needed four more changes, each its own commit:

| Change | Why | Where |
|---|---|---|
| `COSMO_MOUNT_NOBUDGET`: a ramfs mount with no page budget | the engine sizes its guest's memory file past the 64 MiB a ramfs mount may cache (`ENOSPC`) | uapi `syscall.h`, `vfs.h`, `mount.cee`, `ramfs.cee` |
| CPUID 1 hides MCE and MCA | no vCPU has the machine-check MSRs Linux reads when it sees them | `cpuid.cee` |
| x86 `/proc/cpuinfo` says `cpu MHz`, the TSC's measured rate | under nested TCG every reference read is an exit slower than Linux's calibration allows; the engine passes the rate as `tsc_early_khz` | `kernel/arch/x86_64/cpu.c` |
| The APIC timer cancels a pending host timer before re-arming it | Linux writes a new TSC deadline while one is pending: `timer_start: timer ... is already pending` panicked the kernel. `hv-guest-lapic` now writes a far deadline, then a near one | `vlapic.cee`, `guest_lapic.S` |

The same boot under Hyper-V's nested VT-x (the mini, an i7-8700B) found
five defects that predate VM4, four in the VMX backend and one in CPUID.
Each stopped Linux, and the first stopped `hv-guest-lapic` (a VMX run of
the matrix's commit failed it, 1 of 539: the first guest in the suite to
load its own GDT):

| Defect | What it did | Fix |
|---|---|---|
| Descriptor-table exiting, its exits answered with #UD | a guest's first LGDT was #UD and, with no IDT yet, a triple fault | not enabled: LGDT, LIDT, LLDT and LTR are the guest's, as on SVM |
| INVLPG exiting, with no handler | Linux's first INVLPG ended the run as a failure | not enabled: under EPT the guest's translations are its own |
| INVPCID not enabled | #UD in Linux's early TLB flush, silently | enabled when the CPU has the control, as RDTSCP is |
| STAR, LSTAR, CSTAR, SFMASK and KERNEL_GS_BASE kept but never put in the CPU | the guest's first SYSCALL entered CosmoOS's own entry point (CS 8); Linux double-faulted | swapped in around each run with interrupts off, read back after |
| CPUID 0xD sub-leaves 2-63 all zeros while sub-leaf 0 offered AVX state | Linux's XSAVE consistency check failed, then a NULL fpstate | the host's sub-leaf for each component the host keeps for the guest |

And CPUID now hides the speculation controls (leaf 7 EDX bits 26-31,
leaf 0x80000008's AMD equivalents): no vCPU has SPEC_CTRL, PRED_CMD,
FLUSH_CMD or the capability MSRs, and Linux writes PRED_CMD with no
fault handler. QEMU's nested SVM, with only x87 and SSE state and an AMD
CPU, meets none of these.

The branch was rebased onto `1638f83f` (#561) before its final matrix,
then onto `ad27447d` (#563, ports outside the hypervisor) before merging.

## Tests

`hv-guest-lapic` (`hvtest_x86.cee`, `guest_lapic.S`; `testing.md`): the
irqchip's `-EBUSY` after a vCPU; a 32-bit guest with its own GDT and IDT
checks the xAPIC's ID, version and CPUID bits, TPR holding a self-IPI in
IRR and releasing it, a one-shot timer and a TSC-deadline timer each
waking it from a halt in the kernel, the current count, x2APIC mode,
both EOIs, and an MSI its owner sends.

Its first run failed at the guest's `cmpl $0, 0xFEE00020`: a compare
with memory is not a form #559 decodes, so the access went to the owner.
That is the decoder's documented boundary (Linux's APIC accessors are
MOVs); the guest now loads the register with a MOV first.

## Results

The mini (i7-8700B, Windows 11, WSL Debian 13 with CI's toolchain), at
`b626e56d` (the branch on `1638f83f`, code as merged):

- `MATRIX_JOBS=12 sh scripts/matrix.sh`: **PASS**, every step: the four
  builds per architecture, `cee-check`, host tests, fuzzing and static
  analysis on both, and the debug boots (SMP 1, 2 and 4, `smp2`, chaos,
  harness retry) and release boots on x86-64 and AArch64.
- `tools/hyperv-vmx-run.sh` (Hyper-V, nested VT-x): `SELFTEST: PASS (539
  tests)`, `hv-guest-lapic` and `hv-guest-mmio` among them. Before the
  VMX fixes the same run failed `hv-guest-lapic` (1 of 539).
- VM4's acceptance on the VMX host: CeeVM's image (`tools/cosmoos-image.py
  --linux`, built against this branch) under Hyper-V boots Alpine's
  7.3.7-virt in cosmoengine to its shell on hvc0 over virtio-pci, which
  answers `busybox uname -sm` with `Linux x86_64`. In QEMU (TCG, nested
  SVM) the same image passes CeeVM's `tools/test-cosmoos.py --linux`.

After the rebase onto `ad27447d` (a history-file conflict only): the
x86-64 debug boot passes on the Mac (`boot-test: PASS in 180.8s`, 539
self-tests), and the CeeSafe gate passes. CeeVM's QEMU Linux test, re-run
on that commit because the CPUID changes apply under SVM too, passed on
its second run (530 s); its first panicked on the TLB shootdown deadline
with the Mac's load average at 118 (`flakes.md`, recorded there).

## The CeeSafe rule's offset

This PR's C: in `kernel/`, `struct vcpu`'s three APIC fields and two
includes, `struct vm`'s `irqchip`, the system call's number, the
self-test's table entry and prototype; in `kernel-services/`, the run
loop's APIC calls, `vlapic_create`/`vlapic_destroy` in a vCPU's
lifetime and five prototypes. Offset by two ports, the same exports and
behaviour:

- `vcpu_emulate_cpuid` (`vcpu.c`) becomes `cpuid.cee`, with the APIC's
  CPUID bits; `kernel-services/`: 7793 -> 7728 lines of C.
- `kernel/core/utsns.c` (the uts namespace) becomes `utsns.cee`, its
  boot namespace a static C record as before. The `utsns` self-test
  passes.

On `ad27447d`, with the VMX fixes (`vmx.c` grows by the
SYSCALL MSRs' swap and INVPCID, less the two exiting controls) and the cpu
MHz change (-2): `kernel/` 88873 -> 88802, `kernel-services/` 7793 ->
7728 lines of C to convert.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- The EOI of a level-triggered vector (TMR set) is not yet reported to
  the owner for its IOAPIC; MSIs are edge-triggered. VM4's next PR, with
  the engine's IOAPIC and what Linux needs.
- INIT, SIPI and NMI IPIs set ESR's send-illegal bit: more than one vCPU
  booting is VM1's.
- APIC base relocation, LINT0/LINT1 delivery, the thermal and PMC LVTs
  and logical destinations for MSIs are kept as registers and never act.
