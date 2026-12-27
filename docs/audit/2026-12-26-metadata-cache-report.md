# A mount remembers its directories

2026-12-26, branch `metadata-cache`. Backlog CFS-45, roadmap 1.2 A2.

## Before and after

Before: a CosmoFS mount kept 64 blocks of metadata in memory (256 KB) on every machine, in a
list that was searched from its start, and none of the blocks that hold a directory's names
or a link's target. Opening a file read its directories, and mostly the inodes on the way,
from the disk again. BusyBox, built from source by the system's own compiler, was not done
after 16 minutes on x86-64 and 20 on ARM64 under QEMU, with the processors idle most of the time.

After: a mount keeps up to a 32nd of the machine's memory, names and links included, found
by a hash. The same build, with BusyBox's own 303 tests run twice, takes 10 minutes on x86-64
and 18 on ARM64 (579 to 652 s, and 1,084 s with the x86-64 build beside it).

## How it is done

[The design](../kernel-services/filesystem/cosmofs/design.md), "What a mount remembers".
Nothing is written in place on CosmoFS, so a kept block stays true until its address is
given out again, and the one function that gives out addresses drops what is kept of them.
A check of a mounted filesystem drops every clean block first, or it would check the memory.

## What the build found besides

- Main's page cache walked its whole list for every page it took back (MEM-16, its own
  unit). With this cache the build reached that, and stopped.
- The kernel cleared and copied memory a byte at a time (MEM-17, its own unit).

## Tests

- `test_cfsbuf`: its random rounds twice, with the list alone and with a hash of eight
  buckets, with the same answers, reads and evictions; the bound for machines of every
  size and without memory for the hash; what goes and what stays when the cache is full; a
  directory's block beside a metadata block of the same address; the trim before a check.
- `test_cfsalloc`: each address given out, and no other, was dropped from the cache.
- `make test-selfhost`, stage `busybox`: BusyBox built on the installed system. Its own tests
  say the same of it as of the system's, and it passes `test-busybox`'s script.
- Whole boots with four CPUs under QEMU: x86-64 245.6 s, ARM64 307.4 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-busybox` and `make test-selfhost` on both architectures.
- The analyser has nothing new to say on either architecture.

## Gaps

- The memory is not given back when programs need it, other than for this cache's own
  growth: the bound is what keeps it small.
- The names in a directory are still compared one by one.
