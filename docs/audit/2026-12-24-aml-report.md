# The machine's own programs

2026-12-24, branch `aml`. Backlog DRV-4, its first half.

## Before and after

Before: the kernel read ACPI's fixed tables and nothing else. The DSDT, in which a machine describes its
own devices as programs, was opaque: a power-off skipped the preparation that the firmware asks for, and
a press of the power button did nothing. "Shut down" in a virtual machine's menu is that button, so the
host waited and then cut the power.

After: the kernel loads the DSDT and the SSDTs, starts the devices that they describe, runs `\_PTS` before
it turns the machine off, and ends the system in order when the power button is pressed.

## What was built

- `drivers/acpi/aml.cee`: an interpreter for AML (ACPI 6.5, chapter 20): every operator but those that load
  tables at run time, with fields in memory, ports, PCI settings and buffers.
- `drivers/acpi/aml_hw.cee`: what a program reaches outside the interpreter, and what it may not: the kernel's
  own memory, the interrupt controllers, the timer, PCI's address port.
- `drivers/acpi/acpi_ns.cee`: the tables at boot, the devices' start, `\_PTS`, and a thread for the button.
- `kernel/arch/x86_64/poweroff.cee`: ACPI mode at boot, the event interrupt, the button's event.
- `acpi.aml=off` on the kernel's command line leaves all of it out.

## How far firmware is trusted

Firmware runs before the kernel and below it, so a hostile one has won already. A careless one is common. So
a program that never ends, calls itself for ever, fills memory or reads past an end is stopped with an error
and leaves nothing behind; a term that cannot be loaded is passed over and the rest of the table loads; and
nothing in the kernel needs any of it to have worked.

## Not done

- Devices that only the tables name: the second half. A SATA controller and a clock under Parallels, an ARM64
  machine's power button, general-purpose events.
- An embedded controller, batteries, a lid, sleep.
- It has run on QEMU's machines only. Real firmware uses more of the language; the interpreter's own test is
  held to ACPICA's answers for that reason.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 232.0 s, ARM64 284.8 s. Each log has the namespace's line
  with no term passed over: 291 names and 43 devices on q35.
- `make host-test` passes. `test_aml` holds some 180 checks to ACPICA's answers (`tools/aml-cases.py`, with
  Ubuntu's `acpica-tools` 20230628), and runs damaged tables: 600 there, 7,500 more by hand with three seeds,
  and 40,000 mutations of `tests/fuzz/fuzz_aml.c`.
- CI's 50,000 mutations found what those had not (its 42,941st table): a field
  of no bits at offset 0 made `unitOf` subtract one from nothing, which is a panic. `test_aml`'s
  `aml a register of no bits` has that table. Two runs of clang's coverage-guided fuzzer after the fix, five
  minutes each, found nothing more.
- QEMU's own DSDTs for q35, pc and virt load with as many names as ACPICA finds in them.
- `make test-platforms` on x86-64: `acpi-button`, `acpi-prepare`, `acpi-off`, `acpi-poweroff`, `acpi-exit`.
- The analyser has nothing to say on either architecture.
- Not run: a real machine, and any hypervisor but QEMU.
