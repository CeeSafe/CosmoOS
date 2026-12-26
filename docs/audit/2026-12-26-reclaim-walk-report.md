# Evicting a page costs one step

2026-12-26, branch `reclaim-walk`. Backlog MEM-16.

## Before and after

Before: the page cache may take a quarter of the machine's memory. Once it is full, each
page read or written evicts an old one, and for each the kernel walked the list of all
cached pages, under one spinlock with interrupts off. With 256 MB of memory that is 16,384
steps for a page of 4 KB, and with 8 GB half a million. Reading more files than fit in the
cache crawled, all processors waited for the same lock, and on a busy machine the wait
could last a second. Then the kernel stops: `TLB shootdown ... acknowledged by 0 of 1
CPUs`. Any user can read files.

After: an eviction takes the same time however many pages are cached.

## How it was found

BusyBox was built from source on an installed CosmoOS, on four processors with 256 MB. Four
compilers ended at the same moment again and again, after seconds in which nothing
happened, though the processors were idle most of the time. Then one such machine stopped
with the message above. The processor that did not answer was waiting for a spinlock with
interrupts off.

## The fault

`pagecache_reclaim` took the oldest entry off the list's end, gave up the list's lock, tried
the lock of the entry's cache, and could then not know whether the entry was still there: its
page may have been dirtied, dropped or used again. So it looked for the entry on the list,
from the newest end, and the oldest is at the other.

Where the cache's lock could not be had it did not look, and read the entry all the same.
The thread that held the lock could have freed it by then.

## How it is done

The cache's lock is tried while the list's lock is still held. `mutex_trylock` does not wait,
so that is allowed and cannot deadlock. An entry leaves the list before it is dirtied or
freed, and whoever does either holds its cache's lock: with both locks held the entry is
what it was when it was found. Which pages are evicted, and in what order, is unchanged:
`test_pagecache`'s digest is the same.

## Tests

- `test_pagecache`, `busy_victim`: the thread that holds the victim's lock drops the file's
  pages meanwhile. On the old code AddressSanitizer reports a read of a freed entry.
- `test_pagecache`, `evict_cost`: 16 pages evicted from 1,024 and from 16,384 take 3.6 us
  both. The old code took 53 us and 1,477 us.
- `tools/reclaim-walk-probe.py`: a file larger than the page cache, read on a running system,
  and with `--old` the same with the walk put back.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 247.0 s, ARM64 305.0 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`.
- `tools/reclaim-walk-probe.py`, 512 MiB, a file of 224 MiB. x86-64: 8.4 MiB/s while the cache has room and 12.3 when it is full; with `--old` 8.9 and 6.1. ARM64: 6.7 and 9.4; with `--old` 5.7 and 4.4.
- The analyser has nothing new to say on either architecture.
