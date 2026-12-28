# A desktop

2026-12-28, branch `desktop`. The desktop of backlog DRV-16, which the owner asked for on
2026-12-28: windows, several programs side by side, drawn by the processor, designed with CeeUI, with a menu bar
on top and a dock below.

## Before and after

Before, CosmoOS had a text console. A program could have the whole screen (`screen-any`), and none did.

After `pkg install desktop`, `cosmo-desktop` on the console draws a menu bar, a dock, and windows that move, resize,
zoom, hide and fill the screen; the mouse, a tablet and the keyboard in four layouts work it; text is copied from one
window to another. It comes with a Terminal; Files and Settings are the unit after this one.

## How it is done

[Architecture](../desktop/architecture.md) and [design](../desktop/design.md). In short: programs and nothing in the
kernel; the windows speak Wayland, with an implementation of CosmoOS's own on both ends; one process with one thread
draws only what changed.

Wayland and not a protocol of our own, because Linux's programs speak it: that is the next part of DRV-16. CeeUI and not
a toolkit of Linux's, because the owner asked for it and because it is CeeSafe down to the last dot.

## What was measured

In QEMU without KVM's help for the screen, 1280x800, release build, both architectures: the first picture is there
0.9 s after the command. Resident memory: the desktop 39 MiB, the Terminal 6.

## What a review found

Before it was merged the branch was read against itself, by two readers who wrote programs to break it. They found 24
faults that the first 31 checks had not, and each has a check now that fails on the desktop as it was. What they came to:

- **One program could end the desktop or hold it for ever**: with rectangles so far apart that their difference
  overflowed, with menus on menus moved far away, with Super+F while a zoomed window's title bar was held, and with
  hundreds of large pictures committed at once. A real screen that grew wider ended it too; a test's screen writes its
  pictures as a real one does now, so that a test sees it.
- **One program could take what was meant for another**: the keys, with a menu that it opened from behind; the pointer, by
  asking for its window to be moved; what is copied.
- **It could use the desktop up**: files and pictures of objects whose numbers were in use were never given back, and
  answers that a program did not read were bounded only after they had been made.
- **The Terminal** ended when a program asked where the cursor was above its margins, and with a title of 4,084 bytes;
  kept answers without end; stayed when its shell had left something behind; drew no accents of their own, and told
  programs of the left button only. While its checks were written it was also seen to hand on an ignored Control C, which a desktop
  started beside a script has.
- **The build** wrote its C over what another build was compiling, and `make dist` took all that lay there.

[Invariants](../desktop/invariants.md) D1 to D6 say what holds now, with the numbers.

## Validation

- `make test-desktop` on x86-64 and AArch64: pass. Its first run found that the desktop ended when a window was closed with
  a key held down, which no host test had tried; the host test has it now.
- `make test-desktop-host`: 27 checks of the desktop, 12 of the Terminal, and the keyboard's
  tables: pass.
- The kernel is not changed, so the boots' matrix is this pull request's own checks.

## Limits

- Not tried on a real display, or for hours.
- It is started by root on the console. Starting at login, Linux's own programs in windows, and copy and paste with them
  are the next parts.
- `docs/desktop/design.md`, "Not there", has the rest.
