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

VALIDATION

## Gaps

- The console has the screen or a program has it: no switching between the two by a key.
- The boot framebuffer is mapped uncached, so on a real computer a program that draws
  the whole of a large screen is slow. Write-combining needs both architectures' page
  tables to know it.
- Touch screens and drawing tablets are not driven (DRV-37). No tablet has been tried
  outside QEMU.
