# The firmware that stopped before the loader, on AArch64 and in the guide

2026-12-27, branch `firmware-bootindex`. Backlog TEST-48. The tests' start script and the guide change, and nothing of the
system.

## What was seen

CI on main, `user guide commands (macos, aarch64)`: the firmware of the guide's first session stopped before the loader's
banner, twice in a row, and the job failed. It is the sixteenth sighting in [flakes.md](../testing/flakes.md).

## The cause

The one that `firmware-net` found for x86-64 ([report](2026-12-24-firmware-net-report.md)): the network code of edk2 since
2024-05 asks the virtio-rng from timers, and a request that is waiting then waits for ever. That unit turned the network off
in the tests' x86-64 machines, by a switch that AArch64's firmware does not have. The guide's commands had it on both
architectures, and so has anyone who starts CosmoOS as the guide says.

## The fix

QEMU's `bootindex=1` on the disk. The firmware reads from QEMU which device to start from, connects that one and leaves the
others alone, the network card too.

- `scripts/qemu-run.sh` on AArch64. x86-64 keeps its switch, so its firmware still uses the network card before the kernel
  does. `QEMU_FIRMWARE_NET=1` leaves both out. A machine with a store of the firmware's variables (`QEMU_VARS`,
  `test-install`'s boot entries) goes without: `bootindex` would come before the order in there. So does one that
  starts from a USB disk behind a hub: the firmware does not find it by the name that QEMU gives it.
- The guide's commands on both architectures, with a line on what it is for.

## Tests

With edk2 2024-08, the version that the macOS sightings have, and a virtio-rng that gives four bytes each 60 ms:

| Starts that stopped | without | with `bootindex` |
|---|---|---|
| AArch64, the guide's command | 3 of 6 | none of 22 |
| x86-64, the guide's command | 3 of 5 | none of 13 |

- A stopped start leaves the 625 bytes that the eleventh sighting has. Without a network card none of 9 stopped.
- `tools/firmware-net-probe.py --arch aarch64` passes: none of 8 stopped. With `--old` the first one does.
- `make test-install`, `test-images` and `test-mirror` pass on ARM64 with that firmware. The first run of `test-install` failed
  at the boot entries, and the second at the USB disk: both go without `bootindex` since.
- The guide's commands pass on both architectures on Linux, with the firmware of Ubuntu 24.04.

## Gaps

- The few boots on AArch64 with a store of the firmware's variables, or from a USB disk, can still stop; the harness starts them once more.
- The guide's commands on macOS run in CI alone.
- An image that the user starts in another way, with a virtio-rng and newer firmware, can still meet it, very rarely.
