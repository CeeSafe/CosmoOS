# Which machine this is

2026-12-24, branch `smbios`. The report on [/sys](2026-12-23-sysfs-report.md) left
`class/dmi` out.

## Before and after

| | Before | After |
|---|---|---|
| Which computer is this? | nothing said | `cat /sys/class/dmi/id/product_name`, and one line of the boot log |
| `dmidecode`, `systemd-detect-virt`, cloud-init's `ds-identify`, `lshw` | no `dmi` in `/sys` | read the files that they read on Linux |

It is the first half of starting in a cloud without a console: Amazon's and Google's
machines are known by these files, and the settings that such a cloud gives a machine may
be asked for only there.

## How it is done

UEFI's system table leads to the tables, and the loader has always handed its address on.
So the loader and the boot protocol are as they were.
[The reader](../drivers/acpi/design.md) copies the tables once, and `/sys` makes its files
from the copy.

The firmware is not trusted with a length: a hypervisor writes these tables too.

## Checked against dmidecode

`dmidecode` 3.5 was given the table of `test_smbios`, with a version 3.2, a 2.8 and a 2.5
entry point. All 21 fields are the same, the UUID's two orders included, but for the
chassis' type: Linux gives the number, and `dmidecode` its name.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 256.6 s, ARM64 347.5 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, `make fuzz FUZZ_RUNS=50000`.
- The analyser has nothing new to say on either architecture.

## Gaps

- No `modalias` and `uevent`, which `udev` reads to load drivers.
- No real computer's or cloud's tables were read, only QEMU's and the tests'.
