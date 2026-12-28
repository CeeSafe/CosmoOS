# Any screen for a program, and places from a pointer

2026-12-28, branch `screen-any`. The first part of the desktop (backlog DRV-16), which the
owner asked for on 2026-12-28.

## Before and after

| | Before | After |
|---|---|---|
| `/dev/display` where a display driver has the screen (virtio-gpu) | refused, `ENODEV` | that screen |
| The display changes its size while a program has it | cannot happen | the program is told, and draws on the new one |
| A part of the screen | one write for each row | one write for a rectangle |
| Waiting for a key or the mouse | reading again and again | `poll` |
| A virtual machine's tablet | bound, not driven | its places go to `/dev/input` |

## How it is done

[The screen](../kernel/diagnostics/design.md), "A program's screen", and
[the pointer](../drivers/usb/design.md), "A place rather than a distance".

The console never leaves a program's screen half its own: it draws on memory of the same
shape that nobody sees. That was so for the firmware's framebuffer; now a display driver
gives its surface to `display.cee` and not to fbcon, so the driver's screen has the same.

A write that is an offset and pixels, and a read of 16 bytes, are what they were: a
program written for the old device runs as it did. The last byte of the shape, which was
zero, now counts the changes.

## Validation

Under QEMU's emulation (no KVM), both architectures side by side on one computer, the
self-tests' and boots' time limits doubled for these runs alone:

| Step | x86-64 | AArch64 |
|---|---|---|
| debug `make test`, 4 CPUs | PASS in 199.5 s | PASS in 253.6 s |
| `make test-display`'s boots, release: the firmware's screen, virtio-gpu behind it, virtio-gpu alone with its size changed twice under the program | PASS | PASS |
| `make host-test` | PASS | |
| `make analyze` | nothing new | nothing new |

- `tests/host/test_screen.c` runs `display.cee` as it is against a screen, a driver and a
  console that it makes up. Of the file's 31 changed conditions, 30 were caught when made
  always false, and 30 when made always true; the two others were read by hand.
- The first whole boots of this branch did not build: the pointer's description had grown,
  and with it a function's stack frame, over the 2048 bytes that debug kernels allow. The
  range is kept once for each axis now, and the frame is 1320 bytes.
- The review of PR #776 found that a close without memory for the console's text left the
  console in the cover, with the driver's surface still named by it when the driver went.
  The cover is left now when a driver goes or another comes, and `test_screen.c` has both
  (without the change it reads freed memory). It found too that the test asked for a size
  that a small screen has already; it passes with `--size 800x600` now, on x86-64.
- `make test-display`'s panics (its steps d and e) were not run here: nothing in them but
  the flush through the cover changed, which `test_screen.c` has. CI runs them.

## Gaps

- The console has the screen or a program has it: no switching between the two by a key.
- The boot framebuffer is mapped uncached, so on a real computer a program that draws
  the whole of a large screen is slow. Write-combining needs both architectures' page
  tables to know it.
- Touch screens and drawing tablets are not driven (DRV-37). No tablet has been tried
  outside QEMU.
