# DRV-20: Hyper-V's VMBus and its SCSI disks (storvsc), 2026-12-09

Under Hyper-V generation 2, CosmoOS had no disk and no network: the
machine has no PCI devices, and its storage and network adapters are
synthetic devices on VMBus (backlog DRV-20, filed 2026-12-06 from
roadmap C1's runs). This unit drives VMBus and its SCSI controllers, so
the boot disk, more disks and DVDs are block devices there.

The owner asked for this unit (2026-12-09) for CeeVM's Windows 11 work
on CosmoOS (roadmap 2.0 VM5). The Windows ISO and the install disk can
reach a CosmoOS guest under Hyper-V only as VMBus disks, and the boot
archive's ESP is FAT32. It is not a 1.3 milestone.

## Scope and baseline

- Branch `drv20-vmbus` from main at `ab84e968` (#570).
- Baseline under Hyper-V (the mini: Intel, Windows 11 Hyper-V, a
  generation-2 VM `CosmoOS-C1`): `blk_part_scan_all` finds no block
  device. The `pci` self-test skips (no MCFG, no device).

## What changed

- `drivers/vmbus/vmbus.cee` (new; CeeSafe, in the kernel image on both
  architectures; design in `docs/drivers/vmbus/design.md`):
  - Hyper-V detection by CPUID.
  - The hypercall page; the SynIC of the CPU `vmbus_init` pins itself
    to (message and event-flags pages, SINT2 on a vector from
    `irq_request_msi`).
  - INITIATE_CONTACT (protocol 5.3 down to 5.0), REQUESTOFFERS and the
    offers.
  - GPADLs and OPENCHANNEL; the ring buffers.
  - storvsc: protocol negotiation, LUNs 0-63 probed by INQUIRY and READ
    CAPACITY, a blkdev `sd<letter>` per disk or CD-ROM.
  - Requests: READ/WRITE (10 or 16) and SYNCHRONIZE CACHE through 32
    slots with 64 KiB bounce buffers, completed from SINT2's interrupt.
- `kernel/arch/x86_64/hvcall.S` (new): a page-aligned hypercall page in
  the kernel's text (int3 until Hyper-V lays its code over it),
  `hv_hypercall`, and `hv_cpuid`/`hv_rdmsr`/`hv_wrmsr`: CeeSafe has no
  inline assembly.
- `kernel/arch/aarch64/hvcall.S` (new): stubs. CPUID answers zeros, so
  `vmbus_init` finds no Hyper-V there.
- `kernel/core/bootfs.cee`: `bootfs_disks_ready` calls `vmbus_init`
  before the partition scan. Placing the call here, in CeeSafe, keeps
  `main.c` unchanged.
- Build: the port's `PORTS` line (generated header `vmbus_types.h`);
  `drivers/vmbus/vmbus.c` in `kernel.mk`; each `hvcall.S` in its
  `arch.mk`.
- `tools/hyperv-vmx-run.sh` and `.ps1`: `--disk VHDX` (repeatable) and
  `--dvd ISO` put more drives on the SCSI controller; every run takes
  off the earlier run's drives and keeps the boot disk first in the boot
  order.
- `tools/hyperv-vmbus-test.sh` (new): the acceptance test.

## Tests

The acceptance test, `tools/hyperv-vmbus-test.sh`, runs on the mini under
Hyper-V and attaches three drives beside the boot VHDX:

- a data VHDX and an ISO 9660 image (written by the script; Hyper-V
  refuses a DVD that is not one), each random after a marker;
- a scratch VHDX.

storvsc's harness check acts only on disks whose first block carries a
marker. It logs the FNV-1a hash of a data disk's first 4 MiB (64
requests of 64 KiB). On the scratch disk it writes 256 KiB in four
64 KiB requests, flushes, reads the data back and compares it. The host
converts the scratch VHDX back to raw and checks the pattern.

```text
vmbus: Hyper-V; SynIC on CPU 0 (VP 0), vector 56
vmbus: connected, protocol 5.3
vmbus: 13 channels offered
storvsc: LUN 0: disk sda, 135168 blocks of 512 bytes
storvsc: LUN 1: disk sdb, 16384 blocks of 512 bytes
storvsc: sdb: data disk: 4 MiB read, FNV-1a 96da8def4434a50a
storvsc: LUN 2: disk sdc, 16384 blocks of 512 bytes
storvsc: sdc: scratch disk: 256 KiB written, flushed and read back
storvsc: LUN 3: CD-ROM sdd, 4096 blocks of 2048 bytes
storvsc: sdd: data disk: 4 MiB read, FNV-1a 6c031cbb2df004d2
storvsc: channel 13: 4 disks
part: sda1: sda partition 1, sectors 2048-133119, type esp, partuuid ...
```

- **Acceptance test**: `vmbus: PASS` at `b3717c7b`'s code (both hashes
  equal to the host's, the scratch VHDX holds the pattern), after one
  run that found the harness's own mistakes (the CD image was not an
  ISO, then a pattern that missed the comma).
- **Self-tests under Hyper-V** (`hyperv-vmx-run.sh --cpus 4 --memory 8`):
  `SELFTEST: PASS (541 tests)` with VMBus up and the boot disk as `sda`;
  backend VMX, nested paging, PCID on.
- **AArch64** (`make ARCH=aarch64 QEMU_SMP=2 test`, the stubs' path):
  `SELFTEST: PASS (531 tests)`, `boot-test: PASS`.
- The owner's standing rule for this work: test on Hyper-V rather than
  the full validation matrix, with targeted QEMU boots; branch CI runs
  both architectures.

## The CeeSafe rule

No C was added: the driver is CeeSafe, the instructions are assembly,
and `scripts/cee-share.py --gate origin/main` passes. An extern block
of functions only needs no header, so the assembly's functions are
declared in `vmbus.cee` alone. A self-test in `selftest.c`'s table would
have added C, so the acceptance test is the harness's log check instead.

## Not done

- netvsc (DRV-22).
- Hot-plug and rescinds: messages after `vmbus_init` are not read.
- One CPU takes every channel's interrupt.
- No `struct device` for channels.
- Protocols before 5.0.
- The QEMU+KVM route, tried first in WSL on the mini: CosmoOS passed its
  541 self-tests there, but a cosmoengine guest did not reach Linux in
  25 minutes. Three levels of nesting are too slow, so it is no way to
  install Windows.
