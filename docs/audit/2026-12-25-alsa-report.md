# ALSA

2026-12-25, branch `alsa`, on `spec-control`. Backlog DRV-39, in part.

## Before and after

Before: a Linux program could play sound only if it knew the Open Sound System's requests, which few still do. The
others said that there was no sound card. Nothing could change how loud it played.

After: programs that use alsa-lib play, and `amixer` sets the volume, which holds for `/dev/dsp` too.

## What changed

- `kernel-services/audio/alsa.cee`: `/dev/snd/pcmC0D0p` and `/dev/snd/controlC0`.
- `kernel-services/audio/dsp.cee`: the functions that `alsa.cee` has the card by, a count of all frames played, and
  the volume. A program that plays at a rate the card has can fill the ring to the last frame that is free.
- `chrdev_ops.memory`: a device may name a file that a Linux program's `mmap` of it shows. The sound device is the
  first: alsa-lib converts other rates and forms in the device's memory, and refused to play such a file without.

Ubuntu's own `aplay`, `amixer` and `speaker-test` were tried on it, which showed two faults of the first version that
no test of ours had: alsa-lib's first request came before the device was set up and was refused, and the mapping was
missing. Both have their tests now.

The pull request's review found three more, each now with its test: a thread that set the device up while another
prepared it left the card with the old form, so that a write could read past the kernel's buffer; a `DRAIN` whose card
was pulled out said that all was played; and the function for `test_alsa` was in release images.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 217.3 s, ARM64 265.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-sound` on both architectures.
- The analyser has nothing new to say on either architecture.
