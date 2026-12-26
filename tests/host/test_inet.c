/*
 * test_inet.c - The address helpers (kernel-services/network/inet.c,
 * kernel/include/kernel/net/inet.h) on the host: roadmap 2.0 SA6. A digest
 * over seeded addresses, recorded from the C: equality of addresses and of
 * address-and-port across families (equal and nearly equal pairs), the
 * unspecified test, the conversions from and to the user's sockaddr shape
 * (every byte of the result, unsupported families too), and netaddr_str
 * into buffers of every length, with the bytes it leaves. INET_BENCH=1
 * times netaddr_equal (the socket lookups' comparison) and the user-shape
 * conversions.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/mbuf.h>
#include <kernel/net/inet.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The digest of the C (inet.c, 2026-11-01), which the CeeSafe port gives. */
#define INET_DIGEST 0x5bff0d7e00d6e5dfull
#define ROUNDS 20000u
#define SEED 0xC05F5FA2026B0009ull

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

/* A family: mostly IPv4 and IPv6, now and then unspecified or unknown. */
static uint16_t family(void)
{
    uint64_t r = next() % 16;
    if (r < 7)
        return COSMO_AF_INET;
    if (r < 14)
        return COSMO_AF_INET6;
    if (r == 14)
        return 0;
    return (uint16_t)next();
}

/* An address of a family, its bytes often zero (unspecified) or few. */
static void address(struct netaddr *a)
{
    memset(a, 0, sizeof(*a));
    a->family = family();
    a->port = (uint16_t)(next() % 4 == 0 ? 0 : next());
    unsigned style = (unsigned)(next() % 4);
    for (unsigned i = 0; i < 16; i++) {
        uint8_t b = (uint8_t)next();
        a->v6.s6_addr[i] = style == 0 ? 0 : style == 1 ? (uint8_t)(b & 1) : b;
    }
}

/* b: a copy of a, then perhaps one field or byte changed. */
static void nearly(struct netaddr *b, const struct netaddr *a)
{
    *b = *a;
    switch (next() % 6) {
    case 0: b->port = (uint16_t)(b->port + 1); break;
    case 1: b->family = b->family == COSMO_AF_INET ? COSMO_AF_INET6 : COSMO_AF_INET; break;
    case 2: {
        unsigned at = (unsigned)(next() % 16);   /* each draw in its own statement: argument order differs */
        b->v6.s6_addr[at] ^= (uint8_t)(1u << (next() % 8));
        break;
    }
    case 3: b->v6.s6_addr[4 + next() % 12] ^= 0x80; break;   /* past an IPv4 address's bytes */
    default: break;
    }
}

static void test_digest(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    for (unsigned r = 0; r < ROUNDS; r++) {
        struct netaddr a, b;
        address(&a);
        if (next() % 2)
            nearly(&b, &a);
        else
            address(&b);
        bool eq = netaddr_equal(&a, &b);
        bool aeq = netaddr_addr_equal(&a, &b);
        bool un = netaddr_is_unspecified(&a);
        mix(&eq, sizeof(eq));
        mix(&aeq, sizeof(aeq));
        mix(&un, sizeof(un));

        /* From the user's shape: every byte of the result, and the error. */
        struct cosmo_sockaddr in;
        uint8_t *raw = (uint8_t *)&in;
        for (size_t i = 0; i < sizeof(in); i++)
            raw[i] = (uint8_t)next();
        in.family = family();
        struct netaddr out;
        memset(&out, 0xA5, sizeof(out));
        int rc = netaddr_from_user_shape(&out, &in);
        mix32((uint32_t)rc);
        mix(&out, sizeof(out));

        /* To the user's shape. */
        struct cosmo_sockaddr back;
        memset(&back, 0x5A, sizeof(back));
        netaddr_to_user_shape(&back, &a);
        mix(&back, sizeof(back));

        /* netaddr_str into a buffer of any length: what it returns, and every byte it leaves. */
        char buf[72];
        memset(buf, 0x77, sizeof(buf));
        size_t len = (size_t)(next() % 64);
        if (next() % 4 == 0)
            len = sizeof(buf);
        const char *s = netaddr_str(&a, buf, len);
        bool same = s == buf;
        mix(&same, sizeof(same));
        mix(buf, sizeof(buf));
    }
    printf("  inet digest 0x%016llx over %u rounds\n", (unsigned long long)g_digest, ROUNDS);
    EXPECT(g_digest == INET_DIGEST);
}

/* A few fixed strings, so a reader sees the format. */
static void test_strings(void)
{
    struct netaddr a;
    char buf[64];
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET;
    a.v4 = IPV4_ADDR(10, 0, 2, 15);
    a.port = 8080;
    EXPECT(strcmp(netaddr_str(&a, buf, sizeof(buf)), "10.0.2.15:8080") == 0);
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET6;
    a.v6.s6_addr[0] = 0xfe;
    a.v6.s6_addr[1] = 0x80;
    a.v6.s6_addr[15] = 1;
    a.port = 22;
    EXPECT(strcmp(netaddr_str(&a, buf, sizeof(buf)), "[fe80:0:0:0:0:0:0:1]:22") == 0);
    a.family = 0;
    EXPECT(strcmp(netaddr_str(&a, buf, sizeof(buf)), "<unspec>:22") == 0);
    EXPECT(strcmp(netaddr_str(&a, buf, 4), "<un") == 0);
}

/* INET_BENCH=1: best of 15 runs of each path, over 1024 addresses. */
static double ns_since(const struct timespec *t0)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (double)(t1.tv_sec - t0->tv_sec) * 1e9 + (double)(t1.tv_nsec - t0->tv_nsec);
}

static void inet_bench(void)
{
    static struct netaddr as[1024];
    static struct cosmo_sockaddr us[1024];
    g_rng = SEED;
    for (unsigned i = 0; i < 1024; i++) {
        address(&as[i]);
        as[i].family = i % 2 ? COSMO_AF_INET6 : COSMO_AF_INET;
        netaddr_to_user_shape(&us[i], &as[i]);
    }
    double best[2] = {1e18, 1e18};
    uint64_t sink = 0;
    for (unsigned t = 0; t < 15; t++) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned r = 0; r < 200; r++)
            for (unsigned i = 0; i < 1024; i++)
                sink += netaddr_equal(&as[i], &as[(i + r) & 1023]);
        double a = ns_since(&t0) / (200.0 * 1024);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        struct netaddr out;
        for (unsigned r = 0; r < 200; r++)
            for (unsigned i = 0; i < 1024; i++) {
                sink += (uint64_t)netaddr_from_user_shape(&out, &us[(i + r) & 1023]) + out.port;
                netaddr_to_user_shape(&us[i], &out);
            }
        double b = ns_since(&t0) / (200.0 * 1024);
        if (a < best[0]) best[0] = a;
        if (b < best[1]) best[1] = b;
    }
    printf("  bench netaddr_equal %.2f ns, user shape round trip %.2f ns (sink %llu)\n", best[0], best[1],
           (unsigned long long)sink);
}

/* Every address there is, for the rules' test: a holder of a port has a set of them. */
static const struct netaddr WORLD[] = {
    { .family = COSMO_AF_INET, .v4 = 0x0100007f },
    { .family = COSMO_AF_INET, .v4 = 0x0f02000a },
    { .family = COSMO_AF_INET6, .v6 = { { [15] = 1 } } },
    { .family = COSMO_AF_INET6, .v6 = { { 0xfe, 0x80, [15] = 1 } } },
    { .family = COSMO_AF_INET },
    { .family = COSMO_AF_INET6 },
};
#define NWORLD (sizeof(WORLD) / sizeof(WORLD[0]))
#define NREAL 4u   /* the rest are the wildcards */

static unsigned set_of(const struct netaddr *a, bool dual)
{
    unsigned set = 0;
    for (unsigned i = 0; i < NREAL; i++)
        if (WORLD[i].family == a->family ? netaddr_is_unspecified(a) || netaddr_addr_equal(a, &WORLD[i])
                                         : dual && a->family == COSMO_AF_INET6 && netaddr_is_unspecified(a))
            set |= 1u << i;
    return set;
}

/* Two sockets may hold one port unless an address is in both their sets, or both ask to share; and what arrives for
 * an address reaches those that have it, the one that says most of it first. */
static void test_use(void)
{
    for (unsigned a = 0; a < NWORLD; a++)
        for (unsigned b = 0; b < NWORLD; b++)
            for (unsigned k = 0; k < 256; k++) {
                const struct net_use x = { .uid = k & 1, .dual = k >> 1 & 1, .addr = k >> 2 & 1, .port = k >> 3 & 1 };
                const struct net_use y = { .uid = k >> 4 & 1, .dual = k >> 5 & 1, .addr = k >> 6 & 1, .port = k >> 7 & 1 };
                bool meet = (set_of(&WORLD[a], x.dual) & set_of(&WORLD[b], y.dual)) != 0;
                bool share = (x.addr && y.addr) || (x.port && y.port && x.uid == y.uid);
                EXPECT(net_use_conflict(&WORLD[a], &x, &WORLD[b], &y, true) == (meet && !share));
                EXPECT(net_use_conflict(&WORLD[a], &x, &WORLD[b], &y, false) == meet);
                if (!y.dual)
                    EXPECT(net_use_conflict(&WORLD[a], &x, &WORLD[b], NULL, false) == meet);
                if (b < NREAL) {
                    unsigned want = (set_of(&WORLD[a], x.dual) >> b & 1) == 0 ? 0 : a == b ? 3
                                    : WORLD[a].family == WORLD[b].family ? 2 : 1;
                    EXPECT(net_use_rank(&WORLD[a], &x, &WORLD[b]) == want);
                }
            }
}

/* ::ffff:a.b.c.d and back; the addresses next to that prefix are plain IPv6. */
static void test_mapped(void)
{
    struct netaddr a = { .family = COSMO_AF_INET, .port = 80, .v4 = 0x04030201 }, b = a;
    netaddr_map(&b);
    const struct in6_addr want = { { [10] = 0xff, 0xff, 1, 2, 3, 4 } };
    EXPECT(b.family == COSMO_AF_INET6 && b.port == 80 && in6_equal(&b.v6, &want));
    EXPECT(netaddr_is_mapped(&b) && !netaddr_is_mapped(&a));
    struct netaddr c = b;
    netaddr_map(&c);
    EXPECT(netaddr_equal(&b, &c));   /* an IPv6 address stays */
    netaddr_unmap(&c);
    EXPECT(netaddr_equal(&a, &c) && netaddr_str(&c, (char[64]){ 0 }, 64) != NULL);
    for (unsigned i = 0; i < 12; i++) {
        c = b;
        c.v6.s6_addr[i] ^= 1;
        EXPECT(!netaddr_is_mapped(&c));
    }
    struct netaddr d = a;
    memset((char *)&d.v6 + 4, 0x5a, 12);   /* the union's bytes that an IPv4 address leaves alone */
    EXPECT(net_use_hash(&a, &b) == net_use_hash(&d, &b) && net_use_hash(&a, &b) != net_use_hash(&b, &a));
}

/* What a socket's packets carry: each option's range and default, and the marks of the packet's own family. */
static void test_marks(void)
{
    enum { V4 = 0, V6 = 41, TOS = 1, TTL = 2, HOPS = 16, TCLASS = 67 };
    struct net_use u = { 0 };
    EXPECT(net_use_getopt(&u, V4, TTL) == 64 && net_use_getopt(&u, V6, HOPS) == 64);
    EXPECT(net_use_getopt(&u, V4, TOS) == 0 && net_use_getopt(&u, V6, TCLASS) == 0);
    for (int v = -3; v < 260; v++) {
        bool in = v >= -1 && v <= 255;
        EXPECT(net_use_setopt(&u, V4, TTL, v) == (in && v != 0 ? 0 : -EINVAL));
        EXPECT(!in || v == 0 || net_use_getopt(&u, V4, TTL) == (v == -1 ? 64 : v));
        EXPECT(net_use_setopt(&u, V6, HOPS, v) == (in ? 0 : -EINVAL));
        EXPECT(!in || net_use_getopt(&u, V6, HOPS) == (v == -1 ? 64 : v));
        EXPECT(net_use_setopt(&u, V4, TOS, v) == 0 && net_use_getopt(&u, V4, TOS) == (v & 0xff));
        EXPECT(net_use_setopt(&u, V6, TCLASS, v) == (in ? 0 : -EINVAL));
        EXPECT(!in || net_use_getopt(&u, V6, TCLASS) == (v == -1 ? 0 : v));
    }
    static const int none[][2] = { { V4, 0 }, { V4, HOPS }, { V4, TCLASS }, { V6, TOS }, { V6, TTL }, { 6, TOS } };
    for (unsigned i = 0; i < sizeof(none) / sizeof(none[0]); i++)
        EXPECT(net_use_setopt(&u, none[i][0], none[i][1], 1) == -ENOPROTOOPT &&
               net_use_getopt(&u, none[i][0], none[i][1]) == -ENOPROTOOPT);
    struct mbuf m = { 0 };
    EXPECT(net_use_setopt(&u, V4, TTL, 7) == 0 && net_use_setopt(&u, V4, TOS, 8) == 0);
    EXPECT(net_use_setopt(&u, V6, HOPS, 0) == 0 && net_use_setopt(&u, V6, TCLASS, 9) == 0);
    net_use_mark(&u, &m, false);
    EXPECT(m.pkt.hops == 8 && m.pkt.tos == 8);
    net_use_mark(&u, &m, true);
    EXPECT(m.pkt.hops == 1 && m.pkt.tos == 9);
    /* A group is 224.0.0.0 to 239.255.255.255, its first byte the lowest: only there does IP_MULTICAST_IF's address count. */
    EXPECT(net_use_group(&u, 0x010000e0u) == 0);
    u.group = 0x0f02000au;
    for (uint32_t first = 0; first < 256; first++)
        EXPECT(net_use_group(&u, 0xe0e0e000u | first) == (first >= 224 && first < 240 ? 0x0f02000au : 0));
}

static const struct host_test tests[] = {
    { "inet digest", test_digest },
    { "inet shared ports", test_use },
    { "inet mapped addresses", test_mapped },
    { "inet strings", test_strings },
    { "inet marks", test_marks },
};

int main(void)
{
    if (getenv("INET_BENCH") != NULL)
        inet_bench();
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
