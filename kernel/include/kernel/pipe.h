/*
 * pipe.h - The pipe's ring, and anonymous pipes over it (docs/kernel/ipc/).
 *
 * The ring (`struct pipe`) is a bounded byte stream with a count of live
 * readers and of live writers; it does not know who counts them. The
 * anonymous pipe is one client: two kobject ends, the read end's type
 * has `read`, the write end's has `write`, both have `stat`, and each
 * end is one reader or one writer for as long as it lives. A named
 * pipe (kernel/ipc/fifo.cee) is the other client: the same ring behind a
 * filesystem node, its counts the opens of each side.
 */

#ifndef KERNEL_PIPE_H
#define KERNEL_PIPE_H

#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <kernel/types.h>
#include <kernel/wait.h>

#define PIPE_SIZE 16384u   /* ring capacity */
#define PIPE_BUF  4096u    /* writes up to this size are never interleaved */

/*
 * The ring, `struct pipe`, and `struct pipe_stats` are CeeSafe's, generated
 * into pipe_types.h; kernel/ipc/pipe.cee says what a client owes the ring (its
 * counts, the wakes, and its hold). The stats count rings (anonymous and named)
 * created and alive, and bytes read.
 */
#include <kernel/pipe_types.h>

/* A ring with no readers, no writers and no hold; NULL when out of memory. */
struct pipe *pipe_ring_alloc(void);
/* A ring that nobody has a hold on. */
void pipe_ring_free(struct pipe *p);
/* A client's hold; the last pipe_ring_put frees the ring (true). */
void pipe_ring_hold(struct pipe *p);
bool pipe_ring_put(struct pipe *p);
/* The stream: `nonblock` is the caller's mode (the thread's I/O-ring
 * mode is applied inside). A read returns 0 only when the ring is empty
 * and no writer remains, -EAGAIN when non-blocking and empty with a
 * writer; a write returns -EPIPE with no reader, lands at most PIPE_BUF
 * bytes whole, and a non-blocking write that cannot fit returns what it
 * wrote or -EAGAIN. Both waits are killable (-EINTR). */
int64_t pipe_ring_read(struct pipe *p, void *buf, size_t len, bool nonblock);
int64_t pipe_ring_write(struct pipe *p, const void *buf, size_t len, bool nonblock);
/* Readiness: READABLE with bytes, READABLE|HANGUP with no writer;
 * WRITABLE with PIPE_BUF free, WRITABLE|ERROR with no reader. */
unsigned pipe_ring_ready_rd(struct pipe *p);
unsigned pipe_ring_ready_wr(struct pipe *p);

/* Create an anonymous pipe; returns the two referenced end objects (one
 * reference each, owned by the caller). -ENOMEM on failure. */
int pipe_create(struct kobject **read_end, struct kobject **write_end);

void pipe_get_stats(struct pipe_stats *out);

#endif /* KERNEL_PIPE_H */
