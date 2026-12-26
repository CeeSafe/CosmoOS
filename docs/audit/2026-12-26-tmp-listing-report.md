# A listing misses nothing when files go

2026-12-26, branch `tmp-listing`.

## What was wrong

- **VFS-20.** `ramfs` kept a listing's position as an index. A program that removes
  what it was told moves the rest down, and the next call starts too far on: `rm -r`
  got a buffer of names, removed them, missed as many, and ended with "Directory not
  empty". `/tmp` is a `ramfs`, and so is the whole live system. The test of the make
  package found it when it removed zlib's sources, on both architectures.
- **CFS-46.** Found while the other filesystems were read for the same fault: CosmoFS
  told every entry that is not a directory as a file, symbolic links too. The other
  filesystems keep positions that do not move: a slot on the disk, or a process's number.

## The fix

Each entry of a `ramfs` directory gets a number when it is added, the next of that
directory, and a position is that number. A rename in one directory keeps the entry's
number and place. At the end of the list, as it was, a reader that renames each file it
is told would be told the new name, and so on without end.

## Validation

- `test_ramfs`: a directory removed as it is listed, with room for 1 to 42 names a call;
  entries removed by others before and behind the position; a position used twice; each
  file renamed as it is told. Against the old code the three fail.
- Both digests changed and are explained: with the old positions, order and two sizes
  put back `test_ramfs`'s is the C's, and with a link told as a file `test_cfsdir`'s is.
- `lxcalls`, part `list`: 300 names renamed and then removed as they are listed, 500
  bytes at a time.
- `tools/tmp-listing-probe.py`, on x86-64 and ARM64: passes, and with `--old` that part
  fails and no other.
- Whole boots with four CPUs under QEMU: x86-64 274.1 s, ARM64 338.7 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`.
- `tools/tmp-listing-probe.py` passes on x86-64 and ARM64, and with `--old` that part of `lxcalls` fails on both and no other.
- The analyser has nothing new to say on either architecture.

## Gaps

- A program that makes a new file for each one it is told is told those too, without
  end, as on many filesystems of Linux.
