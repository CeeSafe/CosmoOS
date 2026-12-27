/*
 * test_socket.c - The socket layer (kernel-services/network/socket.c) on the
 * host: roadmap 2.0 SA6. A digest over seeded histories, recorded from the C,
 * of up to eight sockets of every family and type:
 *
 *   - sockets created (families and types refused, allocations failing, raw
 *     sockets with and without PRIV_NET), bound (reserved ports, the wrong
 *     family), listened on, accepted from, connected (blocking and not, in
 *     progress, refused, already connected), sent on and received from
 *     (blocking, non-blocking and through an I/O ring, short sends, end of
 *     stream, errors), shut down, named, polled and closed, also through
 *     their kobject's I/O operations;
 *   - asynchronous errors set, read once, peeked and delivered with fresh
 *     and stale tokens; wake references and the debug build's held wake.
 *
 * mbuf.c is real. The transports (TCP, UDP, raw and unix), the credentials,
 * the mutexes, kobjects and the waits are the test's: a blocking wait asks
 * its condition, and between asks the seeded world moves -- a connection
 * completes or is refused, data or a datagram arrives, room opens, an error
 * or a shutdown lands, or the waiter is killed. Every socket, pcb and mbuf is
 * freed and no mutex held at the end.
 */

#include "audit_stub.h"
#include "harness.h"

#include <kernel/net/netinfo.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/net/raw.h>
#include <kernel/net/tcp.h>
#include <kernel/net/udp.h>
#include <kernel/object.h>
#include <kernel/percpu.h>
#include <kernel/socket.h>
#include <kernel/thread.h>
#include <kernel/unix.h>
#include <kernel/wait.h>

#include <uapi/cosmo/syscall.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The digest of the C (socket.c, 2026-11-03), which the CeeSafe port gave
 * (0xc27cb34a9bd69c1d), until 46890969 (2026-12-15): shutdown and
 * getpeername settle a finished non-blocking connect first, so a shutdown
 * after one sends the FIN. Recorded again with TEST-35 (2026-12-19), and with
 * lx-msg-flags (2026-12-23): a receive of no bytes from a stream returns at
 * once (0x76a3fcfb0029219b with that line out); and with dual-stack
 * (2026-12-23): an IPv6 socket names an IPv4 sender ::ffff:a.b.c.d
 * (0x9154285662f54964 without); and with raw-sockets (2026-12-24): a raw
 * socket can be bound and connected (0xb37101e56d2d2afe with both refused). */
#define SOCKET_DIGEST 0x1d931e851cecb997ull
#define ROUNDS 20000u
#define SEED 0xC05F5FA2026B001Bull
#define NSOCK 8u

static uint64_t g_rng, g_digest;
static bool g_no_way;   /* udp_connect finds no way to the peer */

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static void mix(const void *bytes, size_t n)
{
    const uint8_t *b = bytes;
    for (size_t i = 0; i < n; i++) {
        g_digest ^= b[i];
        g_digest *= 0x100000001b3ull;
    }
}

static void mix32(uint32_t v) { mix(&v, sizeof(v)); }
static void mix64(uint64_t v) { mix(&v, sizeof(v)); }

static void note(uint32_t which, uint64_t value)
{
    mix32(0x6000u + which);
    mix64(value);
}

/* ---- memory: mbuf.c's caches and kzalloc over malloc, an allocation failing when g_fail_in counts down to it ---- */

static int g_fail_in = -1;
static long g_live;

static bool fail_now(void) { return g_fail_in >= 0 && g_fail_in-- == 0; }

struct kmem_cache *kmem_cache_create(const char *name, size_t size, size_t align)
{
    (void)align;
    struct kmem_cache *c = calloc(1, sizeof(*c));
    c->name = name;
    c->object_size = size;
    return c;
}

void *kmem_cache_alloc(struct kmem_cache *c, unsigned flags)
{
    (void)flags;
    g_live++;
    return malloc(c->object_size);
}

void kmem_cache_free(struct kmem_cache *c, void *p)
{
    (void)c;
    if (p != NULL)
        g_live--;
    free(p);
}

void *kzalloc(size_t size)
{
    if (fail_now())
        return NULL;
    g_live++;
    return calloc(1, size);
}

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- the thread, its credentials ---- */

static struct thread g_thread;
static struct percpu g_percpu = { .current = &g_thread };

struct percpu *arch_percpu_get(void) { return &g_percpu; }

static struct credentials g_cred;

const struct credentials *cred_current(void) { return &g_cred; }

/* ---- kobjects, mutexes, wait queues ---- */

void kobject_init(struct kobject *obj, const struct kobject_type *type)
{
    obj->type = type;
    obj->refcount = 1;
}

void kobject_get(struct kobject *obj) { obj->refcount++; }

bool kobject_tryget(struct kobject *obj)
{
    if (obj->refcount == 0)
        return false;
    obj->refcount++;
    return true;
}

void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    if (--obj->refcount == 0)
        obj->type->release(obj);
}

static const struct mutex *g_held[4];
static unsigned g_nheld;

void mutex_init(struct mutex *m, const char *name)
{
    (void)m;
    (void)name;
}

void mutex_lock(struct mutex *m)
{
    for (unsigned i = 0; i < g_nheld; i++)
        EXPECT(g_held[i] != m);   /* one thread: a second lock would deadlock */
    EXPECT(g_nheld < 4);
    g_held[g_nheld++] = m;
}

void mutex_unlock(struct mutex *m)
{
    for (unsigned i = 0; i < g_nheld; i++)
        if (g_held[i] == m) {
            g_held[i] = g_held[--g_nheld];
            return;
        }
    EXPECT(!"unlocking a mutex not held");
}

void waitqueue_init(struct waitqueue *wq, const char *name)
{
    (void)wq;
    (void)name;
}

unsigned waitqueue_wake_all(struct waitqueue *wq)
{
    (void)wq;
    note(1, 0);
    return 0;
}

/* ---- the transports ---- */

/* Netlink's (test_netlink.c): no family drawn here is its. */
#define NOT_HERE(name) void name(void); void name(void) { abort(); }
NOT_HERE(netlink_attach)
NOT_HERE(netlink_release)
NOT_HERE(netlink_bind)
NOT_HERE(netlink_connect)
NOT_HERE(netlink_send)
NOT_HERE(netlink_setopt)
NOT_HERE(netlink_getopt)

#define A(a, b, c, d) IPV4_ADDR(a, b, c, d)

static uint64_t g_policy;   /* bits drawn per operation: what the transports answer */

static bool refuses(unsigned bit) { return (g_policy >> bit) & 1; }

/* A TCP pcb and what the test's TCP holds for it. */
struct tstub {
    struct tcp_pcb pcb;
    uint32_t send_space, recv_avail, backlog;
    uint32_t sent;
    uint32_t unacked;
};

static struct tstub *tstub(struct tcp_pcb *pcb) { return container_of(pcb, struct tstub, pcb); }

static uint32_t g_pattern;

static struct tcp_pcb *new_pcb(uint16_t family)
{
    struct tstub *t = calloc(1, sizeof(*t));
    g_live++;
    t->pcb.state = TCP_CLOSED;
    t->pcb.local.family = family;
    t->pcb.remote.family = family;
    t->send_space = (uint32_t)(next() % 3000);
    return &t->pcb;
}

struct tcp_pcb *tcp_pcb_new(uint16_t family)
{
    if (fail_now())
        return NULL;
    return new_pcb(family);
}

void tcp_close(struct tcp_pcb *pcb)
{
    note(10, pcb->state);
    g_live--;
    free(tstub(pcb));
}

int tcp_bind(struct tcp_pcb *pcb, const struct netaddr *local)
{
    if (refuses(1))
        return -EADDRINUSE;
    pcb->local = *local;
    if (pcb->local.port == 0)
        pcb->local.port = 40000;
    return 0;
}

int tcp_listen(struct tcp_pcb *pcb, unsigned backlog)
{
    note(11, backlog);
    if (refuses(2))
        return -ENOMEM;
    pcb->state = TCP_LISTEN;
    return 0;
}

bool tcp_accept_ready(struct tcp_pcb *pcb) { return tstub(pcb)->backlog > 0; }

struct tcp_pcb *tcp_accept(struct tcp_pcb *pcb, struct socket *owner)
{
    struct tstub *t = tstub(pcb);
    if (t->backlog == 0)
        return NULL;
    t->backlog--;
    struct tcp_pcb *c = new_pcb(pcb->local.family);
    c->sock = owner;
    c->state = TCP_ESTABLISHED;
    c->local = pcb->local;
    c->remote.port = (uint16_t)(1000 + next() % 50);
    c->remote.v4 = A(10, 0, 2, (uint8_t)(2 + next() % 5));
    tstub(c)->recv_avail = (uint32_t)(next() % 200);
    return c;
}

int tcp_connect(struct tcp_pcb *pcb, const struct netaddr *remote)
{
    if (pcb->error)
        return pcb->error;   /* a dead connection stays dead: its error is sticky (tcp.h) */
    pcb->remote = *remote;
    switch (next() % 6) {
    case 0: return -ENETUNREACH;
    case 1: pcb->state = TCP_ESTABLISHED; return 0;
    case 2:
        pcb->state = TCP_CLOSED;
        if (next() % 2)
            __atomic_store_n(&pcb->error, -ECONNREFUSED, __ATOMIC_RELEASE);   /* else closed with no word why */
        return 0;
    default: pcb->state = TCP_SYN_SENT; return 0;
    }
}

int64_t tcp_send(struct tcp_pcb *pcb, const void *data, size_t len)
{
    struct tstub *t = tstub(pcb);
    if (pcb->error)
        return pcb->error;
    if (refuses(3))
        return -EPIPE;
    uint32_t n = len < t->send_space ? (uint32_t)len : t->send_space;
    if (n == 0)
        return refuses(4) ? -EAGAIN : 0;
    mix(data, n < 32 ? n : 32);
    t->send_space -= n;
    t->sent += n;
    note(12, n);
    return n;
}

uint32_t tcp_send_space(struct tcp_pcb *pcb) { return tstub(pcb)->send_space; }

int64_t tcp_recv(struct tcp_pcb *pcb, void *data, size_t len, bool *peer_closed)
{
    struct tstub *t = tstub(pcb);
    if (t->recv_avail == 0) {
        if (pcb->error && refuses(5))
            return pcb->error;
        if (pcb->fin_rcvd)
            *peer_closed = true;
        return 0;
    }
    uint32_t n = len < t->recv_avail ? (uint32_t)len : t->recv_avail;
    uint8_t *b = data;
    for (uint32_t i = 0; i < n; i++)
        b[i] = (uint8_t)(g_pattern++ * 31u);
    t->recv_avail -= n;
    return n;
}

/* The bytes tcp_recv would return, which stay. */
int64_t tcp_peek(struct tcp_pcb *pcb, void *data, size_t len, bool *peer_closed)
{
    uint32_t pattern = g_pattern, avail = tstub(pcb)->recv_avail;
    int64_t n = tcp_recv(pcb, data, len, peer_closed);
    g_pattern = pattern;
    tstub(pcb)->recv_avail = avail;
    return n;
}

bool tcp_all_acked(struct tcp_pcb *pcb) { return tstub(pcb)->unacked == 0 || pcb->state == TCP_CLOSED; }

uint32_t tcp_recv_avail(struct tcp_pcb *pcb) { return tstub(pcb)->recv_avail; }

enum tcp_state tcp_state_of(struct tcp_pcb *pcb) { return pcb->state; }

int tcp_shutdown_write(struct tcp_pcb *pcb)
{
    note(13, pcb->state);
    return refuses(6) ? -ENOTCONN : 0;
}

unsigned tcp_ready(struct tcp_pcb *pcb)
{
    struct tstub *t = tstub(pcb);
    unsigned r = 0;
    if (t->recv_avail > 0 || pcb->fin_rcvd || t->backlog > 0)
        r |= COSMO_IO_READABLE;
    if (pcb->state == TCP_ESTABLISHED && t->send_space > 0)
        r |= COSMO_IO_WRITABLE;
    if (pcb->error)
        r |= COSMO_IO_ERROR;
    return r;
}

/* ksock_setopt's and ksock_getopt's TCP half (since sockopts): no history
 * here sets an option, so the stub models SO_LINGER's off (-1) and abort (0),
 * which a test does set, and refuses every other. */
static int64_t g_abort = -1;

int tcp_setopt(struct tcp_pcb *pcb, int level, int opt, int64_t value)
{
    (void)pcb;
    if (level != COSMO_SOL_SOCKET || opt != COSMO_SO_LINGER)
        return -ENOPROTOOPT;
    g_abort = value;
    return 0;
}

int64_t tcp_getopt(struct tcp_pcb *pcb, int level, int opt)
{
    (void)pcb;
    if (level == COSMO_SOL_SOCKET && opt == COSMO_SO_LINGER)
        return g_abort;
    return -ENOPROTOOPT;
}

int udp_pcb_init(struct udp_pcb *pcb, uint16_t family)
{
    memset(pcb, 0, sizeof(*pcb));
    pcb->local.family = family;
    pcb->remote.family = family;
    mbufq_init(&pcb->rxq, 8, "udp-rxq");
    mbufq_init(&pcb->errq, 8, "udp-errq");
    return 0;
}

void udp_unbind(struct udp_pcb *pcb)
{
    note(20, pcb->local.port);
    pcb->local.port = 0;
    mbufq_drain(&pcb->rxq);
}

int udp_bind(struct udp_pcb *pcb, const struct netaddr *local)
{
    if (refuses(1))
        return -EADDRINUSE;
    pcb->local = *local;
    if (pcb->local.port == 0)
        pcb->local.port = 50000;
    return 0;
}

/* The same to a guest by a published port: nobody else's connect may come this way, nor this one by that. */
static unsigned g_led;
int tcp_connect_guest(struct tcp_pcb *pcb, const struct netaddr *remote);
int tcp_connect_guest(struct tcp_pcb *pcb, const struct netaddr *remote)
{
    EXPECT(remote->v4 == A(10, 88, 0, 2));
    g_led++;
    return tcp_connect(pcb, remote);
}
int udp_connect(struct udp_pcb *pcb, const struct netaddr *remote);
int udp_connect_guest(struct udp_pcb *pcb, const struct netaddr *remote);
int udp_connect_guest(struct udp_pcb *pcb, const struct netaddr *remote)
{
    EXPECT(remote->v4 == A(10, 88, 0, 2));
    g_led++;
    return udp_connect(pcb, remote);
}

/* udp.cee's, to socket.cee alone. */
int udp_connect(struct udp_pcb *pcb, const struct netaddr *remote);
int udp_connect(struct udp_pcb *pcb, const struct netaddr *remote)
{
    if (g_no_way)
        return -ENETUNREACH;
    pcb->remote = *remote;
    return 0;
}

void udp_local(const struct udp_pcb *pcb, struct netaddr *out);
void udp_local(const struct udp_pcb *pcb, struct netaddr *out) { *out = pcb->local; }

/* What the last datagram was sent with. */
static struct net_via g_via;

int udp_sendto_via(struct udp_pcb *pcb, const void *data, size_t len, const struct netaddr *to, const struct net_via *via);
int udp_sendto_via(struct udp_pcb *pcb, const void *data, size_t len, const struct netaddr *to, const struct net_via *via)
{
    g_via = via != NULL ? *via : (struct net_via){ 0 };
    mix(to, sizeof(*to));
    mix(data, len < 32 ? len : 32);
    note(21, len);
    if (refuses(3))
        return -ENETUNREACH;
    if (pcb->local.port == 0)
        pcb->local.port = 50001;
    return 0;
}

struct mbuf *udp_recv(struct udp_pcb *pcb) { return mbufq_dequeue(&pcb->rxq); }

struct mbuf *udp_recv_error(struct udp_pcb *pcb, uint64_t *token);
struct mbuf *udp_recv_error(struct udp_pcb *pcb, uint64_t *token)
{
    ksock_error_peek(container_of(pcb, struct socket, udp), token);
    struct mbuf *m = mbufq_dequeue(&pcb->errq);
    if (m == NULL || mbufq_len(&pcb->errq) > 0)
        *token = 0;
    return m;
}

/* What the two ways carry, by the interface alone and as learnt. */
uint32_t ipv4_width(uint32_t net, uint32_t dst, bool learnt);
uint32_t ipv4_width(uint32_t net, uint32_t dst, bool learnt) { EXPECT(net == 0); (void)dst; return learnt ? 1400 : 1500; }
uint32_t ipv6_width(uint32_t net, const struct in6_addr *dst, bool learnt);
uint32_t ipv6_width(uint32_t net, const struct in6_addr *dst, bool learnt) { EXPECT(net == 0); (void)dst; return learnt ? 1300 : 1500; }

struct raw_pcb *raw_pcb_new(struct socket *sock, uint8_t proto)
{
    if (fail_now())
        return NULL;
    struct raw_pcb *p = calloc(1, sizeof(*p));
    g_live++;
    p->proto = proto;
    p->local.family = p->remote.family = proto == IPPROTO_ICMPV6 ? COSMO_AF_INET6 : COSMO_AF_INET;
    p->sock = sock;
    mbufq_init(&p->rxq, 8, "raw-rxq");
    sock->raw = p;
    return p;
}

void raw_pcb_free(struct raw_pcb *pcb)
{
    if (pcb == NULL)
        return;
    mbufq_drain(&pcb->rxq);
    g_live--;
    free(pcb);
}

int raw_sendto_via(struct raw_pcb *pcb, const void *data, size_t len, const struct netaddr *to, const struct net_via *via);
int raw_sendto_via(struct raw_pcb *pcb, const void *data, size_t len, const struct netaddr *to, const struct net_via *via)
{
    (void)via;
    if (to == NULL && netaddr_is_unspecified(&pcb->remote))
        return -EDESTADDRREQ;
    mix(data, len < 32 ? len : 32);
    note(22, len);
    return refuses(3) ? -ENETUNREACH : 0;
}

struct mbuf *raw_recv(struct raw_pcb *pcb) { return mbufq_dequeue(&pcb->rxq); }

/* The names and the filter are kept, and nothing is asked of them here. */
int raw_set_name(struct raw_pcb *pcb, bool peer, const struct netaddr *a);
int raw_set_name(struct raw_pcb *pcb, bool peer, const struct netaddr *a)
{
    if (a->family != pcb->local.family)
        return -EAFNOSUPPORT;
    *(peer ? &pcb->remote : &pcb->local) = *a;
    return 0;
}

bool netif_owns_ipv4(uint32_t net, uint32_t addr);
bool netif_owns_ipv4(uint32_t net, uint32_t addr) { return net == harness_net && addr == A(10, 0, 2, 15); }
bool raw_get_name(struct raw_pcb *pcb, bool peer, struct netaddr *out);
bool raw_get_name(struct raw_pcb *pcb, bool peer, struct netaddr *out)
{
    *out = peer ? pcb->remote : pcb->local;
    return !netaddr_is_unspecified(out);
}

void raw_filter(struct raw_pcb *pcb, bool set, uint32_t *words);
void raw_filter(struct raw_pcb *pcb, bool set, uint32_t *words)
{
    if (set)
        memcpy(pcb->blocked, words, sizeof(pcb->blocked));
    else
        memcpy(words, pcb->blocked, sizeof(pcb->blocked));
}

int unix_create(struct socket *s)
{
    (void)s;
    return refuses(7) ? -ENOMEM : 0;
}

void unix_release(struct socket *s)
{
    (void)s;
    note(30, 0);
}

int unix_listen(struct socket *s, int backlog)
{
    (void)s;
    note(31, (uint32_t)backlog);
    return refuses(2) ? -EINVAL : 0;
}

int unix_accept(struct socket *s, struct socket **out)
{
    (void)s;
    (void)out;
    return refuses(2) ? -EINVAL : -EAGAIN;
}

int64_t unix_send(struct socket *s, const void *buf, size_t len, const struct unix_addr *to, struct unix_handles *h,
                  unsigned how)
{
    (void)s;
    (void)to;
    (void)h;
    mix(buf, len < 32 ? len : 32);
    note(32, ((uint64_t)how << 32) | len);
    return refuses(3) ? -EPIPE : (int64_t)len;
}

int64_t unix_recv(struct socket *s, void *buf, size_t len, struct unix_addr *from, struct unix_handles *h,
                  unsigned *flags, unsigned how)
{
    (void)s;
    (void)from;
    (void)h;
    (void)flags;
    note(33, ((uint64_t)how << 32) | len);
    size_t n = len < 7 ? len : 7;
    memcpy(buf, "unixdgm", n);
    return refuses(3) ? -EAGAIN : (int64_t)n;
}

int unix_shutdown(struct socket *s, int how)
{
    (void)s;
    note(34, (uint32_t)how);
    return 0;
}

unsigned unix_ready(struct socket *s)
{
    (void)s;
    return (unsigned)(g_policy >> 8) & (COSMO_IO_READABLE | COSMO_IO_WRITABLE);
}

/* ---- the world, which moves while a caller waits ---- */

static struct mbuf *datagram(void)
{
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL);
    uint8_t b[64];
    uint32_t n = (uint32_t)(next() % sizeof(b));
    for (uint32_t i = 0; i < n; i++)
        b[i] = (uint8_t)next();
    m_append(m, b, n);
    m->pkt.src.family = COSMO_AF_INET;
    m->pkt.src.port = (uint16_t)(next() % 100);
    m->pkt.src.v4 = A(10, 0, 2, 9);
    return m;
}

static void world_step(struct socket *s)
{
    uint64_t k = next() % 8;
    note(40, k);
    if (k == 0) {
        __atomic_fetch_or(&s->shut, 1u, __ATOMIC_RELAXED);   /* another thread shut it down */
        return;
    }
    if (k == 1) {
        sock_set_error(s, -ECONNRESET);
        return;
    }
    if (s->family == COSMO_AF_UNIX)
        return;
    if (s->type == COSMO_SOCK_RAW) {
        mbufq_enqueue(&s->raw->rxq, datagram());
        return;
    }
    if (s->type == COSMO_SOCK_DGRAM) {
        mbufq_enqueue(&s->udp.rxq, datagram());
        return;
    }
    struct tcp_pcb *p = s->tcp;
    struct tstub *t = tstub(p);
    switch (k) {
    case 2:
        if (p->state == TCP_SYN_SENT || p->state == TCP_SYN_RCVD)
            p->state = next() % 4 == 0 ? TCP_CLOSED : TCP_ESTABLISHED;
        else
            t->recv_avail += (uint32_t)(1 + next() % 300);
        break;
    case 3: t->send_space += (uint32_t)(1 + next() % 2000); break;
    case 4: p->fin_rcvd = true; break;
    case 5: __atomic_store_n(&p->error, -ETIMEDOUT, __ATOMIC_RELEASE); p->state = TCP_CLOSED; break;
    case 6: t->backlog++; break;
    default: t->recv_avail += 5; break;
    }
}

static unsigned g_waits;   /* this operation's waits: a socket.c loop that waits without progress is caught */

int wait_floor_until_killable(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    (void)wq;
    if (++g_waits > 1000) {
        EXPECT(!"a wait loop made no progress");
        return -EINTR;
    }
    for (unsigned k = 0; k < 6; k++) {
        if (cond(arg))
            return 0;
        if (next() % 16 == 0)
            return -EINTR;
        world_step(arg);
    }
    return -EINTR;
}

/* The clock, which only a timed wait moves: by all of its time, since no history sets a limit and the tests that do
 * have a world where nothing comes. */
static uint64_t g_now = 1000;
static unsigned g_timed;

uint64_t clock_now_ns(void) { return g_now; }

int wait_floor_until_killable_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    (void)wq;
    g_timed++;
    if (cond(arg))
        return 0;
    g_now += ns;
    return -ETIMEDOUT;
}

bool wait_floor_until_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    (void)wq;
    note(41, ns);
    return cond(arg);   /* no other thread: what is not true now never becomes true */
}

void wait_floor_until(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    (void)wq;
    EXPECT(cond(arg));   /* one thread: a wait that is not already over never ends */
}

/* ---- the histories ---- */

static struct socket *g_socks[NSOCK];

static unsigned free_slot(void)
{
    for (unsigned i = 0; i < NSOCK; i++)
        if (g_socks[i] == NULL)
            return i;
    return NSOCK;
}

static struct socket *some_sock(unsigned *slot)
{
    unsigned i = (unsigned)(next() % NSOCK);
    *slot = i;
    return g_socks[i];
}

static void some_addr(struct netaddr *a, int family)
{
    memset(a, 0, sizeof(*a));
    a->family = (uint16_t)(next() % 8 == 0 ? COSMO_AF_INET6 + COSMO_AF_INET - family : family);
    static const uint16_t PORTS[] = { 0, 80, 1023, 1024, 8080 };
    a->port = PORTS[next() % 5];
    a->v4 = next() % 4 == 0 ? 0 : A(10, 0, 2, (uint8_t)(1 + next() % 9));
}

static void mix_addr(const struct netaddr *a) { mix(a, sizeof(*a)); }

static void op_create(void)
{
    unsigned i = free_slot();
    if (i == NSOCK)
        return;
    static const int FAMILIES[] = { COSMO_AF_INET, COSMO_AF_INET, COSMO_AF_INET6, COSMO_AF_UNIX, 99 };
    static const int TYPES[] = { COSMO_SOCK_STREAM, COSMO_SOCK_STREAM, COSMO_SOCK_DGRAM, COSMO_SOCK_RAW, 77 };
    int family = FAMILIES[next() % 5];
    int type = TYPES[next() % 5];
    g_fail_in = next() % 16 == 0 ? (int)(next() % 2) : -1;
    struct socket *s = NULL;
    int rc;
    if (next() % 6 == 0) {
        static const int PROTOS[] = { IPPROTO_ICMP, IPPROTO_ICMP, IPPROTO_UDP };
        g_cred.privs = next() % 4 == 0 ? 0 : COSMO_PRIV_NET;
        if (next() % 4 == 0)
            g_fail_in = (int)(next() % 2);   /* the socket's allocation, or the pcb's */
        rc = ksock_create_raw(family, PROTOS[next() % 3], 1000, &s);
    } else {
        rc = ksock_create(family, type, (uint32_t)(next() % 2000), &s);
    }
    g_fail_in = -1;
    note(50, ((uint64_t)(uint32_t)rc << 32) | ((uint64_t)(uint32_t)family << 8) | (uint32_t)type);
    if (rc == 0) {
        EXPECT(s != NULL);
        mix32((uint32_t)s->state);
        g_socks[i] = s;
    }
}

static void op_bind(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    struct netaddr a;
    some_addr(&a, s->family);
    g_cred.privs = next() % 2 ? COSMO_PRIV_NET : 0;
    g_cred.euid = next() % 8 == 0 ? 1000 : 0;
    note(51, ((uint64_t)i << 32) | (uint32_t)ksock_bind(s, &a));
    mix32((uint32_t)s->state);
}

static void op_listen(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    note(52, ((uint64_t)i << 32) | (uint32_t)ksock_listen(s, (int)(next() % 6) - 1));
    mix32((uint32_t)s->state);
}

static void op_accept_on(unsigned i)
{
    struct socket *s = g_socks[i];
    if (s == NULL)
        return;
    struct socket *c = NULL;
    struct netaddr peer;
    memset(&peer, 0x5a, sizeof(peer));
    bool want_peer = next() % 2;
    g_fail_in = next() % 16 == 0 ? 0 : -1;
    int rc = ksock_accept(s, &c, want_peer ? &peer : NULL);
    g_fail_in = -1;
    note(53, ((uint64_t)i << 32) | (uint32_t)rc);
    if (want_peer)
        mix_addr(&peer);
    if (rc == 0) {
        mix32((uint32_t)c->state);
        unsigned j = free_slot();
        if (j == NSOCK)
            ksock_put(c);
        else
            g_socks[j] = c;
    }
}

static void op_accept(void)
{
    op_accept_on((unsigned)(next() % NSOCK));
}

static void op_connect(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    struct netaddr a;
    some_addr(&a, s->family);
    note(54, ((uint64_t)i << 32) | (uint32_t)ksock_connect(s, &a));
    mix32((uint32_t)s->state);
}

static uint8_t g_buf[6000];

static void op_send(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    size_t len = next() % 8 == 0 ? 5000 : (size_t)(next() % 300);
    for (size_t k = 0; k < 32 && k < len; k++)
        g_buf[k] = (uint8_t)next();
    struct netaddr a;
    some_addr(&a, s->family);
    bool to = next() % 3 == 0;
    int64_t n = ksock_sendto(s, g_buf, len, to ? &a : NULL);
    note(55, ((uint64_t)i << 32) | (uint32_t)n);
    mix32((uint32_t)s->state);
}

static void op_recv(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    size_t len = (size_t)(next() % 400);
    struct netaddr from;
    memset(&from, 0x5a, sizeof(from));
    bool want_from = next() % 2;
    int64_t n = ksock_recvfrom(s, g_buf, len, want_from ? &from : NULL);
    note(56, ((uint64_t)i << 32) | (uint32_t)n);
    if (n > 0)
        mix(g_buf, (size_t)n);
    if (want_from)
        mix_addr(&from);
}

static void op_shutdown(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    int how = (int)(next() % 5) - 1;
    note(57, ((uint64_t)i << 32) | (uint32_t)ksock_shutdown(s, how));
    mix32(s->shut);
}

static void op_names(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    struct netaddr a, b;
    memset(&a, 0x5a, sizeof(a));
    memset(&b, 0x5a, sizeof(b));
    int ra = ksock_getsockname(s, &a);
    int rb = ksock_getpeername(s, &b);
    note(58, ((uint64_t)(uint32_t)ra << 32) | (uint32_t)rb);
    if (ra == 0)
        mix_addr(&a);
    if (rb == 0)
        mix_addr(&b);
}

static void op_ready(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    note(59, ksock_ready(s));
}

static void op_errors(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    switch (next() % 4) {
    case 0: sock_set_error(s, -(int)(1 + next() % 120)); break;
    case 1: note(60, (uint32_t)ksock_error(s)); break;
    default: {
        uint64_t token;
        int e = ksock_error_peek(s, &token);
        note(61, (uint32_t)e);
        mix64(token);
        if (next() % 3 == 0)
            sock_set_error(s, e ? e : -EIO);   /* the same errno again while the first is in flight */
        ksock_error_delivered(s, token);
        mix64(s->error);
        break;
    }
    }
}

static void op_wake(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    note(62, sock_wake_ref(NULL) == NULL);
    struct socket dying = { .type = COSMO_SOCK_RAW };   /* its count at zero: being released, so a wake may not take it */
    note(62, sock_wake_ref(&dying) == NULL);
    if (s == NULL)
        return;
    uint64_t k = next() % 8;
    if (k == 0) {
        sock_test_wake_hold_arm(s);   /* armed, and released with no wake held */
        note(64, sock_test_wake_hold_release());
    } else if (k == 1) {
        sock_test_wake_hold_arm(s);   /* two wakes: the second finds the hold taken */
        for (unsigned n = 0; n < 2; n++) {
            struct socket *r = sock_wake_ref(s);
            sock_wake(r);
            sock_wake_unref(r);
        }
        note(64, sock_test_wake_hold_release());
    } else if (k < 4) {
        sock_test_wake_hold_arm(s);
        struct socket *r = sock_wake_ref(s);
        EXPECT(r == s);
        sock_wake(r);
        sock_wake_unref(r);
        note(63, sock_test_wake_hold_wait(1000));
        note(64, sock_test_wake_hold_release());
    } else {
        struct socket *r = sock_wake_ref(s);
        EXPECT(r == s);
        sock_wake(r);
        sock_wake_unref(r);
    }
    note(65, socket_wake_refs());
}

/* Through the socket's kobject: what a handle table's read, write, fstat, poll and fcntl do. */
static void op_object(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    EXPECT(socket_from_kobject(&s->obj) == s);
    const struct kobject_io_type *io = (const struct kobject_io_type *)s->obj.type;
    switch (next() % 6) {
    case 0: {
        size_t len = (size_t)(next() % 64);
        int64_t n = io->read(&s->obj, g_buf, len);
        note(66, (uint64_t)n);
        if (n > 0)
            mix(g_buf, (size_t)n);
        break;
    }
    case 1: note(67, (uint64_t)io->write(&s->obj, g_buf, (size_t)(next() % 64))); break;
    case 2: {
        struct cosmo_stat st;
        memset(&st, 0x5a, sizeof(st));
        note(68, (uint32_t)io->stat(&s->obj, &st));
        mix(&st, sizeof(st));
        break;
    }
    case 3: note(69, io->ready(&s->obj)); break;
    case 4: note(70, (uint32_t)io->set_nonblock(&s->obj, (int)(next() % 3) - 1)); break;
    default: note(71, io->poll_wq(&s->obj, COSMO_IO_READABLE) == &s->wait); break;
    }
}

/* The network moves while nobody waits: a connection completes, data or a datagram arrives, an error lands. */
static void op_progress(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s != NULL)
        world_step(s);
}

/* A server: bound, listening, accepting what arrives. */
static void op_server(void)
{
    unsigned i = free_slot();
    if (i == NSOCK)
        return;
    struct socket *s = NULL;
    g_policy = 0;
    if (ksock_create(COSMO_AF_INET, COSMO_SOCK_STREAM, 0, &s) != 0)
        return;
    g_socks[i] = s;
    struct netaddr a;
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET;
    a.port = 8080;
    g_cred.privs = COSMO_PRIV_NET;
    g_cred.euid = 0;
    note(80, (uint32_t)ksock_bind(s, &a));
    note(81, (uint32_t)ksock_listen(s, 4));
    tstub(s->tcp)->backlog = (uint32_t)(next() % 3);
    for (unsigned n = 0; n < 3; n++)
        op_accept_on(i);
}

/* A non-blocking connect left in progress, then finished (or closed with no word why) before the next call. */
static void op_nb_connect(void)
{
    unsigned i = free_slot();
    if (i == NSOCK)
        return;
    struct socket *s = NULL;
    g_policy = 0;
    if (ksock_create(COSMO_AF_INET, COSMO_SOCK_STREAM, 0, &s) != 0)
        return;
    g_socks[i] = s;
    ksock_set_nonblock(s, true);
    struct netaddr a;
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET;
    a.port = 80;
    a.v4 = A(10, 0, 2, 2);
    note(82, (uint32_t)ksock_connect(s, &a));
    if (s->state != SS_CONNECTING)
        return;
    bool done = next() % 2;
    s->tcp->state = done ? TCP_ESTABLISHED : TCP_CLOSED;
    if (done && next() % 2)
        note(83, (uint64_t)ksock_sendto(s, g_buf, 10, NULL));
    else
        note(84, (uint32_t)ksock_connect(s, &a));
    mix32((uint32_t)s->state);
}

static void op_nonblock(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s != NULL)
        ksock_set_nonblock(s, next() % 2);
    g_thread.io_nonblock = next() % 8 == 0;
}

static void op_close(void)
{
    unsigned i;
    struct socket *s = some_sock(&i);
    if (s == NULL)
        return;
    if (next() % 4 == 0) {
        ksock_get(s);   /* a second holder: the first put does not release */
        ksock_put(s);
    }
    ksock_put(s);
    g_socks[i] = NULL;
    note(72, socket_count());
}

static void test_digest(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    mbuf_init();
    socket_init();
    g_cred.privs = COSMO_PRIV_NET;
    struct kobject other = { 0 };
    static const struct kobject_type other_type = { .name = "other" };
    other.type = &other_type;
    EXPECT(socket_from_kobject(&other) == NULL);
    for (unsigned r = 0; r < ROUNDS; r++) {
        g_policy = next();
        g_waits = 0;
        uint64_t k = next() % 32;
        if (k < 4)
            op_create();
        else if (k < 6)
            op_bind();
        else if (k < 7)
            op_listen();
        else if (k < 9)
            op_accept();
        else if (k < 11)
            op_connect();
        else if (k < 15)
            op_send();
        else if (k < 19)
            op_recv();
        else if (k < 20)
            op_shutdown();
        else if (k < 21)
            op_names();
        else if (k < 22)
            op_ready();
        else if (k < 24)
            op_errors();
        else if (k < 25)
            op_wake();
        else if (k < 28)
            op_object();
        else if (k < 29)
            op_nonblock();
        else if (k < 30)
            op_progress();
        else if (k < 31 || r % 4 == 1)
            op_close();
        else if (r % 4 == 2)
            op_nb_connect();
        else
            op_server();
        EXPECT(g_nheld == 0);
        EXPECT(harness_locks_held() == 0);
    }
    for (unsigned i = 0; i < NSOCK; i++)
        if (g_socks[i] != NULL) {
            ksock_put(g_socks[i]);
            g_socks[i] = NULL;
        }
    note(73, socket_count());
    printf("  socket digest 0x%016llx over %u rounds\n", (unsigned long long)g_digest, ROUNDS);
    EXPECT(g_digest == SOCKET_DIGEST);
    EXPECT(socket_count() == 0);
    EXPECT(g_live == 0);
}

/* A datagram socket whose peer cannot be reached is not connected. */
static void test_no_way(void)
{
    struct socket *s = NULL;
    struct netaddr peer = { .family = COSMO_AF_INET, .port = 53, .v4 = IPV4_ADDR(10, 0, 2, 3) }, got;
    g_policy = 0;
    EXPECT(ksock_create(COSMO_AF_INET, COSMO_SOCK_DGRAM, 0, &s) == 0 && s != NULL);
    g_no_way = true;
    EXPECT(ksock_connect(s, &peer) == -ENETUNREACH);
    EXPECT(ksock_getpeername(s, &got) == -ENOTCONN && ksock_sendto(s, "x", 1, NULL) == -ENOTCONN);
    g_no_way = false;
    EXPECT(ksock_connect(s, &peer) == 0 && ksock_getpeername(s, &got) == 0 && got.v4 == peer.v4);
    ksock_put(s);
}

static struct socket *made(int type)
{
    struct socket *s = NULL;
    EXPECT(ksock_create(COSMO_AF_INET, type, 0, &s) == 0 && s != NULL);
    return s;
}

static void queue(struct socket *s, const char *text)
{
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL);
    m_append(m, text, (uint32_t)strlen(text));
    m->pkt.src.family = COSMO_AF_INET;
    m->pkt.src.port = 53;
    m->pkt.src.v4 = A(10, 0, 2, 3);
    EXPECT(mbufq_enqueue(&s->udp.rxq, m));
}

/* A call's own flags: a look leaves the bytes, a cut datagram says so and can tell its length, and DONTWAIT waits for
 * nothing whatever the socket is. */
static void test_flags(void)
{
    char b[16];
    struct netaddr from;
    unsigned flags = 0;
    g_policy = 0;
    g_thread.io_nonblock = false;
    struct socket *u = made(COSMO_SOCK_DGRAM);
    struct netaddr any = { .family = COSMO_AF_INET, .port = 5000 };
    EXPECT(ksock_bind(u, &any) == 0);
    g_waits = 0;
    EXPECT(ksock_recv(u, b, sizeof(b), NULL, KSOCK_DONTWAIT, &flags) == -EAGAIN);
    queue(u, "first datagram");
    queue(u, "second");
    for (int k = 0; k < 2; k++) {
        memset(b, 0, sizeof(b));
        EXPECT(ksock_recv(u, b, 5, &from, KSOCK_PEEK, &flags) == 5 && memcmp(b, "first", 6) == 0);
        EXPECT(flags == COSMO_MSG_TRUNC && from.port == 53);
        EXPECT(ksock_recv(u, b, 5, NULL, KSOCK_PEEK | KSOCK_TRUNC, NULL) == 14);
        EXPECT(ksock_recv(u, NULL, 0, NULL, KSOCK_PEEK | KSOCK_TRUNC, &flags) == 14 && flags == COSMO_MSG_TRUNC);
    }
    EXPECT(ksock_recv(u, b, 5, NULL, KSOCK_TRUNC, &flags) == 14 && flags == COSMO_MSG_TRUNC);
    memset(b, 0, sizeof(b));
    EXPECT(ksock_recv(u, b, sizeof(b), NULL, KSOCK_TRUNC, &flags) == 6 && flags == 0 && memcmp(b, "second", 7) == 0);
    EXPECT(ksock_recv(u, b, sizeof(b), NULL, KSOCK_DONTWAIT | KSOCK_PEEK, &flags) == -EAGAIN);

    struct netaddr all = { .family = COSMO_AF_INET, .port = 67, .v4 = 0xffffffffu };
    EXPECT(ksock_send(u, b, 1, &all, 0) == -EACCES);
    int64_t v = 7;
    EXPECT(ksock_getopt(u, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, &v) == 0 && v == 0);
    EXPECT(ksock_setopt(u, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, 9) == 0);
    EXPECT(ksock_getopt(u, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, &v) == 0 && v == 1);
    EXPECT(ksock_send(u, b, 1, &all, 0) == 1);
    ksock_put(u);

    /* A raw socket that is connected there asks for the permission at each send, as one that names it. */
    struct socket *r = NULL;
    uint64_t could = g_cred.privs;
    g_cred.privs = ~0u;
    EXPECT(ksock_create_raw(COSMO_AF_INET, 1, 0, &r) == 0);
    EXPECT(ksock_getopt(r, COSMO_SOL_SOCKET, 38, &v) == 0 && v == 1);
    EXPECT(ksock_send(r, b, 1, NULL, 0) == -EDESTADDRREQ);
    r->raw->remote = all;
    EXPECT(ksock_send(r, b, 1, NULL, 0) == -EACCES);
    EXPECT(ksock_setopt(r, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, 1) == 0 && ksock_send(r, b, 1, NULL, 0) == 1);
    EXPECT(ksock_setopt(r, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, 0) == 0 && ksock_send(r, b, 1, NULL, 0) == -EACCES);
    ksock_put(r);
    EXPECT(ksock_create_raw(COSMO_AF_INET6, 58, 0, &r) == 0);
    EXPECT(ksock_getopt(r, COSMO_SOL_SOCKET, 38, &v) == 0 && v == 58);
    ksock_put(r);
    g_cred.privs = could;

    struct socket *t = made(COSMO_SOCK_STREAM);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_BROADCAST, 1) == -ENOPROTOOPT);
    __atomic_store_n(&t->state, SS_CONNECTED, __ATOMIC_RELEASE);
    t->tcp->state = TCP_ESTABLISHED;
    tstub(t->tcp)->recv_avail = 10;
    tstub(t->tcp)->send_space = 3;
    char c[16];
    EXPECT(ksock_recv(t, b, 0, NULL, 0, NULL) == 0);   /* room for nothing, with bytes waiting: it used to spin */
    EXPECT(ksock_recv(t, b, 4, NULL, KSOCK_PEEK, NULL) == 4 && ksock_recv(t, c, 10, NULL, 0, NULL) == 10);
    EXPECT(memcmp(b, c, 4) == 0);
    EXPECT(ksock_recv(t, b, 4, NULL, KSOCK_DONTWAIT, NULL) == -EAGAIN);
    EXPECT(ksock_recv(t, b, 0, NULL, 0, NULL) == 0);
    EXPECT(ksock_send(t, b, 8, NULL, KSOCK_DONTWAIT) == 3 && ksock_send(t, b, 5, NULL, KSOCK_DONTWAIT) == -EAGAIN);
    EXPECT(g_waits == 0 && g_timed == 0);
    ksock_put(t);
    EXPECT(g_live == 0);
}

/* The time limits: each call waits its own time and no more, and says what it had moved. */
static void test_limits(void)
{
    char b[16] = { 0 };
    int64_t v = 0;
    g_policy = 0;
    g_thread.io_nonblock = false;
    struct socket *t = made(COSMO_SOCK_STREAM);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, -1) == -EINVAL);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, 250000) == 0);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_SNDTIMEO, 1500000) == 0);
    EXPECT(ksock_getopt(t, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, &v) == 0 && v == 250000);
    EXPECT(ksock_getopt(t, COSMO_SOL_SOCKET, COSMO_SO_SNDTIMEO, &v) == 0 && v == 1500000);
    __atomic_store_n(&t->state, SS_CONNECTED, __ATOMIC_RELEASE);
    t->tcp->state = TCP_ESTABLISHED;
    tstub(t->tcp)->send_space = 3;
    uint64_t was = g_now;
    EXPECT(ksock_recv(t, b, 4, NULL, 0, NULL) == -EAGAIN && g_now - was == 250000000);
    was = g_now;
    EXPECT(ksock_send(t, b, 8, NULL, 0) == 3 && g_now - was == 1500000000);
    was = g_now;
    EXPECT(ksock_send(t, b, 8, NULL, 0) == -EAGAIN && g_now - was == 1500000000);

    /* SO_LINGER's wait at the last close: its seconds, unless everything was acknowledged or the socket never waits;
     * and 0 seconds is the TCP layer's abort. */
    g_abort = 5;
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_LINGER, 0) == 0 && g_abort == 0);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_LINGER, 2) == 0 && g_abort == -1);
    EXPECT(ksock_getopt(t, COSMO_SOL_SOCKET, COSMO_SO_LINGER, &v) == 0 && v == 2);
    tstub(t->tcp)->unacked = 3;
    was = g_now;
    sock_last_closed(t);
    EXPECT(g_now - was == 2000000000);
    was = g_now;
    ksock_set_nonblock(t, true);
    sock_last_closed(t);
    ksock_set_nonblock(t, false);
    tstub(t->tcp)->unacked = 0;
    sock_last_closed(t);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_LINGER, -1) == 0);
    EXPECT(ksock_getopt(t, COSMO_SOL_SOCKET, COSMO_SO_LINGER, &v) == 0 && v == -1);
    tstub(t->tcp)->unacked = 3;
    sock_last_closed(t);
    EXPECT(g_now == was);
    ksock_put(t);

    struct socket *u = made(COSMO_SOCK_DGRAM);
    struct netaddr any = { .family = COSMO_AF_INET, .port = 5000 };
    EXPECT(ksock_bind(u, &any) == 0 && ksock_setopt(u, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, 1) == 0);
    was = g_now;
    EXPECT(ksock_recvfrom(u, b, 4, NULL) == -EAGAIN && g_now - was == 1000);
    ksock_put(u);

    struct socket *l = made(COSMO_SOCK_STREAM), *child = NULL;
    EXPECT(ksock_bind(l, &any) == 0 && ksock_listen(l, 4) == 0);
    EXPECT(ksock_setopt(l, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, 5000000) == 0);
    was = g_now;
    EXPECT(ksock_accept(l, &child, NULL) == -EAGAIN && g_now - was == 5000000000);
    tstub(l->tcp)->backlog = 1;
    EXPECT(ksock_accept(l, &child, NULL) == 0);
    EXPECT(ksock_getopt(child, COSMO_SOL_SOCKET, COSMO_SO_RCVTIMEO, &v) == 0 && v == 5000000);
    ksock_put(child);
    ksock_put(l);
    EXPECT(g_live == 0);
}

/* An IPv6 socket and IPv4's addresses: refused until V6ONLY is off, then taken as themselves and told as mapped. */
static void test_dual(void)
{
    g_policy = 0;
    g_thread.io_nonblock = false;
    struct socket *u = NULL;
    EXPECT(ksock_create(COSMO_AF_INET6, COSMO_SOCK_DGRAM, 7, &u) == 0);
    const struct netaddr v4 = { .family = COSMO_AF_INET, .port = 53, .v4 = A(10, 0, 2, 3) };
    struct netaddr mapped = v4, out;
    netaddr_map(&mapped);
    int64_t v = 9;
    EXPECT(ksock_getopt(u, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, &v) == 0 && v == 1);
    g_cred.privs = 0;
    EXPECT(ksock_bind(u, &mapped) == -EPERM);              /* a low port, before anything else */
    mapped.port = 5300;
    EXPECT(ksock_bind(u, &mapped) == -EINVAL && ksock_connect(u, &mapped) == -ENETUNREACH);
    EXPECT(ksock_send(u, "x", 1, &mapped, 0) == -ENETUNREACH && ksock_connect(u, &v4) == -EAFNOSUPPORT);
    EXPECT(ksock_setopt(u, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, 0) == 0 && u->udp.use.dual == 1);
    EXPECT(ksock_connect(u, &mapped) == 0 && u->udp.remote.family == COSMO_AF_INET);
    EXPECT(ksock_getpeername(u, &out) == 0 && netaddr_equal(&out, &mapped));
    EXPECT(ksock_setopt(u, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, 1) == -EINVAL);
    const struct netaddr any = { .family = COSMO_AF_INET6, .port = 5000 };
    u->udp.local = any;
    queue(u, "hello");
    char b[8];
    mapped.port = 53;
    for (unsigned how = KSOCK_PEEK; how != ~0u; how = how ? 0 : ~0u)
        EXPECT(ksock_recv(u, b, sizeof(b), &out, how, NULL) == 5 && netaddr_equal(&out, &mapped));
    EXPECT(ksock_setopt(u, COSMO_SOL_SOCKET, COSMO_SO_REUSEPORT, 3) == 0 && u->udp.use.port == 1 && u->udp.use.uid == 7);
    EXPECT(ksock_getopt(u, COSMO_SOL_SOCKET, COSMO_SO_REUSEPORT, &v) == 0 && v == 1 && u->udp.use.addr == 0);
    EXPECT(ksock_setopt(u, COSMO_SOL_SOCKET, COSMO_SO_REUSEADDR, 1) == 0 && u->udp.use.addr == 1);
    ksock_put(u);
    struct socket *t = made(COSMO_SOCK_STREAM);
    EXPECT(ksock_setopt(t, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, 0) == -ENOPROTOOPT);
    EXPECT(ksock_setopt(t, COSMO_SOL_SOCKET, COSMO_SO_REUSEPORT, 1) == 0 && t->tcp->use.port == 1);
    ksock_put(t);
    EXPECT(g_live == 0);
}

/* A worker is still at a wake when the last reference goes: the close is whole before the put returns, its port with it,
 * and the memory stays for the wake, whichever of two ends last. */
static void test_late_wake(void)
{
    g_policy = 0;
    for (int kind = COSMO_SOCK_STREAM; kind <= COSMO_SOCK_DGRAM; kind++) {
        for (unsigned wakes = 0; wakes <= 2; wakes++) {
            struct socket *s = made(kind);
            unsigned sockets = socket_count();
            long live = g_live;
            for (unsigned i = 0; i < wakes; i++)
                EXPECT(sock_wake_ref(s) == s);
            ksock_put(s);
            EXPECT(g_live == live - (kind == COSMO_SOCK_STREAM) - (wakes == 0));   /* the pcb, and the socket */
            for (unsigned i = wakes; i > 0; i--) {
                EXPECT(socket_count() == sockets && s->tcp == NULL && s->udp.sock == NULL);
                sock_wake(s);
                sock_wake_unref(s);
            }
            EXPECT(socket_count() == sockets - 1);
            EXPECT(g_live == live - 1 - (kind == COSMO_SOCK_STREAM));
        }
    }
    struct socket *raw = NULL;                                          /* a raw socket's wake is a whole reference */
    g_cred.privs = ~0u;
    EXPECT(ksock_create_raw(COSMO_AF_INET, IPPROTO_ICMP, 0, &raw) == 0);
    EXPECT(sock_wake_ref(raw) == raw && raw->wakers == 0);
    ksock_put(raw);
    EXPECT(raw->raw != NULL);
    sock_wake_unref(raw);
    struct socket *nl = made(COSMO_SOCK_DGRAM);                          /* and a netlink socket's */
    nl->family = 16;
    EXPECT(sock_wake_ref(nl) == nl && nl->wakers == 0 && nl->obj.refcount == 2);
    sock_wake_unref(nl);
    nl->family = COSMO_AF_INET;
    ksock_put(nl);
    EXPECT(g_live == 0);
}

/* socket.cee's, which only CeeSafe files call. */
int ksock_info_setopt(struct socket *s, int level, int opt, int64_t value);
int ksock_info_getopt(struct socket *s, int level, int opt, int64_t *value);
uint32_t ksock_wants(struct socket *s);
int64_t ksock_send_via(struct socket *s, const void *buf, size_t len, const struct netaddr *to, unsigned how,
                       const struct net_via *via);
int64_t ksock_recv_info(struct socket *s, void *buf, size_t len, struct netaddr *from, unsigned how, unsigned *flags,
                        struct net_info *info);
bool net_info_option(int level, int opt);

enum { IP = 0, V6 = 41, SOCKET = 1, FAULTS = 0x2000 };

static bool can(struct socket *s, int level, int opt)
{
    int64_t v = -1;
    return ksock_info_setopt(s, level, opt, 5) == 0 && ksock_info_getopt(s, level, opt, &v) == 0 && v == 1 &&
           ksock_info_setopt(s, level, opt, 0) == 0 && ksock_info_getopt(s, level, opt, &v) == 0 && v == 0;
}

/* What a program may ask to be told of its datagrams: who may ask for what, and what it then reads. */
static void test_told(void)
{
    static const struct { int level, opt; bool errors; } asks[] = {
        { SOCKET, 29, false }, { SOCKET, 35, false }, { IP, 8, false }, { IP, 12, false }, { IP, 13, false }, { IP, 11, true },
        { V6, 49, false }, { V6, 51, false }, { V6, 66, false }, { V6, 25, true },
    };
    g_policy = 0;
    g_thread.io_nonblock = false;
    struct socket *u = made(COSMO_SOCK_DGRAM), *t = made(COSMO_SOCK_STREAM), *six = NULL, *r = NULL;
    EXPECT(ksock_create(COSMO_AF_INET6, COSMO_SOCK_DGRAM, 0, &six) == 0);
    g_cred.privs = ~0u;
    EXPECT(ksock_create_raw(COSMO_AF_INET, IPPROTO_ICMP, 0, &r) == 0);
    int64_t v = 0;
    for (unsigned i = 0; i < sizeof(asks) / sizeof(asks[0]); i++) {
        EXPECT(net_info_option(asks[i].level, asks[i].opt) && can(six, asks[i].level, asks[i].opt));
        EXPECT(can(u, asks[i].level, asks[i].opt) == (asks[i].level != V6));
        EXPECT(can(r, asks[i].level, asks[i].opt) == (asks[i].level != V6 && !asks[i].errors));
        EXPECT(!can(t, asks[i].level, asks[i].opt));
        /* The native call has no way to tell a program: it is refused there. */
        EXPECT(ksock_setopt(u, asks[i].level, asks[i].opt, 1) == -ENOPROTOOPT);
        EXPECT(ksock_getopt(u, asks[i].level, asks[i].opt, &v) == -ENOPROTOOPT);
    }
    EXPECT(!net_info_option(IP, 1) && !net_info_option(V6, 26) && !net_info_option(SOCKET, 2) && !net_info_option(6, 11));
    /* IP_MULTICAST_IF: an address of this host, or none; read back as an int, whatever its top bit. */
    static const uint32_t froms[] = { 0x0f02000au, 0x0900007fu, 0xff00007fu, 0 };
    struct socket *const dgrams[] = { u, r, six };
    for (unsigned i = 0; i < 3; i++) {
        EXPECT(ksock_getopt(dgrams[i], IP, COSMO_IP_MULTICAST_IF, &v) == 0 && v == 0);
        for (unsigned j = 0; j < 4; j++)
            EXPECT(ksock_setopt(dgrams[i], IP, COSMO_IP_MULTICAST_IF, (int32_t)froms[j]) == 0 &&
                   ksock_getopt(dgrams[i], IP, COSMO_IP_MULTICAST_IF, &v) == 0 && v == (int32_t)froms[j]);
        EXPECT(ksock_setopt(dgrams[i], IP, COSMO_IP_MULTICAST_IF, 0x010200c0) == -EADDRNOTAVAIL);
        EXPECT(ksock_setopt(dgrams[i], V6, COSMO_IP_MULTICAST_IF, 0) == -ENOPROTOOPT);
    }
    EXPECT(ksock_setopt(t, IP, COSMO_IP_MULTICAST_IF, 0) == -EINVAL);
    /* The time in one form at once; everything together. */
    EXPECT(ksock_info_setopt(u, SOCKET, 29, 1) == 0 && ksock_info_setopt(u, SOCKET, 35, 1) == 0 && ksock_wants(u) == 2);
    EXPECT(ksock_info_setopt(u, IP, 12, 1) == 0 && ksock_wants(u) == (2 | 8) && ksock_wants(t) == 0);
    /* How large packets are treated: any of six ways, and for a connection the two that are its own. */
    for (int how = -1; how <= 6; how++) {
        int want = how < 0 || how > 5 ? -EINVAL : 0;
        EXPECT(ksock_info_setopt(u, IP, 10, how) == want && ksock_info_setopt(six, V6, 23, how) == want);
        EXPECT(want != 0 || (ksock_info_getopt(u, IP, 10, &v) == 0 && v == how && u->udp.use.pmtu == (how ^ 1)));
        EXPECT(ksock_info_setopt(t, IP, 10, how) == (want == 0 && how != 1 && how != 2 ? -ENOPROTOOPT : want));
    }
    /* The way's width, for whoever has a peer. */
    EXPECT(ksock_getopt(u, IP, 14, &v) == -ENOTCONN && ksock_getopt(six, V6, 24, &v) == -ENOTCONN);
    const struct netaddr peer = { .family = COSMO_AF_INET, .port = 53, .v4 = A(10, 0, 2, 3) };
    const struct netaddr peer6 = { .family = COSMO_AF_INET6, .port = 53, .v6 = { { 0x20, 1, [15] = 1 } } };
    EXPECT(ksock_connect(u, &peer) == 0 && ksock_getopt(u, IP, 14, &v) == 0 && v == 1400);
    EXPECT(ksock_connect(six, &peer6) == 0 && ksock_getopt(six, V6, 24, &v) == 0 && v == 1300);

    /* What came with a datagram, looked at and taken. */
    char b[16];
    struct net_info info;
    struct netaddr from;
    unsigned flags = 0;
    u->udp.local.port = 5000;
    queue(u, "hello");
    struct mbuf *m = u->udp.rxq.head;
    m->pkt.hops = 33, m->pkt.rxif = 2;
    for (unsigned how = KSOCK_PEEK; how != ~0u; how = how ? 0 : ~0u) {
        memset(&info, 0x5a, sizeof(info));
        EXPECT(ksock_recv_info(u, b, sizeof(b), &from, how, &flags, &info) == 5 && info.ttl == 33 && info.ifindex == 2 &&
               info.err == 0);
    }
    const struct net_via via = { .limit = 9, .tos = -1 };
    EXPECT(ksock_send_via(u, b, 1, NULL, 0, &via) == 1 && g_via.limit == 9 && ksock_send(u, b, 1, NULL, 0) == 1 &&
           g_via.limit == 0);

    /* What failed: its bytes, where it went, what was said; the pending error goes with the last of them, unless
     * another came between. Nothing waits for it, and nobody but UDP has any. */
    g_waits = 0;
    EXPECT(ksock_recv_info(u, b, 16, &from, FAULTS, &flags, &info) == -EAGAIN);
    EXPECT(ksock_recv_info(t, b, 16, &from, FAULTS, &flags, &info) == -EAGAIN);
    EXPECT(ksock_recv_info(r, b, 16, &from, FAULTS, &flags, &info) == -EAGAIN && g_waits == 0);
    for (int n = 0; n < 2; n++) {
        struct net_info said = { .err = 111, .origin = 2, .kind = 3, .code = 3 };
        memcpy(said.dst, &peer, sizeof(said.dst));
        m = m_getcl();
        m_append(m, &said, sizeof(said));
        m_append(m, "ping", 4);
        EXPECT(mbufq_enqueue(&u->udp.errq, m));
    }
    EXPECT((ksock_ready(u) & COSMO_IO_ERROR) != 0 && (ksock_ready(u) & COSMO_IO_READABLE) == 0);
    sock_set_error(u, -ECONNREFUSED);
    memset(b, 0, sizeof(b));
    EXPECT(ksock_recv_info(u, b, 3, &from, FAULTS, &flags, &info) == 3 && flags == COSMO_MSG_TRUNC && b[3] == 0);
    EXPECT(memcmp(b, "pin", 3) == 0 && netaddr_equal(&from, &peer) && info.err == 111 && info.kind == 3);
    uint64_t token;
    EXPECT(ksock_error_peek(u, &token) == -ECONNREFUSED);
    EXPECT(ksock_recv_info(u, b, 16, &from, FAULTS, &flags, &info) == 4 && flags == 0);
    EXPECT(ksock_error_peek(u, &token) == 0 && (ksock_ready(u) & COSMO_IO_ERROR) == 0);
    /* Not wanted any more, they are gone. */
    m = m_getcl();
    EXPECT(mbufq_enqueue(&u->udp.errq, m) && ksock_info_setopt(u, IP, 11, 0) == 0 && mbufq_len(&u->udp.errq) == 0);
    ksock_put(u);
    ksock_put(t);
    ksock_put(six);
    ksock_put(r);
    EXPECT(g_live == 0);
}

/* The port 8080 of the machine is a guest's 80. */
static bool g_published;

bool nat_pf_dialled(uint8_t proto, uint32_t *ip, uint16_t *port)
{
    if (!g_published || *port != (proto == IPPROTO_TCP ? 8080 : 5300) || *ip != INADDR_LOOPBACK_N)
        return false;
    *ip = A(10, 88, 0, 2);
    *port = proto == IPPROTO_TCP ? 80 : 53;
    return true;
}

/* A connection to a published port of the machine's goes to the guest, and is told as what was asked for. */
static void test_dialled(void)
{
    g_policy = 0;
    g_thread.io_nonblock = true;
    g_published = true;
    const struct netaddr asked = { .family = COSMO_AF_INET, .port = 8080, .v4 = INADDR_LOOPBACK_N };
    struct netaddr mapped = asked, out;
    netaddr_map(&mapped);
    for (unsigned k = 0; k < 40; k++) {
        bool six = k % 2 != 0;
        struct socket *s = NULL;
        EXPECT(ksock_create(six ? COSMO_AF_INET6 : COSMO_AF_INET, COSMO_SOCK_STREAM, 7, &s) == 0);
        if (six)
            EXPECT(ksock_setopt(s, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, 0) == 0);
        int rc = ksock_connect(s, six ? &mapped : &asked);
        EXPECT(s->tcp->remote.family == COSMO_AF_INET && s->tcp->remote.v4 == A(10, 88, 0, 2) && s->tcp->remote.port == 80);
        if (rc == 0)
            EXPECT(ksock_getpeername(s, &out) == 0 && netaddr_equal(&out, six ? &mapped : &asked));
        ksock_put(s);
    }
    EXPECT(g_led == 40);
    struct socket *u = made(COSMO_SOCK_DGRAM);
    EXPECT(ksock_connect(u, &asked) == 0 && u->udp.remote.v4 == INADDR_LOOPBACK_N && u->udp.remote.port == 8080);
    EXPECT(ksock_getpeername(u, &out) == 0 && netaddr_equal(&out, &asked) && g_led == 40);
    /* Datagrams too: the guest's come from the port that was asked for, and what came before from whom it did. */
    const struct netaddr name = { .family = COSMO_AF_INET, .port = 5300, .v4 = INADDR_LOOPBACK_N };
    const struct netaddr guest = { .family = COSMO_AF_INET, .port = 53, .v4 = A(10, 88, 0, 2) };
    const struct netaddr other = { .family = COSMO_AF_INET, .port = 53, .v4 = A(10, 0, 2, 3) };
    EXPECT(ksock_connect(u, &name) == 0 && netaddr_equal(&u->udp.remote, &guest) && g_led == 41);
    EXPECT(ksock_getpeername(u, &out) == 0 && netaddr_equal(&out, &name));
    u->udp.local.port = 50002; /* as a connect gives it one */
    const struct netaddr *const senders[] = { &guest, &other, &guest };
    char b[8];
    for (unsigned i = 0; i < 3; i++) {
        struct mbuf *m = m_getcl();
        m_append(m, "ab", 2);
        m->pkt.src = *senders[i];
        EXPECT(mbufq_enqueue(&u->udp.rxq, m));
    }
    EXPECT(ksock_recv(u, b, 8, &out, KSOCK_PEEK, NULL) == 2 && netaddr_equal(&out, &name));
    EXPECT(ksock_recvfrom(u, b, 8, &out) == 2 && netaddr_equal(&out, &name));
    EXPECT(ksock_recvfrom(u, b, 8, &out) == 2 && netaddr_equal(&out, &other));
    /* A connect that fails changes nothing of it, and one to somebody else ends it. */
    g_no_way = true;
    EXPECT(ksock_connect(u, &other) == -ENETUNREACH && ksock_getpeername(u, &out) == 0 && netaddr_equal(&out, &name));
    g_no_way = false;
    EXPECT(ksock_connect(u, &other) == 0 && ksock_getpeername(u, &out) == 0 && netaddr_equal(&out, &other));
    EXPECT(ksock_recvfrom(u, b, 8, &out) == 2 && netaddr_equal(&out, &guest));
    ksock_put(u);
    g_published = false;
}

/* Who may open a ping socket: the groups of net.ipv4.ping_group_range, root's rights or not. */
static uint64_t g_pings = 1;   /* from 1 to 0: nobody */
static struct raw_pcb *g_ping;

uint64_t netns_pings(void);
uint64_t netns_pings(void) { return g_pings; }

struct raw_pcb *raw_ping_new(struct socket *sock, uint8_t proto);
bool raw_is_ping(struct raw_pcb *pcb);
struct raw_pcb *raw_ping_new(struct socket *sock, uint8_t proto) { return g_ping = raw_pcb_new(sock, proto); }
bool raw_is_ping(struct raw_pcb *pcb) { return pcb == g_ping; }

static void test_pings(void)
{
    struct socket *s = NULL;
    int64_t kind = 0;
    g_cred = (struct credentials){ .euid = 7, .egid = 100, .ngroups = 1, .groups = { 205 } };
    EXPECT(ksock_create_ping(COSMO_AF_INET, IPPROTO_ICMP, 7, &s) == -EACCES && s == NULL);
    g_cred.privs = ~0u;
    g_cred.euid = 0;
    EXPECT(ksock_create_ping(COSMO_AF_INET, IPPROTO_ICMP, 0, &s) == -EACCES);
    g_cred.privs = 0;
    g_cred.euid = 7;
    static const struct {
        uint32_t low, high;
        bool may;
    } ranges[] = { { 100, 100, true }, { 0, 99, false }, { 101, 204, false }, { 205, 300, true }, { 0, ~0u, true } };
    for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        g_pings = (uint64_t)ranges[i].high << 32 | ranges[i].low;
        int rc = ksock_create_ping(COSMO_AF_INET, IPPROTO_ICMP, 7, &s);
        EXPECT(rc == (ranges[i].may ? 0 : -EACCES));
        if (rc == 0) {
            EXPECT(ksock_getopt(s, COSMO_SOL_SOCKET, 3 /* SO_TYPE */, &kind) == 0 && kind == COSMO_SOCK_DGRAM);
            ksock_put(s);
        }
    }
    EXPECT(ksock_create_ping(COSMO_AF_INET6, IPPROTO_ICMP, 7, &s) == -EPROTONOSUPPORT);
    g_pings = 1;
    g_cred = (struct credentials){ .euid = 0, .privs = ~0u };
}

/* Raw sockets: each family's own ICMP and no other, names, and the filter that no other kind has. */
static void test_raw_kind(void)
{
    g_policy = 0;
    g_thread.io_nonblock = true;
    struct socket *four = NULL, *six = NULL, *none = NULL, *u = made(COSMO_SOCK_DGRAM);
    g_cred.privs = 0;
    EXPECT(ksock_create_raw(COSMO_AF_INET6, IPPROTO_ICMPV6, 0, &none) == -EPERM);
    g_cred.privs = ~0u;
    EXPECT(ksock_create_raw(COSMO_AF_INET6, IPPROTO_ICMP, 0, &none) == -EPROTONOSUPPORT);
    EXPECT(ksock_create_raw(COSMO_AF_INET, IPPROTO_ICMPV6, 0, &none) == -EPROTONOSUPPORT);
    EXPECT(ksock_create_raw(COSMO_AF_INET6, 255, 0, &none) == -EPROTONOSUPPORT && none == NULL);
    EXPECT(ksock_create_raw(COSMO_AF_INET, IPPROTO_ICMP, 0, &four) == 0);
    EXPECT(ksock_create_raw(COSMO_AF_INET6, IPPROTO_ICMPV6, 0, &six) == 0);
    int64_t only = 9;   /* its protocol stands where another's port does: too late, and never a panic */
    EXPECT(ksock_setopt(six, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, 0) == -EINVAL);
    EXPECT(ksock_getopt(six, COSMO_IPPROTO_IPV6, COSMO_IPV6_V6ONLY, &only) == 0 && only == 0);
    EXPECT(four->raw->proto == IPPROTO_ICMP && six->raw->proto == IPPROTO_ICMPV6);

    const struct netaddr us = { .family = COSMO_AF_INET, .v4 = A(10, 0, 2, 15) }, any = { .family = COSMO_AF_INET };
    const struct netaddr them6 = { .family = COSMO_AF_INET6, .v6 = { { 0x20, 1, [15] = 1 } } };
    struct netaddr name;
    EXPECT(ksock_getsockname(four, &name) == 0 && name.family == COSMO_AF_INET && name.v4 == 0 && name.port == 0);
    EXPECT(ksock_bind(four, &us) == 0 && ksock_getsockname(four, &name) == 0 && name.v4 == us.v4);
    EXPECT(ksock_bind(four, &them6) == -EAFNOSUPPORT && ksock_connect(six, &us) == -EAFNOSUPPORT);
    EXPECT(ksock_getpeername(six, &name) == -ENOTCONN && ksock_sendto(six, "12345678", 8, NULL) == -EDESTADDRREQ);
    EXPECT(ksock_connect(six, &them6) == 0 && ksock_getpeername(six, &name) == 0 && memcmp(&name.v6, &them6.v6, 16) == 0);
    EXPECT(ksock_sendto(six, "12345678", 8, NULL) == 8);
    EXPECT(ksock_connect(four, &us) == 0 && ksock_connect(four, &any) == 0 && ksock_getpeername(four, &name) == -ENOTCONN);

    uint32_t words[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, back[8];
    EXPECT(ksock_raw_filter(six, true, words) == 0 && ksock_raw_filter(six, false, back) == 0);
    EXPECT(memcmp(words, back, sizeof(words)) == 0 && ksock_raw_filter(u, true, words) == -ENOPROTOOPT);
    ksock_put(four);
    ksock_put(six);
    ksock_put(u);
}

static const struct host_test tests[] = {
    { "socket digest", test_digest },
    { "no way to a peer", test_no_way },
    { "socket flags", test_flags },
    { "socket limits", test_limits },
    { "socket dual", test_dual },
    { "socket late wake", test_late_wake },
    { "socket told", test_told },
    { "socket raw", test_raw_kind },
    { "socket pings", test_pings },
    { "socket dialled", test_dialled },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
