# The boot that stopped in the firmware: the report (2026-12-24)

Branch `firmware-rng`. About one x86-64 boot in some thousands printed the loader's
`paging: root at` line and then nothing. Thirteen are recorded since 2026-10-20
([flakes.md](../testing/flakes.md), "The kernel stopped in the firmware's RNG call"), each
in a test of CI's that had nothing to do with it; the last was in #631's `test-fsck`.

## Cause

The next thing the loader does is ask the firmware for 64 random bytes. With a virtio-rng,
edk2's driver answers: it puts the request in the device's ring, always in the same place,
works out what the ring's count of answers will be, and waits until the count **equals** that.

Newer edk2's network code (2025.02's; not Ubuntu 24.04's 2024.02) takes its random numbers
from the same driver, four bytes at a time, and some of it runs from timers. A timer that fires while the loader's request waits
makes a request inside it. The device answers both, the count is then one past what the outer
request waits for, and it waits for ever.

What had been seen fits. Every trace ends with a 64-byte request and a 4-byte one after it,
both answered; the queue is idle; CPU 0 is in the firmware's delay function. A trace with
times (Ubuntu 25.10's edk2 2025.02, the release CI's Debian has) shows such a 4-byte request
10 ms after the loader's first line, 0.4 s after the one before it.

## What changed

- `boot/uefi/firmware.c` raises the task priority level to `TPL_NOTIFY` for the call, so no
  event's function runs in it. The specification allows protocols to be called there.

The firmware can still do this to itself, in its own code before the loader; that is edk2's.

## Tests

- `tools/firmware-rng-probe.py`: a loader that asks 2,000 times while a timer of its own asks
  for four bytes each millisecond. With `--old` it stops, on both architectures; with the
  change it gets its 2,000 answers, and the timer its own in between.

## Validation

- `tools/firmware-rng-probe.py` on both architectures: with `--old` the loader stops in
  the firmware within its first calls; with the change it has its 2,000 answers, while
  the timer gets its own.
- `make test` with 4 CPUs, the whole boot: PASS on x86-64 (195.0 s) and ARM64 (228.6 s).
- Not run: Windows' and Parallels' firmware, whose drivers for a generator are others.
