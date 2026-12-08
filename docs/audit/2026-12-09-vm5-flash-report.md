# Roadmap 2.0 VM5, second PR: a guest's access to its own memory, 2026-12-09

VM5 is UEFI and ACPI, then Windows 11. Windows 11 keeps its boot
configuration and Secure Boot's keys in UEFI variables, which must
outlive the VM. OVMF keeps them in a NOR flash the way QEMU's Q35
presents it: in read-array mode the guest reads the flash as memory
(OVMF's PEI reads its variables straight from it); in any other mode
(status, identifier, a program in progress) each read is the device's.
So the engine needs the flash's pages readable and executable with
writes trapping, then not mapped at all, and back again. The hypervisor
could map a page read-only (`map_prot`, used by the self-checks) but gave
the owner no way to ask. This PR adds the call.

## Scope and baseline

Branch `vm5-flash` from main at `20d2d757` (#565). The new kernel code
is CeeSafe.

## What changed

| Change | Where |
|---|---|
| `SYS_vm_mem_protect(vm, gpa, len, prot)`: pages the VM already has remapped for the guest read and execute only (writes exit as MMIO, decoded), not at all (every access exits), or read, write and execute again. Whole pages of the VM's memory or `-EINVAL` with nothing changed; read-only needs `map_prot` (`-ENOTSUP`); VM_MAP, as giving memory is | `kernel-services/virtualization/memprot.cee`, `uapi/cosmo/syscall.h` (`COSMO_VM_PROT_*`), `kernel/syscall/native.cee` |
| The self-test `hv-mem-protect`: a 32-bit guest reads and runs a read-only page with no exit, its write comes to the owner described and never lands, a read with no access comes to the owner and its answer reaches the register, and the page given back is memory again | `hvtest_x86.cee`, `tests/hv/x86_64/guest_rom.S` |
| Design and testing docs | `docs/kernel-services/virtualization/` |
| The 8254 PIT test interrupt source ported to CeeSafe (the CeeSafe rule's offset) | `kernel/arch/x86_64/pit.cee` |

The pages stay the region's (`guestmem.c`), so `vm_mem_rw` and a memory
file's shared mapping see them whatever the guest may do. Unmapping
invalidates the backend's cached translations (VMX's INVEPT on every CPU
that ran the VM; SVM flushes the ASID at each VMRUN).

## Tests

| Check | Where | Result |
|---|---|---|
| `gmake ARCH=x86_64 test` (QEMU, nested SVM): `hv-mem-protect ... ok` among 540 | Mac | PASS |
| `tools/test-matrix.sh` (28 targets) | mini, Debian | 27 PASS; `test-chaos-aarch64` failed once on `process-user`'s 15 s bound (17.1 s under TCG with chaos, code this PR does not touch); rerun: CHAOS_RERUN |
| `tools/hyperv-vmx-run.sh` (Hyper-V nested VT-x): 540 self-tests, `hv-mem-protect` among them | mini | PASS |
| CeeVM's cosmoengine on this kernel: OVMF with its variables in the flash the call makes (`QemuFlashDetected => FD behaves as FLASH, writable`), the variables reach their file, Alpine boots to `Linux x86_64` | mini, Hyper-V, 4 vCPUs | PASS |
| `scripts/cee-share.py --gate origin/main` | Mac | PASS |

## The CeeSafe rule

The syscall and its self-test are CeeSafe. The C that changed is a
registration line each in `selftest.c` and `selftest.h` and the uapi
header's numbers (+6 lines), offset by porting `kernel/arch/x86_64/pit.c`
(the 8254 as the self-tests' interrupt source) to `pit.cee`.
`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- AArch64's EL2 backend has `map_prot` and so gets the call, but nothing
  there uses it yet and its self-test is x86's.
- VM5's next steps, CeeVM's and this kernel's: the TPM, NVMe and xHCI
  for x86, a display, and memory beyond `COSMO_HV_VM_MEM_MAX` (512 MiB)
  and the 4 GiB guest-physical window (`HV_GPA_LIMIT`), both of which
  Windows 11's 4 GiB needs.
