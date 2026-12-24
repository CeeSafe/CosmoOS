# Power off on x86-64

2026-12-23, branch `power-off`.

## Before and after

Before: `poweroff` synced the disks, stopped the processors and left the
machine on. `arch_power_off` was empty on x86-64, because the values that
mean "off" are in the DSDT and the kernel has no AML interpreter.

After: the machine turns off. Under QEMU without its `isa-debug-exit`
device, the emulator exits by itself with status 0, as AArch64's has since
PSCI (2026-10-15).

## How

| Part | What it does |
|---|---|
| `drivers/acpi/acpi_sleep.cee` | at boot, from the checked tables: the PM1 and general-purpose event ports, `SMI_CMD` and `ACPI_ENABLE` from the FADT, and the two `SLP_TYP` values from `\_S5` in the DSDT or an SSDT |
| `kernel/arch/x86_64/poweroff.cee` | at the end: ACPI mode if the machine is not in it, wake sources off, `SLP_TYP`, then `SLP_EN` |

`\_S5` needs no interpreter because of what it is: a name defined as a
package of integer constants, which AML writes as a fixed byte sequence.
The reader accepts that and refuses everything else.

Two functions moved from C to CeeSafe with it, `arch_power_off` and
`acpi_platform_is_qemu`.

## What it does not do

- `\_PTS`, the method that firmware may want run first, is not run. It needs
  the interpreter (backlog DRV-4). A machine that depends on it may stay
  on; the log then says `shutdown: the machine did not turn off`.
- Hardware-reduced ACPI machines, which have a sleep control register
  instead of PM1, are not handled.
- **It has not run on a physical PC.** It has turned off QEMU's two PC
  machines, q35 (ICH9, control register at port 0x604) and `pc` (PIIX4, at
  0xb004).

## Tests

`test_acpi` reads `\_S5` from tables of its own, good and bad ones.
`platform_test.py`'s `acpi-exit` and `acpi-poweroff` boot x86-64 without the
device that ends QEMU, and pass when the emulator exits by itself.

Both passed on the q35 machine, and the `pc` machine was turned off by hand.
The whole four-CPU boot passed on x86-64 and AArch64 under QEMU's emulation.
After that boot the branch took `signal_send`'s move to CeeSafe from the one
below, where the whole boots passed again; here the build on both processors
and the host tests did.
