# The firmware that stopped before the loader: the report (2026-12-24)

Branch `firmware-net`. A test's boot, about one in some thousands, printed the firmware's
screen clears and nothing more: no `cosmoboot-uefi`. The harness starts such a boot once
more, and fails when that stops too. Fifteen are recorded since 2026-10-09, and six more
after a reset inside one QEMU ([flakes.md](../testing/flakes.md), "firmware handover" and
"The firmware stalled on the reset"). The last failed a job of #654's.

## Cause

The one the `firmware-rng` unit found for a boot that stopped a little later, in the loader's
own request ([report](2026-12-24-firmware-rng-report.md)): edk2's virtio-rng driver waits until
its count of answers **equals** the one its request will have. The network code of edk2 since
2024-05 asks it for four bytes at a time, partly from timers. A timer that asks while another
request waits moves the count on, and the outer one waits for ever.

A request takes some microseconds, so a timer rarely comes within one. A busy host makes that
likelier, because QEMU answers later. With a virtio-rng told to give four bytes each 60 ms,
the same firmware as CI's (edk2 2025.02) stops within its first few starts, with the
87 bytes that the sightings' logs have.

## What changed

- `scripts/qemu-run.sh` passes two switches of OVMF's, `opt/org.tianocore/IPv4Support` and
  `IPv6Support`, both `no`. Nothing here boots from the network. `QEMU_FIRMWARE_NET=1` leaves
  it on. The firmware's driver for the network device stays, so the kernel still finds a
  device that the firmware has used.

## What stays

- Firmware for AArch64 has no such switch. Its sightings, three, were in the guide's commands on
  macOS, which are run as the guide has them. The harness's retry stays for these.
- edk2's driver has the fault still. Anyone who runs CosmoOS in QEMU with a virtio-rng and
  newer x86 firmware can meet it, very rarely, and starts the machine again.

## Tests

- `tools/firmware-net-probe.py`: with `--old` a start stops; as it is now, none does.

## Validation

- `tools/firmware-net-probe.py` with edk2 2025.02, the version CI has: 4 of 5 starts stopped with the
  firmware's network on, each for the 30 s it was given; none of 13 with it off, 3.0 to 3.4 s each.
- Whole boots on four processors, all self-tests, the Linux tests and the shell's script: pass on x86-64
  (229.5 s) and ARM64 (288.7 s), here with edk2 2024.02.
- `check-docs`; the C line count: pass. The change is to the tests' start script alone.
- Not run: the other multi-boot tests, which CI runs on this change.
