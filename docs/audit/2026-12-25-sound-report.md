# Sound

2026-12-25, branch `sound`. Backlog DRV-38 and DRV-39 opened.

## Before and after

| | Before | After |
|---|---|---|
| `cat song.wav > /dev/dsp` | no such file, on any computer | the song, on Intel High Definition Audio |
| A Linux program that plays through the Open Sound System | finds no device | plays |

## How it is done

`/dev/dsp` is the kernel's and the card is a module's, with six calls between
them ([design](../drivers/audio/design.md)). The kernel's side has everything
that programs can get wrong: the samples' form, the rates, the WAV header, the
ring, who waits. The driver's side has the controller and the codec, and no
list of boards: what a codec says of itself is enough to find its sockets and
open the way to them.

A native program has no request for a device's settings, so it writes the file
with its header. That is the whole of the native interface, and `cat` is the
player.

The Open Sound System was chosen before ALSA because it is small, documented
and enough to hear something: a rate, a form, a write. Most Linux programs of
today ask ALSA first; DRV-39 has it.

## What has not been tried

**No real sound card has run this.** QEMU's codec is one converter and one
socket. The simulated one has what real boards have, and was written from the
same specification as the driver, so it cannot show where a board departs from
it.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 232.5 s, ARM64 299.7 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-sound` on both architectures: every tone at its place, its side and its strength.
- The analyser has nothing new to say on either architecture.
