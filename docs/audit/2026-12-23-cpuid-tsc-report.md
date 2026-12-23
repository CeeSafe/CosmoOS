# VIRT-14: a guest is told its TSC's rate, 2026-12-23

Asked for by the owner on 2026-12-23, for CeeVM's host agent on CosmoOS
(CeeVM `research/FLEET-PLAN.md`, F4 step 5): a virtual machine that the
agent makes starts a Linux from a CD through OVMF and GRUB, and under
Hyper-V that Linux stopped in its first second. Not a roadmap milestone:
a backlog item, VIRT-14, opened and closed by this unit.

## Scope and baseline

Baseline: main at `a6a1da5f`. One source file,
`kernel-services/virtualization/cpuid.cee` (CeeSafe; no C added), its
self-test (`tests/hv/x86_64/guest_leaves.S`,
`kernel-services/virtualization/hvtest_x86.cee`), a probe, and the
documents. x86-64 only: AArch64 has no CPUID.

## The defect

A guest's highest basic CPUID leaf was at most 0xD, so no guest saw leaf
0x15, the TSC's rate. A Linux that a boot loader starts has no rate on
its command line (CeeVM's direct boot gives it one, which is why that
path worked) and measures the TSC against the PIT, then the HPET or the
ACPI timer. Each read is an exit to the VM's owner. Under a nested
hypervisor an exit takes longer than Linux allows (it wants an HPET read
inside 131072 TSC cycles, about 45 µs at 2.9 GHz), and it finds no rate:

    tsc: Unable to calibrate against PIT
    tsc: HPET/PMTIMER calibration failed
    tsc: Marking TSC unstable due to could not calculate TSC khz

With no rate it measures the local APIC timer against a timer tick, and
cosmoengine's PC has no 8259 PIC, so Linux takes no interrupt 0 ("Failed
to register legacy timer interrupt") and waits for `jiffies` for ever.
Seen 2026-12-22 on the Mac mini under Hyper-V (nested VT-x): Alpine's
x86-64 "virt" ISO, started by OVMF and GRUB, stopped there, in each of
the two runs made without this change.

Tried first in the engine and taken out: an 8259 PIC. Linux then takes
interrupt 0 and tests it at its own 1000 ticks a second, which an HPET
whose interrupt is raised only when the vCPU leaves the guest (the host's
250 ticks a second) fails, with a panic ("IO-APIC + timer doesn't
work!"). That would stop a Linux on a host without Hyper-V under it too.

## Decision

On an Intel host whose TSC runs at one rate, tell the guest the rate, in
the leaf made for it:

- `statesTsc`: "GenuineIntel", the host's own leaves reaching 0xD (so
  that no leaf below 0xD is the host's to answer and absent), and a
  constant TSC by the host's invariant-TSC bit or by Hyper-V stating the
  frequency, which is what leaf 0x80000007 already goes by.
- The highest basic leaf is then 0x15. Leaf 0x15: ECX 1000000000, the
  "crystal", which is the local APIC timer's rate (`vlapic.cee` counts
  nanoseconds), because Linux takes that timer's rate from it where it
  does not use the TSC deadline; EBX / EAX the TSC's rate over it.
- The rate is `arch_clock_hz`: what CosmoOS keeps time by, what the
  guest's TSC-deadline timer is armed by, and what its Hyper-V frequency
  MSR (0x40000022) has always answered. The three now agree by
  construction.
- EBX is at most 4294: Linux computes `crystal_khz * ebx / eax` in 32
  bits, and 1000000 x 4294 is the most that fits. `tscRatio` finds the
  closest fraction with both numbers at most 4294, by adding, with no
  division a step. Against a brute-force search over 3000 rates between
  0.8 and 5 GHz it gives the same fraction every time; the error is 0
  for a whole number of MHz up to 4294, at most 114 in a million (a rate
  357 kHz beside a whole GHz), and 0.13 in a million at the median.
- Leaves 0xE to 0x14 are empty there. The host's own describe resource
  monitoring and allocation, SGX and processor trace, none of which a
  guest has, and with a highest leaf of 0xD no guest asked for them.
- Not on an AMD host: Linux reads leaf 0x15 on Intel's processors only,
  so the leaf would change what an AMD host's guests see for nothing.

## What the tests check

- `hv-guest-leaves` decides from the host's own CPUID leaves and clock
  (not from `cpuid.cee`) whether this host is to tell its guests, says
  so in the log, and requires the guest's `F` there and its `f` on any
  other host.
- The guest (`guest_leaves.S`), where leaf 0 says 0x15: leaf 0x14 is
  empty; leaf 0x15 has a denominator, a numerator of at most 4294, the
  1 GHz crystal and EDX 0; the crystal is the rate MSR 0x40000023 states
  for the local APIC timer; and 1000000 x EBX / EAX, Linux's own sum, is
  within 1 in 4096 of the kHz MSR 0x40000022 states for the TSC.
- `tools/cpuid-tsc-probe.py` boots under Hyper-V, because QEMU's
  emulation is no such host (its nested virtualization is AMD's).
  `--old` reverses the fix's change to `cpuid.cee` and passes when
  `hv-guest-leaves` alone fails, for the missing leaf.

## Not done

- A Windows guest was not started with this. It takes its clock from the
  Hyper-V interface's TSC page and frequency MSRs, which are unchanged,
  but the leaf is new to it too.
- An Intel host with no hypervisor under it: there the rate is the one
  measured against the PIT at boot, and the path was not run.
- An AMD host's guests are told nothing, and a Linux there measures as
  before. A leaf Linux would read there is a hypervisor's own, and
  CosmoOS's vendor leaf has none.
- The probe does not run under QEMU or on AArch64: the rule's "both
  architectures" cannot hold for a CPUID leaf.
- Leaf 0x16 (the processor's base frequency in MHz) is not given.

## Validation

No full matrix and no wait for branch CI, by the owner's standing word
for this repository (2026-12-09: the matrix takes too long and CI's
runners are overwhelmed; test under Hyper-V instead). What ran, on this
branch:

On the Mac mini under Hyper-V with nested VT-x (an Intel host, 2 CPUs),
built there, 2026-12-23:

- `tools/hyperv-vmx-run.sh`: 541 self-tests PASS, backend vmx, the 24
  hv-* self-tests ok; `timer: Hyper-V states TSC 3192001850 Hz`;
  `hv-leaves: this host's guests are told their TSC's rate (CPUID leaf
  0x15)`; `hv-guest-leaves ... ok`.
- `tools/cpuid-tsc-probe.py`: PASS. `--old`: PASS, with
  `hv-leaves: console "MVNASfTR", expected "MVNASFTR"` and
  `hv-guest-leaves ... FAIL: the guest printed something else`, the only
  failed self-test.
- CeeVM's host test (`tools/cosmoos-image.py --host`, the image built on
  a Mac from this branch): a VM that `ceevmd` makes starts Alpine's ISO
  through OVMF and GRUB and comes to `localhost login:`; the VM is then
  stopped and deleted, `HOST: PASS`. With main's kernel the same run
  stops at the three `tsc:` lines above.

On an Apple silicon Mac under QEMU, 2026-12-23:

- `make ARCH=x86_64 BUILD=debug QEMU_SMP=1 test`: PASS, 541 self-tests;
  `hv-leaves: this host's guests are not told their TSC's rate`.
- `make ARCH=aarch64 BUILD=debug QEMU_SMP=1 test`: PASS, 531 self-tests.
- `make cee-check` and `make check-docs`: PASS.
- `scripts/cee-share.py --gate origin/main`: no tree has more C.
