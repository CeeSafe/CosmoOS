/*
 * test_raw.c - Raw ICMP sockets (kernel-services/network/raw.c) on the host:
 * roadmap 2.0 SA6. A digest over seeded histories, recorded from the C, of up
 * to forty raw sockets, more than delivery's batch of sixteen:
 *
 *   - pcbs made (kzalloc failing) for ICMP and for another protocol, and
 *     freed with messages queued;
 *   - messages out: with no address, the wrong family, the unspecified
 *     address, past 65,515 bytes, with no source, past a cluster, with
 *     allocations failing and the output refusing;
 *   - ICMP messages in, one copy for each raw ICMP socket in id order, in
 *     batches: with options in the IPv4 header, split across mbufs, copies
 *     and prepends failing, sockets being released, queues full;
 *   - messages read, and the statistics.
 *
 * And one at a time, what the C did not have: sockets of ICMPv6 beside those of ICMP, with its checksum over the
 * addresses filled in; a socket bound, connected and both; and the types one does not want.
 *
 * mbuf.c is real; the IP output and the sockets are stubs that fold each call
 * into the digest. Every mbuf and pcb is freed, every wake reference given
 * back and no lock held at the end.
 *
 * RAW_BENCH=1 times an echo reply delivered to four sockets, and a message sent.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/net/inet.h>
#include <kernel/net/ip.h>
#include <kernel/net/raw.h>
#include <kernel/socket.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The digest of the C (raw.c, 2026-11-03), which the CeeSafe port gives. */
#define RAW_DIGEST 0x51770db96e3ebf5eull
#define ROUNDS 20000u
#define SEED 0xC05F5FA2026B0018ull
#define NSOCK 40u

static uint64_t g_rng, g_digest;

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

static bool g_benching;

static void note(uint32_t which, uint64_t value)
{
    if (g_benching)
        return;
    mix32(0x5d00u + which);
    mix64(value);
}

/* mbuf.c's caches and kzalloc over malloc; an allocation fails when g_fail_in counts down to it. */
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
    if (fail_now())
        return NULL;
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
    void *p = malloc(size);
    memset(p, 0x6b, size);   /* kzalloc must zero it: show it if it does not */
    memset(p, 0, size);
    return p;
}

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- the stubs ---- */

static uint64_t g_policy;

static bool refuses(unsigned bit) { return (g_policy >> bit) & 1; }

#define A(a, b, c, d) IPV4_ADDR(a, b, c, d)

uint32_t ipv4_source_for(uint32_t net, uint32_t dst)
{
    EXPECT(net == 0);
    note(1, dst);
    return refuses(0) ? 0 : A(10, 0, 2, 15);
}

static int g_out_rc;
static uint32_t g_out_from;

int ipv4_output(struct mbuf *m, uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl)
{
    g_out_from = src;
    if (!g_benching) {
        uint8_t bytes[96];
        uint32_t n = m_length(m);
        uint32_t take = n < sizeof(bytes) ? n : (uint32_t)sizeof(bytes);
        m_copydata(m, 0, take, bytes);
        note(2, ((uint64_t)src << 32) | dst);
        note(3, ((uint64_t)n << 16) | ((uint64_t)proto << 8) | ttl);
        mix32(m->pkt.len);
        mix(bytes, take);
    }
    m_freem(m);
    return g_out_rc;
}

/* This machine is 10.0.2.15 and fd00::15. */
static const struct in6_addr OURS6 = { { 0xfd, [15] = 0x15 } }, THEIRS6 = { { 0xfd, [15] = 2 } }, NOBODY6;
bool netif_owns_ipv4(uint32_t net, uint32_t ip) { EXPECT(net == 0); return ip == A(10, 0, 2, 15); }
bool netif_owns_ipv6(uint32_t net, const struct in6_addr *ip) { EXPECT(net == 0); return memcmp(ip, &OURS6, sizeof(OURS6)) == 0; }

static bool g_no_way6;
static uint8_t g_sent6[4096];
static uint32_t g_sent6_len;
static struct in6_addr g_sent6_from, g_sent6_to;
static uint8_t g_sent6_proto;

void ipv6_source_for(uint32_t net, const struct in6_addr *dst, struct in6_addr *src)
{
    EXPECT(net == 0);
    (void)dst;
    *src = g_no_way6 ? NOBODY6 : OURS6;
}

int ipv6_output(struct mbuf *m, const struct in6_addr *src, const struct in6_addr *dst, uint8_t proto, uint8_t hoplimit)
{
    EXPECT(hoplimit == 64 && m->pkt.len == m_length(m) && m->pkt.len <= sizeof(g_sent6));
    g_sent6_len = m->pkt.len;
    m_copydata(m, 0, g_sent6_len, g_sent6);
    g_sent6_from = *src;
    g_sent6_to = *dst;
    g_sent6_proto = proto;
    m_freem(m);
    return 0;
}

static struct socket g_socks[NSOCK];
static struct raw_pcb *g_pcbs[NSOCK];
static bool g_dying[NSOCK];
static long g_wake_refs;

static unsigned sock_index(const struct socket *s) { return (unsigned)(s - g_socks); }

struct socket *sock_wake_ref(struct socket *s)
{
    if (s == NULL) {
        note(4, NSOCK);
        return NULL;
    }
    unsigned i = sock_index(s);
    note(4, ((uint64_t)g_dying[i] << 8) | i);
    if (g_dying[i])
        return NULL;
    g_wake_refs++;
    return s;
}

void sock_wake_unref(struct socket *s)
{
    note(5, sock_index(s));
    g_wake_refs--;
}

void sock_wake(struct socket *s) { note(6, sock_index(s)); }

/* ---- the histories ---- */

static void op_new(void)
{
    unsigned i = (unsigned)(next() % NSOCK);
    if (g_pcbs[i] != NULL)
        return;
    uint8_t proto = next() % 4 == 0 ? IPPROTO_UDP : IPPROTO_ICMP;
    g_socks[i].raw = NULL;
    g_fail_in = next() % 8 == 0 ? 0 : -1;
    struct raw_pcb *p = raw_pcb_new(&g_socks[i], proto);
    g_fail_in = -1;
    note(10, ((uint64_t)(p != NULL) << 32) | ((uint64_t)proto << 8) | i);
    if (p == NULL)
        return;
    EXPECT(g_socks[i].raw == p);
    EXPECT(p->sock == &g_socks[i]);
    mix64(p->id);
    mix32(p->proto);
    g_pcbs[i] = p;
}

static void op_free(void)
{
    unsigned i = (unsigned)(next() % NSOCK);
    raw_pcb_free(g_pcbs[i]);   /* NULL too */
    g_pcbs[i] = NULL;
    note(11, i);
}

static uint8_t g_data[4096];

static void op_send(void)
{
    unsigned i = (unsigned)(next() % NSOCK);
    if (g_pcbs[i] == NULL)
        return;
    struct netaddr to;
    memset(&to, 0, sizeof(to));
    to.family = next() % 8 == 0 ? COSMO_AF_INET6 : COSMO_AF_INET;
    to.v4 = next() % 8 == 0 ? 0 : A(10, 0, 2, (uint8_t)(1 + next() % 9));
    size_t len;
    switch (next() % 8) {
    case 0: len = 65535 - 20 + next() % 2; break;   /* the largest, and one past it */
    case 1: len = sizeof(g_data); break;
    case 2: len = 0; break;
    default: len = 8 + next() % 120; break;
    }
    if (len > sizeof(g_data) && len <= 65535 - 20)
        len = sizeof(g_data);   /* only the size check needs the real 65,515 */
    for (size_t k = 0; k < len && k < 64; k++)
        g_data[k] = (uint8_t)next();
    g_policy = next();
    g_out_rc = refuses(1) ? -ENOBUFS : 0;
    g_fail_in = next() % 8 == 0 ? (int)(next() % 3) : -1;
    int rc = raw_sendto(g_pcbs[i], g_data, len, next() % 16 == 0 ? NULL : &to);
    g_fail_in = -1;
    note(12, ((uint64_t)i << 32) | (uint32_t)rc);
}

static void op_recv(void)
{
    unsigned i = (unsigned)(next() % NSOCK);
    if (g_pcbs[i] == NULL)
        return;
    struct mbuf *m = raw_recv(g_pcbs[i]);
    if (m == NULL) {
        note(13, i);
        return;
    }
    uint8_t bytes[96];
    uint32_t n = m_length(m);
    uint32_t take = n < sizeof(bytes) ? n : (uint32_t)sizeof(bytes);
    m_copydata(m, 0, take, bytes);
    note(14, ((uint64_t)i << 32) | n);
    mix32(m->pkt.len);
    mix(&m->pkt.src, sizeof(m->pkt.src));
    mix(bytes, take);
    m_freem(m);
}

/* An mbuf holding `bytes`, sometimes split across two (the tail at the end of the chain). */
static struct mbuf *packet(const uint8_t *bytes, uint32_t len)
{
    struct mbuf *m = next() % 2 ? m_getcl() : m_get();
    EXPECT(m != NULL);
    m->flags |= M_PKTHDR;
    uint32_t split = len > 1 && next() % 4 == 0 ? (uint32_t)(1 + next() % (len - 1)) : len;
    m_append(m, bytes, split);
    if (split < len) {
        struct mbuf *tail = m_getcl();
        EXPECT(tail != NULL);
        memcpy(tail->data, bytes + split, len - split);
        tail->len = len - split;
        struct mbuf *last = m;
        while (last->next != NULL)
            last = last->next;
        last->next = tail;
        m->pkt.len = len;
    }
    return m;
}

static void op_input(void)
{
    uint8_t ip4b[60];
    unsigned ihl = next() % 4 == 0 ? 20 + 4 * (unsigned)(next() % 11) : 20;
    for (unsigned k = 0; k < ihl; k++)
        ip4b[k] = (uint8_t)next();
    struct ipv4_hdr *iph = (struct ipv4_hdr *)ip4b;
    iph->vhl = (uint8_t)(0x40 | ihl / 4);
    iph->proto = IPPROTO_ICMP;
    static uint8_t msg[1600];
    uint32_t len = next() % 8 == 0 ? 1200 + (uint32_t)(next() % 400) : 8 + (uint32_t)(next() % 120);
    for (uint32_t k = 0; k < len; k++)
        msg[k] = (uint8_t)next();
    struct mbuf *m = packet(msg, len);
    for (unsigned i = 0; i < NSOCK; i++)
        g_dying[i] = next() % 8 == 0;
    g_fail_in = next() % 4 == 0 ? (int)(next() % 24) : -1;
    note(15, ((uint64_t)ihl << 32) | len);
    raw_icmp_input(m, iph);
    g_fail_in = -1;
    for (unsigned i = 0; i < NSOCK; i++)
        g_dying[i] = false;
    /* Not consumed or changed (N31). */
    EXPECT(m_length(m) == len && m->pkt.len == len);
    uint8_t check[1600];
    m_copydata(m, 0, len, check);
    EXPECT(memcmp(check, msg, len) == 0);
    m_freem(m);
}

static void op_stats(void)
{
    struct raw_stats s;
    memset(&s, 0x33, sizeof(s));
    raw_get_stats(&s);
    mix(&s, sizeof(s));
}

static void setup(void)
{
    static bool done;
    if (!done) {
        mbuf_init();
        done = true;
    }
}

static void teardown(void)
{
    for (unsigned i = 0; i < NSOCK; i++) {
        raw_pcb_free(g_pcbs[i]);
        g_pcbs[i] = NULL;
    }
}

static void test_digest(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    setup();
    for (unsigned r = 0; r < ROUNDS; r++) {
        g_policy = 0;
        g_out_rc = 0;
        uint64_t k = next() % 32;
        if (k < 6)
            op_new();
        else if (k < 8)
            op_free();
        else if (k < 13)
            op_send();
        else if (k < 22)
            op_recv();
        else if (k < 31)
            op_input();
        else
            op_stats();
        EXPECT(harness_locks_held() == 0);
    }
    op_stats();
    teardown();
    printf("  raw digest 0x%016llx over %u rounds\n", (unsigned long long)g_digest, ROUNDS);
    EXPECT(g_digest == RAW_DIGEST);
    EXPECT(g_live == 0);
    EXPECT(g_wake_refs == 0);
}

/* RAW_BENCH=1: the median of nine runs, 100,000 messages each. */
static double ns_since(const struct timespec *t0)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (double)(t1.tv_sec - t0->tv_sec) * 1e9 + (double)(t1.tv_nsec - t0->tv_nsec);
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void raw_bench(void)
{
    g_rng = SEED;
    setup();
    g_benching = true;
    g_policy = 0;
    g_out_rc = 0;
    for (unsigned i = 0; i < 4; i++)
        g_pcbs[i] = raw_pcb_new(&g_socks[i], IPPROTO_ICMP);
    uint8_t ip4b[20] = { 0x45 };
    struct ipv4_hdr *iph = (struct ipv4_hdr *)ip4b;
    iph->proto = IPPROTO_ICMP;
    iph->src = A(10, 0, 2, 7);
    uint8_t reply[64] = { 0 };
    double in[9], out[9];
    for (unsigned t = 0; t < 9; t++) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned i = 0; i < 100000; i++) {
            struct mbuf *m = m_getcl();
            m_append(m, reply, sizeof(reply));
            raw_icmp_input(m, iph);
            m_freem(m);
            for (unsigned k = 0; k < 4; k++)
                m_freem(raw_recv(g_pcbs[k]));
        }
        in[t] = ns_since(&t0) / 100000;
        struct netaddr to = { .family = COSMO_AF_INET, .v4 = A(10, 0, 2, 7) };
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned i = 0; i < 100000; i++)
            (void)raw_sendto(g_pcbs[0], reply, sizeof(reply), &to);
        out[t] = ns_since(&t0) / 100000;
    }
    qsort(in, 9, sizeof(double), cmp_double);
    qsort(out, 9, sizeof(double), cmp_double);
    teardown();
    g_benching = false;
    printf("  bench raw_icmp_input (64 bytes, four sockets) %.1f ns, raw_sendto (64 bytes) %.1f ns\n", in[4], out[4]);
}

/* ---- ICMPv6, names and filters, one thing at a time ---- */

/* raw.cee's for socket.cee: no C calls them. */
int raw_set_name(struct raw_pcb *pcb, bool peer, const struct netaddr *a);
bool raw_get_name(struct raw_pcb *pcb, bool peer, struct netaddr *out);
void raw_filter(struct raw_pcb *pcb, bool set, uint32_t *words);

static struct raw_pcb *made(unsigned i, uint8_t proto)
{
    g_policy = 0;
    g_out_rc = 0;
    g_fail_in = -1;
    EXPECT(g_pcbs[i] == NULL);
    g_pcbs[i] = raw_pcb_new(&g_socks[i], proto);
    EXPECT(g_pcbs[i] != NULL);
    return g_pcbs[i];
}

static struct netaddr at4(uint32_t v4) { return (struct netaddr){ .family = COSMO_AF_INET, .v4 = v4 }; }
static struct netaddr at6(const struct in6_addr *a) { return (struct netaddr){ .family = COSMO_AF_INET6, .v6 = *a }; }

/* The sum of RFC 8200, 8.1, from its words: 0xffff over a message with a right checksum in it. */
static uint32_t whole_sum(const struct in6_addr *src, const struct in6_addr *dst, const uint8_t *msg, uint32_t len)
{
    uint64_t sum = len + IPPROTO_ICMPV6;
    for (unsigned k = 0; k < 16; k += 2)
        sum += (uint32_t)(src->s6_addr[k] << 8 | src->s6_addr[k + 1]) + (uint32_t)(dst->s6_addr[k] << 8 | dst->s6_addr[k + 1]);
    for (uint32_t k = 0; k < len; k++)
        sum += k % 2 ? msg[k] : (uint32_t)msg[k] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint32_t)sum;
}

/* A message of `type` from `src` to `dst` arrives. */
static void arrives6(uint8_t type, const struct in6_addr *src, const struct in6_addr *dst)
{
    uint8_t msg[40] = { type, 0, 0xab, 0xcd };
    struct ipv6_hdr h;
    memset(&h, 0, sizeof(h));
    h.vtcfl = htonl(6u << 28 | 0x5au << 20 | 0x12345);
    h.hoplimit = 63;
    h.src = *src;
    h.dst = *dst;
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL && m_append(m, msg, sizeof(msg)) == 0);
    raw_icmp6_input(m, &h);
    EXPECT(m_length(m) == sizeof(msg));   /* not consumed (N31) */
    m_freem(m);
}

static void arrives4(uint8_t type, uint32_t src, uint32_t dst)
{
    uint8_t msg[40] = { type, 0, 0xab, 0xcd };
    struct ipv4_hdr h;
    memset(&h, 0, sizeof(h));
    h.vhl = 0x45;
    h.proto = IPPROTO_ICMP;
    h.src = src;
    h.dst = dst;
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL && m_append(m, msg, sizeof(msg)) == 0);
    raw_icmp_input(m, &h);
    m_freem(m);
}

/* How many messages wait at a socket, taken off. */
static unsigned waiting(unsigned i)
{
    unsigned n = 0;
    for (struct mbuf *m; (m = raw_recv(g_pcbs[i])) != NULL; n++)
        m_freem(m);
    return n;
}

static void test_six(void)
{
    setup();
    struct raw_pcb *six = made(0, IPPROTO_ICMPV6);
    made(1, IPPROTO_ICMP);
    const struct netaddr to = at6(&THEIRS6), to4 = at4(A(10, 0, 2, 2)), none = at6(&NOBODY6);

    /* The checksum is ours to fill in, whatever stood there: lengths odd and even, past one mbuf too. */
    static const uint32_t lens[] = { 8, 9, 64, 65, 1499, 4000 };
    for (unsigned k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
        uint8_t msg[4000];
        for (uint32_t b = 0; b < lens[k]; b++)
            msg[b] = (uint8_t)(b * 7 + k);
        msg[0] = 128;
        EXPECT(raw_sendto(six, msg, lens[k], &to) == 0);
        EXPECT(g_sent6_proto == IPPROTO_ICMPV6 && g_sent6_len == lens[k]);
        EXPECT(memcmp(&g_sent6_from, &OURS6, 16) == 0 && memcmp(&g_sent6_to, &THEIRS6, 16) == 0);
        EXPECT(whole_sum(&OURS6, &THEIRS6, g_sent6, lens[k]) == 0xffff);
        EXPECT(memcmp(g_sent6, msg, 2) == 0 && memcmp(g_sent6 + 4, msg + 4, lens[k] - 4) == 0);
    }
    uint8_t echo[8] = { 128 };
    EXPECT(raw_sendto(six, echo, 7, &to) == -EINVAL);   /* no room for one */
    EXPECT(raw_sendto(six, echo, 8, &to4) == -EAFNOSUPPORT && raw_sendto(g_pcbs[1], echo, 8, &to) == -EAFNOSUPPORT);
    EXPECT(raw_sendto(six, echo, 8, &none) == -EINVAL && raw_sendto(six, echo, 8, NULL) == -EDESTADDRREQ);
    EXPECT(raw_sendto(six, g_data, 65536, &to) == -EMSGSIZE);
    g_no_way6 = true;
    EXPECT(raw_sendto(six, echo, 8, &to) == -ENETUNREACH);
    g_no_way6 = false;

    /* Each protocol's messages to its own sockets; no header in front of these, and what the header said beside. */
    arrives6(129, &THEIRS6, &OURS6);
    EXPECT(waiting(1) == 0);
    struct mbuf *m = raw_recv(six);
    uint8_t got[64] = { 0 };
    EXPECT(m != NULL && m_length(m) == 40);
    m_copydata(m, 0, 40, got);
    EXPECT(got[0] == 129 && got[2] == 0xab && got[3] == 0xcd);
    EXPECT(m->pkt.src.family == COSMO_AF_INET6 && memcmp(&m->pkt.src.v6, &THEIRS6, 16) == 0);
    EXPECT(m->pkt.dst.family == COSMO_AF_INET6 && memcmp(&m->pkt.dst.v6, &OURS6, 16) == 0);
    EXPECT(m->pkt.hops == 63 && m->pkt.tos == 0x5a);
    m_freem(m);
    arrives4(0, A(10, 0, 2, 2), A(10, 0, 2, 15));
    EXPECT(waiting(0) == 0 && waiting(1) == 1);
    teardown();
    EXPECT(g_live == 0 && g_wake_refs == 0 && harness_locks_held() == 0);
}

static void test_names(void)
{
    setup();
    struct raw_pcb *p = made(0, IPPROTO_ICMP), *six = made(1, IPPROTO_ICMPV6);
    const struct netaddr us = at4(A(10, 0, 2, 15)), them = at4(A(10, 0, 2, 2)), any = at4(0);
    const struct netaddr us6 = at6(&OURS6), them6 = at6(&THEIRS6), any6 = at6(&NOBODY6);
    struct netaddr name;
    EXPECT(!raw_get_name(p, false, &name) && name.family == COSMO_AF_INET && !raw_get_name(six, true, &name));
    EXPECT(name.family == COSMO_AF_INET6);
    /* To be bound to an address it has to be ours; to be connected to one, not. */
    EXPECT(raw_set_name(p, false, &them) == -EADDRNOTAVAIL && raw_set_name(six, false, &them6) == -EADDRNOTAVAIL);
    EXPECT(raw_set_name(p, false, &us6) == -EAFNOSUPPORT && raw_set_name(six, true, &them) == -EAFNOSUPPORT);
    EXPECT(!raw_get_name(p, false, &name));
    EXPECT(raw_set_name(p, false, &us) == 0 && raw_set_name(six, false, &us6) == 0);
    EXPECT(raw_get_name(p, false, &name) && name.v4 == us.v4);
    EXPECT(raw_get_name(six, false, &name) && memcmp(&name.v6, &OURS6, 16) == 0 && !raw_get_name(six, true, &name));

    /* Bound: only what was sent to that address. */
    arrives4(0, them.v4, us.v4);
    arrives4(0, them.v4, A(224, 0, 0, 1));
    arrives6(129, &THEIRS6, &OURS6);
    arrives6(129, &THEIRS6, &(struct in6_addr){ { 0xff, 2, [15] = 1 } });
    EXPECT(waiting(0) == 1 && waiting(1) == 1);
    /* Connected too: only what the other sent. */
    EXPECT(raw_set_name(p, true, &them) == 0 && raw_set_name(six, true, &them6) == 0);
    arrives4(0, them.v4, us.v4);
    arrives4(0, A(10, 0, 2, 3), us.v4);
    arrives6(129, &THEIRS6, &OURS6);
    arrives6(129, &OURS6, &OURS6);
    EXPECT(waiting(0) == 1 && waiting(1) == 1);
    /* Sending with nobody named goes there, and to another still can. */
    uint8_t echo[8] = { 128 };
    EXPECT(raw_sendto(six, echo, 8, NULL) == 0 && memcmp(&g_sent6_to, &THEIRS6, 16) == 0);
    EXPECT(raw_sendto(six, echo, 8, &us6) == 0 && memcmp(&g_sent6_to, &OURS6, 16) == 0);
    EXPECT(raw_sendto(p, echo, 8, NULL) == 0);
    /* A bound socket sends from its address, also where nothing else suits the way. */
    g_no_way6 = true;
    EXPECT(raw_sendto(six, echo, 8, NULL) == 0 && memcmp(&g_sent6_from, &OURS6, 16) == 0);
    g_no_way6 = false;
    g_policy = 1;   /* ipv4_source_for has none */
    EXPECT(raw_sendto(p, echo, 8, NULL) == 0);
    g_policy = 0;
    /* And neither again. */
    EXPECT(raw_set_name(p, true, &any) == 0 && raw_set_name(p, false, &any) == 0);
    EXPECT(raw_set_name(six, true, &any6) == 0 && raw_set_name(six, false, &any6) == 0);
    /* IP_MULTICAST_IF's address is for a group alone, and for a socket that is bound to none. */
    const struct netaddr all = at4(A(224, 0, 0, 1));
    p->use.group = A(10, 9, 9, 9);
    EXPECT(raw_sendto(p, echo, 8, &all) == 0 && g_out_from == A(10, 9, 9, 9));
    EXPECT(raw_sendto(p, echo, 8, &them) == 0 && g_out_from == A(10, 0, 2, 15));
    EXPECT(raw_set_name(p, false, &us) == 0 && raw_sendto(p, echo, 8, &all) == 0 && g_out_from == A(10, 0, 2, 15));
    EXPECT(raw_set_name(p, false, &any) == 0);
    p->use.group = 0;
    EXPECT(raw_sendto(p, echo, 8, NULL) == -EDESTADDRREQ && !raw_get_name(six, true, &name));
    arrives4(0, A(10, 0, 2, 3), A(224, 0, 0, 1));
    arrives6(129, &OURS6, &(struct in6_addr){ { 0xff, 2, [15] = 1 } });
    EXPECT(waiting(0) == 1 && waiting(1) == 1);
    teardown();
    EXPECT(g_live == 0 && g_wake_refs == 0 && harness_locks_held() == 0);
}

static void test_filters(void)
{
    setup();
    struct raw_pcb *six = made(0, IPPROTO_ICMPV6);
    made(1, IPPROTO_ICMPV6);
    uint32_t f[8], back[8];
    raw_filter(six, false, back);
    for (unsigned k = 0; k < 8; k++)
        EXPECT(back[k] == 0);
    /* What ping6 asks for: replies alone. */
    memset(f, 0xff, sizeof(f));
    f[129 / 32] &= ~(1u << 129 % 32);
    raw_filter(six, true, f);
    raw_filter(six, false, back);
    EXPECT(memcmp(f, back, sizeof(f)) == 0);
    for (unsigned type = 0; type < 256; type++) {
        arrives6((uint8_t)type, &THEIRS6, &OURS6);
        EXPECT(waiting(0) == (type == 129) && waiting(1) == 1);
    }
    /* Each type alone. */
    for (unsigned type = 0; type < 256; type++) {
        memset(f, 0, sizeof(f));
        f[type / 32] = 1u << type % 32;
        raw_filter(six, true, f);
        arrives6((uint8_t)type, &THEIRS6, &OURS6);
        arrives6((uint8_t)(type ^ 32), &THEIRS6, &OURS6);
        arrives6((uint8_t)(type ^ 1), &THEIRS6, &OURS6);
        EXPECT(waiting(0) == 2 && waiting(1) == 3);
    }
    teardown();
    EXPECT(g_live == 0 && g_wake_refs == 0 && harness_locks_held() == 0);
}

/* Ping sockets have an identifier each, odd and not 0, as long as there are not too many; then there is no socket. */
struct raw_pcb *raw_ping_new(struct socket *sock, uint8_t proto);
static void test_pings(void)
{
    enum { MANY = 1024 };
    static struct socket socks[MANY + 2];
    static uint8_t had[65536];
    setup();
    for (unsigned round = 0; round < 40; round++) { /* the ids go on, so it starts at all of them */
        memset(had, 0, sizeof(had));
        for (unsigned i = 0; i < MANY; i++) {
            struct raw_pcb *p = raw_ping_new(&socks[i], IPPROTO_ICMP);
            EXPECT(p != NULL && socks[i].raw == p && p->local.port % 2 == 1 && had[p->local.port]++ == 0);
        }
        long live = g_live;
        EXPECT(raw_ping_new(&socks[MANY], IPPROTO_ICMP) == NULL && socks[MANY].raw == NULL && g_live == live);
        struct raw_pcb *six = raw_ping_new(&socks[MANY], IPPROTO_ICMPV6), *raw = raw_pcb_new(&socks[MANY + 1], IPPROTO_ICMP);
        EXPECT(six != NULL && raw != NULL && raw->local.port == 0); /* others are counted for themselves */
        raw_pcb_free(six), raw_pcb_free(raw);
        raw_pcb_free(socks[round].raw);
        struct netaddr a = at4(0);
        a.port = socks[MANY - 1].raw->local.port;
        EXPECT(raw_set_name(socks[MANY - 2].raw, false, &a) == -EADDRINUSE);
        EXPECT((socks[round].raw = raw_ping_new(&socks[round], IPPROTO_ICMP)) != NULL);
        for (unsigned i = 0; i < MANY; i++)
            raw_pcb_free(socks[i].raw);
    }
    EXPECT(g_live == 0 && harness_locks_held() == 0);
}

static const struct host_test tests[] = {
    { "raw digest", test_digest },
    { "raw ICMPv6", test_six },
    { "raw names", test_names },
    { "raw filters", test_filters },
    { "raw pings", test_pings },
};

int main(void)
{
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    if (getenv("RAW_BENCH") != NULL)
        raw_bench();
    return rc;
}
