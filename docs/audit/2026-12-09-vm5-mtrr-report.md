# Roadmap 2.0 VM5, third PR: a guest's MTRRs, 2026-12-09

VM5 is UEFI and ACPI, then Windows 11. Windows 11 needs Secure Boot, and
OVMF keeps Secure Boot's variables safe from the guest only under SMM or
with a host variable service. CeeVM's cosmoengine now has the latter
(OVMF's `QEMU_PV_VARS`: the firmware's variable driver sends its requests
to a register page the engine serves). Under Hyper-V on this kernel, OVMF
found the device and booted Linux, and Linux then faulted on the device's
physical address at its first SetVariable (`efi_enter_virtual_mode`
deleting its dummy variable). OVMF's log said why:
`VirtMmHwMemAttr: SetMemorySpaceAttributes failed: Unsupported`. The page
must be uncached and runtime for OVMF to list it in the memory map Linux
maps, and UEFI's CpuDxe refuses any cache type on a CPU without MTRRs.
This kernel's vCPUs had none (MTRRcap read 0).

## Scope and baseline

Branch `vm5-mtrr` from main at `e57154c5` (#566). The new kernel code is
CeeSafe.

## What changed

| Change | Where |
|---|---|
| MTRRcap reads 0x508 (8 variable ranges, fixed ranges, write-combining) and refuses writes; MTRRdefType, the 11 fixed-range MSRs and the 8 variable pairs keep what the guest writes, with #GP for a type other than UC, WC, WT, WP or WB and for reserved bits; kept per vCPU | `kernel-services/virtualization/msr.cee`, `vcpu.mtrr` in `kernel/include/kernel/hv.h` |
| Self-test `hv-guest-mtrr`: a real-mode guest finds MTRRs in CPUID and MTRRcap, writes MTRRdefType, a variable pair and a fixed range and reads them back, and finds an unwritten pair 0 | `hvtest_x86.cee`, `tests/hv/x86_64/guest_mtrr.S` |
| AArch64's legacy PCI stubs ported to CeeSafe (the CeeSafe rule's offset) | `kernel/arch/aarch64/pci.cee` |
| Design and testing docs | `docs/kernel-services/virtualization/` |

The MTRRs change nothing in how guest memory is mapped: the second-level
tables decide that, as before. A guest needs them to exist.

## Tests

| Check | Where | Result |
|---|---|---|
| `gmake ARCH=x86_64 test` (QEMU, nested SVM): `hv-guest-mtrr ... ok` among 541 | Mac | PASS |
| `gmake ARCH=aarch64` with `pci.cee` | Mac | builds |
| `scripts/matrix.sh` (29 targets) at b45a9c2b | mini, Debian | PASS |
| `tools/hyperv-vmx-run.sh` (Hyper-V nested VT-x): 541 self-tests, `hv-guest-mtrr` among them | mini | PASS |
| CeeVM's cosmoengine, OVMF with its variables kept by the engine (`QEMU_PV_VARS`), setup mode: OVMF marks the register page runtime MMIO, Linux runs its runtime SetVariable and boots to `Linux x86_64` (before this PR: a page fault on 0xFEF10002) | mini, Hyper-V, 4 vCPUs | PASS |
| The same with Secure Boot's keys enrolled: `OVMF: Secure boot image verification failed` for the unsigned kernel | mini, Hyper-V | as expected |
| `scripts/cee-share.py --gate origin/main` | Mac | PASS |

## The CeeSafe rule

The emulation and the self-test are CeeSafe. The C that changed is the
`vcpu.mtrr` field and a registration line each in `selftest.c` and
`selftest.h` (+3), offset by porting `kernel/arch/aarch64/pci.c` to
`pci.cee`. `scripts/cee-share.py --gate origin/main`: no tree has more C
to convert than main.

## Not done

- The physical-address-width bits of a variable pair are not checked (the
  guest's width is the host's).
- SMRR is not offered (no SMM).
- VM5's next steps: PKCS#7 verification in CeeVM's variable service, the
  TPM, NVMe and xHCI for x86, a display, and memory beyond
  `COSMO_HV_VM_MEM_MAX` (512 MiB) and the 4 GiB guest-physical window.
