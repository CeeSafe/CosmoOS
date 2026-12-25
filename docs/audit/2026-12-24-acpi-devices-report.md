# Devices that only the tables name

2026-12-24, branch `acpi-devices`, on `aml`. Backlog DRV-4, its second half.

## Before and after

Before: a device that is not on PCI and has no fixed address did not exist for the kernel. Parallels' SATA
controller is one, so a system there needs an NVMe disk. An ARM64 machine's power button is another: "shut
down" in the virtual machine's menu did nothing. A PC's general-purpose events stayed off.

After: every device of the DSDT and the SSDTs that is there is on a bus of its own, `acpi`, with its memory
and interrupts, and a driver finds it by its id or its class. The AHCI driver does. The machine's events run
their methods, and the power button works on ARM64.

## What was built

- `drivers/acpi/acpi_bus.cee`, `acpi_crs.cee`: the bus, and the resources that `_CRS` writes.
- `drivers/storage/ahci.c`: the controller's start and end no longer ask PCI for anything that a device of the
  tables has too. One path for both but for the registers' address and the interrupt.
- `drivers/acpi/acpi_events.cee`: general-purpose events (`kernel/arch/x86_64/poweroff.cee` has their
  registers), generic event devices, the pins of a PL061.
- `drivers/acpi/acpi_clock.cee`: a time and alarm device (`ACPI000E`) as `/dev/rtc0`.
- `drivers/pci/pci_ignore.cee`: `pci.ignore=` leaves a function out.

## Choices

- By class, not by name. Logs of Linux on Parallels name the controller `PRL4010:00` and show the generic
  platform AHCI driver on it, which matches the class 01/06/01. A list of names would need the next one.
- No clock of Parallels' was found in those logs: Linux there asks the firmware. The standard device is in,
  for machines that have it. Under Parallels the time at boot stays the firmware's.
- A device that does not see the caches (`_CCA` 0) is left alone, with a line in the log. The kernel's DMA
  memory is cached on every machine it knows.
- `_CRS` is read once, at boot. `_SRS` and `_PRS`, by which a system moves a device, are not used.

## Found on the way

- A list of ids in `_CID` was read as none. `test_acpi_devices` found it.
- `ahci.c` had to stay as long as it was. `device_irq_request` takes a PCI function's message too, so the driver
  asks in one place and lost its own choice between MSI-X and MSI.
- Two interrupts could write a PL061's registers at once with the thread, and lose a pin's enable bit. They
  take a lock now.

## Not done

- It has not run on Parallels, or on a real machine: QEMU's q35 with its SATA controller hidden from PCI and
  named by a table is the nearest that could be tested here.
- An embedded controller, batteries, a lid, sleep. They need a laptop.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 257.6 s, ARM64 334.6 s.
- `make host-test` passes, with `test_acpi_devices` in it.
- `make test-platforms`: `acpi-button` on both architectures; `acpi-disk`, `acpi-event`, `acpi-prepare` and
  `acpi-off` on x86-64, on a debug and on a release kernel.
- The analyser has nothing new to say on either architecture.
- Host-tested only: the time and alarm device, and events that come in by a PL061's pins. QEMU's ARM64 machine
  takes no table from outside.
