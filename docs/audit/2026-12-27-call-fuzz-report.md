# What random calls found

2026-12-27, branch `call-fuzz`, on `timer-overrun`. Backlog SEC-27, VFS-23, part of TEST-9.

## Before and after

Before: any program could stop CosmoOS with one `recvmsg`, or keep a processor for a minute with one
`fsync`. After: both answer as Linux does, and a program that makes random calls is there to find
the next one.

## The program

`tests/linux/lxfuzz.c` starts a child for each seed. The child opens descriptors of every kind, fills
256 KiB with numbers, addresses, names of files and odd values, becomes the user it's told to be,
and makes some thousand calls with arguments of the same sort. It is killed when a call keeps it
for half a second. Up to eight threads of a child can do so at once, on the same memory and descriptors. The same seed makes the same calls, so a crash can be repeated. The calls that end the
child or its parent, or make children of their own, are left out.

`tools/call-fuzz-probe.py` runs it in a virtual machine on a release image. It asks for one thing: that the
kernel lives.

## The two faults

- **`recvmsg` and room for descriptors.** The number of handles in `struct unix_handles` is the
  room on the way in and the count on the way out. The two receive functions turned one into the
  other. `unix_recv` refuses some receives before it calls them: with `MSG_OOB` or `MSG_ERRQUEUE`, and on a
  socket with no connection. The caller then dropped as many handles as there had been room for, and the
  first of these null pointers stopped the kernel. `unix_recv` takes the room at its start now, and the
  Linux side puts the count at zero when the receive failed, whoever refused it.
- **The write-back of a hole.** `pagecache_sync` looked at each page number below the file's length,
  with the file locked. A `memfd` of 2^40 bytes with one page has 268 million of them: 54 s here for one call, and
  whoever wanted the file waited too. It still goes page by page, which is quickest for a file that is
  there. After as many pages without a dirty one as the cache's table is wide, it asks the table for the next 32.

The panic of [`timer_getoverrun`](2026-12-27-timer-overrun-report.md) had been found by a test's odd number. That's
what made random numbers look worthwhile.

## Tests

- `lxmsg` `room`: three kinds of unix socket, connected and not, three sorts of receive. It passes on Linux.
- `sparse_sync` in `tests/host/test_pagecache.c`: a file of 2^46 bytes with a few pages in it. The old
  code runs into the test's time limit; what is written, and in which order, is the same as before in
  every other case.
- Whole boots with four CPUs under QEMU: x86-64 297.2 s, ARM64 407.9 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- In the first of the boots on x86-64 the self-test `waitqueue` failed, which gave its waiters 5 ms on a busy host. That's the test's fault, and corrected on its own (TEST-42). The boot passed when it ran alone.
- `tools/call-fuzz-probe.py` found nothing more: on x86-64 some 2000 seeds of 1500 calls, 200 of them with four threads and 100 with two on a debug kernel; on ARM64 200, half of them as root.
- `make test-busybox` on both architectures, and the installed system's network and login test on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- The calls are blind: nothing tells the program that a call got further than the one before.
- It isn't part of CI. A run finds something or it doesn't, and a check should answer the same each time.
- `clone`, `execve` and the calls that send signals to others are left out.
