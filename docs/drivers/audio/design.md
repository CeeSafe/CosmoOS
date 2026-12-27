# Sound

A program writes samples to `/dev/dsp`, or through ALSA's library, and they
come out of the machine's sound card, or of USB speakers. Four pieces do it,
all in CeeSafe:

| Piece | Where | What it knows |
|---|---|---|
| `dsp.cee` | `kernel-services/audio/`, in the kernel | `/dev/dsp`, what programs write and in which form, the sum of what they play, the ring |
| `alsa.cee` | beside it | `/dev/snd`: the same card for programs that ask in ALSA's way |
| `hda.cee` | `drivers/audio/`, the module `hda` | Intel High Definition Audio, the sound of nearly every PC since 2005 |
| `usb_audio.cee` | `drivers/usb/`, the module `usb_audio` | USB speakers and headsets (`docs/drivers/usb/design.md`, "Speakers and headsets") |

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
| eight programs play already | open: `EBUSY` |
| the card goes away meanwhile | write: `ENODEV` |
| a WAV file of other samples (24 bits, six channels, compressed), or whose header is cut | write: `EINVAL` |
| a read | `EINVAL`: nothing is recorded |

A write waits for room, or gives `EAGAIN` when the file is non-blocking; poll
says `POLLOUT` when a step of the ring is free. The device is for everybody
(mode 0666). A close does not wait: what was written plays on.

## ALSA

Today's Linux programs ask for sound through alsa-lib, and it asks two
devices:

| Device | What it does |
|---|---|
| `/dev/snd/pcmC0D0p` | plays: card 0, device 0 |
| `/dev/snd/controlC0` | says what the card is, and has its two controls |

- **What the card can be set to** is a short list: 8 or 16 bits, one channel or
  two, the card's own rates, periods of whole steps of the card and a buffer of
  two periods to the whole ring but a step. alsa-lib hands over a table of what
  it would take and gets it back narrowed (`HW_REFINE`). The kernel goes
  through the whole list each time and answers with the hull of the settings
  that fit, so an answer never loses one and never ends at a value that no
  setting has. Other rates and forms are alsa-lib's to convert, by its `plug`.
- **The states** are ALSA's: open, set up, prepared, running, late (`XRUN`),
  draining. The card starts by itself once as much waits as the program asked
  for. When everything is played and nothing new came the program is late, and
  its next write says `EPIPE` until it has prepared the device again. One that
  asks not to be stopped has silence instead. Only one thread at a time sets the
  device up or prepares it (the mutex `alsa.setting`), since a card is prepared
  outside the spinlock: until it is, the device counts as set up and takes no
  frames. So what `dsp.cee` plays always has the form that `alsa.cee` counts by.
- **A card that is gone** ends every request with `ENODEV`, a `DRAIN` too that
  was waiting for it.
- **Writes** wait for room, or give `EAGAIN`.
- **A mapping**: a program may say (`MMAP_INTERLEAVED`) that it writes its
  frames into the device's memory instead, as alsa-lib does whenever it
  converts: any file whose rate or form the card does not have. That memory is
  a file without a name, as a memfd is, as large as the buffer. A `mmap` of the
  device shows it (`chrdev_ops.memory`), and the
  file lives as long as the last mapping. The program says with `SYNC_PTR` how
  many frames it has written, and they go to the card's ring there and then, at
  the card's own rate and with the volume. The two pages of counts that Linux
  also maps are not there, and alsa-lib asks for the counts by `SYNC_PTR`.
- **A close drops** what is not played yet, as on Linux; `DRAIN` waits for it.
- **The volume**: `Master Playback Volume`, 0 to 100, and `Master Playback
  Switch`, which `amixer` and `alsamixer` set. The samples are multiplied by
  the volume's cube, which the ear takes for even steps, `/dev/dsp`'s too. What
  waits in the ring keeps its own. A volume lasts until the machine is
  restarted.

A program of ALSA's and one of `/dev/dsp` play beside each other; to ALSA the
device has eight subdevices, and an open takes a free one. Not there: `dmix`,
alsa-lib's own mixer, which changes frames that it said were written and so
needs the card's ring itself, and which nothing needs here; a pause; going back
over what was written; recording.

## The ring

The driver gives `dsp_register` a ring of memory that the card reads round and
round, always 16-bit stereo, with three functions: `prepare(rate)`, which may
sleep, and `run(on)` and `place()`, which may not. The card's interrupt calls
`dsp_moved` after each step. What `place` has passed is heard so many
milliseconds later as the driver said: 0 for `hda`, up to 32 for USB. The two
answers on how much waits (`GETODELAY`, ALSA's `DELAY`) have that in them, so
that a film's picture fits its sound.

- Up to eight programs play at once. Each has a **stream**: memory as long as
  the ring, in which its frames wait in the card's form: 8 bits widened, one
  channel on both sides. A rate that the card has not is brought to 48000 Hz on
  straight lines between the program's samples.
- While a stream runs its frames are in the ring too, and each frame of the ring
  is the sum of the streams that have one at that place, held to 16 bits. The
  sum is always made anew from the streams' memory, so a stream that is dropped
  leaves the others as they would have been without it.
- A stream that starts while the card plays joins a quarter of a step after the
  card's place (5 ms at 48000 Hz), since the card may have read ahead. One that
  is dropped is still heard for as long.
- The card has one rate. The first program chooses it. While another needs the
  card as it is, `/dev/dsp` converts to it, and ALSA is offered no other, so
  that alsa-lib converts.
- What the card has played is made silence before anything else is done, so a
  program that is late gives silence and never the last second again.
- One step stays free, so that what the card has read ahead is not written
  over.
- When every stream is played the card is stopped, and the next write starts it
  from the ring's beginning.
- Another rate waits until what the program wrote at the old one is played.

One spin lock (`DSP`) covers all of it, and is held over `run` and `place`. A
mutex (`CARDS`) is held over `prepare` and over a change of the card:
`dsp_unregister` therefore returns only when none of the driver's functions
runs or will run.

## Several cards

Up to four are known, and one is used: the one that was plugged in last, or
else the first that was there from the beginning. So a headset takes over from
the computer's own speakers when it is plugged in, and they play again when it
goes. What waited in the ring is lost with the change. A program that writes to
`/dev/dsp` goes on with the new card and does not hear of it. One of ALSA's is
told that it was late (`EPIPE`), prepares the device again as after any such
moment, and goes on. Without any card both get `ENODEV`.

Nothing lets a user choose the card.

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
its monitor) is left alone. The log says so:

    hda: pci:00:1b.0: /dev/dsp plays here, on 2 converter(s)
    hda: pci:01:00.1: no analogue output

It clears the PCI Express "no snoop" bit, since samples may still be in the
processor's caches when the controller reads them. A controller that does not
stop at remove keeps its memory (`device_retain_dma`).

## What it does not do

Recording; HDMI and S/PDIF; muting the speakers when
headphones are plugged in; power saving; the settings that particular computers
need beyond what their codec says; a volume that is kept; a choice between
cards. Backlog DRV-39.

**It has not yet run on real hardware** (backlog DRV-38).

## Tests

- `make host-test`: `test_sound` runs `dsp.cee` and the whole driver against a
  simulated controller and codecs. A codec there is a graph too, and a sample
  is heard at a socket only if some way to a converter is powered, chosen and
  not mute; the board's codec has mixers, a selector, lists with ranges, a
  microphone, a digital output and a socket that leads nowhere. What the card
  plays is recorded and compared sample by sample.
- `test_alsa` runs `alsa.cee` over `dsp.cee` with a card of its own: 3000 random
  tables are narrowed and the answers compared with a list made a second time,
  and a program goes through every state, by writes and by a mapping, and so
  does a second thread while the first prepares the card. Cards come and go
  under a program of each kind.
- `make test-sound` (CI, both architectures): QEMU's `intel-hda` and
  `hda-output`, whose sound goes to a WAV file on the host. The test plays
  files of its own, then measures the recording in pieces of 20 ms: the tones,
  their sides, how long and how loud. `tests/linux/lxdsp.c` and `lxalsa.c` are
  the Linux programs in it. Then QEMU's `usb-audio`, which records to a file of
  its own, is plugged in, played on and pulled out again.
