# Files and Settings

2026-12-28, branch `desktop-apps`. The third part of backlog DRV-16, after the desktop with its
Terminal ([report](2026-12-28-desktop-report.md)).

## Before and after

Before, the desktop had one program, the Terminal. What it looks like was a file to be edited.

After, the same package has two more:

- **Files** (`cosmo-files`): folders as pictures or as a list; names, copies, moves, new folders; a trash that gives
  back; a search; files opened by the program that says it opens their kind.
- **Settings** (`cosmo-settings`): light or dark, a colour, the dock's size; the keyboard's layout and how a held key
  repeats; the pointer's speed and the wheel's way; the network's addresses, the disk's room, and what the machine is.

And two things of the desktop and its Terminal, found with programs from a Linux distribution: a program that no
`.desktop` file speaks of has its place in the dock while it has a window (`check_stray`), and text in the Terminal is
chosen by the nearest edge between two letters, so that a line's last place can be too (`check_copy`).

## How it is done

[Design](../desktop/design.md), "The programs" and "What was chosen". Both are windows of `desktop/window`. What Files
does to folders is apart from what it draws, and tested alone. Settings tells the desktop nothing: it writes the file that
the desktop looks at.

## What the review found

The pull request's review found eight faults, each fixed with a check that fails on the version before: a copy that failed
because another program had taken the name removed that program's file; a link in the trash led to files outside it, which
could be deleted for good; what lies in a folder of the trash was put back by its own name alone; the trash was not emptied
of hidden files; Files started on a folder named from where it was could not put back what it threw away; keys went on
to the files while the question of deletion waited; a pointer's speed below its line's end ended Settings; and text copied
in a field reached no other program.

## Validation

- `make test-desktop` on x86-64 and AArch64, with two more steps (Settings by its name, a choice that is kept and seen;
  Files from the dock): pass.
- `make test-desktop-host`: 11 checks of Files and 10 of its folders alone, 5 of Settings: pass.
- Resident memory in that test: Files 20 MiB, Settings 10.

## Limits

- Files copies within itself only: what it copies is not offered to other programs, nor dragged to them.
- Settings reads the network and changes nothing of it.
- `docs/desktop/invariants.md`, D9: what is not guarded against.
