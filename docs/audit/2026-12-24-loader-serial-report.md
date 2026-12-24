# The loader's lines that were lost: the report (2026-12-24)

Branch `loader-serial`. Backlog BOOT-17. Twice since 2026-11-19 an x86-64 boot in CI passed
everything and had none of the loader's lines, from its banner to `jumping to kernel entry`
([flakes.md](../testing/flakes.md), "no line of the loader's on the console").

## Cause

The loader's first act is to look whether COM1 is there: it puts the port in loopback,
writes 0xA5 and reads it back. The firmware's console driver reads the same port for typing,
from a timer. When that timer runs between the write and the read, it takes the 0xA5 as a key.
The loader reads something else, and

- counts the port as absent, so the lines it writes to the port itself are left out;
- returned with the port still in loopback, so the lines it gives to the firmware's console,
  which end on the same port, never left it.

The kernel sets the port up again, which is why its lines were all there.

## What changed

- `console_init` (`boot/uefi/console.c`) holds the firmware's timers off
  (`TPL_NOTIFY`) while the port is set up and tested, as `fw_seed` does for its call.
- `arch_serial_init` (`boot/uefi/arch/x86_64/serial.c`) leaves loopback whatever the test
  says. A port that fails the test for another reason is still the firmware's to use.

ARM64's loader tests no port: the firmware's tables name it.

## Tests

- `tools/loader-serial-probe.py`: a loader that sets its console up 300,000 times and counts
  the ports it did not find. With `--old`, some; with the change, none.

## Validation

- `tools/loader-serial-probe.py`: with `--old` 7 of 300,000 times the port was not found;
  with the change, never.
- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (187.2 s) and ARM64 (227.9 s).
- `check-docs`, and the C line count against `main` and v1.1.3: pass.
