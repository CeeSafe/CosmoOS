/*
 * test_ipv6.c - IPv6 input and output and ICMPv6 (kernel-services/network/
 * ipv6.c) on the host: roadmap 2.0 SA6. A digest over seeded histories,
 * recorded from the C, of a loopback and an Ethernet interface: datagrams in
 * (well-formed or not, every next header, padded, short, split across two
 * mbufs, with m_pullup's allocation failing; to us, to all-nodes, to our
 * solicited-node group or another group, to another host; from a loopback or
 * our own address; ICMPv6 with a good or a bad checksum, echoes that are
 * answered or rate-limited, solicitations and advertisements with and without
 * the hop limit ND requires), datagrams out (to the loopback, to our own
 * address, link-local and multicast, unroutable; from a given, an unspecified
 * or no source; up to and past the MTU; with checksum offload; through ND's
 * answers: resolved, pending, refused; with and without the headroom the
 * header needs), the routing and source choices, and the statistics.
 *
 * Then, by hand: the firewall's chains; the extension headers; the errors sent
 * and received; path MTU discovery; fragments in and out.
 *
 * mbuf.c, the checksum, ipfrag.cee and netparse are real; the interface registry, ND,
 * UDP, TCP, the transmits and the rate limit are stubs that fold each call
 * into the digest. Every mbuf is freed and every interface reference given
 * back at the end.
 *
 * IPV6_BENCH=1 times an echo answered and a datagram sent.
 */

#include "harness.h"

#include <kernel/net/netinfo.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/net/cksum.h>
#include <kernel/net/ether.h>
#include <kernel/net/fw.h>
#include <kernel/net/fw6_types.h>
#include <kernel/net/ip.h>
#include <kernel/net/ipfrag_types.h>
#include <kernel/net/tcp.h>
#include <kernel/net/udp.h>
#include <kernel/netif.h>
#include <kernel/object.h>
#include <kernel/random.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The digest. The C's (ipv6.c, 2026-11-03) was 0x58f5b59e3be23bcc. On 2026-12-23 it became 0x8692ba70ca80d5c4 (a
 * packet's marks go with its start: test_mbuf.c, "mbuf marks"), 0x58c7d4be001a281c (a multicast source and a mapped
 * address are refused), 0x4802dbfb507f65b1 (extension headers are read, errors sent and taken, and datagrams cut), and
 * this (raw sockets are given each message: the call noted, it is the one before otherwise). With those
 * switched off again it still gives the ones before. */
#define IPV6_DIGEST 0xdc3f473db3851630ull
#define ROUNDS 20000u
#define SEED 0xC05F5FA2026B0011ull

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

/* A call to a stub: which, and a value. */
static void note(uint32_t which, uint64_t value)
{
    if (g_benching)
        return;
    mix32(0x5a00u + which);
    mix64(value);
}

/* mbuf.c's caches, over malloc; an allocation fails when g_fail_in counts down to it. */
static int g_fail_in = -1;
static long g_live;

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
    if (g_fail_in >= 0 && g_fail_in-- == 0)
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

/* ---- the kernel services ipv6.c calls ---- */

static struct netif g_lo, g_eth;
static struct netif *g_default;   /* netif_default's answer: g_eth, or NULL now and then */
static long g_refs[2];

static unsigned nif_index(const struct netif *nif) { return nif == &g_lo ? 0 : 1; }

void kobject_get(struct kobject *obj) { g_refs[nif_index(container_of(obj, struct netif, obj))]++; }
void kobject_put(struct kobject *obj) { g_refs[nif_index(container_of(obj, struct netif, obj))]--; }

struct netif *netif_loopback(uint32_t net)
{
    EXPECT(net == 0);
    netif_get(&g_lo);
    return &g_lo;
}

struct netif *netif_default(uint32_t net)
{
    EXPECT(net == 0);
    if (g_default != NULL)
        netif_get(g_default);
    return g_default;
}

bool netif_owns_ipv6(uint32_t net, const struct in6_addr *a)
{
    EXPECT(net == 0);
    bool owns = memcmp(a, &g_eth.ip6_ll, 16) == 0;
    note(1, owns);
    return owns;
}

/* What went to a transport or out, whole, for the tests by hand (`which` as sent()'s). */
#define KEPT_MAX 50u
struct kept { uint32_t which, len; uint8_t bytes[2048]; };
static struct kept g_kept[KEPT_MAX];
static unsigned g_kept_n;
static bool g_keeping;

static struct mbuf *g_taken;     /* the last packet that went on: to a transport, or out */
static unsigned g_flags_seen;    /* and its flags */

/* What leaves: the interface, the bytes, the packet header's fields. */
static void sent(uint32_t which, const struct netif *nif, struct mbuf *m)
{
    g_taken = m;
    g_flags_seen = m->flags;
    if (g_keeping && g_kept_n < KEPT_MAX) {
        struct kept *k = &g_kept[g_kept_n++];
        k->which = which;
        k->len = m_length(m);
        EXPECT(k->len == m->pkt.len && m->nextpkt == NULL);
        m_copydata(m, 0, k->len < sizeof(k->bytes) ? k->len : (uint32_t)sizeof(k->bytes), k->bytes);
    }
    if (!g_benching) {
        uint8_t bytes[96];
        uint32_t n = m_length(m);
        uint32_t take = n < sizeof(bytes) ? n : (uint32_t)sizeof(bytes);
        m_copydata(m, 0, take, bytes);
        note(which, nif_index(nif));
        mix32(n);
        mix32(m->pkt.len);
        mix32(m->flags & (M_BCAST | M_MCAST));
        mix(&m->pkt.proto, sizeof(m->pkt.proto));
        mix(&m->pkt.csum_flags, sizeof(m->pkt.csum_flags));
        mix(&m->pkt.csum_start, sizeof(m->pkt.csum_start));
        mix(bytes, take);
    }
    m_freem(m);
}

static int g_tx_rc;

int netif_transmit(struct netif *nif, struct mbuf *m)
{
    sent(2, nif, m);
    return g_tx_rc;
}

int ether_output(struct netif *nif, struct mbuf *m, const uint8_t *dst, uint16_t type)
{
    if (!g_benching) {
        mix(dst, ETH_ALEN);
        mix32(type);
    }
    sent(3, nif, m);
    return g_tx_rc;
}

/* ND's answer: resolved (0, a MAC), pending (it keeps the packet), or refused (it frees it). */
static int g_nd_answer;

int nd_resolve(struct netif *nif, const struct in6_addr *ip, uint8_t *mac, struct mbuf *m)
{
    note(4, nif_index(nif));
    if (!g_benching)
        mix(ip, 16);
    if (g_nd_answer == 0) {
        memset(mac, 0x42, ETH_ALEN);
        return 0;
    }
    while (m != NULL) {      /* a datagram's one packet, or its fragments */
        struct mbuf *rest = m->nextpkt;
        m->nextpkt = NULL;
        if (g_nd_answer == -EINPROGRESS)
            sent(5, nif, m);   /* parked: it is ND's now */
        else
            m_freem(m);
        m = rest;
    }
    return g_nd_answer;
}

/* Every message with a right checksum, before anything else is made of it; the first bytes are together. */
void raw_icmp6_input(const struct mbuf *m, const struct ipv6_hdr *ip6);
void raw_icmp6_input(const struct mbuf *m, const struct ipv6_hdr *ip6)
{
    EXPECT(m->len >= 8);
    note(23, m->pkt.len);
    if (!g_benching)
        mix(&ip6->src, 16);
}

void nd_input_ns(struct netif *nif, struct mbuf *m, const struct ipv6_hdr *ip6)
{
    if (!g_benching)
        mix(&ip6->src, 16);
    sent(6, nif, m);
}

void nd_input_na(struct netif *nif, struct mbuf *m, const struct ipv6_hdr *ip6)
{
    if (!g_benching)
        mix(&ip6->dst, 16);
    sent(7, nif, m);
}

uint64_t nd_pending_count(void) { return 7; }

void udp_input(struct netif *nif, struct mbuf *m, const struct ipv4_hdr *ip4, const struct ipv6_hdr *ip6)
{
    note(8, ip4 == NULL);
    if (!g_benching)
        mix(ip6, sizeof(*ip6));
    sent(9, nif, m);
}

void tcp_input(struct netif *nif, struct mbuf *m, const struct ipv4_hdr *ip4, const struct ipv6_hdr *ip6)
{
    note(10, ip4 == NULL);
    if (!g_benching)
        mix(ip6, sizeof(*ip6));
    sent(11, nif, m);
}

static bool g_rate_ok = true;

bool icmp_ratelimit_allow(void)
{
    note(12, g_rate_ok);
    return g_rate_ok;
}

static uint64_t g_now = 1000000000ull;
uint64_t clock_now_ns(void) { return g_now; }
uint64_t random_u64(void) { return 0x1122334455667788ull; }

/* addr6.cee (test_addr6.c): this host has the link-local addresses alone here. */
uint32_t addr6_route(uint32_t net, const struct in6_addr *dst, struct in6_addr *hop);
uint32_t addr6_route(uint32_t net, const struct in6_addr *dst, struct in6_addr *hop) { EXPECT(net == 0); (void)dst; (void)hop; return 0; }
bool addr6_source(uint32_t index, const struct in6_addr *dst, struct in6_addr *out);
bool addr6_source(uint32_t index, const struct in6_addr *dst, struct in6_addr *out)
{
    (void)index; (void)dst; (void)out;
    return false;
}
uint32_t addr6_link_mtu(uint32_t index);
uint32_t addr6_link_mtu(uint32_t index) { (void)index; return 0; }
bool addr6_solicited(uint32_t index, uint8_t a, uint8_t b, uint8_t c);
bool addr6_solicited(uint32_t index, uint8_t a, uint8_t b, uint8_t c)
{
    (void)index; (void)a; (void)b; (void)c;
    return false;
}
void addr6_input_advertisement(struct netif *nif, struct mbuf *m, const struct ipv6_hdr *ip6);
void addr6_input_advertisement(struct netif *nif, struct mbuf *m, const struct ipv6_hdr *ip6)
{
    (void)nif; (void)ip6;
    m_freem(m);
}
struct netif *netif_find_index(uint32_t net, unsigned index) { EXPECT(net == 0); EXPECT(index == 0); return NULL; }

/* TCP's and UDP's word on what an ICMPv6 error quotes: whether the flow is theirs. */
static bool g_flow_known;
static struct netaddr g_told_local, g_told_remote;
static uint32_t g_told_seq;
static int g_told, g_told_n;   /* the MTU or the error */

bool tcp_pmtu_notify(uint32_t net, const struct netaddr *local, const struct netaddr *remote, uint32_t seq, uint16_t mtu)
{
    EXPECT(net == 0);
    g_told_local = *local, g_told_remote = *remote, g_told_seq = seq, g_told = mtu, g_told_n++;
    return g_flow_known;
}

static uint32_t g_ended_seq;
bool tcp_error_notify(uint32_t net, const struct netaddr *local, const struct netaddr *remote, uint32_t seq, int err);
bool tcp_error_notify(uint32_t net, const struct netaddr *local, const struct netaddr *remote, uint32_t seq, int err)
{
    EXPECT(net == 0);
    g_told_local = *local, g_told_remote = *remote, g_ended_seq = seq, g_told = err, g_told_n++;
    return g_flow_known;
}

static struct net_info g_said;
static uint32_t g_said_at;

bool udp_error_notify(uint32_t net, const struct netaddr *local, const struct netaddr *remote, int err, struct net_info *what,
                      const struct mbuf *m, uint32_t at)
{
    EXPECT(net == 0);
    (void)m;
    g_said = *what, g_said_at = at;
    if (err == -EMSGSIZE)
        return false;   /* no news to most, and counted by nobody */
    g_told_local = *local, g_told_remote = *remote, g_told = err, g_told_n++;
    return g_flow_known;
}

bool udp_has_socket(uint32_t net, const struct netaddr *local, const struct netaddr *remote);
bool udp_has_socket(uint32_t net, const struct netaddr *local, const struct netaddr *remote)
{
    EXPECT(net == 0);
    g_told_local = *local, g_told_remote = *remote, g_told_n++;
    return g_flow_known;
}

/* The firewall's answers (fw.cee's own are test_fw.c's): ACCEPT, and no flow, throughout the digest. */
static uint32_t g_verdict = FW_ACCEPT;
static bool g_track;
static unsigned g_asked, g_recorded;   /* 1 INPUT, 2 host, 4 OUTPUT */
static struct in6_addr g_judged_src;
static uint8_t g_judged_proto;
static uint32_t g_judged_at;

uint32_t fw_input_verdict6(struct netif *nif, struct mbuf *m, const struct in6_addr *src, const struct in6_addr *dst,
                           uint8_t proto, uint32_t at)
{
    (void)nif; (void)m; (void)src; (void)dst;
    g_judged_proto = proto;
    g_judged_at = at;
    g_asked |= 1;
    return g_verdict;
}

uint32_t fw_host_verdict6(struct mbuf *m, const struct in6_addr *src, const struct in6_addr *dst, uint8_t proto,
                          uint32_t at)
{
    (void)m; (void)src; (void)dst;
    g_judged_proto = proto;
    g_judged_at = at;
    g_asked |= 2;
    return g_verdict;
}

uint32_t fw_output_verdict6(uint32_t flags, struct mbuf *m, const struct in6_addr *src, const struct in6_addr *dst,
                            uint8_t proto)
{
    (void)m; (void)dst; (void)proto;
    EXPECT((flags & NETIF_LOOPBACK) == 0);
    g_asked |= 4;
    g_judged_src = *src;
    return g_verdict;
}

bool fw_host_flow6_of(uint32_t flags, struct mbuf *m, const struct in6_addr *src, const struct in6_addr *dst,
                      uint8_t proto, struct fw_host_flow6 *f)
{
    (void)flags; (void)m; (void)src; (void)dst; (void)proto; (void)f;
    return g_track;
}

void fw_host_record6(uint32_t net, const struct fw_host_flow6 *f) { EXPECT(net == 0); (void)f; g_recorded++; }

/* ---- the histories ---- */

static const struct in6_addr g_all_nodes = { { 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 } };
static const struct in6_addr g_loopback = { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 } };

/* An address of one kind: ours, the loopback, all-nodes, our solicited-node group, another group, link-local, global,
 * unspecified. */
static struct in6_addr address(void)
{
    struct in6_addr a;
    for (unsigned i = 0; i < 16; i++)
        a.s6_addr[i] = (uint8_t)next();
    switch (next() % 9) {
    case 0: return g_eth.ip6_ll;
    case 1: return g_loopback;
    case 2: return g_all_nodes;
    case 3:
        memcpy(a.s6_addr, (const uint8_t[]){ 0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff }, 13);
        memcpy(a.s6_addr + 13, g_eth.ip6_ll.s6_addr + 13, 3);
        uint64_t near = next() % 6;
        if (near == 0)
            a.s6_addr[11] = 2;   /* almost: not the solicited-node prefix */
        else if (near == 1)
            a.s6_addr[13 + next() % 3] ^= 1;   /* another node's group: one of the last three bytes differs */
        return a;
    case 4: a.s6_addr[0] = 0xff; return a;
    case 5: a.s6_addr[0] = 0xfe; a.s6_addr[1] = 0x80; return a;
    case 6: memset(&a, 0, sizeof(a)); return a;
    default: a.s6_addr[0] = 0x20; return a;
    }
}

/* An mbuf holding `bytes`, in one buffer or split across two (at `at`, or anywhere when 0), with or without a
 * cluster's headroom. */
static struct mbuf *packet_at(const uint8_t *bytes, uint32_t len, uint32_t at)
{
    struct mbuf *m = next() % 2 ? m_getcl() : m_get();
    EXPECT(m != NULL);
    m->flags |= M_PKTHDR;
    uint32_t split = at != 0 && at < len ? at : len > 1 && next() % 4 == 0 ? (uint32_t)(1 + next() % (len - 1)) : len;
    m_append(m, bytes, split);
    if (split < len) {
        struct mbuf *tail = m_getcl();   /* room for the rest of a 200-byte datagram */
        EXPECT(tail != NULL);
        memcpy(tail->data, bytes + split, len - split);
        tail->len = len - split;
        struct mbuf *last = m;
        while (last->next != NULL)
            last = last->next;   /* m_append may have chained more than one mbuf already */
        last->next = tail;
        m->pkt.len = len;
    }
    return m;
}

static struct mbuf *packet(const uint8_t *bytes, uint32_t len) { return packet_at(bytes, len, 0); }

static void put16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

/* An ICMPv6 message's checksum over the pseudo-header, as a sender computes it. */
static void icmp_checksum(uint8_t *msg, uint32_t len, const struct in6_addr *src, const struct in6_addr *dst)
{
    msg[2] = msg[3] = 0;
    uint32_t sum = cksum_pseudo6(src, dst, IPPROTO_ICMPV6, len);
    uint16_t c = cksum_fold(cksum_partial(msg, len, sum));
    memcpy(msg + 2, &c, 2);
}

static void op_input(unsigned r)
{
    uint8_t d[200];
    uint32_t plen = (uint32_t)(next() % 120);
    for (unsigned i = 0; i < sizeof(d); i++)
        d[i] = (uint8_t)next();
    d[0] = (uint8_t)(next() % 16 == 0 ? next() : 0x60);
    d[1] = d[2] = d[3] = 0;
    uint64_t nk = next() % 8;
    d[6] = nk < 4 ? IPPROTO_ICMPV6 : nk < 5 ? IPPROTO_UDP : nk < 6 ? IPPROTO_TCP : (uint8_t)next();
    d[7] = next() % 4 ? 255 : (uint8_t)next();
    struct in6_addr src = address(), dst = address();
    memcpy(d + 8, &src, 16);
    memcpy(d + 24, &dst, 16);
    if (d[6] == IPPROTO_ICMPV6 && plen >= 8) {
        uint64_t t = next() % 6;
        d[40] = t < 2 ? ICMPV6_ECHO : t < 3 ? ICMPV6_NS : t < 4 ? ICMPV6_NA : (uint8_t)next();
        d[41] = 0;
        if (next() % 8)
            icmp_checksum(d + 40, plen, &src, &dst);
    }
    uint64_t lk = next() % 16;
    uint32_t pad = lk < 3 ? (uint32_t)(next() % 32) : 0;                  /* a padded frame */
    put16(d + 4, (uint16_t)(lk == 3 ? plen + 1 + next() % 8 : plen));    /* or a payload length that lies */
    uint32_t len = lk == 4 ? (uint32_t)(next() % 40) : 40 + plen + pad;  /* or a header cut short */
    if (len > sizeof(d))
        len = sizeof(d);
    bool icmp_split = r % 53 == 0 && d[6] == IPPROTO_ICMPV6 && plen >= 8;
    struct mbuf *m = packet_at(d, len, icmp_split ? 41 + (uint32_t)(next() % 7) : 0);   /* the ICMPv6 header across two */
    struct netif *nif = next() % 6 == 0 ? &g_lo : &g_eth;
    g_rate_ok = next() % 5 != 0;
    g_tx_rc = 0;
    g_nd_answer = 0;
    if (icmp_split)
        g_fail_in = 0;                   /* the ICMPv6 header's m_pullup */
    else if (r % 71 == 0)
        g_fail_in = (int)(next() % 3);   /* m_pullup's, or the echo reply's prepend */
    ipv6_input(nif, m);
    g_fail_in = -1;
}

static void op_output(unsigned r)
{
    struct in6_addr dst = address(), src = address();
    uint32_t len = next() % 8 == 0 ? (uint32_t)(1400 + next() % 200) : (uint32_t)(next() % 300);
    if (r % 211 == 0)
        len = 65536 + (uint32_t)(next() % 64);   /* past what a payload length can say */
    static uint8_t payload[65600];
    for (uint32_t i = 0; i < len; i++)
        payload[i] = (uint8_t)next();
    struct mbuf *m = next() % 4 ? m_getcl() : m_get();   /* without headroom, m_prepend allocates */
    EXPECT(m != NULL);
    m->flags |= M_PKTHDR;
    m_append(m, payload, len);
    m->pkt.csum_flags = (uint16_t)(next() % 4);
    m->pkt.csum_start = (uint16_t)(next() % 64);
    uint64_t sk = next() % 4;
    const struct in6_addr *sp = sk == 0 ? NULL : &src;
    uint64_t na = next() % 4;
    g_nd_answer = na < 2 ? 0 : na == 2 ? -EINPROGRESS : -ENETUNREACH;
    g_tx_rc = (int)(next() % 3) - 1;
    g_default = next() % 8 == 0 ? NULL : &g_eth;
    if (r % 67 == 0)
        g_fail_in = 0;                   /* the header's prepend, when it needs an allocation */
    uint8_t proto = (uint8_t)(next() % 2 ? IPPROTO_UDP : IPPROTO_TCP);   /* drawn one after the other */
    uint8_t hops = (uint8_t)next();
    int rc = ipv6_output(m, sp, &dst, proto, hops);
    g_fail_in = -1;
    g_default = &g_eth;
    note(20, (uint64_t)(int64_t)rc);
}

static void op_route(void)
{
    struct in6_addr dst = address(), src;
    g_default = next() % 8 == 0 ? NULL : &g_eth;
    memset(&src, 0xee, sizeof(src));
    ipv6_source_for(0, &dst, &src);
    mix(&src, sizeof(src));
    struct netif *nif = ipv6_route(0, &dst);
    note(21, nif == NULL ? 2 : nif_index(nif));
    if (nif != NULL)
        netif_put(nif);
    g_default = &g_eth;
}

static void op_stats(void)
{
    struct ip_stats s;
    memset(&s, 0x33, sizeof(s));
    ipv6_get_stats(&s);
    mix(&s, offsetof(struct ip_stats, tx_fragments));   /* the fields the C had: the rest are IPv4's */
}

static void setup(void)
{
    static bool done;
    if (!done) {
        mbuf_init();
        done = true;
    }
    memset(&g_lo, 0, sizeof(g_lo));
    memset(&g_eth, 0, sizeof(g_eth));
    memcpy(g_lo.name, "lo", 3);
    memcpy(g_eth.name, "eth0", 5);
    g_lo.flags = NETIF_UP | NETIF_LOOPBACK;
    g_lo.mtu = 65536;
    g_eth.flags = NETIF_UP;
    g_eth.mtu = 1500;
    for (unsigned i = 0; i < ETH_ALEN; i++)
        g_eth.mac[i] = (uint8_t)next();
    g_eth.ip6_ll.s6_addr[0] = 0xfe;
    g_eth.ip6_ll.s6_addr[1] = 0x80;
    for (unsigned i = 8; i < 16; i++)
        g_eth.ip6_ll.s6_addr[i] = (uint8_t)next();
    g_lo.ip6_ll = g_loopback;
    g_default = &g_eth;
}

static void test_digest(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    setup();
    for (unsigned r = 0; r < ROUNDS; r++) {
        uint64_t k = next() % 16;
        if (k < 8)
            op_input(r);
        else if (k < 13)
            op_output(r);
        else if (k < 15)
            op_route();
        else
            op_stats();
    }
    op_stats();
    mix64((uint64_t)g_refs[0]);
    mix64((uint64_t)g_refs[1]);
    ipv4_frag_flush(g_eth.index);   /* the fragments that came alone, the loopback's too */
    printf("  ipv6 digest 0x%016llx over %u rounds\n", (unsigned long long)g_digest, ROUNDS);
    EXPECT(g_digest == IPV6_DIGEST);
    EXPECT(g_live == 0);
    EXPECT(g_refs[0] == 0 && g_refs[1] == 0);
}

/* One datagram in on `nif`, of `proto`, from a link-local neighbour to `dst`; what became of it. */
static bool give(struct netif *nif, const struct in6_addr *src, const struct in6_addr *dst, uint8_t proto)
{
    uint8_t d[60] = { 0x60, 0, 0, 0, 0, 20, proto, 64 };
    memcpy(d + 8, src, 16);
    memcpy(d + 24, dst, 16);
    if (proto == IPPROTO_ICMPV6) {
        d[40] = ICMPV6_ECHO;
        icmp_checksum(d + 40, 20, src, dst);
    }
    g_taken = NULL;
    g_asked = 0;
    ipv6_input(nif, packet(d, sizeof(d)));
    return g_taken != NULL;
}

static uint64_t counted(size_t field)
{
    struct ip_stats s;
    ipv6_get_stats(&s);
    return *(const uint64_t *)((const char *)&s + field);
}
#define COUNTED(f) counted(offsetof(struct ip_stats, f))

static void test_chains(void)
{
    g_rng = SEED;
    setup();
    g_rate_ok = true;
    g_nd_answer = g_tx_rc = 0;
    struct in6_addr peer = g_eth.ip6_ll, mapped = { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 10, 0, 2, 2 } };
    peer.s6_addr[15] ^= 1;

    /* A real link: the host chain. ACCEPT delivers as it came; DROP delivers TCP and UDP quiet, and nothing else. */
    EXPECT(give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_TCP) && g_asked == 2 && (g_flags_seen & M_FW_QUIET) == 0);
    EXPECT(give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_ICMPV6) && g_asked == (2 | 4));   /* the reply passes OUTPUT */
    g_verdict = FW_DROP;
    uint64_t quiet = COUNTED(hin_quiet), filtered = COUNTED(hin_filtered), in = COUNTED(in_filtered);
    EXPECT(give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_TCP) && (g_flags_seen & M_FW_QUIET) != 0);
    EXPECT(give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_UDP) && (g_flags_seen & M_FW_QUIET) != 0);
    EXPECT(!give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_ICMPV6) && g_asked == 2);
    EXPECT(!give(&g_eth, &peer, &g_all_nodes, IPPROTO_ICMPV6));
    EXPECT(COUNTED(hin_quiet) == quiet + 2 && COUNTED(hin_filtered) == filtered + 2);
    /* A guest's tap: the INPUT chain, whose DROP delivers nothing. */
    g_eth.flags |= NETIF_MASQUERADE;
    EXPECT(!give(&g_eth, &peer, &g_eth.ip6_ll, IPPROTO_TCP) && g_asked == 1 && COUNTED(in_filtered) == in + 1);
    g_eth.flags &= ~NETIF_MASQUERADE;
    /* The loopback passes no chain. */
    EXPECT(give(&g_lo, &g_eth.ip6_ll, &g_eth.ip6_ll, IPPROTO_TCP) && g_asked == 0);

    /* OUTPUT: refused with -EPERM and nothing sent; judged by the address the datagram will carry. */
    uint64_t tx = COUNTED(tx), out = COUNTED(tx_filtered);
    struct mbuf *m = m_getcl();
    m_append(m, &peer, sizeof(peer));
    EXPECT(ipv6_output(m, NULL, &peer, IPPROTO_UDP, 64) == -EPERM);
    EXPECT(COUNTED(tx) == tx && COUNTED(tx_filtered) == out + 1);
    EXPECT(memcmp(&g_judged_src, &g_eth.ip6_ll, 16) == 0);
    g_verdict = FW_ACCEPT;
    /* A flow is recorded once its datagram is accepted for transmission, and not for one refused. */
    g_track = true;
    g_recorded = 0;
    m = m_getcl();
    m_append(m, &peer, sizeof(peer));
    EXPECT(ipv6_output(m, NULL, &peer, IPPROTO_UDP, 64) == 0 && g_recorded == 1);
    g_nd_answer = -ENETUNREACH;
    m = m_getcl();
    m_append(m, &peer, sizeof(peer));
    EXPECT(ipv6_output(m, NULL, &peer, IPPROTO_UDP, 64) == -ENETUNREACH && g_recorded == 1);
    g_nd_answer = 0;
    g_track = false;

    /* From a group, or as an IPv4 address: refused before any chain. */
    uint64_t bad = COUNTED(rx_bad_header);
    EXPECT(!give(&g_eth, &g_all_nodes, &g_eth.ip6_ll, IPPROTO_UDP) && g_asked == 0);
    EXPECT(!give(&g_eth, &mapped, &g_eth.ip6_ll, IPPROTO_UDP) && g_asked == 0);
    EXPECT(COUNTED(rx_bad_header) == bad + 2);
    EXPECT(g_live == 0 && g_refs[0] == 0 && g_refs[1] == 0);
}

/* ---- extension headers, errors, path MTU, fragments ---- */

void ipv6_pmtu_flush(void);   /* icmp6.cee */

static struct in6_addr g_peer;

/* A packet from the neighbour to `dst`: `next` in the fixed header, then `body`. */
static void arrives(struct netif *nif, const struct in6_addr *dst, uint8_t next_header, const void *body, uint32_t len)
{
    static uint8_t d[4096];
    memset(d, 0, 40);
    d[0] = 0x60;
    put16(d + 4, (uint16_t)len);
    d[6] = next_header;
    d[7] = 255;
    memcpy(d + 8, &g_peer, 16);
    memcpy(d + 24, dst, 16);
    memcpy(d + 40, body, len);
    struct mbuf *m = m_getcl();
    m_append(m, d, 40 + len < 1500 ? 40 + len : 1500);
    if (40 + len > 1500)
        m_append(m, d + 1500, 40 + len - 1500);
    g_kept_n = 0;
    g_asked = 0;
    g_told_n = 0;
    ipv6_input(nif, m);
}

static void by_hand(void)
{
    g_rng = SEED;
    setup();
    g_rate_ok = true;
    g_nd_answer = g_tx_rc = 0;
    g_verdict = FW_ACCEPT;
    g_keeping = true;
    g_flow_known = false;
    ipv6_pmtu_flush();
    g_peer = g_eth.ip6_ll;
    g_peer.s6_addr[15] ^= 1;
}

static void by_hand_ends(void)
{
    g_keeping = false;
    ipv4_frag_flush(g_eth.index);
    ipv6_pmtu_flush();
    EXPECT(g_live == 0 && g_refs[0] == 0 && g_refs[1] == 0);
}

/* The one packet out is an ICMPv6 error to the neighbour from `src`, whose checksum is right, of this kind, about
 * `quote`: `len` bytes of what arrived. */
static bool error_out(const struct in6_addr *src, uint8_t kind, uint8_t code, uint32_t word, uint32_t len)
{
    const struct kept *k = &g_kept[0];
    const uint8_t *b = k->bytes;
    if (g_kept_n != 1 || k->which != 3 || k->len != 40 + 8 + len || b[6] != IPPROTO_ICMPV6 || b[7] != 255 ||
        memcmp(b + 8, src, 16) != 0 || memcmp(b + 24, &g_peer, 16) != 0)
        return false;
    uint32_t w = (uint32_t)b[44] << 24 | (uint32_t)b[45] << 16 | (uint32_t)b[46] << 8 | b[47];
    if (cksum_fold(cksum_partial(b + 40, 8 + len, cksum_pseudo6(src, &g_peer, IPPROTO_ICMPV6, 8 + len))) != 0)
        return false;
    return b[40] == kind && b[41] == code && w == word && b[48] == 0x60 && memcmp(b + 56, &g_peer, 16) == 0;
}

/* The one packet that reached a transport (UDP's is 9, TCP's 11) is `len` bytes that begin with `first`. */
static bool reached(uint32_t which, uint32_t len, uint8_t first)
{
    return g_kept_n == 1 && g_kept[0].which == which && g_kept[0].len == len && g_kept[0].bytes[0] == first;
}

static void test_headers(void)
{
    by_hand();
    const struct in6_addr *us = &g_eth.ip6_ll;
    uint64_t bad = COUNTED(rx_bad_header), unknown = COUNTED(rx_unknown_proto);

    /* Hop-by-hop with padding and an option to step over (router alert), a spent routing header, destination options
     * twice, and a fragment header around a whole packet: UDP gets its datagram, and the firewall was told where. */
    uint8_t all[] = {
        43, 0, 0, 5, 2, 0, 0, 0,             /* hop by hop: Pad1, router alert, Pad1 */
        60, 0, 0, 0, 0, 0, 0, 0,             /* routing, no hops left */
        44, 1, 1, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,   /* destination options: PadN of 12 */
        60, 0, 0, 0, 9, 9, 9, 9,             /* a fragment that is the whole */
        17, 0, 0x1e, 4, 1, 2, 3, 4,          /* destination options: one to step over */
        0xab, 1, 2, 3, 4, 5, 6, 7,
    };
    arrives(&g_eth, us, 0, all, sizeof(all));
    EXPECT(reached(9, 8, 0xab) && g_asked == 2 && g_judged_proto == IPPROTO_UDP && g_judged_at == 40 + 48);
    EXPECT(COUNTED(rx_bad_header) == bad);

    /* Hops left in a routing header: this host routes for nobody. The error points at the field. */
    uint8_t routing[] = { 17, 0, 0, 1, 0, 0, 0, 0, 0xab, 1, 2, 3, 4, 5, 6, 7 };
    arrives(&g_eth, us, 43, routing, sizeof(routing));
    EXPECT(error_out(us, 4, 0, 42, 40 + sizeof(routing)) && COUNTED(rx_bad_header) == bad + 1);

    /* Hop-by-hop anywhere but first; and a protocol nobody speaks here. */
    uint8_t late[] = { 0, 0, 1, 4, 0, 0, 0, 0, 17, 0, 1, 4, 0, 0, 0, 0 };
    arrives(&g_eth, us, 60, late, sizeof(late));
    EXPECT(error_out(us, 4, 1, 40, 40 + sizeof(late)));
    arrives(&g_eth, us, 132, late, sizeof(late));
    EXPECT(error_out(us, 4, 1, 6, 40 + sizeof(late)) && COUNTED(rx_unknown_proto) == unknown + 1);
    arrives(&g_eth, us, 59, late, sizeof(late));   /* nothing follows: nothing to say */
    EXPECT(g_kept_n == 0 && COUNTED(rx_unknown_proto) == unknown + 2);

    /* An option not known: its number says to step over it, to drop, to tell, or to tell unless it was for a group. */
    for (unsigned action = 0; action < 4; action++) {
        uint8_t option[] = { 17, 0, 0, (uint8_t)(action << 6 | 0x1e), 2, 0, 0, 0, 0xab, 1, 2, 3, 4, 5, 6, 7 };
        arrives(&g_eth, us, 60, option, sizeof(option));
        EXPECT(action == 0 ? reached(9, 8, 0xab) : action == 1 ? g_kept_n == 0
                                                               : error_out(us, 4, 2, 43, 40 + sizeof(option)));
        arrives(&g_eth, &g_all_nodes, 60, option, sizeof(option));
        EXPECT(action == 0 ? reached(9, 8, 0xab) : action == 2 ? error_out(us, 4, 2, 43, 40 + sizeof(option))
                                                               : g_kept_n == 0);
    }

    /* Headers longer than the packet, an option longer than its header, too many headers, and more than a kilobyte of
     * them: dropped without a word. */
    uint8_t longer[] = { 17, 3, 1, 4, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    arrives(&g_eth, us, 60, longer, sizeof(longer));
    EXPECT(g_kept_n == 0);
    uint8_t outside[] = { 17, 0, 1, 5, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    arrives(&g_eth, us, 60, outside, sizeof(outside));
    EXPECT(g_kept_n == 0);
    static uint8_t many[2100];
    for (unsigned headers = 8; headers <= 9; headers++) {
        for (unsigned i = 0; i < headers; i++)
            memcpy(many + 8 * i, (const uint8_t[]){ i + 1 < headers ? 60 : 17, 0, 1, 4, 0, 0, 0, 0 }, 8);
        many[8 * headers] = 0xab;
        arrives(&g_eth, us, 60, many, 8 * headers + 8);
        EXPECT(headers == 8 ? reached(9, 8, 0xab) : g_kept_n == 0);
    }
    memset(many, 0, sizeof(many));
    many[0] = 17, many[1] = 127;    /* 1024 bytes of padding */
    arrives(&g_eth, us, 60, many, 1100);
    EXPECT(g_kept_n == 0);

    /* The firewall's DROP is not talked round by a packet that is wrong: no error leaves. */
    g_verdict = FW_DROP;
    arrives(&g_eth, us, 43, routing, sizeof(routing));
    EXPECT(g_kept_n == 0 && g_asked == 2);
    arrives(&g_eth, us, 132, late, sizeof(late));
    EXPECT(g_kept_n == 0);
    by_hand_ends();
}

/* The first bytes of a packet of ours to the neighbour, as an error quotes it: ports 0x1234 to 0x5678, sequence
 * 0x01020304; in a first or a later fragment when `piece` is 1 or 2. Returns its length. */
static uint32_t quote_of(uint8_t *q, uint8_t proto, unsigned piece)
{
    memset(q, 0, 40);
    q[0] = 0x60;
    q[6] = piece ? 44 : proto;
    memcpy(q + 8, &g_eth.ip6_ll, 16);
    memcpy(q + 24, &g_peer, 16);
    uint32_t at = 40;
    if (piece) {
        memcpy(q + 40, (const uint8_t[]){ proto, 0, piece == 1 ? 0 : 5, 1, 9, 9, 9, 9 }, 8);
        at = 48;
    }
    memcpy(q + at, (const uint8_t[]){ 0x12, 0x34, 0x56, 0x78, 1, 2, 3, 4 }, 8);
    return at + 8;
}

/* An error of the network's about such a packet. */
static void error_in(uint8_t kind, uint8_t code, uint32_t word, uint8_t proto, unsigned piece)
{
    uint8_t b[8 + 60] = { kind, code, 0, 0, (uint8_t)(word >> 24), (uint8_t)(word >> 16), (uint8_t)(word >> 8),
                          (uint8_t)word };
    uint32_t len = 8 + quote_of(b + 8, proto, piece);
    icmp_checksum(b, len, &g_peer, &g_eth.ip6_ll);
    arrives(&g_eth, &g_eth.ip6_ll, IPPROTO_ICMPV6, b, len);
}

static bool told_of_our_flow(void)
{
    return g_told_n == 1 && g_told_local.family == COSMO_AF_INET6 && g_told_remote.family == COSMO_AF_INET6 &&
           g_told_local.port == 0x1234 && g_told_remote.port == 0x5678 &&
           memcmp(&g_told_local.v6, &g_eth.ip6_ll, 16) == 0 && memcmp(&g_told_remote.v6, &g_peer, 16) == 0;
}

void icmpv6_send_error(struct netif *nif, struct mbuf *orig, uint8_t kind, uint8_t code, uint32_t last);

static void test_errors(void)
{
    by_hand();
    g_flow_known = true;
    uint64_t delivered = COUNTED(icmp_unreach_delivered);
    static const struct { uint8_t kind, code; int err; } said[] = {
        { 1, 0, -ENETUNREACH }, { 1, 1, -EACCES }, { 1, 2, -EHOSTUNREACH }, { 1, 3, -EHOSTUNREACH },
        { 1, 4, -ECONNREFUSED }, { 1, 5, -EACCES }, { 1, 6, -EACCES }, { 3, 0, -EHOSTUNREACH }, { 4, 1, -ECONNREFUSED },
    };
    for (unsigned i = 0; i < sizeof(said) / sizeof(said[0]); i++) {
        error_in(said[i].kind, said[i].code, 0, IPPROTO_UDP, i & 1);
        EXPECT(told_of_our_flow() && g_told == said[i].err);
        EXPECT(g_said.origin == 3 && g_said.kind == said[i].kind && g_said.code == said[i].code && g_said.ttl == 255 &&
               memcmp(&g_said.from[1], &g_peer, 16) == 0 && g_said_at == (i & 1 ? 64u : 56u));
    }
    EXPECT(COUNTED(icmp_unreach_delivered) == delivered + 9);
    /* A connection's that is being opened, by its first segment. */
    static const struct { uint8_t kind, code; int err; } ends[] = {
        { 1, 0, -ENETUNREACH }, { 1, 1, -EACCES }, { 1, 3, -EHOSTUNREACH }, { 1, 4, -ECONNREFUSED }, { 3, 0, -EHOSTUNREACH },
    };
    for (unsigned i = 0; i < 5; i++) {
        error_in(ends[i].kind, ends[i].code, 0, IPPROTO_TCP, 0);
        EXPECT(told_of_our_flow() && g_told == ends[i].err && g_ended_seq == 0x01020304u);
    }
    EXPECT(COUNTED(icmp_unreach_delivered) == delivered + 14);
    /* Not a later fragment's (it has no ports), and not about an address that is not ours. */
    error_in(1, 4, 0, IPPROTO_UDP, 2);
    EXPECT(g_told_n == 0);
    struct in6_addr ours = g_eth.ip6_ll;
    uint8_t b[8 + 48] = { 1, 4 };
    quote_of(b + 8, IPPROTO_UDP, 0);
    b[8 + 8] ^= 1;
    icmp_checksum(b, sizeof(b), &g_peer, &ours);
    arrives(&g_eth, &ours, IPPROTO_ICMPV6, b, sizeof(b));
    EXPECT(g_told_n == 0);
    icmp_checksum(b, 40, &g_peer, &ours);        /* a quote cut short */
    arrives(&g_eth, &ours, IPPROTO_ICMPV6, b, 40);
    EXPECT(g_told_n == 0);

    /* Of a neighbour that does not answer this host tells itself: from its own address, with a checksum that its own
     * input takes. Nothing about an error that waited, nor about half a message. */
    uint8_t lost[48];
    quote_of(lost, IPPROTO_TCP, 0);
    for (unsigned i = 0; i < 3; i++) {
        lost[6] = i < 2 ? IPPROTO_ICMPV6 : IPPROTO_TCP;
        lost[40] = i < 2 ? 3 : 0x12;
        struct mbuf *waited = m_getcl();
        EXPECT(waited != NULL && m_append(waited, lost, i == 1 ? 40 : sizeof(lost)) == 0);
        g_kept_n = 0;
        icmpv6_send_error(&g_eth, waited, 1, 3, 0);
        m_freem(waited);
        EXPECT(i == 2 || g_kept_n == 0);
    }
    EXPECT(g_kept_n == 1 && g_kept[0].which == 2 && g_kept[0].len == 40 + 8 + 48);
    const uint8_t *said_to_us = g_kept[0].bytes;
    EXPECT(memcmp(said_to_us + 8, &ours, 16) == 0 && memcmp(said_to_us + 24, &ours, 16) == 0 && said_to_us[40] == 1 &&
           said_to_us[41] == 3);
    EXPECT(cksum_fold(cksum_partial(said_to_us + 40, 56, cksum_pseudo6(&ours, &ours, IPPROTO_ICMPV6, 56))) == 0);

    /* What no single host sent draws no error (RFC 4443 §2.4), nor does anything once the second's are spent. */
    const uint8_t strange[16] = { 0 };
    arrives(&g_eth, &ours, 132, strange, sizeof(strange));
    EXPECT(g_kept_n == 1);
    g_rate_ok = false;
    arrives(&g_eth, &ours, 132, strange, sizeof(strange));
    EXPECT(g_kept_n == 0);
    g_rate_ok = true;
    memset(&g_peer, 0, sizeof(g_peer));
    arrives(&g_eth, &ours, 132, strange, sizeof(strange));
    EXPECT(g_kept_n == 0);
    by_hand_ends();
}

static uint16_t g_hops;   /* what `sends` marks its packet with */
static uint8_t g_class;

/* A datagram of `len` bytes to the neighbour; what went out is in g_kept. */
static int sends(uint32_t len, uint8_t proto, uint16_t csum_flags)
{
    static uint8_t payload[70000];
    for (uint32_t i = 0; i < len; i++)
        payload[i] = (uint8_t)(i * 7 + i / 251);
    struct mbuf *m = m_getcl();
    m->flags |= M_PKTHDR;
    m_append(m, payload, len);
    m->pkt.csum_flags = csum_flags;
    m->pkt.hops = g_hops;
    m->pkt.tos = g_class;
    g_kept_n = 0;
    return ipv6_output(m, &g_eth.ip6_ll, &g_peer, proto, 64);
}

/* What went out is `len` bytes in fragments of at most `limit`, each as RFC 8200 §4.5 has it. */
static bool in_pieces(uint32_t len, uint32_t limit)
{
    uint32_t at = 0;
    for (unsigned i = 0; i < g_kept_n; i++) {
        const struct kept *k = &g_kept[i];
        const uint8_t *b = k->bytes;
        uint32_t take = k->len - 48;
        bool last = i + 1 == g_kept_n;
        uint32_t field = (uint32_t)b[42] << 8 | b[43];
        if (k->len > limit || b[6] != 44 || ((uint32_t)b[4] << 8 | b[5]) != take + 8 || b[40] != IPPROTO_UDP ||
            field != (at | !last) || (!last && take % 8 != 0) || memcmp(b + 44, "\x55\x66\x77\x88", 4) != 0)
            return false;
        for (uint32_t j = 0; j < take; j++)
            if (b[48 + j] != (uint8_t)((at + j) * 7 + (at + j) / 251))
                return false;
        at += take;
    }
    return at == len && g_kept_n > 1;
}

static void test_path_mtu(void)
{
    by_hand();
    uint64_t heard = COUNTED(icmp_needfrag_rcvd), learnt = COUNTED(pmtu_updates);

    /* What the link takes goes whole, a byte more in fragments; TCP's segment is refused instead. */
    EXPECT(sends(1460, IPPROTO_UDP, 0) == 0 && g_kept_n == 1 && g_kept[0].len == 1500);
    EXPECT(sends(1461, IPPROTO_UDP, 0) == 0 && in_pieces(1461, 1500) && g_kept_n == 2);
    EXPECT(sends(1461, IPPROTO_TCP, 0) == -EMSGSIZE && g_kept_n == 0);
    /* What the socket asked for is in every fragment; a limit of 0 is one. */
    for (unsigned hops = 0; hops < 3; hops++) {
        g_hops = (uint16_t)hops;
        g_class = 0xb9;
        EXPECT(sends(hops == 2 ? 100 : 3000, IPPROTO_UDP, 0) == 0 && g_kept_n == (hops == 2 ? 1 : 3));
        for (unsigned i = 0; i < g_kept_n; i++)
            EXPECT(g_kept[i].bytes[0] == 0x6b && g_kept[i].bytes[1] == 0x90 && g_kept[i].bytes[2] == 0 &&
                   g_kept[i].bytes[7] == (hops == 0 ? 64 : hops - 1));
    }
    g_hops = g_class = 0;
    EXPECT(sends(65535, IPPROTO_UDP, 0) == 0 && in_pieces(65535, 1500));
    EXPECT(sends(65536, IPPROTO_UDP, 0) == -EMSGSIZE);

    /* A router says 1400: believed when the socket is there, not otherwise. */
    error_in(2, 0, 1400, IPPROTO_UDP, 0);
    EXPECT(told_of_our_flow() && COUNTED(icmp_needfrag_rcvd) == heard + 1 && COUNTED(pmtu_updates) == learnt);
    EXPECT(sends(1460, IPPROTO_UDP, 0) == 0 && g_kept_n == 1);
    g_flow_known = true;
    error_in(2, 0, 1400, IPPROTO_UDP, 1);        /* quoting the first fragment of one */
    EXPECT(told_of_our_flow() && COUNTED(pmtu_updates) == learnt + 1);
    EXPECT(g_said.err == 90 && g_said.info == 1400);
    /* A socket that will not have its packets cut is refused one too large for the way as it is known (2), or for the
     * interface alone (3). */
    g_hops = (0x2 ^ 1) << 12;
    EXPECT(sends(1360, IPPROTO_UDP, 0) == 0 && g_kept_n == 1 && sends(1361, IPPROTO_UDP, 0) == -EMSGSIZE);
    g_hops = (3 ^ 1) << 12;
    EXPECT(sends(1460, IPPROTO_UDP, 0) == 0 && g_kept_n == 1 && sends(1461, IPPROTO_UDP, 0) == -EMSGSIZE);
    g_hops = 0;
    EXPECT(sends(1360, IPPROTO_UDP, 0) == 0 && g_kept_n == 1 && g_kept[0].len == 1400);
    EXPECT(sends(1361, IPPROTO_UDP, 0) == 0 && in_pieces(1361, 1400));
    /* Larger than what is known changes nothing; under IPv6's least it is not even looked at. */
    error_in(2, 0, 1450, IPPROTO_UDP, 0);
    EXPECT(sends(1361, IPPROTO_UDP, 0) == 0 && g_kept_n == 2);
    error_in(2, 0, 1279, IPPROTO_UDP, 0);
    EXPECT(g_told_n == 0);
    EXPECT(sends(1360, IPPROTO_UDP, 0) == 0 && g_kept_n == 1);
    /* TCP is told, with the sequence number that proves the quote. */
    error_in(2, 0, 1280, IPPROTO_TCP, 0);
    EXPECT(told_of_our_flow() && g_told == 1280 && g_told_seq == 0x01020304);
    EXPECT(sends(1240, IPPROTO_UDP, 0) == 0 && g_kept_n == 1 && sends(1241, IPPROTO_UDP, 0) == 0 && g_kept_n == 2);
    /* Forgotten after ten minutes. */
    g_now += 600ull * 1000000000ull;
    EXPECT(sends(1460, IPPROTO_UDP, 0) == 0 && g_kept_n == 1);

    /* Parked while the neighbour is asked, or refused, every fragment. */
    g_nd_answer = -EINPROGRESS;
    EXPECT(sends(3000, IPPROTO_UDP, 0) == 0 && g_kept_n == 3 && g_kept[2].which == 5);
    g_nd_answer = -ENETUNREACH;
    EXPECT(sends(3000, IPPROTO_UDP, 0) == -ENETUNREACH && g_kept_n == 0);
    g_nd_answer = 0;
    for (int fail = 0, rc = -ENOMEM; rc == -ENOMEM; fail++) {   /* no memory for one of them: none goes */
        static uint8_t payload[3000];
        struct mbuf *m = m_getcl();
        m_append(m, payload, sizeof(payload));
        g_fail_in = fail;
        g_kept_n = 0;
        rc = ipv6_output(m, &g_eth.ip6_ll, &g_peer, IPPROTO_UDP, 64);
        g_fail_in = -1;
        EXPECT(rc == 0 ? g_kept_n == 3 && fail >= 3 : g_kept_n == 0);
    }
    by_hand_ends();
}

/* A fragment of the neighbour's: `len` bytes from `start` of a datagram whose bytes are their own places. */
static void piece_in(uint32_t id, uint32_t start, uint32_t len, bool more, uint8_t proto)
{
    uint8_t b[8 + 1500] = { proto, 0, (uint8_t)(start >> 8), (uint8_t)(start | more), 0, 0, 0, (uint8_t)id };
    for (uint32_t i = 0; i < len; i++)
        b[8 + i] = (uint8_t)((start + i) * 13 + 1);
    arrives(&g_eth, &g_eth.ip6_ll, 44, b, 8 + len);
}

static bool whole(uint32_t len)
{
    if (g_kept_n != 1 || g_kept[0].which != 9 || g_kept[0].len != len)
        return false;
    for (uint32_t i = 0; i < len && i < sizeof(g_kept[0].bytes); i++)
        if (g_kept[0].bytes[i] != (uint8_t)(i * 13 + 1))
            return false;
    return true;
}

static void test_fragments(void)
{
    by_hand();
    uint64_t in = COUNTED(rx_fragments);
    piece_in(1, 800, 400, false, 17);            /* in any order; the firewall is asked once, about the whole */
    EXPECT(g_kept_n == 0 && g_asked == 0);
    piece_in(1, 0, 400, true, 17);
    piece_in(1, 0, 400, true, 17);               /* said twice */
    EXPECT(g_kept_n == 0 && g_asked == 0);
    piece_in(1, 400, 400, true, 17);
    EXPECT(whole(1200) && g_asked == 2 && g_judged_proto == IPPROTO_UDP && g_judged_at == 40);
    EXPECT(COUNTED(rx_fragments) == in + 4);

    piece_in(2, 0, 400, true, 17);               /* an overlap: none of it, and nothing said */
    piece_in(2, 392, 400, true, 17);
    piece_in(2, 400, 400, false, 17);
    EXPECT(g_kept_n == 0);
    piece_in(3, 0, 401, true, 17);               /* not whole units of eight */
    piece_in(3, 400, 8, false, 17);
    EXPECT(g_kept_n == 0);
    piece_in(4, 65528, 16, false, 17);           /* past the longest there is */
    EXPECT(g_kept_n == 0);
    struct ipv4_frag_stats f0, f1;
    ipv4_frag_get_stats(&f0);
    g_now += 30ull * 1000000000ull;              /* what is left waits thirty seconds */
    ipv4_frag_age(g_now);
    ipv4_frag_get_stats(&f1);
    EXPECT(f1.timeouts == f0.timeouts + 2);

    /* Cut again on the way: a fragment header inside what was put together. */
    uint8_t inner[16 + 8] = { 44, 0, 0, 1, 0, 0, 0, 7, 17, 0, 0, 0, 0, 0, 0, 8 };
    arrives(&g_eth, &g_eth.ip6_ll, 44, inner, 16);
    memset(inner + 8, 0, 16);
    inner[3] = 8;
    arrives(&g_eth, &g_eth.ip6_ll, 44, inner, 16);
    EXPECT(g_kept_n == 0);

    /* The longest datagram, out and in again. */
    static struct kept out[KEPT_MAX];
    EXPECT(sends(65535, IPPROTO_UDP, 0) == 0);
    unsigned n = g_kept_n;
    EXPECT(n == 46);
    memcpy(out, g_kept, sizeof(out));
    for (unsigned i = 0; i < n; i++)
        arrives(&g_eth, &g_eth.ip6_ll, 44, out[i].bytes + 40, out[i].len - 40);
    EXPECT(g_kept_n == 1 && g_kept[0].which == 9 && g_kept[0].len == 65535);
    by_hand_ends();
}

/* IPV6_BENCH=1: the median of nine runs, 100,000 packets each. */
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

static void ipv6_bench(void)
{
    g_rng = SEED;
    setup();
    g_benching = true;
    g_rate_ok = true;
    g_nd_answer = 0;
    g_tx_rc = 0;
    /* An echo request to our address, from a link-local neighbour. */
    uint8_t echo[40 + 64];
    memset(echo, 0, sizeof(echo));
    echo[0] = 0x60;
    put16(echo + 4, 64);
    echo[6] = IPPROTO_ICMPV6;
    echo[7] = 255;
    struct in6_addr peer = g_eth.ip6_ll;
    peer.s6_addr[15] ^= 1;
    memcpy(echo + 8, &peer, 16);
    memcpy(echo + 24, &g_eth.ip6_ll, 16);
    echo[40] = ICMPV6_ECHO;
    icmp_checksum(echo + 40, 64, &peer, &g_eth.ip6_ll);
    uint8_t payload[512] = { 0 };
    double in[9], out[9];
    for (unsigned t = 0; t < 9; t++) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned i = 0; i < 100000; i++) {
            struct mbuf *m = m_getcl();
            m_append(m, echo, sizeof(echo));
            ipv6_input(&g_eth, m);
        }
        in[t] = ns_since(&t0) / 100000;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned i = 0; i < 100000; i++) {
            struct mbuf *m = m_getcl();
            m_append(m, payload, sizeof(payload));
            (void)ipv6_output(m, &g_eth.ip6_ll, &peer, IPPROTO_UDP, 64);
        }
        out[t] = ns_since(&t0) / 100000;
    }
    qsort(in, 9, sizeof(double), cmp_double);
    qsort(out, 9, sizeof(double), cmp_double);
    g_benching = false;
    printf("  bench ipv6_input (an echo answered) %.1f ns, ipv6_output (512 bytes, resolved) %.1f ns\n", in[4], out[4]);
}

static const struct host_test tests[] = {
    { "ipv6 digest", test_digest },
    { "ipv6 chains", test_chains },
    { "ipv6 headers", test_headers },
    { "ipv6 errors", test_errors },
    { "ipv6 path mtu", test_path_mtu },
    { "ipv6 fragments", test_fragments },
};

int main(void)
{
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    if (getenv("IPV6_BENCH") != NULL)
        ipv6_bench();
    return rc;
}
