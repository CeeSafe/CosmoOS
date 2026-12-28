# A mapping that moves to grow

2026-12-28, branch `mremap-move`. Backlog LX-9.

## Before and after

Before, `mremap` made a mapping larger only where the addresses after it were free, whatever
`MREMAP_MAYMOVE` said, and failed with `ENOMEM` else. A `realloc` then copies by itself. Ubuntu's
`apt` does not: with the lists of `main` and `universe` it ended with "Dynamic MMap ran out of
room", and no package could be installed without a line in its configuration.

After, with `MREMAP_MAYMOVE` the mapping goes where there is room.

## How it is done

`relocate` in `lxmem.cee`, when growing in place has failed: a new anonymous mapping of the new
size, what the old one holds copied into it, the old one's protection, and then the old one
goes. What was never touched is in no page table; it is stepped over and stays untouched, unless
something of the program is swapped out, when a page that is in no table may be on the disk.

A mapping can also have become one region with a neighbour like it, which the kernel makes of two.
`vm_user_remap` wants a whole region and refused it. `resizePart` resizes it by the calls that a program
has for it: its end is unmapped, or a mapping made behind it, else it moves.

Three cases came from the review of the pull request. A region that is written and run by turns
(M53) keeps `WRITE` and `EXEC` and not the door's word that means by turns, so it could neither move
nor grow by parts: `asked` puts the word back. A mapping that ends where the program's addresses do
has no room behind it but may have some below: that was `EINVAL`, and it moves now. Taking the old place away can be
refused for want of a record, when it is a part of a region; the new place then goes instead, and
the answer is `ENOMEM`.

Linux moves the pages and copies nothing. Here a move costs the copy, and for its time the memory
of both. Moving them is not done: it would take a table for the new place under the space's lock,
and what is swapped out goes by its address. A failure leaves the old mapping as it was.

## Tests

- `lxtest`: a page with another mapping behind it is refused without the flag and moves with it,
  with what it held, zeros after it, and nothing at the old place; 512 MiB of which four pages were
  touched, that may only be read, become 600 with those pages and that protection; two pages out of six
  that were mapped together move, grow and shrink, and the others stay; code in a page that is
  written and run by turns grows in place, moves, runs there and may still be written; the last page of
  the program's addresses moves down.
- `tools/mremap-move-probe.py`: the boot test with the fix, and with `--old`.

## Validation

- `make test`, debug, four CPUs: PASS on x86-64 and AArch64.
- `tools/mremap-move-probe.py`: PASS on both, with and without `--old`.
- `apt-get update` and `apt-get install` of Ubuntu 24.04 in a folder on x86-64, with its usual
  configuration.

## Limits

`MREMAP_FIXED`, `MREMAP_DONTUNMAP`, a file's mapping and a range over several mappings that differ are
refused, as before. No test makes the kernel run out of memory between the copy and the end of the old place.
