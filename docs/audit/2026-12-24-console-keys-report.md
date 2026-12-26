# The machine's screen and keyboard as a terminal

2026-12-24, branch `console-keys`. Backlog DRV-19 and DRV-36 closed.

## Before and after

| | Before | After |
|---|---|---|
| `vi`, `less`, `top`, `nano` on the machine's own screen | text over text: most of what they send was ignored | as in an ssh session |
| `clear` | erased nothing | an empty screen |
| Arrows, Home, End, Insert, Delete, Page Up and Down, F1 to F12, Caps Lock, Alt | nothing | what the Linux console's keys send |
| A key held down on a USB keyboard | one character | repeats after half a second |
| The cursor | none | an inverted cell |
| Lines, blocks and arrows (UTF-8 or the VT100's set) | boxes, one for each byte | drawn |
| A byte sequence of several bytes with no glyph | a box for each byte, so the columns were wrong | one box, or two for the wide scripts |

## Root cause

Not one: neither side was written. The console's parser knew colours, `ESC [ 2 J`,
`ESC [ K` to the end of the row and the arrows' moves, for the welcome screen. Each
keyboard's driver had a table of characters, and a key without one was dropped.

## How it is done

- [The screen as a terminal](../kernel/diagnostics/design.md): `kernel/core/fbscreen.cee`
  is the terminal, without a pixel in it; `fbcon.c` draws the cells it names and is 150
  lines shorter.
- [The console's keys](../kernel/tty/design.md): `kernel/tty/contty.cee`, for USB and PS/2.
- `TERM=linux` in the console's session, and `OPOST` off means something there now: a
  program's newline is then a line feed alone.
- The console shell turns `OPOST` back on while a line is edited, as BusyBox's editor
  does: its new lines are meant to return.

## Validation

- `test_conterm`: about two hundred screens written out by hand, every glyph, a surface of
  another size taking over in mid-sequence, and 80,000 random pieces on 400 screens, with
  each pixel cell compared with the text after each. It fails with the scroll, the erase,
  the cursor or the bound broken.
- 2,800 random screens were compared with tmux's by hand, once. What differed is tmux's
  choice or its fault, and the Linux console's rule was followed.
- `test_usb_hid`: the keys, their repeat, and a keyboard pulled out with a key down.
- `make test-display`, check g: `clear`, then `vi` typed at through QEMU's keyboard.
- `tools/console-keys-probe.py [--old] [--arch]`: before the fix `clear` leaves the text and
  Up sends nothing.

- Whole boots with four CPUs under QEMU: x86-64 230.4 s, ARM64 302.5 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-display`; `tools/console-keys-probe.py`, fixed and `--old`; and `make host-test`, with every fuzz target for 1,000 runs.
- The analyser has nothing new to say on either architecture.

## Gaps

- The US layout only, and the lock keys' lights stay off.
- A letter outside ASCII is one box: the font has none.
- A program that asks the terminal where its cursor is (`ESC [ 6 n`) hears nothing.
- One screen: no virtual consoles, no scrolling back.
- The serial line is the terminal at its other end, which `TERM=linux` may not describe.
