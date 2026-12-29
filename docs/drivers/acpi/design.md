# ACPI Tables: design

## Data structures

Public records are in `kernel/include/kernel/acpi.h`; the private ones
and all state are in `drivers/acpi/acpi.c`.

```c
struct acpi_sdt_header { char signature[4]; uint32_t length; uint8_t revision, checksum;
                         char oem_id[6], oem_table_id[8]; uint32_t oem_revision,
                         creator_id, creator_revision; } __packed;      /* 36 bytes */
struct acpi_madt_cpu      { uint32_t apic_id, acpi_id; bool x2apic; };
struct acpi_madt_ioapic   { uint8_t id; paddr_t address; uint32_t gsi_base; };
struct acpi_madt_override { uint8_t bus, source; uint32_t gsi; uint16_t flags; };
struct acpi_gic { unsigned version; paddr_t gicd_base, gicc_base, v2m_base;
                  unsigned v2m_spi_base, v2m_spi_count;
                  paddr_t gicr_base; uint64_t gicr_length; paddr_t gicc_gicr_base;
                  paddr_t its_base; unsigned its_id;
                  paddr_t gicv_base, gich_base; unsigned maint_gsiv; };
```

Private to `acpi.c`: `struct acpi_rsdp` (the 36-byte ACPI 2.0 RSDP),
`struct acpi_madt` (header, `lapic_address`, `flags`), and `struct
madt_entry` (`type`, `length`). The MADT entry types decoded are the
`MADT_*` constants 0, 1, 2, 5, 9, 11, 12, 13, 14 and 15; every other
type is skipped by its length.

State, all file-scope statics in `acpi.c`:

| Variable | Contents |
|---|---|
| `g_tables[ACPI_MAX_TABLES]`, `g_table_count` | Pointers to the checksum-valid tables named by the root table, in root-table order; `ACPI_MAX_TABLES` is 64, and the walk stops once 64 are recorded (skipped entries do not count) |
| `g_lapic_base` | MADT `lapic_address`, replaced by a type 5 (64-bit override) entry if one appears |
| `g_cpus[ACPI_MAX_CPUS]`, `g_cpu_count` | Processor entries (types 0, 9, 11) flagged enabled or online capable (AC7); at most 64 |
| `g_ioapics[ACPI_MAX_IOAPICS]`, `g_ioapic_count` | Type 1 entries; at most 8 |
| `g_overrides[ACPI_MAX_OVERRIDES]`, `g_override_count` | Type 2 entries; at most 24 |
| `g_gic`, `g_gic_present` | The GIC description; `g_gic_present` is set by a type 12 (distributor) entry only |
| `g_available` | Set at the end of `acpi_init`, after the MADT is parsed |

`struct acpi_madt_cpu.apic_id` is the CPU's hardware id, not always an
APIC id: for a type 0 entry it is the 8-bit APIC id, for type 9 the
32-bit x2APIC id, for type 11 (GICC) the MPIDR affinity fields packed
as Aff0-Aff2 in bits 0-23 and Aff3 in bits 24-31. `kernel/core/smp.c`
compares it with `arch_smp_boot_hw_id()` to skip the boot CPU.

For `struct acpi_gic`, each field is written only while it is still
zero, so the first entry giving a non-zero value wins: `gicc_base`
(GICC physical base), `gicc_gicr_base` (GICC redistributor base),
`v2m_base` (MSI frame; its SPI range is copied only when the frame's
flags bit 0 says the entry overrides the frame's own TYPER),
`gicr_base`/`gicr_length` (GICR entry), `its_base`/`its_id` (ITS
entry). `gicv_base`, `gich_base` and `maint_gsiv` are written together
by every GICC entry until one leaves `gich_base` non-zero; on a GICv3,
which reports GICH as 0, the last GICC entry's values remain.
`gicd_base` and `version` are written by every type 12 entry, so the
last one wins.

## Initialisation sequence (`acpi_init`)

1. `bootinfo_get()->acpi_rsdp` must be non-zero. The UEFI loader
   (`find_acpi_rsdp` in `boot/uefi/main.c`) fills it with the ACPI 2.0
   configuration table, falling back to the ACPI 1.0 one.
2. `acpi_map` the RSDP (36 bytes), compare the signature with
   `"RSD PTR "`, verify the checksum over the first 20 bytes.
3. If `revision >= 2` and `xsdt_address != 0`: verify the extended
   checksum over `min(rsdp->length, 36)` bytes and use the XSDT with
   8-byte entries. Otherwise use the RSDT with 4-byte entries; the
   extended checksum is then not checked.
4. `map_table` the root table. Its signature is not compared with
   `"XSDT"`/`"RSDT"`; it only has to have `length >= 36` and a zero
   checksum.
5. For each non-zero entry, `map_table` it and append it to `g_tables`
   while there is room. A table with a bad checksum is logged with
   `kwarn` and skipped; one that cannot be mapped or has a length below
   36 is skipped silently; the walk stops once 64 tables are recorded
   (`g_table_count == ACPI_MAX_TABLES`), so skipped entries do not use up
   the 64.
6. `acpi_find_table("APIC")` must find the MADT; `parse_madt` decodes
   it; `g_available` is set; one `kinfo` line summarises the result
   (GIC form when `g_gic_present`, LAPIC form otherwise), with extra
   lines for GICv3 redistributor/ITS and GIC virtualisation fields
   when any of them is non-zero.

`map_table` maps the 36-byte header first, reads `length`, maps the
full length and checksums it. `parse_madt` walks entries from offset
44 while two bytes of entry header fit, stops (with a `kwarn`) at an
entry whose length is below 2 or runs past the table end, and reads
each entry's fields only if the entry is long enough for them (for
example 8 bytes for type 0, 16 for type 9, 76 for type 11). All
multi-byte fields are read with `memcpy`, so unaligned entries are
safe.

Tables only reachable through another table (the DSDT and FACS through
the FADT) are not in `g_tables`; `acpi_find_table("DSDT")` returns
NULL. The DSDT is read once, for [soft off](#soft-off). When the root table lists two tables with one signature (several
SSDTs, for instance), `acpi_find_table` returns the first.

## Soft off

`acpi_sleep.cee`. `acpi_init` hands `acpi_sleep_init` the checked tables,
and it keeps one `struct acpi_soft_off` (`kernel/acpi_sleep_types.h`,
generated), which `acpi_soft_off_get` returns:

- from the FADT: the ports of the PM1 event and control blocks and of the
  general-purpose events, `SMI_CMD` and `ACPI_ENABLE`. An extended (64-bit)
  address is used where the table has one in I/O space, the 32-bit field
  otherwise; an address that is not a port is none. A hardware-reduced
  machine (FADT flag 20) has no such registers and no soft off here.
- from the DSDT (`X_DSDT`, or `DSDT`), or else from the first SSDT that has
  it: `\_S5`, whose first two elements are the `SLP_TYP` values. The DSDT
  is mapped and checked as every table is.

`\_S5` is found without an interpreter: the bytes of a `Name` of it, rooted
or not, followed by a package whose first two elements are integer
constants (`ZeroOp`, `OneOp`, `OnesOp`, or a byte, word or double word). A
package of one element holds both values in its low two bytes. Its length
must fit the table. Anything else (a method, elements that are names) is no
soft off. That form is what firmware writes; the case it misses would need
the interpreter (DRV-4).

`usable` is false until all of it is there. The one user is
`kernel/arch/x86_64/poweroff.cee`
([design](../../kernel/arch/design.md#shutdownc-and-poweroffcee-emulator-exit-power-off-restart));
AArch64 machines are turned off through PSCI, and their FADTs give no PM1
registers.

## What the machine is (SMBIOS)

`drivers/acpi/smbios.cee` reads what the firmware says the machine is: its maker,
model, serial number, UUID and firmware version (DMTF DSP0134). Programs ask for it
to know a cloud or a hypervisor from a computer on a desk, and a person asks for it
to know which computer it is.

The loader needs no change for it. It hands on the address of UEFI's system table,
which stays readable after `ExitBootServices`, and that table's configuration table
has the address of an entry point: version 3's, or else version 2's. That table may
lie in memory of the boot services, which the kernel gives out, so `smbios_note` takes
the address before `pmm_init`. The tables it leads to may not (UEFI 2.10, 4.6), and
`bootfs_init` calls `smbios_init` once, before `/sys` can be mounted:

1. The system table's signature, and a configuration table of at most 512 entries
   (`smbios_note`).
2. The entry point: its signature, length and sums. Version 2's length of 30, a
   misprint in the standard that firmware copied, is read as 31.
3. The table, from where the entry point says, at most 256 KiB. Version 3 gives a
   most and not a length, so there it ends with the structure that says so.
4. A copy in the kernel's memory, and one line: `smbios: 3.0, QEMU Standard PC (Q35
   + ICH9, 2009), firmware EDK II ...`.

Nothing changes after that, so readers take no lock. A field is looked for in the copy
at each read: the first structure of its type that is long enough to have it, as Linux
does. `smbios_field_name` has Linux's names for them, in order, and
`smbios_field_secret` says which are for the superuser alone: the serial numbers and
the UUID, which tell this machine from every other. `/sys` is the only reader
([its design](../../kernel-services/filesystem/sysfs/design.md)).

No table, or a damaged one, is no error: a line says so, and `/sys` has no `dmi`.

## The TPM 2.0

`drivers/acpi/tpm.cee` talks to the machine's security chip, a TPM 2.0 (TCG PC Client
Platform TPM Profile), and gives programs `/dev/tpm0`, which is what Linux's TPM tools
open. The kernel itself asks the chip only what `/sys` shows: `class/tpm/tpm0` has its
registers, `pcr-sha256/0` to `23`, each read from the chip as it is opened to be read.

`bootfs_disks_ready` calls `tpm_init` once. The firmware's `TPM2` table says that there
is a chip and which of the ways in it has:

| Start method | The way | Where |
|---|---|---|
| 6 | The FIFO (TIS): one register takes the command's bytes and gives the answer's, as many at a time as the status register says | x86-64: `0xFED40000`, the same in every PC. ARM64: the first fixed piece of memory in the DSDT's resources after the name `MSFT0101`; no AML is run |
| 7 | The command buffers (CRB): the command and the answer lie in memory, and a register starts the one | the table's control area |

Every other method (an ACPI call, ARM's secure monitor) gives one line, `tpm: the
firmware names a TPM 2.0 that this kernel cannot reach`, and no device. So do registers
that read as nothing. Then the driver asks the chip for its maker, starting it first
(`TPM2_Startup`) where the firmware did not, and says `tpm: a TPM 2.0 by IBM, command
buffers`.

A command is one call, `ask`: take locality 0, send, start, wait, read, give it back.
Only the polling of registers waits, asleep between looks, for 2 seconds at each step
and 5 minutes for the command itself: a prime for an RSA key takes long. A command
that takes longer is cancelled. The chip's interrupt is not used.

`/dev/tpm0` is Linux's: one open at a time (`EBUSY`; threads that share the open file
take turns, a read waiting for the command before it), since what one program loaded into
the chip the next would find there; a command goes in one write, which returns once it
is done; the answer is read in any pieces, and until it is begun the next write gets
`EBUSY`. A command longer than 4096 bytes is `E2BIG`; one cut short, or shorter than it
says, `EINVAL`. The kernel does not look at what a command does.

Not there: `/dev/tpmrm0`, Linux's resource manager, which shares the chip between
programs, and the firmware's event log.

## Ownership and lifetime

The driver owns nothing it allocates explicitly. Table pointers are
either direct-map addresses (`phys_to_virt`) or windows created by
`vm_map_phys`; neither is ever unmapped, so every pointer
`acpi_find_table` returns is valid for the life of the kernel. The
memory behind a RAM-resident table stays reserved because
`kernel/memory/pmm.c` and `kernel/memory/bootmem.cee` take free memory
only from
`COSMOBOOT_MEM_USABLE` and `COSMOBOOT_MEM_LOADER_RECLAIMABLE` ranges;
`COSMOBOOT_MEM_ACPI_RECLAIMABLE` and `COSMOBOOT_MEM_ACPI_NVS` are never
handed to the allocator.

The decoded arrays are static. `acpi_madt_cpus`, `acpi_madt_ioapics`
and `acpi_madt_overrides` hand out pointers to them; `acpi_madt_gic`
copies `g_gic` into the caller's struct. Callers never free anything.

## Concurrency model

`acpi_init` runs once from `kernel_main` (`kernel/core/main.c`) on the
boot CPU, after `vmm_init` and before `irq_init`, `smp_init` and any
other thread. After it returns nothing writes the state again, so all
accessors read without locks or atomics. Nothing guards against a
second `acpi_init` call; one would append duplicate entries to every
array.

Accessors called before `acpi_init` return the zero-initialised
statics: no tables, count 0, LAPIC base 0, `acpi_madt_gic` false.

## Memory

Static footprint: 64 table pointers, 64 `acpi_madt_cpu`, 8
`acpi_madt_ioapic`, 24 `acpi_madt_override`, one `acpi_gic`. No heap
allocation by the driver itself. `acpi_map` uses the direct map when
the first and last byte of the range are RAM in the boot memory map
(`bootinfo_phys_is_ram`); otherwise it calls `vm_map_phys` with
`VM_PROT_READ` and `VM_CACHE_WB` over the page-rounded range, which
takes `kernel_space.lock` and allocates a `vm_region` record. On a
table outside RAM `map_table` therefore creates two windows (header,
then full length), and the header window is never released.

## Error handling

| Condition | Result |
|---|---|
| `acpi_rsdp == 0` | `panic("acpi: firmware provided no RSDP ...")` |
| RSDP unmappable or wrong signature | `panic("acpi: bad RSDP signature ...")` |
| RSDP checksum (20 bytes) wrong | `panic("acpi: RSDP checksum failed")` |
| Extended checksum wrong (XSDT path) | `panic("acpi: RSDP extended checksum failed")` |
| Root table unmappable, short or bad checksum | `panic("acpi: root table ... is unusable")` |
| No `APIC` table | `panic("acpi: no MADT ...")` |
| Other table with a bad checksum | `kwarn`, table skipped |
| Other table unmappable or `length < 36` | Skipped, no message |
| More than 64 root-table entries | Rest ignored, no message |
| MADT entry length < 2 or past the end | `kwarn`, MADT walk stops; entries already decoded are kept |
| Entry shorter than its fields need | Entry skipped, no message |
| LAPIC/GICC CPU entries past 64 | `kwarn` per extra entry, dropped |
| x2APIC CPU entries past 64 | Dropped, no message |
| I/O APIC entries past 8 | `kwarn`, dropped |
| Interrupt source overrides past 24 | Dropped, no message |

No function returns an error code; the accessors cannot fail.

## Performance

All work happens once at boot: one linear pass over the root table's
entries (each table checksummed byte by byte) and one over the MADT.
`acpi_find_table` is a linear `memcmp` scan of at most 64 pointers; its
callers (`pci.c`, `arm_smmuv3.c`, `intel_vtd.c`, the AArch64 `timer.c`,
`pl011.c` and `smp.c`) each call it once during initialisation.

## Security

Firmware tables are part of the trusted computing base, but their shape
is still checked: checksums on every table before it is recorded,
`acpi_map` refuses a zero length and a range whose end wraps,
`map_table` refuses a length below the header size, and every MADT
entry is checked against the table end and against its own minimum
length before a field is read.

Not checked: the root table's signature is not compared; and consumers
of `acpi_find_table` must bound their own reads by `hdr.length` (the
AArch64 `timer.c`, `pl011.c` and `smp.c`, `arm_smmuv3.c` and, since
roadmap M6, `pci.c`'s `setup_ecam` compare it with a minimum length; a
MADT shorter than its 44 bytes of fixed fields is ignored).

The ACPI tables' contents are not reachable from user space: no system call or
device file exposes them. SMBIOS' are, below `/sys`, to the superuser.

`/dev/tpm0` is root's, mode 0600, and opening it takes `PRIV_SYS_ADMIN` on top: a program
that has it can clear the chip, or extend the registers that a sealed secret hangs on.
What the chip answers is checked for its length alone.

## Future extensibility

Fuzzing the table parser on the host is listed as remaining work under
"Implementation — missing fuzz/property coverage" in
[docs/plan.md](../../plan.md). Nothing else is planned for this
driver. Not implemented: an AML interpreter, the TPM's other start methods, HPET, SRAT/SLIT (NUMA), the
FACS reached through the FADT, per-CPU GICR/GICV/GICH frames (only the first entry's are kept),
more than one ITS or MSI frame, and hot-added CPUs (online-capable
entries are recorded but nothing brings them up later). A new table
consumer needs no driver change: it calls `acpi_find_table` with the
signature and parses the table itself, as `drivers/pci/pci.c` (MCFG),
`drivers/iommu/intel_vtd.c` (DMAR) and `drivers/iommu/arm_smmuv3.c`
(IORT) do. A new MADT entry type is added as a `case` in `parse_madt`
with a minimum-length check and a field in one of the static records.

## The machine's own programs

The DSDT and the SSDTs are programs in AML (ACPI 6.5, 5.3 and 20). `aml.cee`
runs them. A run is an explicit machine: a stack of terms being worked on
(192), one of values (256) and one of method calls (32), so terms and calls
do not nest the interpreter. What does nest has a limit that the code checks,
and is an error (`E_LIMIT`) past it: a field reached through other fields
(index and bank registers), 4 deep; a package copied with its packages, 8;
and a number that a PCI address needs (`_ADR`, `_BBN`, `_SEG`) and that a
method or a field has to give, 1. Such a number may reach PCI settings
itself, but the address of those has to be plain numbers: a device whose
`_ADR` is a field in its own settings would have no end. The deepest path is
about 4 KiB of the 16 KiB stack. Objects and names live in two
pools of at most 65,536 each, known by number, with a count of holders.

What it takes: every operator of ACPI 6.5 but the ones that load tables at
run time (`Load`, `LoadTable`, `Unload`) and `Timer`'s users' events;
fields in memory, ports and PCI settings, index and bank fields, and fields
in buffers. Other address spaces (an embedded controller, SMBus, GPIO) are
an error to the method that reads one. `_OSI` says yes to Windows' versions
to 2022, as Linux does: firmware leaves parts out for a system it does not
know. A mutex is always free and an event always a timeout, since one
method runs at a time.

Tables are sold with a term or two that no system can load. Such a term is
passed over and counted, and the rest of the table loads.

`acpi_ns_init`:

1. `acpi.aml=off` on the command line ends it here.
2. The DSDT, then every SSDT in the root table's order.
3. On x86-64, ACPI mode (the FADT's `ACPI_ENABLE` to `SMI_CMD`) where
   `SCI_EN` is clear; every PM1 and general-purpose event off; the SCI, level
   and active low unless the MADT's override says otherwise; and the power
   button's event, where the FADT does not say that the button is a device.
4. `_REG(2, 1)` of each device with registers in PCI settings.
5. `\_INI`, then for each device its `_STA` and, where it is there, its
   `_INI`, those above first. One neither there nor working hides what is
   under it.
6. `\_S5` through the interpreter, where the tables' bytes gave none.

7. The devices go on the bus `acpi`, the clock is looked for, and the events
   are turned on.

It logs one line: `acpi: 286 names from 1 table, 43 devices (29 on the bus),
power button, 2 events`.

The power button of a PC: the SCI's handler clears the status bit and wakes the
thread `acpi`, which sends init SIGUSR2, what BusyBox's `poweroff` sends. A
virtual machine's "shut down" is this button. An SCI that comes 10,000 times
in a row with no event of ours is turned off. Elsewhere the button is a device
(`PNP0C0C`), and an event's method says that it was pressed (`Notify`, 0x80):
the thread then does the same.

`kernel_shutdown` calls `acpi_ns_prepare_off` before it stops the other
CPUs: `\_PTS(5)`. A caller with interrupts off goes without, and so does one
that waits two seconds for a method in progress.

## Devices that only the tables name

A device of the namespace becomes a `struct device` on the bus `acpi` when its
`_STA` says that it is there, everything above it is there too, and it has an
id: `_HID` or `_CLS`. Its name is `acpi:PRL4010:00`, the last part a count of
those with the same id. Its memory, ports and interrupts come from `_CRS`; an
ISA line goes through the MADT's overrides, any other is a GSI.

A driver lists the ids it takes: `PNP0C0C` as `_HID` and the first two of
`_CID` write them, or `C` and six digits for a class, the same three bytes as
a PCI function's. The AHCI driver takes `C010601`, which is how Linux finds
Parallels' controller too. `device_irq_request` gives such a driver its
interrupt: a line that `_CRS` names, or for a PCI function one message.

A device whose `_CCA`, its own or that of what it is in, is 0 reads and writes
memory past the processors' caches. No driver here is ready for that, so it is
on the bus and no driver gets it. An IOMMU that is on lets no such device at
memory either: nothing tells it which requests are the device's. Both are for
a machine that has not been met yet.

`pci.ignore=00:1f.2` on the command line has PCI's enumeration pass over a
function. `make test-platforms` uses it to leave q35's own SATA controller to
a table that names it.

## Events

| Source | How it comes | Its method |
|---|---|---|
| general-purpose event | a bit in the FADT's `GPE0` or `GPE1` block, through the SCI | `\_GPE._Lxx`, `_Exx` |
| generic event device, `ACPI0013` | an interrupt of its `_CRS` | its `_EVT`, given the interrupt's number |
| pin of a PL061, `ARMH0061` | the controller's interrupt; `_AEI` lists the pins | `_L0x`, `_E0x`, or `_EVT` |

At most 64 have a method and are turned on; one that `_PRW` names is for
waking a sleeping machine and stays off. The handler turns the source off (an
edge interrupt excepted), notes it and wakes the thread. The thread runs the
method, clears the status of one that is a level, and turns the source on. So
a source comes once for each run of its method, however fast it is. One that
comes more than 200 times in a second is one whose method does not see to it:
it stays off, with a warning.

`Notify` for anything but a power button is a line at debug level: `acpi: C002
says 0x1`, a processor that was put in.

## A clock that the tables name

`ACPI000E`, the time and alarm device, has `_GRT` and `_SRT`: 16 bytes with the
date, the time and the zone. Where there is no PL031 (ARM64) it is the clock
behind `/dev/rtc0`. A PC's is the CMOS clock as before. The first time at boot
stays the firmware's, which is read before the tables are.
