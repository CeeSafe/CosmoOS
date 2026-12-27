# The gap that the sound test heard was its player's

2026-12-27, branch `sound-writes`. Backlog TEST-47. A test alone changes.

## What was seen

`make test-sound` failed in CI on ARM64, once, in a pull request that has nothing to do with sound (#765):

    h. on USB speakers, 48000 Hz stereo: 4478 in a piece, which should be 12000

One piece of 20 ms was mostly silent.

## The cause

The test played its files with `cat file > /dev/dsp`. The system's `cat` writes 4 KiB at a time, which is 21 ms of sound,
and the card starts at the first write, as with the Open Sound System on Linux. Until the second write is there the card has
21 ms to play. On a busy machine it was not there in time, so silence was played between the two. The USB speakers record
that silence, and the test listens for just that.

Shown by a player that writes 4 KiB, waits, and goes on: with 10 ms and with 40 ms the recording begins with a piece of the
very strength that CI saw (4478 on the right) and weaker ones than the rest after it. A machine that was halted for 90 or
250 ms in the middle of the sound, and one whose processors were kept from running for 100 ms, left no gap.

## The fix

The files are played with `dd bs=64k`, so the first write holds a third of a second, and each later one is due only when
most of that has been played. What the test asks of the recording is as strict as before.

## Tests

- `tools/sound-writes-probe.py` runs the sound test with a player that is always 40 ms late with its second write. With
  `--old` its first write holds 4 KiB, as `cat`'s: on both architectures the test hears a gap and fails (12 and 13 sounds
  instead of 11). With 64 KiB it passes on both.
- `make test-sound`'s test, four times on each architecture beside other work: it passes each time.

## Gaps

- A program that writes little at a time can still have such a gap at its start, here as on Linux.
- The failure came back in CI with this fix in. A late write leaves the same number behind, but what CI saw was the kernel's own
  fault (`2026-12-27-usb-underrun-report.md`).
