# ACPI Tables: invariants

Prefix `AC`.

**AC1. No table is recorded or exposed without a valid checksum.**
`map_table` returns NULL unless the sum of `length` bytes is zero, and
only its results enter `g_tables`; the RSDP's 20-byte checksum (and the
extended one on the XSDT path) is verified before its addresses are
used. Check: `acpi` self-test (`acpi_find_table("APIC")` succeeds on
QEMU's firmware). Gap: no test feeds a table with a bad checksum; the
rejection path is reviewed, not driven.

**AC2. Every MADT entry is read only within the table and within its own
declared length.** `parse_madt` stops at an entry whose `length` is
below 2 or runs past `madt->hdr.length`, and each `case` checks a
minimum entry length before its `memcpy`s; a MADT shorter than its
fixed fields (`hdr.length < sizeof(struct acpi_madt)`, 44 bytes) is
ignored with a warning before `lapic_address` is read (roadmap M6).
Check: review. Gap: no malformed-table test or fuzzer exists (host
fuzzing of ACPI tables is open work in [docs/plan.md](../../plan.md)).

**AC3. The decoded arrays never exceed their capacities.** Every append
to `g_cpus`, `g_ioapics`, `g_overrides` and `g_tables` is guarded by a
comparison with `ACPI_MAX_CPUS`, `ACPI_MAX_IOAPICS`,
`ACPI_MAX_OVERRIDES` and `ACPI_MAX_TABLES`. Check: review; the guards
are unconditional. Gap: x2APIC CPU, override and table overflow are
dropped without a message (LAPIC/GICC CPU and I/O APIC overflow log a
`kwarn`).

**AC4. Written once, read-only afterwards.** All state is written only
inside `acpi_init`, which runs once on the boot CPU before `irq_init`,
`smp_init` and the first thread; accessors therefore take no lock.
Check: review (the only call is in `kernel_main`). Gap: nothing asserts
against a second call.

**AC5. A pointer handed out stays valid for the life of the kernel.**
Direct-map pointers cover memory the allocator never frees (`pmm.c` and
`bootmem.c` take free memory only from `USABLE` and
`LOADER_RECLAIMABLE` ranges), and `vm_map_phys` windows are never
unmapped. Check: review. Gap: none tested; a future reclaim of
`ACPI_RECLAIMABLE` memory would break this and every
`acpi_find_table` caller.

**AC6. A machine without an RSDP or a MADT does not boot.** `acpi_init`
panics rather than continue, so `acpi_available()` is true whenever any
other code runs. Check: `acpi` self-test asserts `acpi_available()`;
every boot reaches `acpi_init`. Gap: the panic paths are not exercised.

**AC7. Only usable processors are reported.** A processor entry (type
0, 9 or 11) enters `g_cpus` only when its flags say enabled (bit 0) or
online capable: bit 1 in a LAPIC or x2APIC entry
(`MADT_CPU_ONLINE_CAPABLE`), bit 3 in a GICC entry
(`MADT_GICC_ONLINE_CAPABLE`, ACPI 6.5 5.2.12.14, where bit 1 is the
performance interrupt's trigger mode); `smp_init` starts every reported
CPU except the boot CPU.
Check: `smp-online` self-test (`online == reported` unless more than
`CONFIG_MAX_CPUS` were reported), run at `QEMU_SMP` 1, 2 and 4.
Gap: until roadmap M6 a GICC entry was tested against bit 1 like a
LAPIC entry, so a disabled GICC entry with an edge-triggered performance
interrupt was reported; QEMU marks every GICC entry enabled, so no test
reaches either version (inventory, section 3).

**AC8. The boot CPU is identified by the same id space the MADT uses.**
`acpi_madt_cpu.apic_id` holds the APIC/x2APIC id on x86-64 and the
packed MPIDR affinity on AArch64, the same encoding
`arch_smp_boot_hw_id()` returns, so `smp_init` skips exactly one entry.
Check: `smp-online` (a mismatch would start the boot CPU twice or miss
an AP, changing the online count). Gap: none.

**AC9. A table's program ends, and leaves nothing.** A run ends with an
error after 4 million steps, 10 seconds asleep or 20 seconds in all, or when
a stack, a pool or its 16 MiB of texts and buffers is used up; whatever it
held is let go of, the firmware's lock given back, and the names a method
made removed. Starting every device takes at most 30 seconds. Check:
`test_aml` "limits" (each such program, twice, with the counts of names,
objects and allocations after it) and "damage" (tables with bytes changed).
Gap: none known.

**AC10. A table's program does not reach what is the kernel's.** An access to
memory that the loader gave the kernel (`USABLE`, `LOADER_RECLAIMABLE`,
`KERNEL`, `BOOTINFO`, `BOOT_PAGETABLES`, `ARCHIVE`, `EL2_STUB`), or to the
ports of the interrupt controllers, the timer and PCI's address register, is
an error to the method. Check: review (`aml_hw.cee`, `ownerOf` and `kept`).
Gap: a device's registers are not guarded: firmware may write to a device
that a driver also drives, as it may under every other system.

**AC11. A resource is read inside its buffer, and the walk ends.** Every length
in `_CRS` and `_AEI` is checked against the buffer that the method gave, and
each step goes on by at least a byte. Check: `test_acpi_devices` "resources":
200,000 buffers cut short or with bytes changed, under ASan. Gap: none.

**AC12. An event does not flood.** A level's source is off from its interrupt
until its method has run, and any source that comes more than 200 times in a
second stays off. Check: `test_acpi_devices` "events"; the
`acpi-event` and `acpi-button` boots of `make test-platforms`. Gap: an edge
interrupt of a generic event device stays on, as nothing would be kept of an
edge that comes while it is off.

**AC13. Nothing in SMBIOS is believed about its own size.** An entry point is used
only when its signature and its sums are right; a structure ends where its strings do
or is not there; a string's number is looked for within its structure. Every reader
sees the kernel's copy, whose length is the only one used. Check: `test_smbios` cuts a
table at each byte, gives a structure of each length, and changes bytes 20,000 times;
`fuzz_smbios` writes the system table and all it leads to.

**AC10. A TPM's answer is as long as it says and no longer than its buffer, and a chip
that stops costs one command.** The length in an answer's header is used only between
10 bytes and the smaller of 4096 and the chip's own buffer; every wait has an end; the
locality is given back on every way out, and the next command starts afresh. Check:
`test_tpm`'s `faults` stops a simulated chip at each step and gives lengths that cannot
be, and `fifo` and `buffers` send commands of every length to 200 and more to 4096.
