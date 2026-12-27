# Several programs play at once

2026-12-25, branch `sound-mixer`, on `alsa`. Backlog DRV-39, in part.

## Before and after

Before: one program had the sound card, and every other was told that it was busy, for as long as the first had it open
and played nothing.

After: up to eight programs play at once, through `/dev/dsp` or ALSA, and what is heard is the sum.

## How it is done

`dsp.cee` kept what it had put in the card's ring; now each program has memory of its own as long as the ring, and the
ring is the sum of it. The sum is made anew wherever it changes, from what the programs wrote, so that dropping one
program's sound changes nothing of the others'. There is no thread that mixes, and no delay but a quarter of a step
(5 ms) for a program that joins.

The card plays at one rate: the first program's. The others' is converted, by the kernel for `/dev/dsp` and by alsa-lib
for ALSA, which is offered that rate alone.

The memory is 64 KiB for each program that has the device open, and is given back when it closes.

## Limits

A program that keeps the device open without playing holds the card's rate. The conversion is on straight lines, as
before. There is no volume for each program.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 207.7 s, ARM64 264.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-sound` on both architectures.
- The analyser has nothing new to say on either architecture.
