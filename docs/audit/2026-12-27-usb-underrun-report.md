# A ring that ran dry gave back a packet that was still waiting

2026-12-27, branch `usb-underrun`. Backlog DRV-42; it also corrects what TEST-47 said of its own failure in CI.

## What was seen

`make test-sound` failed in CI a third time, on x86-64, after its player had been fixed (`sound-writes`, TEST-47):

    h. on USB speakers, 48000 Hz stereo: 4478 in a piece, which should be 12000

4478 is what the first piece of every good recording holds, since the tone begins in the middle of it. The test leaves a
sound's first piece out. So something had been heard before the beginning. Here it took some 27 beginnings to catch one: the
recording has a millisecond of the tone, the second one, 31 ms before its time, and silence around it.

## The cause

The driver of USB speakers has 32 packets of a millisecond with the controller. They start silent, and each that has been
played is filled with the ring's next samples and given out again.

An isochronous ring that has nothing to do says so: the controller writes a Transfer Event with the completion code *Ring
Underrun* (xHCI 4.10.3.1). It is about the endpoint. Its pointer is not valid; QEMU puts the place there where the next TD will
be. `xhci.c` read every event as the word of the transfer that its pointer names. When the first packet of a sound was taken at
the doorbell, which happens at one beginning in eight, the ring was dry for a moment, and by the time the event was read the
second packet stood at that place. So the second packet was given back as failed, with the controller still to fetch it. The
driver filled it with sound and sent it again, and the controller played that buffer twice.

Whether it can be heard depends on when the interrupt comes: most often the packet had been taken by then. The kernel's log
said it each time, as `xhci0: usb0-6 ep 0x01: completion code 14`, up to eight times.

This is more than a click. A request that is given back is its owner's again, memory and all (U10), while the controller could
still reach it.

## The fix

`drivers/usb/xhci_ep.cee` says which completion codes report on the transfer that an event points at. *Ring Underrun* and *Ring
Overrun* do not, and neither do the three of Stop Endpoint, which `xhci.c` left out already. Such an event changes nothing.

## Tests

- `make test-sound` begins forty more sounds on the USB speakers, silent ones of 10 ms, and wants no packet to come back with
  an error. With the old driver 8 of them did on x86-64 and 3 on ARM64, and the test fails; with the new one none does, and it
  passes on both.
- `tools/usb-underrun-probe.py` shows both on either architecture.
- `tests/host/test_usb_audio.c` asks about each of the 256 codes.

## Gaps

- Only QEMU's controller has been asked. A real one may point an underrun elsewhere, or nowhere; none of that is read now.
- TEST-47's gap is real, and `sound-writes` cures it. What CI saw each time was this, as far as the numbers show: all three
  failures have the same strength, which a late write leaves as well.
