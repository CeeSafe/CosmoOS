# Short names that a listing lost, 2026-12-23

Found by the first whole boot of later work, whose test starts three threads and
lists them. The code is main's, and in every release that runs Linux programs.

## Finding

A Linux program that lists a directory did not see all of it when the directory has
many names of one to three letters.

`getdents64` reads the kernel's own records into one buffer and writes Linux's into
another. The two differ in what comes before the name: 12 bytes and 19. It read three
quarters of the caller's size, on the ground that the records are about as long. For a
short name they are 16 bytes and 24, half as long again. Those that did not fit the
second buffer were dropped, and the directory's position was past them already.

| Who reads | Its buffer | Read, and given |
|---|---|---|
| BusyBox and all that uses musl | 2,048 | 96, and 85 |
| glibc | 32,768 | 1,536, and 1,365 |

So `ls` and `find` missed files, `rm -r` said that a directory was not empty, `cp -r`
copied part of one, and `ps` missed processes, whose names in `/proc` are such.
Nothing on a disk was ever changed by it.

## What changed

- `file_readdir_as` (`kernel-services/vfs/vfs_file.cee`) takes the size of the record
  that the caller will make, and stops where that is full. `file_readdir` is the same
  with the kernel's own.
- `getdents64` uses it. An entry that does not fit an empty buffer is `EINVAL`, as on
  Linux, and is still there for the next call. A buffer of 24 bytes is enough for a
  short name, as on Linux; it had to be 32.

## Proof

`lxcalls` has a new part, `list`: 300 names of one to three digits, read in buffers of
32,768, 2,048, 500, 64 and 24 bytes, each told once. It passes on Linux.
`tools/short-names-probe.py` boots with the fix, and with `--old` without it, where that
part fails.

## Validation

| Check | x86-64 | AArch64 |
|---|---|---|
| Whole boot, four processors, every self-test and program | pass, 203 s | pass, 261 s |
| `short-names-probe.py --old`: names are missing | pass | pass |
| Host tests | pass | the same |

The first AArch64 boot failed in the new test, not in the fix: it opened the directory
with x86's number for `O_DIRECTORY`, which on AArch64 is `O_DIRECT`. It opens it with
no flag now.
