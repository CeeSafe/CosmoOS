# ACPI Tables: Architecture

## Purpose

Read the static ACPI tables the firmware leaves in memory so the kernel
can enumerate CPUs and interrupt controllers, turn an x86-64 machine off
(`acpi_sleep.cee`), and run the programs that the DSDT and the SSDTs hold
(`aml.cee`, `aml_hw.cee`, `acpi_ns.cee`): the machine's own preparation for
being turned off, its devices' start, its events and power button, and the
devices that only those tables name (`acpi_bus.cee`), a clock among them.

## Position

`drivers/acpi/acpi.c` sits below the interrupt controllers and SMP
bring-up and above the memory subsystem. What it decodes from
firmware's bytes -- the checksum, the RSDP, the root table's entries
and the MADT -- is `acpi_parse.cee`, in CeeSafe since roadmap 2.0 SA5
(`acpi_internal.h`); `acpi.c` maps the tables, panics and logs. Its only input is
`cosmoboot_info.acpi_rsdp`. It reads tables through the direct map when
they lie in RAM-typed memory (ACPI reclaim and NVS count as RAM, and the
direct map covers all RAM after `vmm_init`), and through a read-only
`vm_map_phys` window otherwise (`acpi_map`).

## Responsibilities

- Validate the RSDP (signature, checksum, revision) and choose the XSDT
  (revision ≥ 2) or the RSDT.
- Validate every referenced table header checksum before exposing it.
- `acpi_find_table("SIG")` for consumers.
- Decode the MADT into typed arrays: local APIC base (with the 64-bit
  override entry), processor entries (LAPIC and x2APIC, only those
  flagged enabled or online-capable), I/O APICs, ISA interrupt source
  overrides; since Phase 13 also the GIC entries: CPU interfaces (type
  11, the MPIDR affinity fields become the processor `hw_id`, the first
  entry's base is the GICv2 CPU interface), the distributor (type 12,
  base and version) and the MSI frame (type 13, base and optional SPI
  range); for GICv3 the GICR discovery window (type 14), the GICC
  entry's own redistributor base and the ITS (type 15); and the GICC
  virtualisation fields (GICV, GICH, maintenance GSIV). All are exposed
  as `struct acpi_gic` through `acpi_madt_gic()`.

## Non-responsibilities

Sleep, batteries, embedded controllers and heat; HPET, MCFG (PCIe, Phase 6), SRAT (NUMA, later).
The AArch64 backend reads its own tables through `acpi_find_table`
(GTDT for the timer interrupts, the FADT's ARM boot flags for the PSCI
conduit); this driver only locates them. The console's SPCR (or DBG2) is
read by the loader (`boot/uefi/acpi.c`) and reaches the kernel in the
boot info (protocol v9). The driver also reports the RSDP's OEM id
(`acpi_rsdp_oem`, `acpi_platform_is_qemu`), which decides whether QEMU
`virt`'s fixed addresses may stand in for a missing table
(`docs/kernel/arch/aarch64/design.md`, "Platform discovery").

## The namespace

| File | Holds |
|---|---|
| `aml.cee` | the interpreter: loads a table into a tree of names, finds a name, evaluates it. No access to anything outside its own memory but through ten functions `aml_hw_*`, so `tests/host/test_aml.c` runs the same code against a machine it made up |
| `aml_hw.cee` | those functions: memory, ports, PCI settings, time, the FACS's global lock |
| `acpi_ns.cee` | what the kernel does with the names: `acpi_ns_init` at boot, `acpi_ns_prepare_off` at the end, the thread for the power button; one mutex over all of it |
| `acpi_crs.cee` | `_CRS`'s and `_AEI`'s resource descriptors, one at a time |
| `acpi_bus.cee` | the bus `acpi` of the device model: a device of the tables that is there and has an id, with its resources; and interrupts for a driver whose device is on no PCI bus |
| `acpi_events.cee` | events that have a method: general-purpose events, generic event devices, pins of a PL061; the power buttons that are devices |
| `acpi_clock.cee` | the time and alarm device (`ACPI000E`) as `/dev/rtc0`, where the machine has no clock that the kernel knows |
| `kernel/arch/x86_64/poweroff.cee` | the fixed registers: ACPI mode, the SCI, the power button's event, the general-purpose event blocks, soft off |

`acpi_ns_init` runs in `kernel_main` with interrupts on, every CPU up and
the PCI bus known, before the first driver, so that a driver finds the bus
`acpi` with its devices on it. [design.md](design.md), "The
machine's own programs", has the order and the limits.

## Interfaces

`kernel/acpi.h`: `acpi_init`, `acpi_find_table`, `acpi_madt_*` accessors
(including `acpi_madt_gic`) and the `struct acpi_madt_*` / `struct
acpi_gic` records.

## Concurrency and ownership

Initialised once on the BSP before any other CPU exists; read-only
afterwards, no locks. Decoded arrays are static with fixed maxima
(`ACPI_MAX_CPUS` 64, `ACPI_MAX_IOAPICS` 8, `ACPI_MAX_OVERRIDES` 24) and
at most 64 tables are recorded; excess entries are dropped, with a
warning for LAPIC/GICC CPUs and I/O APICs and silently for x2APIC CPUs,
overrides and tables.

The namespace is under one mutex, held while a method sleeps, so AML runs
one method at a time. The interrupt handlers touch only their own registers,
keep a source from coming again, and wake a thread, which runs its method.

## Error handling

A table that loads in part, or a method that fails, is a warning (five
methods at most are named); nothing in the kernel depends on one.


A missing or invalid RSDP, an unusable root table or a missing MADT is
a panic: this kernel targets APIC (x86-64) and GIC (AArch64) platforms
only. A bad checksum on an individual table skips that table with a
warning.

## Security

What a table's program may do is bounded as [invariants.md](invariants.md)
AC9 and AC10 say: time, memory, and no address that is the kernel's.

Tables come from firmware, part of the trusted computing base, but
table lengths are checked against the header size and every MADT entry
against the table end and its own minimum length before it is read; a
MADT shorter than its fixed fields is ignored ([invariants.md](invariants.md)
AC2).

## Testing

Self-test `acpi`: the MADT reports at least one CPU and either the LAPIC
base (x86-64) or the GIC distributor (AArch64) is present. The
`smp-online` self-test checks that as many CPUs come online as the MADT
reports. See [testing.md](testing.md).
