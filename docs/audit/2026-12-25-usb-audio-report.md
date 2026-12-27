# Speakers and headsets on USB

2026-12-25, branch `usb-audio`, on `tcp-timestamps`. Backlog DRV-39, in part.

## Before and after

Before: sound came out of Intel High Definition Audio only. USB speakers, a headset or a converter were a line in the
log, and no packet that has to be on time could be sent over USB at all.

After: they play from the moment they are plugged in, through `/dev/dsp` and ALSA, and the computer's own card plays
again when they go.

## How it is done

- **`usb_audio.cee`** speaks the USB Audio Class 1.0 and 2.0 (`docs/drivers/usb/design.md`, "Speakers and headsets").
  It keeps 32 ms of packets with the controller, and starts with silence for as long, so that the ring goes by at the
  speed at which it is heard. A device with a clock of its own gets as many samples as it asks for.
- **`xhci.c`** sends isochronous packets, one TD each, and completes in order those that the controller passed over.
  What the controller is told of an endpoint moved to CeeSafe on the way (`xhci_ep.cee`). It now says also how much an
  interrupt endpoint may carry in an interval (Max ESIT Payload), which the specification asks for and which was left
  at 0.
- **`dsp.cee`** knows up to four cards. The one plugged in last is used. It was: the first, and the others were turned
  away, so that a headset would have been silent on every PC that has a card.
- A device's configuration may be 2048 bytes long. The limit was 512, which a headset with several settings exceeds.

## Decisions

- **The setting is the first that takes samples.** The controller is given a device's endpoints once, when it is
  plugged in; a device that has 16 bits first and 24 bits second plays 16. The ring is 16 bits anyway.
- **Endpoints that send to the host are not given to the controller**, but for the 4 bytes in which a player says how
  fast it is: bandwidth is set aside for each from then on, and a camera's could leave none for a disk.
- **The device's volume stays as it is**, unless it starts at the bottom, where nobody could hear anything.
- **No choice between cards.** The one that the user just plugged in is the likely one.

## Tests

- `test_usb_audio` (new): the driver against seven devices, and what the controller is told of eleven endpoints.
- `test_alsa`: cards that come and go under a program of each kind. `test_sound`: a second card waits.
- `make test-sound`: QEMU's `usb-audio` is plugged in, played on, recorded, and pulled out.
- `test_usbdesc`: its digest was recorded again, because its random descriptors are as long as the limit allows.

Each of the 80 faults put into the new code on purpose made a test fail, but for two that change nothing that can be
heard.

The pull request's review found two more, each now with its test: a start whose first packet was not taken stayed silent
for good, and a clock behind a multiplier was set to the rate itself.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 247.0 s, ARM64 298.7 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-sound` on both architectures.
- The analyser has nothing new to say on either architecture.

## Gaps

It has not run on real speakers. DRV-39 has what is left of sound.
