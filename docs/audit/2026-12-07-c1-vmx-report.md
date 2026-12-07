# Roadmap 1.2 C1: the VMX backend executed, 2026-12-06 to 2026-12-07

Roadmap 1.2's C1 ("VMX executed"), taken by the owner as a single unit
(the roadmap allows it: "its C1 (VMX under KVM) and C2 (KASLR) could be
taken as single units later"). It absorbs VIRT-1, VIRT-2, VIRT-3 and
MEM-7.

## Scope and baseline

Branch `c1-vmx` from main at `ea055b5b` (#548's merge). The acceptance
asks for a CI job `vmx` under KVM. Neither GitHub's hosted runners nor
the owner's machines offer KVM with nested VT-x; the one Intel machine
is a laptop running Windows 11 with Hyper-V. The owner chose (2026-12-06)
to run the unit there, with recorded evidence and a script, in place of
the CI job; and, for VIRT-3, a kernel self-test with two vCPU threads in
place of a virtio device model under a guest OS (x86 has no virtual
LAPIC, so no SMP guest OS runs).

The host: MSI GE60 2PC, Intel Core i7-4700HQ (Haswell: VT-x with EPT and
unrestricted guest, VPID, PCID, INVPCID; no APICv), 12 GB. CosmoOS ran
as a Hyper-V generation 2 VM (Secure Boot off, 2 GB static, two vCPUs,
`-ExposeVirtualizationExtensions`, COM1 on a named pipe), built in WSL2
Ubuntu on the same laptop from the branch.

## What the first execution found

Each was found by a boot on the laptop, fixed, and is held by a guest
test or the boot itself.

| Found | Fix | Commit |
|---|---|---|
| Hyper-V's firmware fails `ExitBootServices` when the loader has typed memory with OS-defined types | the loader uses `EfiLoaderData` when the firmware vendor is Microsoft's | `1fbe702e` |
| TSC calibration read 646,500 Hz: generation 2 has no PIT | the TSC and APIC frequencies from Hyper-V's MSRs 0x40000022/0x40000023 when CPUID 0x40000003 offers them | `1fbe702e` |
| VMX self-check refused the guest: `CR0.PE`/`PG` are fixed-1 only without unrestricted guest | the guest's fixed-0 set leaves them out when unrestricted guest is on | `1fbe702e` |
| `hv-guest-spin` hung while `ACK_INTR_ON_EXIT` was set: that exit acknowledges the host's interrupt itself, and the kernel, which takes it with interrupts re-enabled after the exit, never saw it | the exit control is no longer set | `1fbe702e` |
| `hv-guest-cpuid` hung: the guests used VMMCALL, which is `#UD` on Intel | the guests use VMCALL on GenuineIntel | `1fbe702e` |
| Two vCPUs: a triple fault on an AP, the CPU writing a descriptor's accessed bit into the read-only trampoline page | the trampoline's GDT descriptors are marked accessed | `dabd642f` |
| A per-CPU panic: `skip_instruction` wrote the VMCS from a thread that could move | the interrupt shadow's end is written at the next entry | `a7243004` |
| `hv-guest-dr`: VM entry failed on an exception injected with an error code into a real-mode guest | no error code when `CR0.PE` is clear (both backends) | `ab4f2df8` |
| `hv-guest-string`'s paged guest stopped at its first `mov %eax, %cr0`: PE and PG were always in the CR0 guest/host mask, and nothing emulates a CR access | the mask is the bits the guest may not change | `e80bf6c6` |

## VIRT-2: guest fidelity

- MOV to and from DR0-DR7 is emulated (VMX); RDPMC is `#GP(0)` on both
  backends (SVM gains its intercept); WBINVD is a no-op; RDTSCP is
  passed through where CPUID offers it. `hv-guest-dr` (`11GWT`).
- The CPUID leaves a guest sees (highest leaf, VMX, MONITOR and SVM
  hidden, the vCPU's APIC id) and its TSC (monotonic, `IA32_TSC` agrees).
  `hv-guest-leaves` (`MVNASTR`).
- String I/O: one element at a time, through guest memory and rSI/rDI/
  rCX, the guest's own paging walked (none, 32-bit with PSE, PAE,
  4-level); elements for a kernel device are done in the kernel (up to
  4,096 a run), one for an unclaimed port exits to the owner (an INS
  completed on the next run); RIP passes the instruction after the last.
  Both backends report the address size and the OUTS segment (VMX: the
  instruction information when `VMX_BASIC[54]`; SVM: EXITINFO1).
  `hv-guest-string` (`STRbaxy`, and a 32-bit paged guest's `PAGE`). An
  address the guest's paging does not map is `#GP(0)`, not `#PF`.

## VIRT-3: two vCPUs at once

`hv-guest-smp-pio`: both vCPUs of one VM run the same guest, each writing
2,000 doublewords to one kernel device model's port (its index, its own
iteration count and its loop count), four rounds of a new VM each. The
device counts lost, repeated and disturbed writes; the test reads each
guest's final iteration count back. On the laptop the vCPUs ran on two
host CPUs and the accesses overlapped: every round clean.

Under QEMU (TCG, SVM) vCPU 0 failed in 6 of 8 boots: it started its guest
over, or stopped at RIP `0xffffffff80234255`, the instruction after
`vmrun`. Instrumented, one VMRUN entered with the guest's state and
exited with the host's (CS 8, CR0 `0x80010033`, the kernel's CR3), though
`VM_HSAVE_PA` and every VMCB had been checked distinct just before it.
With `-accel tcg,thread=single` 0 of 4 boots failed. The test runs both
vCPUs on one host CPU under TCG (CPUID 0x40000000 `TCGTCGTCGTCG`);
flakes.md has the entry, VIRT-11 the follow-up (no AMD host to settle
it).

## MEM-7: PCID

`CR4.PCIDE` on every CPU when the boot CPU has PCID and INVPCID; tags
are 12 bits. A switch keeps the incoming tag's entries (CR3 bit 63)
unless a rollover asks for a flush of every tag; a user invalidation and
its shootdown name the space's tag with INVPCID, reaching CPUs that ran
the space and switched away; destroying a space drops its tag on every
CPU that ran it; a kernel invalidation drops every PCID and the global
entries (not every kernel mapping is global; MEM-13 narrows it). TCG
offers neither feature, so QEMU keeps the untagged path.

`asid-shootdown` (new): CPU 1 reads a page of space A and switches away;
CPU 0 unmaps the page and maps another frame there; CPU 1 switches back
into A and must read the new frame. With the shootdown handler reduced
to INVLPG (the current PCID only) it read `0x72` — the old frame, freed
and reused — and failed. A first version passed even with no
invalidation at all, because the allocator handed the unmapped frame
straight back; the test now holds the old frame and checks the frames
differ. On AArch64 (QEMU's ASIDs) it passes.

## Results on the laptop

`tools/hyperv-vmx-run.sh` at `0f082631` (two vCPUs): backend `vmx,
nested paging yes, 16 ASIDs`; 17 `hv-*` self-tests and the eight
`asid-*` ones ok; `asid: 12-bit tags, 4095 usable`; `SELFTEST: FAIL (6 of
534)`, the six being the Hyper-V generation 2 ones in the backlog
(`pci` DRV-20, `irq-route` DRV-21, `blk-submit-unregister` BLK-12,
`net-firewall` and `net-tap-release-order` NET-27, `signal-async`
USR-14). `vm-replace-race` (MEM-12) failed in two of about ten boots on
2026-12-06 and in one of three with PCID on 2026-12-07. A boot and the
full self-test run take about 140 s there.

## Pushed, reverted, redone in CeeSafe

The unit was first pushed straight to main at `713183cd` (the owner's
choice, without the PR the scope rules ask for), and CI's `cee-share`
failed (run 47748867767): `kernel/` +387, `kernel-services/` +531 and
`boot/` +21 lines of C to convert. The CeeSafe rule (roadmap 2.0, point 1)
allows no new C. Main was reverted (`cdf70ded`, a revert commit; its tree
is `ea055b5b`'s), and the unit was redone on `c1-cee` from there: C1's
commits again, then

- **its new code in CeeSafe:** string I/O and the guest page walk
  (`kernel-services/virtualization/strio.cee`, out of `vcpu.c`); the four
  x86 guest tests (`hvtest_x86.cee`, out of `hvtest.c`; built on x86-64
  only); `asid-shootdown` (`kernel/memory/asidtest.cee`, out of
  `memtest.c`). TCG is told by `x86_cpu_info()->tcg`, which `cpu.c` sets
  from the hypervisor leaf, since CeeSafe has no CPUID.
- **offsets for the C that stays** (the VMX, SVM and PCID changes, the
  Hyper-V timer, the loader's `EfiLoaderData`): `ipc-pipe`'s and the
  keyboard's self-tests (`kernel/ipc/pipetest.cee`,
  `kernel/device/hidtest.cee`), VirtualInterrupt
  (`kernel-services/virtualization/vintr.cee`), and the loader's display
  decisions (`boot/uefi/display_pick.cee`), the loader's first CeeSafe:
  CeeSafe's core built with the loader's flags, and a panic hook
  (`boot/uefi/ceesafe_panic.c`, `die` with CeeSafe's reason) named in
  `FLOOR` as the kernel's and userland's shims are. Each was ported as it
  was: the same checks, in the same order, with the same reasons.
- **the compiler pinned at the latest release** (the owner's request):
  ceesafec 0.95.65 for 0.57.1 (`cee-gen.py`, CI's checksum,
  `ci/Dockerfile`, the install lines). All 193 sources compile unchanged;
  the generated C differs in 216 files (135,242 lines), 38 releases of
  code generation, held to the same behaviour by the matrix below.

`python3 scripts/cee-share.py --gate origin/main`: no tree has more C to
convert than main. On the laptop at `0bf76085` (ceesafec 0.95.65): backend
VMX, the 17 `hv-*` and eight `asid-*` self-tests ok, 12-bit tags, and the
six Hyper-V failures plus `vm-replace-race` (MEM-12).

## Review of #550, and a VMCS cleared on the wrong CPU

Codex's review of #550 found five defects, each fixed (`8bcb6008`):

- `save_guest_state` took CR0 and CR4 from the read shadows only. With PE
  and PG the guest's since `e80bf6c6` (and every CR4 bit but VMXE always),
  a mode change the guest made without an exit was lost at the next one.
  Each is now the guest field's bits where the mask is clear and the
  shadow's where it is set; `hv-guest-string` checks that the CR0 read back
  after its paged guest has PG.
- The exit's instruction information (and the VM-instruction error) were
  read in `decode_exit`, after interrupts came back, when another VMCS may
  be current; they are read with the other exit fields.
- PCID: a CPU that has not switched since a rollover runs a space under
  its old tag while the space has a new one elsewhere, so a tagged
  invalidation also reaches the current PCID (INVLPG, or a CR3 reload)
  when this CPU runs the space.
- `strio.cee` did not pass a REP INS/OUTS whose count was 0 (the guest
  exited at it forever); `guest_string.S` does one first.
- `hyperv-vmx-run.sh` wrote its build log before `out/x86_64-debug` existed.

The laptop runs that checked those fixes found a defect older than this
unit: `pmm: use after free` while the user tests ran, in four of seven
boots (with PCID on and off: not the TLB). The freed frame was overwritten
in full, with the same structured bytes each time: a VMCS written back by
the processor. VMCLEAR acts on the processor where the VMCS is current;
`vmx_be_vcpu_destroy`, and the run path when a vCPU moved, ran it wherever
the caller was, so the other CPU kept its copy and wrote it into the region
later, after the page was freed. `hv-guest-smp-pio` made it common: its
vCPUs run on CPUs 0 and 1 and are destroyed from the test's thread. The
VMCS is now cleared on its CPU (`vmcs_clear`, by
`smp_call_function_single`), before a move and before the page is freed
(`647b1790`). Four boots after: no use after free.

## Validation

The matrix on the Mac (QEMU 11.1.3, TCG) at `0bf76085`, ceesafec 0.95.65,
2026-12-07 08:08-09:18:

| Step | x86-64 | AArch64 |
|---|---|---|
| `make host-test` | pass | pass |
| `make fuzz` | pass | pass |
| `make analyze` | refused to judge (below) | refused to judge (below) |
| `make test`, `QEMU_SMP=1` | pass | pass |
| `make test`, `QEMU_SMP=2` | pass | pass |
| `make test`, `QEMU_SMP=4` | pass | pass |
| `make test-smp2` | pass | pass |
| `make test-chaos` | pass | pass |
| `make test-harness-retry` | pass | pass |
| `make BUILD=release test` | pass | pass |

`make cee-check` passed: the 217 generated files match their sources,
and the negative source is refused.

An earlier run of the matrix, before the redo (at `ba323cdb`, all C,
ceesafec 0.57.1), failed `hv-guest-smp-pio` in every x86-64 boot with
more than one CPU, with the TCG signature above: under TCG the test ran
its two vCPU threads unpinned, and the scheduler ran them on two CPUs at
once. Both are pinned to CPU 0 there since (`617795a9`, carried into
`hvtest_x86.cee`).

`make analyze` refused on both architectures before analysing anything:
`no reviewed baseline for compiler: Apple clang version 21.0.0
(clang-2100.4.1.1)`. The baselines (`tools/analysis/<arch>.json`) cover
Apple clang 2100.3.34.2 and CI's Debian clang 19.1.7; the Mac's Xcode
has moved on, and the laptop's WSL has Ubuntu clang 21.1.8, refused the
same way. Branch CI's `analyze` jobs, on the baselined Debian clang, are
this PR's static analysis.

The laptop, with `tools/hyperv-vmx-run.sh` (ceesafec 0.95.65, at
`0bf76085`), is under "Pushed, reverted, redone in CeeSafe" above;
`asid-shootdown` was proven there against an INVLPG-only shootdown
handler (a throwaway commit, not kept).
