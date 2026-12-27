# Sound

A program writes samples to `/dev/dsp` and they come out of the machine's
sound card. Two pieces do it, both in CeeSafe:

| Piece | Where | What it knows |
|---|---|---|
| `dsp.cee` | `kernel-services/audio/`, in the kernel | the device, what programs write and in which form, the ring's contents |
| `hda.cee` | `drivers/audio/`, the module `hda` | Intel High Definition Audio, the sound of nearly every PC since 2005 |

## For a program

    cat song.wav > /dev/dsp

A native program writes a WAV file as it stands: the header at the beginning
of its first write says the samples' form, and is not played, nor is what
follows the samples. The header has to be whole in that write. Without one the
samples are 48000 Hz, stereo, 16 bits.

A Linux program uses the Open Sound System's requests (`ffmpeg -f oss`,
`mpg123 -o oss`, SDL's `dsp` driver do):

| Request | Answer |
|---|---|
| `SNDCTL_DSP_SPEED` | the rate, held to 4000..192000 |
| `SNDCTL_DSP_CHANNELS`, `_STEREO` | one channel or two |
| `SNDCTL_DSP_SETFMT`, `_GETFMTS` | `AFMT_U8` or `AFMT_S16_LE`; 16 bits for whatever else is asked |
| `SNDCTL_DSP_GETOSPACE`, `_GETODELAY`, `_GETBLKSIZE` | in the bytes that the program writes, not the card's |
| `SNDCTL_DSP_SYNC` | waits until everything is played |
| `SNDCTL_DSP_RESET` | drops at once what is not played yet |
| `SNDCTL_DSP_POST`, `_SETFRAGMENT`, `_SETTRIGGER`, `_NONBLOCK`, `_GETCAPS`, `OSS_GETVERSION` | taken; a fragment is what the card's step makes it |

| What | How it ends |
|---|---|
| no card | open: `ENODEV` |
| another program has it open | open: `EBUSY`. One program at a time; there is no mixer |
| the card goes away meanwhile | write: `ENODEV` |
| a WAV file of other samples (24 bits, six channels, compressed), or whose header is cut | write: `EINVAL` |
| a read | `EINVAL`: nothing is recorded |

A write waits for room, or gives `EAGAIN` when the file is non-blocking; poll
says `POLLOUT` when a step of the ring is free. The device is for everybody
(mode 0666). A close does not wait: what was written plays on.

## The ring

The driver gives `dsp_register` a ring of memory that the card reads round and
round, always 16-bit stereo, with three functions: `prepare(rate)`, which may
sleep, and `run(on)` and `place()`, which may not. The card's interrupt calls
`dsp_moved` after each step.

- What the program writes is put behind what already waits, in the card's
  form: 8 bits widened, one channel on both sides. A rate that the card has not
  is brought to 48000 Hz on straight lines between the program's samples.
- What the card has played is made silence before anything else is done, so a
  program that is late gives silence and never the last second again.
- One step stays free, so that what the card has read ahead is not written
  over.
- When everything is played the card is stopped, and the next write starts it
  from the ring's beginning.
- Another rate waits until what was written at the old one is played.

One spin lock (`DSP`) covers all of it, and is held over `run` and `place`. A
mutex (`PREPARE`) is held over `prepare` and over a change of the card:
`dsp_unregister` therefore returns only when none of the driver's functions
runs or will run.

## `hda`

The controller is any PCI function of class 04/03. The driver takes the first
of its output streams and gives it a ring of 16 buffers of 4 KiB, each ending
in an MSI: 21 ms at 48000 Hz, a third of a second in all.

What the board's sockets are, and how to reach them, differs from board to
board, and the codec says it: a graph of converters, mixers, selectors and
sockets with the lists of what each can take its sound from. For each analogue
line output, speaker and headphones socket that the board's maker calls
connected, the driver takes the shortest way back to a converter and opens it:
power, choices, amplifiers at 0 dB, the socket's own drive, the amplifier
outside the codec. All of them play the same samples. Where the maker wrote
nothing down, every socket that can give sound out is taken.

Commands go through the controller's two rings (CORB and RIRB) one at a time,
only from probe and `prepare`; no answer in 10 ms counts as none.

A controller whose codecs have digital outputs only (a graphics adapter's, for
its monitor) is left alone, as is every one after the first that plays. The log
says so:

    hda: pci:00:1b.0: /dev/dsp plays here, on 2 converter(s)
    hda: pci:01:00.1: no analogue output

It clears the PCI Express "no snoop" bit, since samples may still be in the
processor's caches when the controller reads them. A controller that does not
stop at remove keeps its memory (`device_retain_dma`).

## What it does not do

Recording; HDMI and S/PDIF; a volume control; several programs at once; muting
the speakers when headphones are plugged in; power saving; the settings that
particular computers need beyond what their codec says; ALSA's interface, which
most of today's Linux programs ask for first; USB sound cards. Backlog DRV-39.

**It has not yet run on real hardware** (backlog DRV-38).

## Tests

- `make host-test`: `test_sound` runs `dsp.cee` and the whole driver against a
  simulated controller and codecs. A codec there is a graph too, and a sample
  is heard at a socket only if some way to a converter is powered, chosen and
  not mute; the board's codec has mixers, a selector, lists with ranges, a
  microphone, a digital output and a socket that leads nowhere. What the card
  plays is recorded and compared sample by sample.
- `make test-sound` (CI, both architectures): QEMU's `intel-hda` and
  `hda-output`, whose sound goes to a WAV file on the host. The test plays
  files of its own, then measures the recording in pieces of 20 ms: the tones,
  their sides, how long and how loud. `tests/linux/lxdsp.c` is the Linux
  program in it.
