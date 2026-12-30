#!/usr/bin/env python3
"""
cee-gen.py - the C that CosmoOS's CeeSafe sources generate (docs/build/ceesafe.md).

Kernel code is written in CeeSafe, a memory-safe language compiled to C
(https://github.com/CeeSafe/CeeSafe; roadmap 2.0's CeeSafe rule). The tree
holds the .cee files only: the build runs this script with the pinned
ceesafec (build/cee.mk) and compiles the generated C from out/cee. A
`make dist` tarball carries the generated C beside each source instead, so
it builds with no ceesafec. Each port lists its source, the C it generates,
and, for a port whose structs and API are defined in CeeSafe, the C header
ceesafec generates for it (--exports-header); every port shares CeeSafe's
runtime, generated too:

  kernel/block/gpt.cee              -> kernel/block/gpt.c
  kernel/object/handle.cee          -> kernel/object/handle.c, kernel/include/kernel/handle_types.h
  kernel/ceesafe/kcore_test.cee     -> kernel/ceesafe/kcore_test.c   (with CeeSafe's kernel library)
  (every port)                      -> kernel/include/ceesafe/rt.h, foreign.h, embed.h, kernel/ceesafe/ceesafe_rt_core.c

The generated C needs a ceesafe_panic for the environment it is linked into
(kernel/ceesafe/ceesafe_panic.c in the kernel, tests/host/ceesafe_panic.c in
host tests and fuzz targets).

A driver module written in CeeSafe (MODULES; roadmap 2.0 SA4,
drivers/ceesafe/README.md) is its driver source compiled with the device
API's sources (drivers/ceesafe/*.cee) and CeeSafe's kernel library, into
one C file that ends with the module's COSMO_MODULE entry. Every module
links its own copy of the runtime, built with the module flags, and the
driver floor (drivers/ceesafe/driver_floor.c, which has its ceesafe_panic):

  drivers/virtio/virtio_rng.cee     -> drivers/virtio/virtio_rng.c   (module virtio_rng)
  drivers/network/alx.cee           -> drivers/network/alx.c         (module alx)
  (every module)                    -> drivers/ceesafe/ceesafe_rt_core.c

The compiler is pinned (CEESAFEC_VERSION): generated C is a pure function of
the source and the compiler, so two builds agree (`make reproducible`).
Moving to another ceesafec is a change of its own: bump the pin here and in
ci/Dockerfile and .github/workflows/ci.yml (with the release's SHA-256).

Every run but the build's own (--no-negative) also checks the sources the
kernel must refuse, tests/ceesafe/negative/*.cee (NEGATIVE): ceesafec must
give exactly the errors their `// error[N...]` lines name.

Usage:
    python3 scripts/cee-gen.py --out out/cee           # generate (make cee; the build runs it)
    python3 scripts/cee-gen.py --out out/cee --check   # compare only (make cee-check)
    python3 scripts/cee-gen.py --list                  # the generated files' paths (no ceesafec needed)
    python3 scripts/cee-gen.py --pinned                # print the pinned version
    python3 scripts/cee-gen.py --stack FILE.c --cc clang -- FLAGS...
                                                       # refuse the generated FILE.c when a call path of its source takes
                                                       # more than a kernel stack, or its recursion has no stated depth
                                                       # (build/rules.mk, before it compiles the object)
The ceesafec used is $CEESAFEC, else `ceesafec` on PATH. To install the pinned one:
    curl -fsSL https://ceesafe.github.io/CeeSafe/install.sh | CEESAFE_VERSION=v<pinned> sh
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

CEESAFEC_VERSION = "0.95.134"

# Each port: its CeeSafe source, the C it generates, what that C is, the header ceesafec generates for it (None
# when the port's header is hand-written C, imported by the source), and whether it uses CeeSafe's kernel library
# (lib/kernel: locks, per-CPU values, kernel objects; ceesafec --kernel cosmoos).
PORTS = [
    ("boot/uefi/load_option.cee", "boot/uefi/load_option.c", "The loader's device paths and load options (boot_entry.cee)", None, False),
    ("boot/uefi/boot_entry.cee", "boot/uefi/boot_entry.c", "The loader's boot entry (docs/boot/design.md)", None, False),
    ("boot/uefi/display_pick.cee", "boot/uefi/display_pick.c", "The loader's display mode decisions (display_pick.h)", None, False),
    ("boot/uefi/memory_types.cee", "boot/uefi/memory_types.c",
     "Which firmware the loader gives its own memory types (loader.h; memory.c's alloc_pages_low)", None, False),
    ("boot/uefi/elf.cee", "boot/uefi/elf.c", "The loader's reader of the kernel's file (loader.h)", None, False),
    ("boot/uefi/firmware_info.cee", "boot/uefi/firmware_info.c", "What the firmware says of itself: ACPI, Secure Boot (loader.h)", None, False),
    ("boot/uefi/programs.cee", "boot/uefi/programs.c",
     "Whether this machine runs only signed programs (docs/boot/design.md)", None, False),
    ("boot/uefi/floor.cee", "boot/uefi/floor.c",
     "The oldest system that this machine starts (loader.h; docs/boot/design.md)", None, False),
    ("boot/uefi/boot_file.cee", "boot/uefi/boot_file.c",
     "The loader's files, read and measured into the TPM (loader.h; docs/boot/design.md)", None, False),
    ("boot/uefi/random.cee", "boot/uefi/random.c", "The random number the kernel's address is picked with (loader.h)", None,
     False),
    ("kernel/block/gpt.cee", "kernel/block/gpt.c", "The GUID Partition Table (gpt.h)", None, False),
    ("kernel/block/mbr.cee", "kernel/block/mbr.c", "The older partition table, a master boot record's",
     "kernel/include/kernel/mbr.h", False),
    ("kernel/block/blk.cee", "kernel/block/blk.c",
     "The block layer: the registry, bio checks, the pending queue, timeouts, resets, unregistration, the flush "
     "sequences, the synchronous helpers (blk.h)", None, True),
    ("kernel/block/blktest.cee", "kernel/block/blktest.c",
     "The block layer's self-tests: blk-queue, blk-segments, blk-timeout, blk-timeout-skew", None, True),
    ("kernel/block/parttest.cee", "kernel/block/parttest.c",
     "The partitions' self-test: blk-gpt", None, True),
    ("kernel-services/virtualization/memfile.cee", "kernel-services/virtualization/memfile.c",
     "Guest memory from a memory file (hv_internal.h)", None, True),
    ("kernel-services/virtualization/memprot.cee", "kernel-services/virtualization/memprot.c",
     "What a guest may do with its memory: SYS_vm_mem_protect (VM5)", None, True),
    ("kernel-services/virtualization/changes.cee", "kernel-services/virtualization/changes.c",
     "The log of a guest's changed pages: SYS_vm_mem_changes (VIRT-4)", None, True),
    ("kernel-services/virtualization/vcpustate.cee", "kernel-services/virtualization/vcpustate.c",
     "A vCPU's and a VM's whole state: SYS_vcpu_state, SYS_vm_state (VIRT-5)", None, True),
    ("kernel-services/virtualization/evchan.cee", "kernel-services/virtualization/evchan.c",
     "Event channels: ioevents and irqfds (VM0)", "kernel/include/kernel/evchan_types.h", True),
    ("kernel-services/virtualization/vm.cee", "kernel-services/virtualization/vm.c",
     "struct vm: lifetime, the kobject, the owner's view (hv.h)", None, True),
    ("kernel-services/virtualization/msi.cee", "kernel-services/virtualization/msi.c",
     "Message-signalled interrupts (VM0)", None, True),
    ("kernel-services/virtualization/hvprobe.cee", "kernel-services/virtualization/hvprobe.c",
     "The self-test hv-probe (testing.md)", None, True),
    ("kernel-services/virtualization/memfiletest.cee", "kernel-services/virtualization/memfiletest.c",
     "The self-test hv-mem-file (VM0)", None, True),
    ("kernel-services/virtualization/vintr.cee", "kernel-services/virtualization/vintr.c",
     "VirtualInterrupt: the per-vCPU pending vector set (hv_internal.h)", None, True),
    ("kernel-services/virtualization/strio.cee", "kernel-services/virtualization/strio.c",
     "x86 string I/O, one element at a time (hv_internal.h)", None, False),
    ("kernel-services/virtualization/mmiodec.cee", "kernel-services/virtualization/mmiodec.c",
     "x86 MMIO exits described (VM4; hv_internal.h)", None, False),
    ("kernel-services/virtualization/crwrite.cee", "kernel-services/virtualization/crwrite.c",
     "A guest's control-register access under VMX (VM5)", None, False),
    ("kernel-services/virtualization/msr.cee", "kernel-services/virtualization/msr.c",
     "MSR emulation for a vCPU (VM4; hv_internal.h)", None, True),
    ("kernel-services/virtualization/cpuid.cee", "kernel-services/virtualization/cpuid.c",
     "CPUID emulation for a vCPU (VM4; hv_internal.h)", None, False),
    ("kernel-services/virtualization/vlapic.cee", "kernel-services/virtualization/vlapic.c",
     "A guest's local APIC and its timer (VM4; hv_internal.h)", None, True),
    ("kernel-services/virtualization/hvtest_x86.cee", "kernel-services/virtualization/hvtest_x86.c",
     "The x86 guest tests of roadmap 1.2 C1", None, True),
    ("kernel-services/storage/pool.cee", "kernel-services/storage/pool.c",
     "The storage pool: members, mirror copies and their states, the missed-region bitmaps, spares, the I/O "
     "(storage.h)", None, True),
    ("kernel/block/part.cee", "kernel/block/part.c",
     "Partitions as block devices: the scan, the forwarding driver, removal and the lookups (part.h)",
     "kernel/include/kernel/part_types.h", True),
    ("kernel/block/ramblk.cee", "kernel/block/ramblk.c",
     "The RAM block device with a write recorder, for the debug builds' harnesses (ramblk.h)",
     "kernel/include/kernel/ramblk_types.h", True),
    ("kernel/block/bootvol.cee", "kernel/block/bootvol.c",
     "The boot volume in the boot archive: the installer ISO's copy of the boot partition, a read-only block device "
     "(bootvol.h)", "kernel/include/kernel/bootvol.h", True),
    ("kernel/memory/asidtest.cee", "kernel/memory/asidtest.c",
     "The self-test asid-shootdown: a shootdown reaches a CPU that switched away (MEM-7)", None, True),
    ("kernel/memory/bootmem.cee", "kernel/memory/bootmem.c", "The allocator of the page array (bootmem.h)",
     "kernel/include/kernel/bootmem.h", True),
    ("kernel/memory/maskedtest.cee", "kernel/memory/maskedtest.c",
     "The self-test shootdown-masked: a processor with interrupts masked answers a shootdown (SMP7)", None, True),
    ("kernel/process/devfilter.cee", "kernel/process/devfilter.c",
     "Which devices a control group may open and make: the programs, their check and the asking", None, True),
    ("kernel/memory/unmaptest.cee", "kernel/memory/unmaptest.c",
     "The self-test munmap-race: what a thread maps stays, whatever the others unmap (M57)", None, True),
    ("kernel/memory/directmap.cee", "kernel/memory/directmap.c",
     "The kernel's direct map of the boot memory's RAM and the boot framebuffer (directmap.h; vmm.c's map_direct_map)",
     "kernel/include/kernel/directmap.h", True),
    ("kernel/memory/mmutables.cee", "kernel/memory/mmutables.c",
     "Page tables, cleared before a fork takes its locks (arch/mmu.h)", None, True),
    ("kernel/memory/turn.cee", "kernel/memory/turn.c",
     "Memory that is writable and executable by turns, and the check of a new image's protections (turn.h)",
     "kernel/include/kernel/turn.h", True),
    ("kernel/memory/swap.cee", "kernel/memory/swap.c",
     "Swap: memory not used lately, kept encrypted on a disk (swap.h)", "kernel/include/kernel/swap.h", True),
    ("kernel/memory/spacelook.cee", "kernel/memory/spacelook.c",
     "Questions about a user space that its regions answer (vmm.h)", None, True),
    ("kernel/memory/bootframes.cee", "kernel/memory/bootframes.c",
     "The physical memory manager's walks of the boot memory map: the deferred frames, and the frames where "
     "boot-time code ran written in place (bootframes.h)", "kernel/include/kernel/bootframes.h", True),
    ("kernel/block/blkserial.cee", "kernel/block/blkserial.c",
     "Disk serials: the printable ASCII drivers keep, and the self-tests' test disks (blk.h)",
     "kernel/include/kernel/blkserial.h", True),
    ("kernel/core/font8x16.cee", "kernel/core/font8x16.c",
     "The kernel console face, generated by tools/mkfont.py (font.h)", None, False),
    ("kernel/process/cputime.cee", "kernel/process/cputime.c",
     "CPU time and the CPU-time interval timers (cputime.h)", None, False),
    ("kernel/process/cpu_account.cee", "kernel/process/cpu_account.c",
     "A process's CPU time and its two CPU-time interval timers (process.h)", None, True),
    ("kernel/process/nice.cee", "kernel/process/nice.c", "The rules of nice values (nice.h)", None, False),
    ("kernel/process/audit.cee", "kernel/process/audit.c", "The audit log",
     "kernel/include/kernel/audit_types.h", True),
    ("kernel/process/domain.cee", "kernel/process/domain.c",
     "Process domains, and the numbers of one that is a PID namespace", "kernel/include/kernel/domain_types.h", True),
    ("kernel/process/view.cee", "kernel/process/view.c",
     "What a program finds files by: its mounts, root and working directory", "kernel/include/kernel/view_types.h", True),
    ("kernel/process/cgroup.cee", "kernel/process/cgroup.c",
     "Control groups: what a set of processes may use together", "kernel/include/kernel/cgroup_types.h", True),
    ("kernel/process/cred.cee", "kernel/process/cred.c", "The credential rules (cred.h)", None, False),
    ("kernel/process/itimer.cee", "kernel/process/itimer.c",
     "ITIMER_REAL: SIGALRM after a delay, and every interval (process.h)", None, True),
    ("kernel/process/ptrace.cee", "kernel/process/ptrace.c", "Tracing a process (ptrace)", None, True),
    ("kernel/process/ptimer.cee", "kernel/process/ptimer.c", "POSIX timers (timer_create)",
     "kernel/include/kernel/ptimer_types.h", True),
    ("kernel/process/spec_control.cee", "kernel/process/spec_control.c",
     "What a thread may ask of the processor's running ahead (prctl's speculation control)", None, True),
    ("kernel/process/sigsend.cee", "kernel/process/sigsend.c", "Sending a signal to a process or a thread (signal.h)", None, True),
    ("kernel/core/extable.cee", "kernel/core/extable.c", "The exception fixup table (extable.h)", None, False),
    ("kernel/core/utsns.cee", "kernel/core/utsns.c", "The uts namespace (utsns.h)", None, True),
    ("kernel/arch/aarch64/pci.cee", "kernel/arch/aarch64/pci.c", "No legacy PCI or PCI I/O on AArch64 (arch/pci.h)",
     None, False),
    ("kernel/arch/x86_64/pit.cee", "kernel/arch/x86_64/pit.c", "The 8254 PIT as a test interrupt source (testhooks.h)",
     None, False),
    ("kernel/arch/x86_64/pci_legacy.cee", "kernel/arch/x86_64/pci_legacy.c",
     "PCI configuration mechanism #1 and PCI I/O space (arch/pci.h)", None, True),
    ("drivers/vmbus/vmbus.cee", "drivers/vmbus/vmbus.c",
     "Hyper-V's VMBus and the SCSI disks on it (DRV-20; vmbus_init, called by bootfs.cee)",
     "kernel/include/kernel/vmbus_types.h", True),
    ("drivers/vmbus/netvsc.cee", "drivers/vmbus/netvsc.c", "Hyper-V's network adapter (DRV-22; called by vmbus.cee)",
     "kernel/include/kernel/netvsc_types.h", True),
    ("kernel/arch/x86_64/pic.cee", "kernel/arch/x86_64/pic.c", "The legacy 8259A PICs, remapped and masked (x86/pic.h)",
     None, False),
    ("kernel/arch/x86_64/poweroff.cee", "kernel/arch/x86_64/poweroff.c",
     "Power off through ACPI's soft-off state (arch/shutdown.h)", None, True),
    ("kernel/arch/x86_64/spec.cee", "kernel/arch/x86_64/spec.c",
     "The speculative-execution policy on x86-64 (docs/kernel/security/speculation.md)",
     "kernel/include/kernel/x86_spec_types.h", True),
    ("kernel/arch/x86_64/nested.cee", "kernel/arch/x86_64/nested.c",
     "An x86 guest's nested page tables, AMD-V's and VT-x's (x86/svm.h, x86/vmx.h)", None, False),
    ("kernel/arch/x86_64/pti.cee", "kernel/arch/x86_64/pti.c",
     "Page tables of their own for programs, where Meltdown needs them (x86/pti.h)", None, True),
    ("kernel/arch/aarch64/spec.cee", "kernel/arch/aarch64/spec.c",
     "The speculative-execution policy on AArch64 (docs/kernel/security/speculation.md)",
     "kernel/include/kernel/aarch64_spec_types.h", True),
    ("kernel/arch/x86_64/trapframe.cee", "kernel/arch/x86_64/trapframe.c",
     "What generic code asks of a trap's frame (arch/trap.h)", None, False),
    ("kernel/arch/x86_64/modreloc.cee", "kernel/arch/x86_64/modreloc.c",
     "x86-64 relocations for ET_REL kernel modules (arch/module.h)", None, False),
    ("kernel/arch/x86_64/i8042.cee", "kernel/arch/x86_64/i8042.c",
     "The PS/2 controller: a laptop's keyboard and touchpad (i8042_init, called by input.cee)", None, True),
    ("kernel/arch/aarch64/i8042.cee", "kernel/arch/aarch64/i8042.c", "No PS/2 controller on AArch64 (i8042_init)", None,
     False),
    ("drivers/pci/pch_usb.cee", "drivers/pci/pch_usb.c",
     "Intel's switchable USB ports routed to the xHCI controller (pci_route_usb3_ports, called by pci_init)", None, True),
    ("kernel-services/input/input.cee", "kernel-services/input/input.c",
     "/dev/input: the keyboard and the pointer for one program (vfs.h)", None, True),
    ("kernel-services/audio/dsp.cee", "kernel-services/audio/dsp.c", "/dev/dsp, which plays sound",
     "kernel/include/kernel/dsp_types.h", True),
    ("kernel-services/audio/alsa.cee", "kernel-services/audio/alsa.c",
     "/dev/snd: ALSA's interface to the same card, for Linux programs", "kernel/include/kernel/alsa_types.h", True),
    ("kernel-services/input/display.cee", "kernel-services/input/display.c",
     "/dev/display: the screen for one program, the boot framebuffer or a driver's (display_dev_init, called by input.cee)", None, True),
    ("kernel/object/console_obj.cee", "kernel/object/console_obj.c", "The console kobject (object.h, tty.h)", None, True),
    ("kernel/module/modsig.cee", "kernel/module/modsig.c", "Module signature trailer verification (modsig.h)", None,
     False),
    ("kernel/module/ksym.cee", "kernel/module/ksym.c", "The exported symbol table and sorted lookup (ksym.h)", None,
     False),
    ("kernel/core/shutdown.cee", "kernel/core/shutdown.c", "Orderly kernel termination (shutdown.h)", None, True),
    ("kernel/security/keyring.cee", "kernel/security/keyring.c", "The trusted key ring's lookup (keyring.h)", None,
     False),
    ("kernel/core/bootarchive.cee", "kernel/core/bootarchive.c", "The boot archive's ustar parsing (bootarchive.h)",
     None, False),
    ("kernel/core/bootfs.cee", "kernel/core/bootfs.c", "Boot composition of the filesystem namespace (bootfs.h)",
     None, False),
    ("kernel/core/entropy_health.cee", "kernel/core/entropy_health.c", "The entropy sources' health tests",
     "kernel/include/kernel/entropy_types.h", True),
    ("kernel/core/jitter.cee", "kernel/core/jitter.c", "CPU timing jitter as an entropy source (jitter.h)", None,
     False),
    ("kernel/core/fwcfg.cee", "kernel/core/fwcfg.c", "Boot parameters from the firmware configuration (fwcfg.h)", None,
     False),
    ("kernel/scheduler/fair.cee", "kernel/scheduler/fair.c",
     "The weighted fair share at the default priority level (fair.h)", None, False),
    ("kernel/scheduler/lead.cee", "kernel/scheduler/lead.c", "Where a new thread begins at the fair level (sched.h)", None,
     False),
    ("kernel/scheduler/preempt.cee", "kernel/scheduler/preempt.c",
     "Whether a wake interrupts the running thread (sched.h)", None, False),
    ("kernel/object/object.cee", "kernel/object/object.c", "The reference-counted kernel object header (object.h)", None,
     False),
    ("kernel/object/handle.cee", "kernel/object/handle.c", "The per-process handle table (handle.h)",
     "kernel/include/kernel/handle_types.h", False),
    ("kernel/scheduler/wait.cee", "kernel/scheduler/wait.c", "Wait queues (wait.h)",
     "kernel/include/kernel/wait_types.h", False),
    ("kernel/scheduler/completion.cee", "kernel/scheduler/completion.c", "One-shot completions (completion.h)",
     "kernel/include/kernel/completion_types.h", False),
    ("kernel/scheduler/semaphore.cee", "kernel/scheduler/semaphore.c", "Counting semaphores (semaphore.h)",
     "kernel/include/kernel/semaphore_types.h", False),
    ("kernel/scheduler/waketest.cee", "kernel/scheduler/waketest.c",
     "The scheduler's self-test sched-wake-moved", None, True),
    ("kernel/scheduler/mutex.cee", "kernel/scheduler/mutex.c", "Sleeping mutexes with priority inheritance (mutex.h)",
     "kernel/include/kernel/mutex_types.h", False),
    ("kernel/iommu/pt.cee", "kernel/iommu/pt.c", "The IOMMU page-table walker (iommu_pt.h)", None, True),
    ("drivers/iommu/dmar.cee", "drivers/iommu/dmar.c", "The DMAR table's device scopes and reserved memory regions",
     None, True),
    ("kernel/core/quiesce.cee", "kernel/core/quiesce.c", "Quiescence: epoch-based reclamation (quiesce.h)",
     "kernel/include/kernel/quiesce_types.h", False),
    ("kernel/device/hidtest.cee", "kernel/device/hidtest.c", "The self-tests hid-arm, hid-keyboard and hid-mouse", None, True),
    ("kernel/ipc/pipetest.cee", "kernel/ipc/pipetest.c", "The self-test ipc-pipe", None, True),
    ("kernel/ipc/pipe.cee", "kernel/ipc/pipe.c", "The pipe's ring, and anonymous pipes over it (pipe.h)",
     "kernel/include/kernel/pipe_types.h", False),
    ("kernel/ipc/fifo.cee", "kernel/ipc/fifo.c", "Named pipes: the pipe's ring behind a filesystem node (fifo.h)",
     "kernel/include/kernel/fifo_types.h", False),
    ("kernel/core/crc32c.cee", "kernel/core/crc32c.c", "CRC-32C", "kernel/include/kernel/crc32c.h", False),
    ("kernel/device/firmware.cee", "kernel/device/firmware.c",
     "A device's firmware: a file under /lib/firmware, read whole for its driver", "kernel/include/kernel/firmware.h",
     False),
    ("kernel/device/firmwaretest.cee", "kernel/device/firmwaretest.c", "The self-test firmware, of firmware.cee", None,
     False),
    ("kernel-services/filesystem/cosmofs/cosmofs_reach.cee", "kernel-services/filesystem/cosmofs/cosmofs_reach.c",
     "cosmofs's tree walk: every block one tree reaches (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_clone.cee", "kernel-services/filesystem/cosmofs/cosmofs_clone.c",
     "cosmofs's writable clones of a snapshot (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_rollback.cee", "kernel-services/filesystem/cosmofs/cosmofs_rollback.c",
     "cosmofs's rollback: the record, the request, cancel, BOOT_OK and the switch at mount (cosmofs_internal.h)", None,
     True),
    ("kernel-services/filesystem/cosmofs/cosmofs_scrub.cee", "kernel-services/filesystem/cosmofs/cosmofs_scrub.c",
     "cosmofs's scrub: every block of every tree, every copy, paced (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_crypt.cee", "kernel-services/filesystem/cosmofs/cosmofs_crypt.c",
     "cosmofs's keys: the key blocks, the key table and the /dev/fsctl key operations (cosmofs.h, cosmofs_internal.h)",
     None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_resilver.cee", "kernel-services/filesystem/cosmofs/cosmofs_resilver.c",
     "cosmofs's resilver, its thread and the pool commands (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_member.cee", "kernel-services/filesystem/cosmofs/cosmofs_member.c",
     "cosmofs's members: labels, assembly, copy state, the member table, read repair (cosmofs_internal.h)", None,
     True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_media.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_media.c",
     "cosmofs's self-tests of the media: badmap, snapshot, mirror, mirror-stale, compress (cosmofs.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_extent.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_extent.c",
     "cosmofs's self-tests of a file's runs: extent-bound, -rebuild, -raw, -fail (cosmofs.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_rollback.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_rollback.c",
     "cosmofs's self-tests of rollbacks and clones (cosmofs.h, cosmofs_internal.h, cosmofstest.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_b2.cee", "kernel-services/filesystem/cosmofs/cosmofstest_b2.c",
     "cosmofs's self-tests of roadmap 1.2 B2: replay, check-dev, the scrub (cosmofs.h, cosmofs_internal.h)", None,
     True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_basic.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_basic.c",
     "cosmofs's self-tests of the scratch disk and the transaction engine (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_copies.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_copies.c",
     "cosmofs's self-tests of a mirror's copies and the resilver (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_freelog.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_freelog.c",
     "cosmofs's self-tests of symlinks, the free record and the snapshot deadlists (cosmofs.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_names.cee", "kernel-services/filesystem/cosmofs/cosmofstest_names.c",
     "cosmofs's self-tests of old formats, two members, snapshot identity, long names and links (cosmofs.h)", None,
     True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_check.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_check.c",
     "cosmofs's self-tests of encryption, the member table and the structural check (cosmofs.h, cosmofstest.h)",
     None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_orphan.cee",
     "kernel-services/filesystem/cosmofs/cosmofstest_orphan.c",
     "cosmofs's self-tests of the orphan record, the check's partial answers and /dev/fsctl (cosmofs.h, fsctl.h)",
     None, True),
    ("kernel-services/filesystem/cosmofs/cosmofstest_lib.cee", "kernel-services/filesystem/cosmofs/cosmofstest_lib.c",
     "what cosmofs's self-tests share: files, the engine mount, the check's fixture (cosmofs.h, cosmofstest.h)", None,
     True),
    ("kernel-services/filesystem/cosmofs/cosmofscrash.cee", "kernel-services/filesystem/cosmofs/cosmofscrash.c",
     "cosmofs's crash-consistency self-test, cosmofs-replay (cosmofs.h, ramblk.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_keytest.cee", "kernel-services/filesystem/cosmofs/cosmofs_keytest.c",
     "cosmofs's self-test of an encrypted root's pool, format 14 (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_dir.cee", "kernel-services/filesystem/cosmofs/cosmofs_dir.c",
     "cosmofs's directory operations (cosmofs_internal.h)", None, True),
    ("kernel-services/vfs/vfstest_base.cee", "kernel-services/vfs/vfstest_base.c",
     "the VFS's self-tests of crc32c, the page cache, symlinks, ramfs, fsync, namespaces and concurrency (vfs.h)",
     None, True),
    ("kernel-services/vfs/vfstest_wb.cee", "kernel-services/vfs/vfstest_wb.c",
     "the VFS's self-tests of write-back errors, the dirty bound, the benches and pinned frames (vfs.h)", None, True),
    ("kernel-services/vfs/vfstest_walk.cee", "kernel-services/vfs/vfstest_walk.c",
     "the VFS's self-tests of renames, named lookups and unmounts from a start (vfs.h)", None, True),
    ("kernel-services/vfs/vfstest_fill.cee", "kernel-services/vfs/vfstest_fill.c",
     "the VFS's self-tests of filled reads and dirty-bounded writers (vfs.h, aio.h)", None, True),
    ("kernel-services/vfs/vfstest_dev.cee", "kernel-services/vfs/vfstest_dev.c",
     "the VFS's self-tests of /dev/fsctl, character devices and the syscall bounce (vfs.h, fsctl.h)", None, True),
    ("kernel-services/vfs/vfstest_mount.cee", "kernel-services/vfs/vfstest_mount.c",
     "the VFS's self-tests of page budgets, cache limits, the last put and mounts' names and pins (vfs.h)", None,
     True),
    ("kernel-services/vfs/notify.cee", "kernel-services/vfs/notify.c", "Watching files: inotify's watchers (vfs.h)",
     "kernel/include/kernel/notify_types.h", True),
    ("kernel-services/vfs/vfs_vnode.cee", "kernel-services/vfs/vfs_vnode.c",
     "The VFS's vnodes: allocation, the hash, the last put and its release, stat, and the held-walk seam (vfs.h)",
     None, True),
    ("kernel-services/vfs/vfs_mount.cee", "kernel-services/vfs/vfs_mount.c",
     "The VFS's mounts: the registry, mount and unmount, the root switched, sync, the device claims, init, formats "
     "and passes (vfs.h, vfs_internal.h)", None, True),
    ("kernel-services/vfs/vfs_walk.cee", "kernel-services/vfs/vfs_walk.c",
     "The VFS's path walk: permissions, attributes and owners, links expanded, lookups and an open's walk (vfs.h)",
     None, True),
    ("kernel-services/vfs/vfs_file.cee", "kernel-services/vfs/vfs_file.c",
     "The VFS's open files: the object, reads and writes, streams, seeks, syncs and flushes, listings and fills "
     "(vfs.h)", None, True),
    ("kernel-services/vfs/vfs_dir.cee", "kernel-services/vfs/vfs_dir.c",
     "The VFS's namespace operations: entries made, removed and renamed, truncation, stats and links (vfs.h)", None,
     True),
    ("kernel-services/vfs/fsctl.cee", "kernel-services/vfs/fsctl.c",
     "/dev/fsctl: mount listing, checks, scrubs, snapshots, pools and keys, and /proc/mounts (vfs.h, fsctl.h)", None,
     True),
    ("kernel-services/vfs/ramfs.cee", "kernel-services/vfs/ramfs.c",
     "ramfs: the in-memory filesystem, its character devices, anonymous files and the boot archive (vfs.h)", None,
     True),
    ("kernel-services/vfs/pagecache.cee", "kernel-services/vfs/pagecache.c",
     "The per-vnode page cache: lookups, reads and writes, write-back, reclaim and the dirty bound (pagecache.h)",
     None, True),
    ("kernel-services/vfs/blkctl.cee", "kernel-services/vfs/blkctl.c",
     "/dev/blkctl: the block devices' list, sector reads and writes, flushes, rescans and formats (blkctl.h)", None,
     True),
    ("kernel-services/vfs/nsfs.cee", "kernel-services/vfs/nsfs.c", "A process's namespaces as files",
     "kernel/include/kernel/nsfs_types.h", True),
    ("kernel-services/vfs/mountns.cee", "kernel-services/vfs/mountns.c",
     "Mount namespaces: the views, their copies and references, and visibility (mountns.h)", None, True),
    ("kernel-services/vfs/bind.cee", "kernel-services/vfs/bind.c",
     "Binds: a directory or a file mounted a second time (vfs.h)", None, True),
    ("kernel-services/vfs/overlay.cee", "kernel-services/vfs/overlay.c",
     "Overlays: directories shown as one, the topmost over the rest (vfs.h)", None, True),
    ("kernel-services/vfs/memdev.cee", "kernel-services/vfs/memdev.c",
     "/dev/null and /dev/zero (vfs.h)", None, True),
    ("kernel-services/vfs/devnodes.cee", "kernel-services/vfs/devnodes.c",
     "/dev/random, /dev/urandom, /dev/full, /dev/shm and the descriptors' names (vfs.h)", None, True),
    ("kernel-services/vfs/disknodes.cee", "kernel-services/vfs/disknodes.c",
     "The disks and their partitions as files in /dev (vfs.h)", None, True),
    ("kernel-services/vfs/loopdev.cee", "kernel-services/vfs/loopdev.c",
     "Files as disks: loop devices, /dev/loop-control and Linux's requests of them, for disknodes.cee",
     "kernel/include/kernel/loopdev_types.h", True),
    ("kernel-services/filesystem/sysfs/sysfs.cee", "kernel-services/filesystem/sysfs/sysfs.c",
     "/sys: processors, disks, network interfaces and PCI devices at Linux's paths (vfs.h)", None, True),
    ("kernel-services/filesystem/cgroupfs/cgroupfs.cee", "kernel-services/filesystem/cgroupfs/cgroupfs.c",
     "The control groups as files, as Linux's cgroup2 has them", "kernel/include/kernel/cgroupfs_types.h", True),
    ("kernel-services/filesystem/procfs/procmore.cee", "kernel-services/filesystem/procfs/procmore.c",
     "The texts of a process's memory map and of /proc/sys, for procfs.cee", "kernel/include/kernel/procmore_types.h",
     True),
    ("kernel-services/filesystem/procfs/procfs.cee", "kernel-services/filesystem/procfs/procfs.c",
     "/proc: processes, their files, links and handles, the system files and /proc/net's paths (vfs.h)", None, True),
    ("kernel-services/filesystem/fat/fat.cee", "kernel-services/filesystem/fat/fat.c",
     "FAT12, FAT16 and FAT32 volumes, read only (vfs.h)", "kernel/include/kernel/fat.h", True),
    ("kernel-services/filesystem/ext/ext.cee", "kernel-services/filesystem/ext/ext.c",
     "ext2, ext3 and ext4 volumes, read only (vfs.h)", "kernel/include/kernel/ext.h", True),
    ("kernel-services/filesystem/iso/iso.cee", "kernel-services/filesystem/iso/iso.c",
     "CDs, DVDs and images of them (ISO 9660), read only (vfs.h)", "kernel/include/kernel/iso.h", True),
    ("kernel-services/filesystem/cosmofs/cosmofs.cee", "kernel-services/filesystem/cosmofs/cosmofs.c",
     "cosmofs's directory blocks, the .snapshots directory and the tree locks (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_vnode.cee", "kernel-services/filesystem/cosmofs/cosmofs_vnode.c",
     "cosmofs's vnodes and the write-through of their inodes (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_file.cee", "kernel-services/filesystem/cosmofs/cosmofs_file.c",
     "a cosmofs regular file's vnode operations (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_data.cee", "kernel-services/filesystem/cosmofs/cosmofs_data.c",
     "a cosmofs file's runs, map, block and record writes and truncation (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_csum.cee", "kernel-services/filesystem/cosmofs/cosmofs_csum.c",
     "cosmofs's file checksums, verified reads, compressed records and the raises to 14 and 15 "
     "(cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_snapctl.cee", "kernel-services/filesystem/cosmofs/cosmofs_snapctl.c",
     "cosmofs's snapshots through /dev/fsctl (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_core.cee", "kernel-services/filesystem/cosmofs/cosmofs_core.c",
     "cosmofs's mount, unmount, writeback thread and first-change mark (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_hooks.cee", "kernel-services/filesystem/cosmofs/cosmofs_hooks.c",
     "cosmofs's stats, key operations on a mount and test hooks (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_corrupt.cee", "kernel-services/filesystem/cosmofs/cosmofs_corrupt.c",
     "cosmofs's corruption hook for the structural check's tests (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_format.cee", "kernel-services/filesystem/cosmofs/cosmofs_format.c",
     "cosmofs's format: a pool made, its test hooks for older formats and poisoned records (cosmofs.h, "
     "cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_commit.cee", "kernel-services/filesystem/cosmofs/cosmofs_commit.c",
     "cosmofs's commit, its bitmap fixpoint, and the free and orphan records (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_alloc.cee", "kernel-services/filesystem/cosmofs/cosmofs_alloc.c",
     "cosmofs's allocator, free and orphan lists, and inode map (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_buf.cee", "kernel-services/filesystem/cosmofs/cosmofs_buf.c",
     "cosmofs's header and superblock seals and the buffer cache (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_snap.cee", "kernel-services/filesystem/cosmofs/cosmofs_snap.c",
     "cosmofs's snapshots: the list, deadlists, create, delete, the raise to 12 (cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cosmofs_check.cee", "kernel-services/filesystem/cosmofs/cosmofs_check.c",
     "cosmofs's structural check and the check of an unmounted device (cosmofs.h, cosmofs_internal.h)", None, True),
    ("kernel-services/filesystem/cosmofs/cfsparse.cee", "kernel-services/filesystem/cosmofs/cfsparse.c",
     "cosmofs's decoders of on-disk metadata (cosmofs_internal.h)", None, False),
    ("kernel/process/elfparse.cee", "kernel/process/elfparse.c", "The user executable validator (elf.h)", None, False),
    ("kernel/process/execread.cee", "kernel/process/execread.c", "Reading a program from its file (elf.h)", None, True),
    ("kernel/process/limits.cee", "kernel/process/limits.c", "Resource limits (rlimit.h, process.h)", None, True),
    ("kernel/syscall/personality.cee", "kernel/syscall/personality.c",
     "Which personality runs a program (process.h)", None, True),
    ("kernel/syscall/uaccess.cee", "kernel/syscall/uaccess.c", "Kernel access to user memory (uaccess.h)", None,
     True),
    ("kernel/syscall/uaccesstest.cee", "kernel/syscall/uaccesstest.c",
     "The self-tests of the exception fixups and the user-access guard: uaccess, uaccess-guard", None, True),
    ("kernel/syscall/seccomp.cee", "kernel/syscall/seccomp.c", "The filters a Linux program puts on its calls (seccomp)", None,
     True),
    ("kernel/syscall/syscall.cee", "kernel/syscall/syscall.c",
     "The system-call dispatcher, the filter and the counters (syscall.h)", None, True),
    ("kernel/syscall/native.cee", "kernel/syscall/native.c",
     "The native personality's system-call table and its record (process.h)", None, False),
    ("kernel/syscall/jobctl.cee", "kernel/syscall/jobctl.c",
     "The native calls on sessions, the terminal, credentials, limits and blocking (syscall.h)", None, False),
    ("kernel/syscall/threads.cee", "kernel/syscall/threads.c",
     "The native calls on threads, futexes, sleeping and the clocks (syscall.h)", None, False),
    ("kernel/syscall/files.cee", "kernel/syscall/files.c",
     "The native calls on paths and open files (syscall.h)", None, False),
    ("kernel/syscall/mount.cee", "kernel/syscall/mount.c",
     "Mounting, unmounting and switching the root (syscall.h)", None, True),
    ("kernel/syscall/mmap.cee", "kernel/syscall/mmap.c", "The native calls on mappings (syscall.h)", None, False),
    ("kernel/syscall/io.cee", "kernel/syscall/io.c",
     "The bounce, reading and writing an object, and the native read, write, log and close (syscall.h)", None, True),
    ("kernel/syscall/sockets.cee", "kernel/syscall/sockets.c", "The native calls on sockets (syscall.h)", None, False),
    ("kernel/syscall/procs.cee", "kernel/syscall/procs.c",
     "The native calls on processes, the aio ring, pipes, handles and introspection, and the shared fstat (syscall.h)",
     None, True),
    ("kernel/syscall/sysctl.cee", "kernel/syscall/sysctl.c",
     "The native sysctl read and write, reboot and getrandom (syscall.h)", None, True),
    ("kernel/module/modelf.cee", "kernel/module/modelf.c", "ET_REL module image validation and layout (modelf.h)", None,
     False),
    ("kernel/module/modspec.cee", "kernel/module/modspec.c", "The module.cycle= specification's parsers (module.h)", None,
     False),
    ("compat/linux/lxconv.cee", "compat/linux/lxconv.c",
     "The Linux personality's decoders, and the conversions fuzz_linux drives (convert.h)", None, False),
    ("compat/linux/netioctl.cee", "compat/linux/netioctl.c",
     "Linux's interface ioctls on a socket (linux_internal.h)", None, True),
    ("compat/linux/sigcalls.cee", "compat/linux/sigcalls.c",
     "Linux's signal system calls (linux_internal.h)", None, True),
    ("compat/linux/lxcmsg.cee", "compat/linux/lxcmsg.c", "The control messages of Linux's sendmsg and recvmsg on inet sockets",
     None, True),
    ("compat/linux/lxsock.cee", "compat/linux/lxsock.c", "Linux's socket system calls (linux_internal.h)", None, False),
    ("compat/linux/lxproc.cee", "compat/linux/lxproc.c",
     "Linux's fork, vfork, clone, execve and the affinity calls (linux_internal.h)", None, False),
    ("compat/linux/lxsys.cee", "compat/linux/lxsys.c",
     "Linux's sysinfo, uname, sethostname and getrandom (linux_internal.h)", None, False),
    ("compat/linux/lxpoll.cee", "compat/linux/lxpoll.c", "Linux's poll, ppoll, select and pselect6 (linux_internal.h)",
     None, False),
    ("compat/linux/lxns.cee", "compat/linux/lxns.c", "Linux's unshare, setns and clone's namespaces",
     "kernel/include/kernel/lxns_types.h", True),
    ("compat/linux/lxmount.cee", "compat/linux/lxmount.c",
     "Linux's mount, umount2, statfs and fstatfs (linux_internal.h)", None, True),
    ("compat/linux/lxswap.cee", "compat/linux/lxswap.c",
     "Linux's swapon and swapoff, and what locking memory means", None, True),
    ("compat/linux/lxbase.cee", "compat/linux/lxbase.c",
     "Linux's path and descriptor helpers: lx_get_path, lx_at_base, lx_file_of (linux_internal.h)", None, False),
    ("compat/linux/lxmem.cee", "compat/linux/lxmem.c",
     "Linux's memory calls: brk, mmap, mprotect, mremap and System V shm (linux_internal.h)", None, True),
    ("compat/linux/lxattr.cee", "compat/linux/lxattr.c",
     "Linux's chmod, chown, chroot and utimensat families (linux_internal.h)", None, False),
    ("compat/linux/lxname.cee", "compat/linux/lxname.c",
     "Linux's calls on names and descriptors: unlinkat, rename, dup, pipe, fcntl (linux_internal.h)", None, True),
    ("compat/linux/lxlock.cee", "compat/linux/lxlock.c", "Linux's file locks: fcntl's and flock (linux_internal.h)", None,
     False),
    ("compat/linux/lxcopy.cee", "compat/linux/lxcopy.c", "Linux's copies between descriptors and a file's size", None,
     True),
    ("compat/linux/lxptimer.cee", "compat/linux/lxptimer.c", "timer_create and its family (linux_internal.h)", None, True),
    ("compat/linux/lxptrace.cee", "compat/linux/lxptrace.c", "ptrace and process_vm_readv (linux_internal.h)", None, True),
    ("compat/linux/lxinotify.cee", "compat/linux/lxinotify.c", "inotify's calls (linux_internal.h)", None, True),
    ("compat/linux/lxclock.cee", "compat/linux/lxclock.c", "adjtimex and clock_adjtime (linux_internal.h)", None, True),
    ("compat/linux/lxmore.cee", "compat/linux/lxmore.c", "Linux's smaller calls, and the calls by number", None, True),
    ("compat/linux/lxtty.cee", "compat/linux/lxtty.c",
     "Linux's ioctl: a terminal's requests, a character device's, a socket's (linux_internal.h)", None, False),
    ("compat/linux/lxio.cee", "compat/linux/lxio.c",
     "Linux's reads, writes and opens: read, pread64, writev, openat, lseek (linux_internal.h)", None, True),
    ("compat/linux/lxstat.cee", "compat/linux/lxstat.c",
     "Linux's stat calls and symbolic links (linux_internal.h)", None, True),
    ("compat/linux/lxfd.cee", "compat/linux/lxfd.c",
     "Linux's eventfd, signalfd, timerfd, memfd_create, ftruncate and epoll (linux_internal.h)", None, True),
    ("compat/linux/lxdir.cee", "compat/linux/lxdir.c",
     "Linux's getdents64, mkdir, rmdir, unlink, access and mknod (linux_internal.h)", None, True),
    ("compat/linux/lxhooks.cee", "compat/linux/lxhooks.c",
     "The Linux personality's process hooks, auxiliary vector and prctl (linux_internal.h)", None, True),
    ("kernel-services/vfs/devnum.cee", "kernel-services/vfs/devnum.c",
     "The numbers of the devices of bytes, by which mknod finds them again", None, True),
    ("kernel/tty/pty.cee", "kernel/tty/pty.c", "Pseudo-terminals and their file system", None, True),
    ("compat/linux/lxbpf.cee", "compat/linux/lxbpf.c", "Linux's bpf, for device filters", None, True),
    ("compat/linux/lxtime.cee", "compat/linux/lxtime.c",
     "Linux's calls on the clocks, sleeping, nice values and rebooting (linux_internal.h)", None, False),
    ("compat/linux/lxident.cee", "compat/linux/lxident.c",
     "Linux's calls on a process's identity, limits, credentials and sessions, and wait4 (linux_internal.h)", None,
     False),
    ("kernel-services/network/netparse.cee", "kernel-services/network/netparse.c",
     "The network receive path's decoders: frames, TCP segments, DHCP and DNS (netparse_types.h)",
     "kernel/include/kernel/net/netparse_types.h", False),
    ("kernel/core/fbvalid.cee", "kernel/core/fbvalid.c", "The framebuffer validator (bootinfo.h)", None, False),
    ("kernel/core/fbrules.cee", "kernel/core/fbrules.c",
     "The framebuffer console's rules that draw nothing: the log lines the screen shows, a colour as a pixel, the "
     "font's scale; the self-test console-log-floor (fbcon.h, console.h)", None, False),
    ("kernel/core/fbscreen.cee", "kernel/core/fbscreen.c",
     "The framebuffer console's screen: the text, the cursor and the escape sequences, as the Linux console's terminal; "
     "the self-test fb-escapes (fbcon.h)", None, True),
    ("kernel/tty/contty.cee", "kernel/tty/contty.c",
     "The console terminal's keys, as the Linux console's, their repeat, and its output's new lines (tty.h)", None, True),
    ("kernel/core/cmdline.cee", "kernel/core/cmdline.c", "The kernel command line (cmdline.h)", None, False),
    ("kernel/core/lz4_decode.cee", "kernel/core/lz4_decode.c", "The LZ4 block decoder (lz4.h)", None, False),
    ("kernel/core/lz4.cee", "kernel/core/lz4.c", "The LZ4 block compressor (lz4.h)", None, False),
    ("kernel/timer/wallclock.cee", "kernel/timer/wallclock.c",
     "The wall clock, set and steered: settimeofday, adjtimex (timer.h)", "kernel/include/kernel/wallclock_types.h", True),
    ("kernel/timer/rtcdev.cee", "kernel/timer/rtcdev.c", "/dev/rtc0, the real-time clock as Linux's RTC device (vfs.h)", None, False),
    ("kernel/security/programs.cee", "kernel/security/programs.c",
     "Which programs may run: signed lists of files (docs/kernel/security/design.md)", None, True),
    ("kernel/security/blake2b.cee", "kernel/security/blake2b.c", "BLAKE2b, plain and keyed (blake2b.h)", None, False),
    ("kernel/security/sha1.cee", "kernel/security/sha1.c", "SHA-1, HMAC-SHA1 and PBKDF2 with it, for WPA2",
     "kernel/include/kernel/sha1.h", False),
    ("kernel/security/aes.cee", "kernel/security/aes.c", "AES-128, CCM and the AES key wrap, for WPA2",
     "kernel/include/kernel/aes.h", False),
    ("kernel/security/wpatest.cee", "kernel/security/wpatest.c", "The self-test wpa-crypto, of sha1.cee and aes.cee", None,
     False),
    ("kernel/io/poll.cee", "kernel/io/poll.c", "io_poll: a wait on many objects at once (poll.h)", None, True),
    ("kernel/io/signalfd.cee", "kernel/io/signalfd.c", "A signalfd as an I/O object (signalfd.h)", None, False),
    ("kernel/io/eventfd.cee", "kernel/io/eventfd.c", "An eventfd counter as an I/O object (eventfd.h)", None, False),
    ("kernel/io/timerobj.cee", "kernel/io/timerobj.c", "A timer as a submittable I/O object, a timerfd (timerobj.h)", None, False),
    ("kernel/tty/ttydev.cee", "kernel/tty/ttydev.c", "/dev/console and /dev/tty (tty.h)", None, False),
    ("kernel/ipc/shm.cee", "kernel/ipc/shm.c", "The System V shared-memory segment registry (shm.h)", None, True),
    ("kernel/process/native_signal.cee", "kernel/process/native_signal.c",
     "The native personality's signal ABI: the frame, sigaction, sigprocmask, sigpending, sigreturn (syscall.h)", None, False),
    ("kernel-services/network/cksum.cee", "kernel-services/network/cksum.c",
     "The Internet checksum over buffers and mbuf chains (cksum.h)", None, False),
    ("kernel-services/network/inet.cee", "kernel-services/network/inet.c",
     "The address helpers: netaddr equality, the user's sockaddr shape, and netaddr_str (inet.h)", None, False),
    ("kernel-services/network/ether.cee", "kernel-services/network/ether.c",
     "Ethernet framing and dispatch: ether_input, ether_output, eth_broadcast (ether.h)", None, False),
    ("kernel-services/network/loopback.cee", "kernel-services/network/loopback.c",
     "The lo interface: its static netif and ops table, transmit and the test filter (netif.h)", None, False),
    ("kernel-services/network/netns.cee", "kernel-services/network/netns.c",
     "Network namespaces: their numbers, who is in which, and their end (netns.md)",
     "kernel/include/kernel/net/netns_types.h", True),
    ("kernel-services/network/netdev.cee", "kernel-services/network/netdev.c",
     "Interfaces that are only software: pairs (veth) and bridges (netns.md)",
     "kernel/include/kernel/net/netdev_types.h", True),
    ("kernel-services/network/netport.cee", "kernel-services/network/netport.c",
     "/dev/net/port: a virtual machine's place on a network that the machine is on (netns.md)",
     "kernel/include/kernel/net/netport_types.h", True),
    ("kernel-services/network/wlan.cee", "kernel-services/network/wlan.c",
     "Wi-Fi: the adapters, the networks they hear, and /dev/net/wlan", "kernel/include/kernel/wlan.h", True),
    ("kernel-services/network/wlanparse.cee", "kernel-services/network/wlanparse.c",
     "What Wi-Fi's frames say: a beacon or a probe response as the network it announces",
     "kernel/include/kernel/net/wlanparse.h", False),
    ("kernel-services/network/wlansta.cee", "kernel-services/network/wlansta.c",
     "Wi-Fi: a station that joins a network, agrees its keys and carries the interface's frames",
     "kernel/include/kernel/net/wlansta.h", True),
    ("kernel-services/network/wpa.cee", "kernel-services/network/wpa.c",
     "WPA2 with a passphrase: the handshake's keys and frames, and CCMP", "kernel/include/kernel/net/wpa.h", False),
    ("kernel-services/network/mbuf.cee", "kernel-services/network/mbuf.c",
     "Packet buffers: mbufs, clusters, chains, queues and their statistics (mbuf.h)", None, True),
    ("kernel-services/network/netif.cee", "kernel-services/network/netif.c",
     "The interface layer: the registry, the per-CPU receive queues and workers, transmit, work items (netif.h)", None, True),
    ("kernel-services/network/arp.cee", "kernel-services/network/arp.c",
     "Address resolution: the neighbour table, requests and replies, ageing (ether.h's ARP half)", None, True),
    ("kernel-services/network/nd.cee", "kernel-services/network/nd.c",
     "Neighbour discovery: the link-local neighbour table, solicitations and advertisements, ageing (ip.h's ND half)",
     None, True),
    ("drivers/storage/diskid.cee", "drivers/storage/diskid.c",
     "What a disk's device reports about itself: ATA IDENTIFY, NVMe Identify, SCSI INQUIRY and READ CAPACITY (diskid.h)",
     "kernel/include/kernel/diskid.h", False),
    ("kernel-services/network/ipv6.cee", "kernel-services/network/ipv6.c",
     "IPv6 input and output, its extension headers and fragments (ip.h's IPv6 half)", None, True),
    ("kernel-services/network/icmp6.cee", "kernel-services/network/icmp6.c",
     "ICMPv6: echo, errors sent and received, path MTU discovery, the dispatch of neighbour discovery (ip.h)", None,
     True),
    ("kernel-services/network/addr6.cee", "kernel-services/network/addr6.c",
     "IPv6 addresses beyond the link, the routes and name servers with them, router discovery, duplicates (ip.h)", None,
     True),
    ("kernel-services/network/ipv4.cee", "kernel-services/network/ipv4.c",
     "IPv4 input, output, routing and forwarding, ICMP, the rate limit and the path MTU cache (ip.h's IPv4 half)",
     None, True),
    ("kernel-services/network/ipfrag.cee", "kernel-services/network/ipfrag.c",
     "IPv4 and IPv6 reassembly: the datagrams whose fragments are still arriving, bounded in number, size and time",
     "kernel/include/kernel/net/ipfrag_types.h", True),
    ("kernel-services/network/udp.cee", "kernel-services/network/udp.c",
     "UDP over IPv4 and IPv6: binding, ephemeral ports, sending, the receive path, ICMP errors, the listing (udp.h)",
     None, True),
    ("kernel-services/network/raw.cee", "kernel-services/network/raw.c",
     "Raw ICMP sockets over IPv4: their pcbs, sends, and a copy of each ICMP message for every one (raw.h)", None, True),
    ("kernel-services/network/netinfo.cee", "kernel-services/network/netinfo.c",
     "What a datagram came with, and what was said of one that failed (recvmsg's control messages)",
     "kernel/include/kernel/net/netinfo.h", True),
    ("kernel-services/network/netlink.cee", "kernel-services/network/netlink.c",
     "Netlink sockets: their ports, groups and messages (AF_NETLINK)", None, True),
    ("kernel-services/network/rtnetlink.cee", "kernel-services/network/rtnetlink.c",
     "NETLINK_ROUTE: interfaces, addresses, routes and neighbours in Linux's messages", None, True),
    ("kernel-services/network/fw.cee", "kernel-services/network/fw.c",
     "The firewall: guests' and the host's rules and policies, the FORWARD, INPUT, host and OUTPUT chains, flows (fw.h)",
     "kernel/include/kernel/net/fw6_types.h", True),
    ("kernel-services/network/nat.cee", "kernel-services/network/nat.c",
     "Masquerade NAT and port forwarding over a bounded conntrack table, ICMP errors translated back (nat.h)",
     None, True),
    ("kernel-services/network/socket.cee", "kernel-services/network/socket.c",
     "The socket layer: blocking calls over the TCP, UDP, raw and unix transports, the error word (socket.h)",
     None, True),
    ("kernel-services/network/tcp.cee", "kernel-services/network/tcp.c",
     "TCP: the state machine, retransmission, congestion, the SYN cache and cookies, reassembly (tcp.h)",
     None, True),
    ("kernel-services/network/tcp_ring.cee", "kernel-services/network/tcp_ring.c",
     "TCP's byte rings: blocks of 64 KiB, grown under a bound for all of them (tcp.h)",
     "kernel/include/kernel/net/tcp_ring_types.h", True),
    ("kernel-services/network/tcp_ranges.cee", "kernel-services/network/tcp_ranges.c",
     "TCP's sets of sequence numbers: reassembly, selective acknowledgement, what to send again (tcp.h)",
     "kernel/include/kernel/net/tcp_ranges_types.h", True),
    ("kernel-services/network/dhcp.cee", "kernel-services/network/dhcp.c",
     "The DHCP client: one per autoconfigured interface, its lease, renewal and rebinding (dhcp.h)",
     None, True),
    ("kernel-services/network/tapsvc.cee", "kernel-services/network/tapsvc.c",
     "The tap's services: a DHCP server for its one guest and a DNS proxy to the upstream resolver (tapsvc.h)",
     "kernel/include/kernel/net/tapsvc_types.h", True),
    ("kernel-services/network/tap.cee", "kernel-services/network/tap.c",
     "A tap interface and its devices: /dev/net/tap's frame channel and /dev/net/tapctl's commands and snapshot (tap.h)",
     "kernel/include/kernel/net/tap_types.h", True),
    ("kernel-services/network/procnet.cee", "kernel-services/network/procnet.c",
     "/proc/net in Linux's formats: interfaces, routes, ARP, TCP and UDP sockets, IPv6 addresses (procnet.h)",
     None, True),
    ("kernel-services/network/nettest_base.cee", "kernel-services/network/nettest_base.c",
     "The network self-tests of the stack's base: mbufs, the queue, the checksum, the ARP table (selftest.h)",
     None, True),
    ("kernel-services/network/nettest_lo.cee", "kernel-services/network/nettest_lo.c",
     "The network self-tests over loopback: UDP, TCP transfers, the delayed ACK, a Nagle peer, the path MSS, loss (selftest.h, nettest.h)",
     "kernel/include/kernel/net/nettest_types.h", True),
    ("kernel-services/network/nettest_sockerr.cee", "kernel-services/network/nettest_sockerr.c",
     "The network self-tests of the socket's pending error and the receive hook's grace period (selftest.h, nettest.h)",
     "kernel/include/kernel/net/nettest_sockerr_types.h", True),
    ("kernel-services/network/nettest_tcp.cee", "kernel-services/network/nettest_tcp.c",
     "The network stack's hardening self-tests: the SYN cache, RFC 5961, reordering, keepalive, the ICMP limit, raw ICMP, non-blocking I/O (selftest.h, nettest.h)",
     "kernel/include/kernel/net/nettest_tcp_types.h", True),
    ("kernel-services/network/nettest_nif.cee", "kernel-services/network/nettest_nif.c",
     "The network self-tests of receive steering and checksum offload over fake interfaces (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_tap.cee", "kernel-services/network/nettest_tap.c",
     "The tap tests' frame builders and the tap, route, forwarding, tap-filter, DHCP and DNS self-tests (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_fwd.cee", "kernel-services/network/nettest_fwd.c",
     "The network self-tests of inbound port forwarding, many guests and the forwarding firewall (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_ctl.cee", "kernel-services/network/nettest_ctl.c",
     "The network self-test of the control channel, /dev/net/tapctl, and the walk of its snapshot (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_input.cee", "kernel-services/network/nettest_input.c",
     "The network self-test of the INPUT chain and the host chains' checksummed ICMP (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_hostin.cee", "kernel-services/network/nettest_hostin.c",
     "The network self-test of the host chain and the uplink's world side the host tests drive (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_hoststate.cee", "kernel-services/network/nettest_hoststate.c",
     "The network self-tests of the host's own state: the zero-window probe, sender SWS, the FIN that acks the last data, host flows (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_flows.cee", "kernel-services/network/nettest_flows.c",
     "The network self-tests of the operator's flow listing: NAT's and the firewall's flows and shares (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_output.cee", "kernel-services/network/nettest_output.c",
     "The network self-tests of the OUTPUT chain and its verdict carried into the connection (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_frag.cee", "kernel-services/network/nettest_frag.c",
     "The network self-test of IPv4 fragments over a real interface, out and in again (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_tapdev.cee", "kernel-services/network/nettest_tapdev.c",
     "The network self-tests of the tap device's readiness and the kernel's DHCP client (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_hooks.cee", "kernel-services/network/nettest_hooks.c",
     "The network self-tests that need the debug and fault-injection hooks: a pcb's timers against its free, a doubled frame (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_lifetime.cee", "kernel-services/network/nettest_lifetime.c",
     "The network self-tests of an interface's lifetime: registration, unregister against a parked neighbour retry, the flush's counts (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_ipv6.cee", "kernel-services/network/nettest_ipv6.c",
     "The network self-test of the firewall's IPv6 half in the running stack: net-firewall6 (selftest.h, nettest.h)", None, True),
    ("kernel-services/network/nettest_neigh.cee", "kernel-services/network/nettest_neigh.c",
     "The network self-tests of a neighbour entry per interface: ARP and ND on two links, input and resolve racing the down (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_worker.cee", "kernel-services/network/nettest_worker.c",
     "The network self-tests of an interface against the receive worker: unregister waits for input, a queue count per interface (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_accept.cee", "kernel-services/network/nettest_accept.c",
     "The network self-tests of accept against its races and the census against a wake reference, and the listen backlog (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_seam.cee", "kernel-services/network/nettest_seam.c",
     "The network self-tests held at a seam: one reading of the flag word, a tap's release order, the seeded cookie secret (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_nat.cee", "kernel-services/network/nettest_nat.c",
     "The network self-tests of masquerade across two taps and of a second interface taking over (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_nicbench.cee", "kernel-services/network/nettest_nicbench.c",
     "The NIC-path benchmark: ARP round trips at the driver boundary, a UDP window, the checksum's share (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_bench.cee", "kernel-services/network/nettest_bench.c",
     "The loopback benchmark: TCP with one and two flows and UDP, steering off and on (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_harness.cee", "kernel-services/network/nettest_harness.c",
     "The host harness's guest side: echo services and the back-connection's retried exchange (selftest.h, nettest.h)",
     None, True),
    ("kernel-services/network/nettest_frame.cee", "kernel-services/network/nettest_frame.c",
     "The network self-tests' release framework: the census, the releases however a test returns, the servers and the host's connect (selftest.h, nettest.h)",
     None, True),
    ("drivers/virtio/virtq_used.cee", "drivers/virtio/virtq_used.c",
     "The virtqueue's decoder of used elements (virtio.h; linked into the virtio module)", None, False),
    ("drivers/usb/xhci_handoff.cee", "drivers/usb/xhci_handoff.c",
     "Taking an xHCI controller from the firmware: USB Legacy Support (xhci_handoff.h; linked into the xhci module)",
     "kernel/include/kernel/xhci_handoff.h", False),
    ("drivers/usb/xhci_ep.cee", "drivers/usb/xhci_ep.c",
     "What an xHCI controller is told of an endpoint (xhci_ep.h; linked into the xhci module)",
     "kernel/include/kernel/xhci_ep.h", False),
    ("drivers/usb/usb_desc.cee", "drivers/usb/usb_desc.c",
     "The USB configuration descriptor decoder (usb.h; linked into the xhci module)", None, False),
    ("drivers/usb/usb_config.cee", "drivers/usb/usb_config.c",
     "Which of a USB device's configurations is used, and reading it (usb.h; linked into the xhci module)", None, True),
    ("drivers/acpi/acpi_parse.cee", "drivers/acpi/acpi_parse.c",
     "The ACPI table walker's decoders: checksum, RSDP, root table, MADT (acpi_internal.h)", None, False),
    ("drivers/acpi/acpi_sleep.cee", "drivers/acpi/acpi_sleep.c",
     "ACPI soft off: the FADT's control registers and the \\_S5 package (acpi_init calls acpi_sleep_init)",
     "kernel/include/kernel/acpi_sleep_types.h", True),
    ("drivers/acpi/aml.cee", "drivers/acpi/aml.c", "ACPI's machine language: the interpreter", None, False),
    ("drivers/acpi/aml_hw.cee", "drivers/acpi/aml_hw.c",
     "ACPI's machine language: the memory, ports and PCI settings that a program reaches", None, False),
    ("drivers/acpi/acpi_ns.cee", "drivers/acpi/acpi_ns.c",
     "ACPI's namespace: the tables loaded and started, _PTS, the power button", None, True),
    ("drivers/acpi/acpi_crs.cee", "drivers/acpi/acpi_crs.c", "ACPI's resource descriptors: _CRS and _AEI (acpi_crs_next)",
     "kernel/include/kernel/acpi_crs_types.h", False),
    ("drivers/acpi/acpi_bus.cee", "drivers/acpi/acpi_bus.c",
     "ACPI's devices on a bus of the device model, and a device's interrupt lines", None, True),
    ("drivers/acpi/acpi_events.cee", "drivers/acpi/acpi_events.c",
     "ACPI's events: general-purpose events, generic event devices, GPIO pins", None, True),
    ("drivers/acpi/acpi_clock.cee", "drivers/acpi/acpi_clock.c", "ACPI's time and alarm device as the clock", None, True),
    ("drivers/pci/pci_ignore.cee", "drivers/pci/pci_ignore.c", "pci.ignore=: functions that enumeration leaves out", None,
     True),
    ("kernel/arch/aarch64/acpi_event.cee", "kernel/arch/aarch64/acpi_event.c",
     "ACPI's fixed registers: none on AArch64", None, False),
    ("drivers/acpi/smbios.cee", "drivers/acpi/smbios.c",
     "What the firmware's SMBIOS tables say the machine is, for /sys (bootfs_init calls smbios_init)", None, True),
    ("drivers/acpi/tpm.cee", "drivers/acpi/tpm.c",
     "The TPM 2.0 and /dev/tpm0 (bootfs_disks_ready calls tpm_init)", None, True),
    ("libc/src/math.cee", "libc/src/math.c",
     "the native C library's <math.h> (docs/libc/math.md)", None, False),
    ("libc/src/fpconv.cee", "libc/src/fpconv.c",
     "a double as text and text as a double: printf's float conversions, strtod, strtof and atof", None, False),
    ("userland/system/cosmo-grow.cee", "userland/system/cosmo-grow.c",
     "cosmo-grow: a copied disk image's partition table moved to the disk's end, its root grown (roadmap 1.3 R2)",
     None, False),
    ("userland/system/seed.cee", "userland/system/seed.c",
     "A NoCloud seed's readers (ISO 9660, FAT) and its YAML subset, for cosmo-seed and the host test (roadmap 1.3 R2)",
     None, False),
    ("userland/system/metadata.cee", "userland/system/metadata.c",
     "What a cloud's settings service tells its machine (Amazon, Google, DigitalOcean, OpenStack), for cosmo-seed",
     None, False),
    ("userland/system/install_table.cee", "userland/system/install_table.c",
     "cosmo-install's partition tables: --list's types and free space, and --free's in-place edit of a disk's table",
     None, False),
    ("userland/system/cosmo-shrink.cee", "userland/system/cosmo-shrink.c",
     "cosmo-shrink: an NTFS partition shrunk in place, so cosmo-install --free has room beside Windows", None, False),
    ("userland/system/ntfs_shrink.cee", "userland/system/ntfs_shrink.c",
     "cosmo-shrink's NTFS: what a volume can give up, and its shrink in place without moving data", None, False),
    ("userland/system/install_copy.cee", "userland/system/install_copy.c",
     "cosmo-install's copy of one file into the new root (moved from cosmo-install.c)", None, False),
    ("userland/system/upgrade_parts.cee", "userland/system/upgrade_parts.c",
     "cosmo-upgrade's pure parts: the boot archive's header fields, the project's old address in a text (docs/development.md)",
     None, False),
    ("userland/system/upgrade_conf.cee", "userland/system/upgrade_conf.c",
     "cosmo-upgrade's move of the project's old address in /etc's two files (docs/development.md)", None, False),
    ("userland/lib/tpm2.cee", "userland/lib/tpm2.c",
     "What cosmo-tpm asks of a TPM 2.0 through /dev/tpm0 (docs/userland/design.md)", None, False),
    ("userland/lib/signedlists.cee", "userland/lib/signedlists.c",
     "The signed lists of files that a system carries (docs/kernel/security/design.md)", None, False),
    ("userland/lib/signedfile.cee", "userland/lib/signedfile.c",
     "A script about to start, looked at as a program is (docs/kernel/security/design.md)", None, False),
    ("userland/system/cosmo-programs.cee", "userland/system/cosmo-programs.c",
     "cosmo-programs: whether only signed programs run here", None, False),
    ("userland/system/espfile.cee", "userland/system/espfile.c",
     "A file of one sector on the ESP (docs/boot/design.md)", None, False),
    ("userland/system/cosmo-done.cee", "userland/system/cosmo-done.c",
     "cosmo-done: a boot completed (docs/boot/design.md, \"Older systems\")", None, False),
    ("userland/system/cosmo-tpm.cee", "userland/system/cosmo-tpm.c",
     "cosmo-tpm: an encrypted root whose key the TPM keeps (docs/userland/design.md)", None, False),
    ("userland/system/cosmo-seed.cee", "userland/system/cosmo-seed.c",
     "cosmo-seed: the SSH key, the host name and the network from a NoCloud seed (roadmap 1.3 R2)", None, False),
    ("userland/coreutils/sync.cee", "userland/coreutils/sync.c",
     "sync: commit every filesystem to its disk, a whole user program (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("userland/system/vmmtest.cee", "userland/system/vmmtest.c",
     "vmmtest: /dev/vmm as a VM engine uses it (roadmap 2.0 VM0's acceptance), a whole user program", None, False),
    ("userland/system/polltest.cee", "userland/system/polltest.c",
     "polltest: SYS_poll as an event loop uses it, a whole user program (rc.test; POLLTEST: PASS)", None, False),
    ("userland/system/screentest.cee", "userland/system/screentest.c",
     "screentest: /dev/display and /dev/input as a desktop uses them (tests/boot/display_test.py)", None, False),
    ("userland/system/trunctest.cee", "userland/system/trunctest.c",
     "trunctest: SYS_ftruncate from a program: grown, cut, refused (rc.test; TRUNCTEST: PASS)", None, False),
    ("userland/tests/tptest.cee", "userland/tests/tptest.c",
     "tptest: the thread pointer SYS_thread_create is given (rc.test; TPTEST: PASS)", None, False),
    ("userland/tests/porttest.cee", "userland/tests/porttest.c",
     "porttest: a guest on a card's network, through /dev/net/port (rc.test; PORTTEST: PASS)", None, False),
    ("userland/tests/mathtest.cee", "userland/tests/mathtest.c",
     "mathtest: <math.h>, printf's and strtod's doubles on the machine itself (rc.test; MATHTEST: PASS)", None, False),
    ("userland/system/locktest.cee", "userland/system/locktest.c",
     "locktest: SYS_file_lock from programs: excluded, shared, cut, waited for, given up (rc.test; LOCKTEST: PASS)",
     None, False),
    ("userland/system/pkgpack.cee", "userland/system/pkgpack.c",
     "pkgpack: a staged install into a signed package, for pkg build (userland.mk's USER_LIB_PROGRAMS)", None, False),
    ("userland/system/ed25519sign.cee", "userland/system/ed25519sign.c",
     "Ed25519 signatures made, for pkgpack", None, False),
    ("userland/system/syslogd.cee", "userland/system/syslogd.c",
     "syslogd: /dev/log and the kernel's messages into a file (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("userland/system/hostname.cee", "userland/system/hostname.c",
     "hostname: print or set the machine's name, a whole user program (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("userland/system/vmnet.cee", "userland/system/vmnet.c",
     "vmctl's network commands, port-forward, filter and flows (moved from vmctl.c with IPv6's rules, NET-5)", None, False),
    ("userland/system/ip.cee", "userland/system/ip.c",
     "ip: addresses, links, routes and neighbours shown, and IPv6's changed (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("userland/system/nft.cee", "userland/system/nft.c",
     "nft: the ports that Netavark publishes for containers (docs/userland/design.md)", None, False),
    ("userland/system/wifi.cee", "userland/system/wifi.c",
     "wifi: the Wi-Fi adapters and the networks they hear (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("userland/system/netcfg.cee", "userland/system/netcfg.c",
     "netcfg: the DHCP leases, and /etc/resolv.conf from them (userland.mk's USER_CEE_PROGRAMS)", None, False),
    ("pkg/pkgparse.cee", "pkg/pkgparse.c",
     "The package manager's decoders: tar, versions, names, paths, hex, times, manifests, the INDEX (pkgparse.h)",
     None, False),
    ("pkg/build.cee", "pkg/build.c",
     "pkg build and pkg keygen: the script that does them, run (pkg.h)", None, False),
    ("kernel/ceesafe/crash_test.cee", "kernel/ceesafe/crash_test.c",
     "The crash test crash-cee: a CeeSafe bounds check that fails on purpose (CRASH_TEST=5)",
     "kernel/include/ceesafe/crash_test.h", False),
    ("kernel/ceesafe/kcore_test.cee", "kernel/ceesafe/kcore_test.c",
     "The boot self-test of CeeSafe's kernel library (selftest cee-kcore)", None, True),
    ("kernel/ceesafe/async_test.cee", "kernel/ceesafe/async_test.c",
     "The boot self-test of CeeSafe's async executor (selftest cee-async; CeeSafe ADR 0039)", None, False),
]
# ceesafe/foreign.h (CeeSafe ADRs 0060-0061, ceesafec 0.12.0) is the C side's allocation calls, which rt.h includes from
# beside itself.
RUNTIME = [("ceesafe/rt.h", "kernel/include/ceesafe/rt.h"), ("ceesafe/foreign.h", "kernel/include/ceesafe/foreign.h"),
           ("ceesafe/embed.h", "kernel/include/ceesafe/embed.h"),
           ("ceesafe_rt_core.c", "kernel/ceesafe/ceesafe_rt_core.c")]
# The async executor (CeeSafe ADR 0039), which only a port that uses async emits: the same from each that does.
ASYNC_RUNTIME = ("ceesafe_rt_async.c", "kernel/ceesafe/ceesafe_rt_async.c")

# The device API every CeeSafe driver module is compiled with (drivers/ceesafe/README.md).
DEVICE_API = ["drivers/ceesafe/driver.cee", "drivers/ceesafe/virtio.cee", "drivers/ceesafe/pci.cee",
              "drivers/ceesafe/netif.cee", "drivers/ceesafe/usb.cee"]

# Each CeeSafe driver module: its name, its driver source, the C it generates, what it is, and its COSMO_MODULE
# entry (kernel/include/kernel/module.h): version, dependencies (comma separated) and capabilities. The source exports
# <name>_module_init and <name>_module_shutdown, which the entry names; build/module.mk links the module.
MODULES = [
    ("virtio_rng", "drivers/virtio/virtio_rng.cee", "drivers/virtio/virtio_rng.c",
     "The virtio entropy device (module virtio_rng)", "1.0", "virtio", "MODULE_CAP_DRIVER"),
    ("virtio_scsi", "drivers/virtio/virtio_scsi.cee", "drivers/virtio/virtio_scsi.c",
     "The virtio SCSI host and its disks (module virtio_scsi)", "1.0", "virtio", "MODULE_CAP_DRIVER"),
    ("alx", "drivers/network/alx.cee", "drivers/network/alx.c",
     "Qualcomm Atheros AR816x and Killer E2200/E2400/E2500 Ethernet (module alx)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("rtl8168", "drivers/network/rtl8168.cee", "drivers/network/rtl8168.c",
     "Realtek RTL8168/RTL8111 gigabit Ethernet (module rtl8168)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("rtl8125", "drivers/network/rtl8125.cee", "drivers/network/rtl8125.c",
     "Realtek RTL8125 2.5-gigabit Ethernet (module rtl8125)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("ena", "drivers/network/ena.cee", "drivers/network/ena.c",
     "Amazon's Elastic Network Adapter (module ena)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("gve", "drivers/network/gve.cee", "drivers/network/gve.c",
     "Google's virtual network adapter, gVNIC (module gve)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("vmxnet3", "drivers/network/vmxnet3.cee", "drivers/network/vmxnet3.c",
     "VMware's paravirtual Ethernet (module vmxnet3)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("igb", "drivers/network/igb.cee", "drivers/network/igb.c",
     "Intel 82576 to I226 Ethernet (module igb)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("iwm", "drivers/network/iwm.cee", "drivers/network/iwm.c",
     "Intel Wireless 3160 Wi-Fi (module iwm)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("hda", "drivers/audio/hda.cee", "drivers/audio/hda.c",
     "Intel High Definition Audio (module hda)", "1.0", "", "MODULE_CAP_DRIVER"),
    ("usb_audio", "drivers/usb/usb_audio.cee", "drivers/usb/usb_audio.c",
     "USB speakers and headsets of the standard class (module usb_audio)", "1.0", "xhci", "MODULE_CAP_DRIVER"),
    ("usb_ether", "drivers/usb/usb_ether.cee", "drivers/usb/usb_ether.c",
     "USB network adapters of the standard class, CDC Ethernet (module usb_ether)", "1.0", "xhci", "MODULE_CAP_DRIVER"),
    ("usb_hid", "drivers/usb/usb_hid.cee", "drivers/usb/usb_hid.c",
     "USB keyboards and mice (module usb_hid)", "1.0", "xhci", "MODULE_CAP_DRIVER"),
]
MODULE_RUNTIME = ("ceesafe_rt_core.c", "drivers/ceesafe/ceesafe_rt_core.c")
# The driver template (drivers/ceesafe/README.md): never built, but checked with the device API on every run but the
# build's own, so it keeps compiling as the API changes.
TEMPLATE = "drivers/ceesafe-template/template.cee"

MODULE_BANNER = """/*
 * {name} - {title}, generated from {source}
 * and the device API (drivers/ceesafe/driver.cee, virtio.cee, pci.cee, netif.cee, usb.cee).
 *
 * GENERATED: do not edit. Change {source} and run `make cee`
 * (scripts/cee-gen.py), which compiles it with the pinned ceesafec. The
 * module links CeeSafe's runtime (drivers/ceesafe/ceesafe_rt_core.c, also
 * generated) and the driver floor (drivers/ceesafe/driver_floor.c).
 */
"""

MODULE_ENTRY = """
/* The module's entry (kernel/include/kernel/module.h), from scripts/cee-gen.py's MODULES. */
#include <kernel/module.h>

COSMO_MODULE("{name}", "{version}", {name}_module_init, {name}_module_shutdown, "{deps}", {caps});
"""

BANNER = """/*
 * {name} - {title}, generated from {source}.
 *
 * GENERATED: do not edit. Change {source} and run `make cee`
 * (scripts/cee-gen.py), which compiles it with the pinned ceesafec. It needs
 * CeeSafe's runtime (kernel/include/ceesafe/rt.h, kernel/ceesafe/ceesafe_rt_core.c, also
 * generated) and a ceesafe_panic for the environment it is linked into
 * (kernel/ceesafe/ceesafe_panic.c in the kernel).
 */
"""


def ceesafec() -> str:
    exe = os.environ.get("CEESAFEC") or shutil.which("ceesafec")
    if exe is None:
        sys.exit(f"cee-gen: no ceesafec: set CEESAFEC or put ceesafec {CEESAFEC_VERSION} on PATH (see the usage in {__file__})")
    out = subprocess.run([exe, "--version"], capture_output=True, text=True).stdout.strip()
    if out != f"ceesafec {CEESAFEC_VERSION}":
        sys.exit(f"cee-gen: {exe} is '{out}', not the pinned ceesafec {CEESAFEC_VERSION}")
    return exe


# The ports that may use floating point: the C library's, for programs, whose vector registers the kernel saves, and
# their test. The kernel itself must not touch them (scripts/check-fpregs.sh), so every other port is compiled with
# --no-float.
FLOATS = {"libc/src/math.cee", "libc/src/fpconv.cee", "userland/tests/mathtest.cee"}


def generated(exe: str, work: Path) -> dict[str, str]:
    """Every generated file, by its path in the tree, as the pinned ceesafec makes it now."""
    files: dict[str, str] = {}
    for i, (source, target, title, header, kernel) in enumerate(PORTS):
        out = work / str(i)
        # The exports header is included by its name under kernel/include (kernel/handle_types.h): the generated C
        # includes it by that name rather than defining its structs again, and its guard comes from it (CeeSafe ADR 0030).
        include = None if header is None else str(Path(header).relative_to("kernel/include"))
        subprocess.run([exe, "build", "--profile", "freestanding", *([] if source in FLOATS else ["--no-float"]),
                        *(["--kernel", "cosmoos"] if kernel else []),
                        *(["--exports-header", include] if include else []), "--emit", "c", "-o", out, source],
                       cwd=ROOT, check=True)
        main = (out / "main.c").read_text()
        files[target] = BANNER.format(name=Path(target).name, title=title, source=source) + main
        if include is not None:
            exports = (out / include).read_text()
            files[header] = BANNER.format(name=Path(header).name, title=title + ": its C interface",
                                          source=source) + exports
        for made, path in RUNTIME:
            text = (out / made).read_text()
            if files.setdefault(path, text) != text:
                sys.exit(f"cee-gen: {source}'s {path} differs from the other ports'")
        made, path = ASYNC_RUNTIME
        if (out / made).exists():
            text = (out / made).read_text()
            if files.setdefault(path, text) != text:
                sys.exit(f"cee-gen: {source}'s {path} differs from the other async ports'")
    for i, (name, source, target, title, version, deps, caps) in enumerate(MODULES):
        out = work / f"module-{i}"
        subprocess.run([exe, "build", "--profile", "freestanding", "--no-float", "--kernel", "cosmoos", "--emit", "c",
                        "-o", out, *DEVICE_API, source], cwd=ROOT, check=True)
        files[target] = (MODULE_BANNER.format(name=Path(target).name, title=title, source=source)
                         + (out / "main.c").read_text()
                         + MODULE_ENTRY.format(name=name, version=version, deps=deps, caps=caps))
        made, path = MODULE_RUNTIME
        text = (out / made).read_text()
        if files.setdefault(path, text) != text:
            sys.exit(f"cee-gen: module {name}'s {path} differs from the other modules'")
    return files


# CeeSafe sources the kernel must refuse (roadmap 2.0 SA3: a sleep under a spin lock's guard does not compile). Each line
# marked `// error[N…]` must be refused with that code, and nothing else may be: the rest are the cases that compile.
NEGATIVE = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "tests" / "ceesafe" / "negative").glob("*.cee"))


def refused(exe: str) -> list[str]:
    """What each negative source's diagnostics got wrong, against its annotations; empty when every one is right."""
    wrong = []
    for source in NEGATIVE:
        expected = set()
        for number, line in enumerate((ROOT / source).read_text().splitlines(), 1):
            expected.update((number, code) for code in re.findall(r"//\s*error\[(N\d{4})\]", line))
        run = subprocess.run([exe, "check", "--profile", "freestanding", "--no-float", "--kernel", "cosmoos",
                              "--diagnostics-format=json", source], cwd=ROOT, capture_output=True, text=True)
        try:
            found = {(d["start"]["line"], d["code"]) for d in json.loads(run.stdout)["diagnostics"]
                     if d["severity"] == "error"}
        except (ValueError, KeyError):
            wrong.append(f"{source}: ceesafec gave no diagnostics: {(run.stdout + run.stderr).strip()[:200]}")
            continue
        wrong += [f"{source}:{n}: expected error[{c}], which ceesafec did not give" for n, c in sorted(expected - found)]
        wrong += [f"{source}:{n}: ceesafec gave error[{c}], which is not expected" for n, c in sorted(found - expected)]
        if not expected:
            wrong.append(f"{source}: no `// error[N…]` line: a negative test must expect a refusal")
    run = subprocess.run([exe, "check", "--profile", "freestanding", "--no-float", "--kernel", "cosmoos", *DEVICE_API,
                          TEMPLATE], cwd=ROOT, capture_output=True, text=True)
    if run.returncode != 0:
        wrong.append(f"{TEMPLATE}: does not compile with the device API: {(run.stdout + run.stderr).strip()[:300]}")
    return wrong


# A kernel thread's stack (kernel/thread.h's THREAD_STACK_SIZE), which no call path inside one source may take more of.
STACK_LIMIT = 16384

# Sources whose paths the report counts past that although they fit. A recursion of several functions counts as the sum of
# all their frames, times the sum of their stated depths and one (tooling.md §15.1), and no source is let off stating them.
STACK_LIMITS = {
    # 41 functions, whose depths add up to 22: 109,512 bytes on x86-64 and 200,288 on AArch64. With each function only as
    # deep as its own check lets it, the deepest path takes 3,280 and 4,192 (docs/audit/2026-12-29-stack-check-report.md).
    "drivers/acpi/aml.cee": 256 * 1024,
}

# Sources that the stack check must refuse and accept: a check that no longer checks would pass everything else.
STACK_TESTS = {"tests/ceesafe/stack/unbounded.cee": False, "tests/ceesafe/stack/stated.cee": True}


def stack(exe: str, sources: list[str], cc: str, cflags: list[str], kernel: bool, header: str = "",
          floats: bool = False) -> subprocess.CompletedProcess:
    """ceesafec stack over what `build` makes of the sources, compiled with cc and cflags. It fails past the limit.

    The limit is named although 16 KiB is the kernel profile's own: only a named one makes a recursion with no stated depth
    an error (CeeSafe's tooling.md §15.4), and in 0.95.134 --deny-warnings does not. The comments that ceesafec writes
    into this C move its columns, which -Wmisleading-indentation goes by; and it turns -Wpedantic on, which the kernel is not
    compiled with."""
    with tempfile.TemporaryDirectory() as temp:
        return subprocess.run(
            [exe, "stack", "--limit", str(STACK_LIMITS.get(sources[-1], STACK_LIMIT)), "--top", "1", "--profile", "freestanding",
             *([] if floats else ["--no-float"]), *(["--kernel", "cosmoos"] if kernel else []),
             *(["--exports-header", header] if header else []), "--emit", "lib", "--cc", cc,
             *(arg for flag in [*cflags, "-Wno-misleading-indentation", "-Wno-pedantic"] for arg in ("--cflag", flag)),
             "-o", str(Path(temp) / "stack"), *sources], cwd=ROOT, capture_output=True, text=True)


def check_stack(exe: str, target: str, cc: str, cflags: list[str]) -> int:
    """The stack check of one generated C file: 0, or 1 with what is wrong. A file that no source of its own makes (the
    runtime's) has nothing to check."""
    for source, made, _, header, kernel in PORTS:
        if made == target:
            include = "" if header is None else str(Path(header).relative_to("kernel/include"))
            run = stack(exe, [source], cc, cflags, kernel, include, source in FLOATS)
            break
    else:
        for _, source, made, _, _, _, _ in MODULES:
            if made == target:
                run = stack(exe, [*DEVICE_API, source], cc, cflags, True)
                break
        else:
            return 0
    if run.returncode == 0:
        return 0
    # The report, with the path and the error under it, is on stdout; what the C compiler said is on stderr.
    sys.stderr.write(run.stdout + run.stderr)
    print(f"cee-gen: {source}: the stack check failed (docs/build/ceesafe.md, \"The kernel's stack\")", file=sys.stderr)
    return 1


def stack_tests(exe: str) -> list[str]:
    """What the stack check got wrong of the sources made for it; empty when nothing."""
    wrong = []
    for source, accepted in STACK_TESTS.items():
        run = stack(exe, [source], os.environ.get("CC", "cc"), [], False)
        if accepted and run.returncode != 0:
            wrong.append(f"{source}: the stack check refused it: {(run.stdout + run.stderr).strip()[-300:]}")
        elif not accepted and (run.returncode != 1 or "recursion, whose depth is not known" not in run.stdout):
            wrong.append(f"{source}: the stack check did not refuse its recursion: {(run.stdout + run.stderr).strip()[-300:]}")
    return wrong


def outputs() -> list[str]:
    """Every generated file's path, relative to the tree, without running ceesafec (make's list)."""
    paths = [target for _, target, _, _, _ in PORTS] + [h for _, _, _, h, _ in PORTS if h] + [p for _, p in RUNTIME]
    paths.append(ASYNC_RUNTIME[1])  # kernel/ceesafe/async_test.cee uses async
    paths += [target for _, _, target, _, _, _, _ in MODULES] + ([MODULE_RUNTIME[1]] if MODULES else [])
    return sorted(set(paths))


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate the C of CosmoOS's CeeSafe sources.")
    parser.add_argument("--out", default="out/cee",
                        help="the directory the generated files go under, at their paths in the tree (default out/cee; "
                             "`make dist` writes them into the tree it packs)")
    parser.add_argument("--check", action="store_true", help="compare with the files under --out instead of writing")
    parser.add_argument("--list", action="store_true", help="print each generated file's path and exit (no ceesafec)")
    parser.add_argument("--no-negative", action="store_true", help="skip the negative sources (the build's own run)")
    parser.add_argument("--pinned", action="store_true", help="print the pinned ceesafec version and exit")
    parser.add_argument("--stack", metavar="FILE.c", help="check the stack of one generated file's source, and exit")
    parser.add_argument("--cc", default="clang", help="with --stack: the C compiler")
    parser.add_argument("cflags", nargs="*", help="with --stack: the flags the file is compiled with, after --")
    args = parser.parse_args()
    if args.stack:
        return check_stack(ceesafec(), args.stack, args.cc, args.cflags)
    if args.pinned:
        print(CEESAFEC_VERSION)
        return 0
    if args.list:
        print("\n".join(outputs()))
        return 0
    out = (ROOT / args.out).resolve()
    exe = ceesafec()
    with tempfile.TemporaryDirectory() as temp:
        files = generated(exe, Path(temp))
    stale = []
    for path, text in files.items():
        target = out / path
        if target.exists() and target.read_text() == text:
            continue
        stale.append(path)
        if not args.check:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text)
    where = out.relative_to(ROOT) if out.is_relative_to(ROOT) else out
    for path in stale:
        print(f"cee-gen: {'differs from its CeeSafe source' if args.check else 'wrote'}: {where}/{path}")
    if not stale:
        print(f"cee-gen: {len(files)} generated files under {where} match their CeeSafe sources (ceesafec {CEESAFEC_VERSION})")
    elif args.check:
        print(f"cee-gen: {where} is not what the pinned ceesafec makes of the CeeSafe sources")
    wrong = [] if args.no_negative else refused(exe) + stack_tests(exe)
    for line in wrong:
        print(f"cee-gen: {line}")
    if not wrong and not args.no_negative:
        print(f"cee-gen: {len(NEGATIVE)} negative source(s) refused as their annotations say; {TEMPLATE} compiles; "
              f"the stack check refuses and accepts what it should")
    return 1 if (args.check and stale) or wrong else 0


if __name__ == "__main__":
    sys.exit(main())
