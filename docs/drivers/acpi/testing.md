# ACPI Tables: testing

## Self-test `acpi` (`kernel/scheduler/schedtest.c`)

`selftest_acpi`, registered as `"acpi"` in the table in
`kernel/core/selftest.c`. Runs in every build with `SELFTEST=1` (the
default for `BUILD=debug`, `build/config.mk`). It checks:

- `acpi_available()`;
- `acpi_madt_lapic_base() != 0` or `acpi_madt_gic()` true (a LAPIC on
  x86-64, a GIC distributor on AArch64);
- `acpi_madt_cpus()` reports at least one CPU;
- `acpi_find_table("APIC")` is non-NULL and `acpi_find_table("ZZZZ")`
  is NULL.

Marker: `SELFTEST: acpi` (name padded to 16 columns) `... ok (N ms)`.

## Indirect coverage

- **`smp-online`** (`kernel/scheduler/smptest.c`): the number of online
  CPUs equals `acpi_madt_cpus()`'s count (unless more than
  `CONFIG_MAX_CPUS` were reported). Run at `QEMU_SMP=1`, `2` and `4`,
  this checks that the MADT walk reports exactly the CPUs QEMU's
  firmware lists and that the hardware ids match
  `arch_smp_boot_hw_id()` (invariants AC7, AC8).
- **`irq-route`** (`kernel/scheduler/schedtest.c`, x86-64): routes the
  PIT's ISA IRQ through `irq_legacy_to_gsi`, which reads
  `acpi_madt_overrides()`; QEMU's MADT overrides ISA IRQ 0 to GSI 2, so
  an interrupt arriving proves the override decode. On AArch64 there is
  no ISA source and the test logs a skip.
- **Every boot**, debug or release: `acpi_init` panics without a valid
  RSDP, root table and MADT, and the interrupt controllers, SMP
  bring-up, PCI ECAM (`MCFG`), the IOMMU drivers (`DMAR`, `IORT`) and,
  on AArch64, the timer (`GTDT`) and PSCI conduit (`FACP`) all depend
  on its output; `make test-platforms` checks on AArch64 that the
  platform line identifies QEMU's firmware by its RSDP OEM id and takes
  the timer PPIs from the GTDT. The boot log carries one summary
  line, for example
  `acpi: XSDT rev 2, 6 tables, LAPIC at 0xfee00000, 1 CPUs, 1 IOAPICs, 5 overrides`
  (from `docs/development.md`); `tests/boot/run_boot_test.py` does not
  match it.
- **`make test-gic`** (AArch64): boots QEMU `virt` with
  `gic-version=3`, which exercises the GICR (type 14) and, when the
  machine provides one, ITS (type 15) entries that `gicv3.c` consumes;
  a second boot with `QEMU_MSI=gicv2m` exercises the MSI frame entry
  under a GICv3 when the host's QEMU supports it.

- **`make test-platforms`** on x86-64: `acpi-exit` and `acpi-poweroff`
  boot q35 without QEMU's `isa-debug-exit` device, end the boot with
  `exit` and with BusyBox's `poweroff`, and require QEMU to exit by
  itself, with status 0, after `shutdown: power off through ACPI S5
  (port 0x0604, type 0)`.

  More: `acpi-button` ends the boot with QEMU's power button
  (`system_powerdown`), on both architectures (a fixed event of q35's, a
  generic event device's on `virt`); `acpi-event` puts a processor in, which
  is a general-purpose event; `acpi-disk` starts from q35's SATA disk with the
  controller left out of PCI and named by a table alone
  (`tests/host/aml/devices.asl`); `acpi-prepare` gives QEMU a second table
  (`tests/host/aml/power.asl`) whose device says on the serial port that it
  starts and whose `_PTS` says that it ran, beside a device that is not there
  and must say nothing; `acpi-off` boots with `acpi.aml=off`.

- **Every boot test** requires the namespace's line: `acpi: N names from N
  table(s)`, with nothing passed over.

## Host test of the interpreter

`tests/host/test_aml.c` runs `aml.cee` against memory, ports and PCI settings
of its own, under ASan and UBSan, on tables compiled from `tests/host/aml/*.asl`:

- "operators": `ops.asl`, some 180 checks over every operator, conversion and
  kind of field. What it expects is what ACPICA answers: `tools/aml-cases.py`
  compiles the sources with `iasl` and refuses one whose `MAIN` fails under
  `acpiexec`. The compiled bytes are in the tree, so the test needs neither.
- "limits": programs that never end, call themselves for ever, ask for too
  much, or read past an end; and no memory at each allocation in turn.
- "hardware": registers behind a bridge, an address that a method computes, a
  field narrower than its access, the global lock, an access refused.
- "names": the walk, the search upward, what is not there.
- "damage": 600 good tables with a few bytes changed or cut short. `AML_DAMAGE`
  and `AML_SEED` in the environment make it longer.

`test_aml TABLE.aml PATH...` loads any compiled table and prints what the
names are: for a look at a machine's own tables by hand.

"aml nesting" has terms that iasl would not write: a device whose address is a
field in its own PCI settings, one whose address a method gives, and a chain of
bank registers. `tools/aml-nesting-probe.py` shows the first using up the stack
without the limit (`--old`).

## Host test of the devices and events

`tests/host/test_acpi_devices.c` runs `acpi_ns.cee`, `acpi_bus.cee`,
`acpi_crs.cee`, `acpi_events.cee` and `acpi_clock.cee` over the real
interpreter and the tables `board.asl` and `devices.asl`; the device model,
the interrupts and the thread are the test's. "bus": which devices are on it,
their names, ids and resources, and the ones that no driver may have.
"events": each of the three sources, level and edge, and what is off while a
method runs. "clock": times read and set, with a zone. "resources": damaged
buffers. QEMU has no way to add a table to its ARM64 machine, so the clock and
the PL061's pins are tested here and not in a boot.

## Host test of soft off

`tests/host/test_acpi.c`, "acpi soft off": `\_S5` as QEMU and PC firmware
write it, in every constant form, and the forms that must be refused (a
method, elements that are names, a package longer than its table); each cut
at every length; 200,000 rounds of random bytes after the name; the FADT's
old and extended addresses, a hardware-reduced machine and a register in
memory. Every table is a heap block of exactly its length, under ASan.

## Host test of SMBIOS

`tests/host/test_smbios.c` writes a firmware's memory: `refused` (no system table, no
tables, each byte of either entry point wrong), `version3` and `version2` (every field
to the byte; `dmidecode` 3.5 says the same of the same table), `strings`, `short` and
`noise` (AC13). `fuzz_smbios` starts from the same machine. In every boot test the kernel
must say `smbios: ..., QEMU ...`, and `lxsysfs`'s `dmi` reads the files.

## Host test of the TPM's driver

`tests/host/test_tpm.c` is a chip: the driver's register accesses go to a simulation,
which also fails the test when a rule is broken (a byte past the count, a start without
the whole command, a register touched without the locality). `absent`, `found`, `fifo`,
`buffers`, `faults` (AC10), `device` (`/dev/tpm0`'s own rules), `registers` and `aml` (a DSDT cut at
every byte, and 20,000 with bytes changed).

## `make test-tpm`

`tests/boot/tpm_test.py` boots the image with a whole TPM 2.0, `swtpm` (Debian and
Ubuntu: `apt install swtpm`), behind each device that QEMU has for the machine: `tpm-crb`
and `tpm-tis` on x86-64, `tpm-tis-device` on ARM64. `lxtpm` (`tests/linux/lxtpm.c`), a
Linux program, opens `/dev/tpm0`, draws random numbers, extends register 16, which is
there to be tried out, and has 1024 bytes hashed; the test sums both again with Python's
`hashlib`. Registers 8 and 9, read from `/sys`, must be what `mkmanifest.py registers`
makes of the image's own files ([measured boot](../../boot/design.md)). A boot with no chip must have no line and no device. CI runs it in the PCI
hotplug job, on that job's build.

No test has a chip with an interrupt, a CRB without localities, or real hardware.

## Running

```sh
gmake test                          # x86-64 debug, 4 CPUs
gmake test QEMU_SMP=1               # and QEMU_SMP=2: AC7/AC8 at other counts
gmake test-smp2
gmake ARCH=aarch64 test             # GICv2 virt machine
gmake ARCH=aarch64 test-gic         # GICv3 (and GICv2m-under-GICv3)
gmake test-tpm                      # needs swtpm
gmake test-tpm-unlock               # the same chip, keeping a root's key (docs/userland/testing.md)
gmake BUILD=release test            # acpi_init on the release build; no self-tests
```

Use GNU make (`gmake` on macOS), as described in
[docs/development.md](../../development.md).

## Gaps

- `tests/host/test_acpi.c` (`make host-test`) drives the decoders
  (`acpi_parse.cee`) on the host: a recorded digest
  (`0x117ff5b066c8c9ab`, the C's they replaced) over 20,000 rounds of
  RSDPs of both revisions with right and wrong signatures and
  checksums, root tables of both widths, and MADTs of every entry type
  at lengths around each one's own, past 64 CPUs and 8 IOAPICs, short,
  and stopped by a bad entry; and q35's MADT. `ACPI_BENCH=1` times the
  MADT decoder. No fuzzer drives them yet: host-side table fuzzing is
  listed as remaining work in [docs/plan.md](../../plan.md)
  ("Implementation — missing fuzz/property coverage").
- In the kernel, nothing drives the failure paths -- a bad table
  checksum, a bad RSDP, the panic on a missing MADT -- but review.
- The RSDT (32-bit) path runs only on firmware with a revision 0 or 1
  RSDP or no XSDT; the x86-64 boot uses the XSDT (the log line above),
  and no test checks which root table AArch64 uses.
- The type 5 (64-bit LAPIC address override) and type 9 (x2APIC)
  entries are not asserted by any test; at the CPU counts the harness
  uses (`QEMU_SMP` at most 4) QEMU describes x86-64 CPUs with type 0
  entries.
- The non-RAM path of `acpi_map` (a `vm_map_phys` window) runs only if
  firmware places a table outside RAM-typed memory; it is not forced by
  any test.
- `gicv_base`, `gich_base`, `maint_gsiv` and `its_id` are logged but
  not asserted by any test.
