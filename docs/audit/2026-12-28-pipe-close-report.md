# A pipe closed at both ends at once

2026-12-28, branch `pipe-close`. Backlog TEST-45.

## What was seen

Once in CI, on 2026-12-27, an AArch64 machine stopped 7.4 seconds into the first start of a freshly
installed disk (run 52102287557, PR #748 at `8ce3d07c`). The job kept the machine's log:

```text
KERNEL PANIC: page fault: kernel execute at 0xffffffff00000000 (not present)
CPU: 0  context: interrupt
```

The kernel of that commit, built again, is the same to the byte, so the addresses can be read. The
disk's interrupt completes a request (`bioComplete`), and the call is the one of the request's
`done`. The pointer's upper half was right and its lower half was zero: somebody had written 32 bits of
zero at offset 0x38 of a live request.

## The cause

A partition's request is 136 bytes and comes from `kmalloc-192`. Of the kernel's structures of that size
class, `struct pipe` has a spinlock's word at 0x38, that of the readers' queue; unlocking writes a
zero there.

`endRelease` took the end's count off under the ring's lock, gave the lock up, and then woke the
other side's queue. The release that saw both counts at zero freed the ring. With the writer's end
released on one CPU and the reader's on another:

```text
CPU 1, the writer's end              CPU 0, the reader's end
writers = 0; unlock the ring
lock the readers' queue
                                     readers = 0: the last; free the ring
                                     a disk request gets the memory
unlock the queue: 0 at offset 0x38
                                     the disk's interrupt calls the request's done
```

The allocator hands a freed place out again at once, which makes the disk request likely, since the
programs of a start read their files from it. Both architectures run this code.

It was made to happen: with 2 ms spent while the queue's lock is held and the other end still open, about ten rings
in each start were freed under a release, and the third of four first starts of an installed disk
stopped with the same address, the same call, and the ring's own address as the request's.

## The fix

The counts say who reads and writes, not who touches the ring. Each end now has a hold on it
(`holds`, in what was padding), given up after its wake; the last to give one up frees the ring and the pair.

A FIFO had the same mistake, with an open in the place of an end, and has the same fix: the ring leaves the fifo
with the last count, so that the next open makes another, and is freed with the last hold.

## Where else

Every other call of `waitqueue_wake_*` was read for the same order: a count or a flag that lets
somebody free the queue, and the wake after it.

- A completion, a unix socket's connection, an interrupt poller and an I/O ring wake with their lock held, or make
  the one who frees take the lock once more.
- A terminal's pair, a timer's object, a mount, a process, a socket and a loop device are woken by
  somebody who has a reference, or are freed after their thread was joined.
- `mutex_unlock` and `semaphore_up` wake after they have let go. No object is freed on the strength of
  having had its own mutex; semaphores have no user outside their test.
- `usb_hub.c`: `hub_remove` says that the hub's worker may free the hub, and then wakes the worker by a
  queue in it. A worker that was awake can be faster. That has a unit of its own (branch
  `usb-hub-free`, backlog DRV-47).

## Tests

- `ipc-pipe`: a thread puts one end and stops between its count and its wake; the other end is put
  meanwhile, and the ring is counted until the thread has gone on. For each end.
  And for a FIFO's writer, with a new open while the thread is stopped.
- The stop is in debug builds only (`pipe_test_hold_arm`).
- `tools/pipe-close-probe.py`: the boot test with the fix, and with `--old`.

## Validation

- `make test`, debug, four CPUs: PASS on x86-64 and AArch64.
- `tools/pipe-close-probe.py`: PASS on both, with and without `--old`.

## Limits

An end seen the same way on x86-64 on 2026-12-25 (status 35 while a machine turned itself off, PR #680) left
no words, so whether it was this cannot be said.
