# Health tests for the entropy sources

2026-12-25, branch `entropy-health`. Closes SEC-6.

## Before and after

Before: whatever `RDSEED`, `RDRAND`, `RNDRRS`, `RNDR`, the firmware or a
virtio-rng delivered was credited. A processor whose instruction gives one
number for ever, as some have, seeded the pool in the first microseconds of the
boot, and every key made after that could be guessed.

After: a source that repeats itself is told in the log and credited nothing
until the next boot, and the pool is seeded by what is left: the other
instruction, a device, or the timing jitter.

## How it is done

Two tests from NIST SP 800-90B, §4.4, run over every credited byte, with their
limits set for 4 bits a byte and one false alarm in 2^40
([design](../kernel/security/design.md), "Health tests"). The test on 64-bit
words is beside the one on bytes because a stuck instruction repeats a word,
whose bytes may all differ.

An instruction and a device first show 1024 bytes. A boot on a CPU with
`RDSEED` therefore makes 144 reads where it made 16.

The read of the CPU's instructions moved from `random.c` to the new CeeSafe
file, since it now stops at the first word that is not believed.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 217.1 s, ARM64 284.6 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- The analyser has nothing new to say on either architecture.
