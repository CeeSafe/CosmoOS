/*
 * socket.h - Sockets: the kernel API shared by system calls and tests.
 *
 * struct socket is a kobject with the io type, so a connected stream socket in a handle table answers read/write/close.
 * Every ksock_* call blocks (wait queues) and runs in thread context; sock->lock serialises callers and protocol locks
 * nest inside it.
 */

#ifndef KERNEL_SOCKET_H
#define KERNEL_SOCKET_H

#include <kernel/mutex.h>
#include <kernel/net/inet.h>
#include <kernel/net/udp.h>
#include <kernel/object.h>
#include <kernel/wait.h>

struct raw_pcb;
struct tcp_pcb;
struct unix_sock;

enum socket_state {
    SS_UNCONNECTED,
    SS_BOUND,
    SS_LISTENING,
    SS_CONNECTING,
    SS_CONNECTED,
    SS_CLOSED,
};

struct socket {
    struct kobject obj;
    int family;                 /* COSMO_AF_INET / COSMO_AF_INET6 / COSMO_AF_UNIX, or Linux's AF_NETLINK */
    int type;                   /* COSMO_SOCK_STREAM / COSMO_SOCK_DGRAM / COSMO_SOCK_RAW */
    enum socket_state state;
    struct udp_pcb udp;         /* SOCK_DGRAM, inet */
    struct tcp_pcb *tcp;        /* SOCK_STREAM, inet */
    struct raw_pcb *raw;        /* SOCK_RAW: ICMP over IPv4 (net/raw.h) */
    struct unix_sock *un;       /* COSMO_AF_UNIX: the transport in kernel/ipc/unix.c; every ksock_* dispatches on the family (netlink.cee's Peer) */
    struct waitqueue wait;
    /* Pending asynchronous error, delivered once (invariant N21). Written by sock_set_error and sock_note_error from any
     * context -- including packet receive, where s->lock cannot be taken -- and read by ksock_error, which exchanges it
     * for 0. Neither holds s->lock: three of the five readers hold that mutex and two do not, so it cannot serve as this
     * field's rule. Atomic accessors only, and never by hand: the low 32 bits are the errno and the high 32 a generation
     * bumped by every write, so a delivery can tell the verdict it carried from an identical errno that arrived while it
     * was being copied out. */
    uint64_t error;
    unsigned shut;              /* 1 = RD, 2 = WR */
    uint64_t rcvtimeo, sndtimeo;   /* SO_RCVTIMEO and SO_SNDTIMEO in ns, 0 for none: atomic accessors only */
    uint32_t linger, broadcast, sndbuf;   /* SO_LINGER's seconds (0: none), SO_BROADCAST, SO_SNDBUF: atomic accessors only */
    uint32_t nonblock, wakers;  /* a property of the object, shared by every handle (a bool); sock_wake_ref's: both atomic */
    struct mutex lock;
    struct netaddr dialled;     /* the forwarded port a connect named, whose guest it is connected to; family 0: none */
    uint32_t uid;               /* creator's effective uid, informational (reserved ports are judged on the
                                   caller's credentials at bind time) */
    uint32_t netns;             /* the network it is of (netns.cee), held: its maker's, an accepted one's its listener's */
};

#define SOCK_IO_CHUNK 4096u

void socket_init(void);
int ksock_create(int family, int type, uint32_t uid, struct socket **out);
/* A raw socket (COSMO_SOCK_RAW): IPPROTO_ICMP of COSMO_AF_INET or IPPROTO_ICMPV6 of COSMO_AF_INET6 only
 * (-EPROTONOSUPPORT otherwise), and only for a caller holding PRIV_NET (-EPERM), judged on the current credentials
 * (design.md, "Raw ICMP sockets"); and the types it is not to be given (ICMP_FILTER, ICMP6_FILTER), a bit each. */
int ksock_create_raw(int family, int proto, uint32_t uid, struct socket **out); int ksock_create_ping(int family, int proto, uint32_t uid, struct socket **out); int ksock_raw_filter(struct socket *s, bool set, uint32_t words[8]);
/* The inet entry points below refuse a unix socket with -EAFNOSUPPORT (an
 * inet address cannot name it); the doors call the unix_* entry points
 * of kernel/unix.h for a unix address. The address-free ones -- listen,
 * accept, a connected send or receive, shutdown, ready -- dispatch. */
int ksock_bind(struct socket *s, const struct netaddr *addr);
int ksock_listen(struct socket *s, int backlog);
int ksock_accept(struct socket *s, struct socket **out, struct netaddr *peer);   /* blocks */
int ksock_connect(struct socket *s, const struct netaddr *addr);               /* blocks */
int64_t ksock_sendto(struct socket *s, const void *buf, size_t len, const struct netaddr *to);
int64_t ksock_recvfrom(struct socket *s, void *buf, size_t len, struct netaddr *from);   /* blocks */
/* The same with a call's own flags, by Linux's numbers: PEEK leaves what it reads, DONTWAIT does not block, TRUNC
 * makes a datagram's whole length the result. `flags` (NULL or out) gets COSMO_MSG_TRUNC for one cut short. */
#define KSOCK_PEEK     0x02u
#define KSOCK_TRUNC    0x20u
#define KSOCK_DONTWAIT 0x40u
int64_t ksock_send(struct socket *s, const void *buf, size_t len, const struct netaddr *to, unsigned how);
int64_t ksock_recv(struct socket *s, void *buf, size_t len, struct netaddr *from, unsigned how, unsigned *flags);
/* When a call that starts to wait now gives up (SO_RCVTIMEO, SO_SNDTIMEO): a clock_now_ns, ~0 for never; and what is
 * left of that, at least 1. */
uint64_t sock_deadline(struct socket *s, bool send);
uint64_t sock_left(uint64_t deadline);
/* The last handle to it anywhere is being closed: a close that lingers waits here (SO_LINGER). */
void sock_last_closed(struct socket *s);
int ksock_shutdown(struct socket *s, int how);
int ksock_setopt(struct socket *s, int level, int opt, int64_t value);   /* COSMO_SO_*; SO_LINGER: -1 off, else seconds */
int ksock_getopt(struct socket *s, int level, int opt, int64_t *value);  /* the same encoding */
int ksock_getsockname(struct socket *s, struct netaddr *out);
int ksock_getpeername(struct socket *s, struct netaddr *out);
/* Non-blocking mode: accept -EAGAIN, connect -EINPROGRESS, recv -EAGAIN,
 * send what fits or -EAGAIN. */
void ksock_set_nonblock(struct socket *s, bool on);
/* COSMO_IO_* bits that would not block now. */
unsigned ksock_ready(struct socket *s);
static inline void ksock_get(struct socket *s) { kobject_get(&s->obj); }
static inline void ksock_put(struct socket *s) { kobject_put(&s->obj); }
struct socket *socket_from_kobject(struct kobject *obj);

/* Protocol side: wake every waiter on the socket (any context). */
void sock_wake(struct socket *s);
/* Protocol side, under the lock of the pcb that names it: the socket's memory held across a wake made after the lock is
 * dropped. Not a reference to the object, whose last put is the close that frees the port (a raw or netlink socket's
 * is one, a tryget: its deliveries use the pcb). NULL for a NULL or dying one of these. Counted while held, so the
 * self-test census can tell a socket a test left behind from one a worker is still waking (socket_wake_refs). */
struct socket *sock_wake_ref(struct socket *s);
void sock_wake_unref(struct socket *s);
void sock_set_error(struct socket *s, int err);   /* and wake */
void sock_note_error(struct socket *s, int err);  /* and wake nobody: for under a protocol's lock */
/* The pending asynchronous error, read once: returns it and clears it, as
 * SO_ERROR does, so two readers cannot both be told the same verdict. A
 * stream socket's own pcb error is reported *without* clearing, because a
 * dead connection must keep failing. 0 when there is none. Takes no lock
 * (invariant N21): safe with or without s->lock held, and against a
 * writer in packet context. */
int ksock_error(struct socket *s);
/* For a caller whose delivery can fail -- a syscall copying the verdict to
 * user memory, where a range check is not a promise the copy succeeds.
 * `peek` reports without clearing and hands back an opaque `token`;
 * `delivered` commits the clear only once the value has reached the
 * caller, and only if the token still names what is there. Taking first
 * and putting it back on failure would leave a window in which a
 * concurrent asker sees 0 while a verdict is pending and undelivered,
 * which is a worse answer than the one this pair can give: if two askers
 * race, both are told the truth and one of them clears it. The token
 * carries a generation rather than only the errno, because two ICMP
 * messages for one flow can carry the same one. */
int ksock_error_peek(struct socket *s, uint64_t *token);
void ksock_error_delivered(struct socket *s, uint64_t token);

unsigned socket_count(void);
/* Wake references held right now (sock_wake_ref). Read with acquire: at a
 * zero, every socket a wake reference was the last holder of has been
 * released and uncounted. Counted only when CONFIG_SELFTEST (the census is
 * its one reader); always 0 otherwise. */
unsigned socket_wake_refs(void);

/*
 * The held-wake seam (`net-census-wake-ref`). CONFIG_DEBUG only; every
 * entry point is a no-op, and _wait false, otherwise.
 *
 * Armed for a socket, the next sock_wake_unref of it -- on whichever
 * thread made the wake -- stops after the wake and before its put, holding
 * the reference, until _release. The hold is bounded (10 s) and a timeout
 * is recorded, never hidden: _release returns false if the held side gave
 * up waiting. _wait blocks until a wake is held, to `ns`.
 */
void sock_test_wake_hold_arm(struct socket *s);
bool sock_test_wake_hold_wait(uint64_t ns);
bool sock_test_wake_hold_release(void);   /* and disarm; waits for the held side to resume */

#endif /* KERNEL_SOCKET_H */
