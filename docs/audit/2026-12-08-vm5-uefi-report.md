# Roadmap 2.0 VM5, first PR: what UEFI firmware needs of the hypervisor, 2026-12-08

VM5 is UEFI and ACPI, then Windows 11. Its first acceptance is a Linux
guest booted through UEFI with ACPI. CeeVM's engine (cosmoengine) now
runs OVMF, the x86 UEFI firmware, on a PC as QEMU's Q35 machine
presents it (CeeVM `research/RESEARCH-PLAN.md` §6x). OVMF is the first
guest here that starts at the reset vector and switches modes itself,
and the first to run on Intel code paths. It found five gaps in the
hypervisor, none of them reachable by a Linux booted directly in long
mode. This PR closes them.

## Scope and baseline

Branch `vm5-uefi` from main at `3726ef06` (#564). New code is CeeSafe;
the C that had to change is the VMX and SVM backends'.

## What changed

| Gap | What it did | Fix | Where |
|---|---|---|---|
| SVM reported a copy of EFER taken at the guest's WRMSR | a guest that set LME, then turned paging on, showed LME without LMA: the MMIO decoder read OVMF's 64-bit code as 16-bit ("undecoded" APIC access), and RDMSR EFER lacked LMA | the VMCB's EFER, less SVME, which the CPU keeps | `svm.c` |
| VMX had no control-register exit handler | OVMF's first CR0 write sets NE, a fixed-1 bit the read shadow had clear: exit 28, "the hardware refused the guest's state" | MOV to and from CR0/CR3/CR4, CLTS and LMSW emulated | `crwrite.cee`, `vmx.c` |
| VMX let the guest switch to long mode itself | with PG not in the CR0 mask, a guest turning paging on with LME entered long mode without the IA-32e entry control; under Hyper-V's nested VT-x the whole host wedged | PE and PG in the mask: each mode switch is `crwrite.cee`'s, which sets LMA; the entry's IA-32e control follows it, as KVM does | `vmx.c` |
| Hyper-V reports INS/OUTS instruction information as 0 | a 16-bit address size in 64-bit mode: OVMF's REP OUTSB read rSI's low 16 bits, zeros, and its log came out empty | a 16-bit size in 64-bit mode is ignored; string I/O takes the mode's | `vmx.c` |
| TSC_AUX had no home on VMX | RDTSCP is enabled and CPUID offers it; Linux's WRMSR to TSC_AUX took #GP | swapped in and out around each run with the SYSCALL MSRs, where the CPU has RDTSCP | `vmx.c` |
| IA32_PLATFORM_ID (0x17) and IA32_FEATURE_CONTROL (0x3A) were #GP | OVMF's CpuMpPei, on an Intel CPU, reads PLATFORM_ID to match microcode | both read 0 and ignore writes | `msr.cee` |

The CR0 mask now holds PE and PG for every VMX guest: each self-test
guest that turns paging on (`hv-guest-string` and others) goes through
`crwrite.cee`.

## Tests

The VMX self-tests (`tools/hyperv-vmx-run.sh`) cover the CR path for
guests that switch modes; the acceptance is the firmware boot itself,
in CeeVM (`tools/test-cosmoos.py --linux ... --firmware ...`, and the
same image under Hyper-V).

## Results

| Check | Where | Result |
|---|---|---|
| `scripts/matrix.sh` (12 jobs) | the mini's Debian WSL, at `088e0473` | PASS |
| x86 boot test, self-tests | macOS QEMU | PASS in 189.7 s, 539 tests |
| VMX self-tests (`tools/hyperv-vmx-run.sh`) | Hyper-V nested VT-x on the mini | PASS, 539 tests |
| OVMF, then Alpine Linux through UEFI with ACPI, under VMX | Hyper-V, 4 vCPUs | reached `Linux x86_64` (`busybox uname -sm`) |
| The same image under QEMU's nested SVM | macOS QEMU, TCG single-threaded | `cosmoos: PASS in 257 s` |
| `scripts/cee-share.py --gate origin/main` | local | PASS |

## The CeeSafe rule's offset

The CR accesses are CeeSafe (`crwrite.cee`, a function of the
qualification and the registers); `vmx.c` keeps a wrapper for its own
state. What stays C in `kernel/`: the CR0 mask, the INS/OUTS check,
TSC_AUX's swap, the SVM change. Offset by one port, the same exports
and behaviour: `kernel/object/console_obj.c` (the console kobject)
becomes `console_obj.cee`. `scripts/cee-share.py --gate origin/main`:
no tree has more C to convert than main.

## Not done

- Under QEMU's nested SVM with multi-threaded TCG, QEMU 11.1.3 and
  10.0.13 fail an assertion (`bql_locked()` in
  `cpu_interrupt`/`tcg_handle_interrupt`) partway through OVMF: a QEMU
  bug. CeeVM's test runs the firmware boot with `-accel
  tcg,thread=single` (`tools/qemu-single-tcg.sh`), which passes.
- One Hyper-V run in three had the firmware-booted Linux stop advancing
  time at 1.56 s, after unpacking its initramfs; the others reached the
  shell. Open, in CeeVM's §6x.
- VM5's next steps are CeeVM's: persistent variables, the TPM, NVMe and
  xHCI for x86, a display, and more guest memory than
  `COSMO_HV_VM_MEM_MAX`'s 512 MiB, which Windows 11 needs.
