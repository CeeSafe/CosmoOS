/*
 * test_addr6.c - IPv6 addresses, routes, router discovery and duplicate
 * detection (kernel-services/network/addr6.cee) on the host, with the rest of
 * IPv6 real around it: ipv6.cee, icmp6.cee, nd.cee, ipfrag.cee, netparse.cee
 * and the buffers. The interface registry, the transports, the firewall and
 * the clock are here, and Ethernet, which keeps what is sent.
 *
 * Every advertisement goes in as a frame's payload through ipv6_input, and
 * what the host does is read from the frames that leave, from the tables'
 * listings, and from what a transport would be handed.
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
#include <uapi/cosmo/netctl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* addr6.cee's and nd.cee's functions that only CeeSafe calls. */
bool addr6_owns(uint32_t net, const struct in6_addr *a);
void addr6_start(struct netif *nif);
void addr6_forget(uint32_t index, bool everything);
void addr6_disable(void);
void addr6_age(uint64_t now);
int addr6_set_address(struct netif *nif, const struct in6_addr *addr, uint8_t prefix, bool add);
int addr6_set_route(struct netif *nif, const struct in6_addr *dst, uint8_t prefix, const struct in6_addr *gateway,
                    bool add);
int addr6_set_auto(struct netif *nif, bool on);
uint32_t addr6_link_mtu(uint32_t index);
uint32_t addr6_list_addresses(struct cosmo_netctl_addr6 *out, uint32_t most);
uint32_t addr6_list_routes(struct cosmo_netctl_route6 *out, uint32_t most);
uint32_t addr6_list_servers(struct cosmo_netctl_dns6 *out, uint32_t most);
uint32_t nd_list(struct cosmo_netctl_neigh6 *out, uint32_t most);
bool udp_has_socket(uint32_t net, const struct netaddr *local, const struct netaddr *remote);

/* No raw sockets here. */
void raw_icmp6_input(const struct mbuf *m, const struct ipv6_hdr *ip6);
void raw_icmp6_input(const struct mbuf *m, const struct ipv6_hdr *ip6) { (void)m, (void)ip6; }

#define SEC 1000000000ull

/* ---- the world ---- */

static uint64_t g_now = 100 * SEC;
uint64_t clock_now_ns(void) { return g_now; }
static uint64_t g_random;
uint64_t random_u64(void) { return g_random; }

struct kmem_cache *kmem_cache_create(const char *name, size_t size, size_t align)
{
    (void)align;
    static struct kmem_cache caches[4];
    static unsigned n;
    caches[n].name = name;
    caches[n].object_size = size;
    return &caches[n++];
}
static long g_live;
void *kmem_cache_alloc(struct kmem_cache *c, unsigned flags) { (void)flags; g_live++; return malloc(c->object_size); }
void kmem_cache_free(struct kmem_cache *c, void *p)
{
    (void)c;
    if (p != NULL)
        g_live--;
    free(p);
}

/* lo, eth0 (configures itself), eth1 (by hand). */
static struct netif g_nifs[3];
static long g_refs[3];
static unsigned nif_of(struct kobject *obj) { return (unsigned)(container_of(obj, struct netif, obj) - g_nifs); }
void kobject_get(struct kobject *obj) { g_refs[nif_of(obj)]++; }
void kobject_put(struct kobject *obj) { g_refs[nif_of(obj)]--; }
struct netif *netif_find_index(uint32_t net, unsigned index)
{
    EXPECT(net == 0);
    if (index == 0 || index > 3)
        return NULL;
    g_refs[index - 1]++;
    return &g_nifs[index - 1];
}
struct netif *netif_loopback(uint32_t net) { EXPECT(net == 0); return netif_find_index(0, 1); }
struct netif *netif_default(uint32_t net) { EXPECT(net == 0); return netif_find_index(0, 2); }
bool netif_owns_ipv6(uint32_t net, const struct in6_addr *a)
{
    EXPECT(net == 0);
    return in6_is_loopback(a) || in6_equal(a, &g_nifs[1].ip6_ll) || in6_equal(a, &g_nifs[2].ip6_ll) || addr6_owns(0, a);
}

/* What left: the interface, the destination MAC and the IPv6 packet. */
struct frame { unsigned nif; uint8_t mac[6]; uint32_t len; uint8_t b[1600]; };
static struct frame g_out[16];
static unsigned g_out_n;
static void left_by(struct netif *nif, const uint8_t *mac, struct mbuf *m)
{
    EXPECT(g_out_n < 16);
    struct frame *f = &g_out[g_out_n++ % 16];
    f->nif = (unsigned)(nif - g_nifs) + 1;
    memcpy(f->mac, mac, 6);
    f->len = m_length(m);
    m_copydata(m, 0, f->len, f->b);
    m_freem(m);
}
int ether_output(struct netif *nif, struct mbuf *m, const uint8_t *dst, uint16_t type)
{
    EXPECT(type == 0x86DD);
    left_by(nif, dst, m);
    return 0;
}
int netif_transmit(struct netif *nif, struct mbuf *m) { left_by(nif, (const uint8_t[6]){ 0 }, m); return 0; }

/* The transports: how many datagrams they were handed, and the last one's destination. */
static unsigned g_got;
static struct in6_addr g_got_dst;
void udp_input(struct netif *nif, struct mbuf *m, const struct ipv4_hdr *ip4, const struct ipv6_hdr *ip6)
{
    (void)nif; (void)ip4;
    g_got++;
    g_got_dst = ip6->dst;
    m_freem(m);
}
void tcp_input(struct netif *nif, struct mbuf *m, const struct ipv4_hdr *ip4, const struct ipv6_hdr *ip6)
{
    udp_input(nif, m, ip4, ip6);
}
bool tcp_error_notify(uint32_t net, const struct netaddr *l, const struct netaddr *r, uint32_t s, int e);
bool tcp_error_notify(uint32_t net, const struct netaddr *l, const struct netaddr *r, uint32_t s, int e)
{
    (void)net; (void)l; (void)r; (void)s; (void)e;
    return false;
}
bool tcp_pmtu_notify(uint32_t net, const struct netaddr *l, const struct netaddr *r, uint32_t s, uint16_t m)
{
    EXPECT(net == 0);
    (void)l; (void)r; (void)s; (void)m;
    return false;
}
bool udp_error_notify(uint32_t net, const struct netaddr *l, const struct netaddr *r, int e, struct net_info *w, const struct mbuf *m, uint32_t at)
{
    EXPECT(net == 0);
    (void)l, (void)r, (void)e, (void)w, (void)m, (void)at;
    return false;
}
bool udp_has_socket(uint32_t net, const struct netaddr *l, const struct netaddr *r) { EXPECT(net == 0); (void)l; (void)r; return false; }
bool icmp_ratelimit_allow(void) { return true; }
uint32_t fw_input_verdict6(struct netif *n, struct mbuf *m, const struct in6_addr *s, const struct in6_addr *d, uint8_t p,
                           uint32_t at) { (void)n; (void)m; (void)s; (void)d; (void)p; (void)at; return FW_ACCEPT; }
uint32_t fw_host_verdict6(struct mbuf *m, const struct in6_addr *s, const struct in6_addr *d, uint8_t p, uint32_t at)
{
    (void)m; (void)s; (void)d; (void)p; (void)at;
    return FW_ACCEPT;
}
uint32_t fw_output_verdict6(uint32_t f, struct mbuf *m, const struct in6_addr *s, const struct in6_addr *d, uint8_t p)
{
    (void)f; (void)m; (void)s; (void)d; (void)p;
    return FW_ACCEPT;
}
bool fw_host_flow6_of(uint32_t f, struct mbuf *m, const struct in6_addr *s, const struct in6_addr *d, uint8_t p,
                      struct fw_host_flow6 *o) { (void)f; (void)m; (void)s; (void)d; (void)p; (void)o; return false; }
void fw_host_record6(uint32_t net, const struct fw_host_flow6 *f) { EXPECT(net == 0); (void)f; }

/* ---- helpers ---- */

#define ETH0 (&g_nifs[1])
#define ETH1 (&g_nifs[2])

static struct in6_addr ip(const char *text)   /* full groups or one "::"; the host's inet_pton is not the kernel's */
{
    struct in6_addr a = { { 0 } };
    uint16_t head[8], tail[8];
    unsigned nh = 0, nt = 0;
    bool gap = false;
    for (const char *p = text; *p != '\0';) {
        if (p[0] == ':' && p[1] == ':') {
            gap = true;
            p += 2;
            continue;
        }
        if (*p == ':')
            p++;
        char *end;
        uint16_t v = (uint16_t)strtoul(p, &end, 16);
        if (gap)
            tail[nt++] = v;
        else
            head[nh++] = v;
        p = end;
    }
    for (unsigned i = 0; i < nh; i++)
        a.s6_addr[2 * i] = (uint8_t)(head[i] >> 8), a.s6_addr[2 * i + 1] = (uint8_t)head[i];
    for (unsigned i = 0; i < nt; i++)
        a.s6_addr[16 - 2 * (nt - i)] = (uint8_t)(tail[i] >> 8), a.s6_addr[17 - 2 * (nt - i)] = (uint8_t)tail[i];
    return a;
}

static bool is(const void *a, const char *text)
{
    struct in6_addr want = ip(text);
    return memcmp(a, &want, 16) == 0;
}

/* A packet from `src` to `dst` with an ICMPv6 message or, for UDP, bytes, in on `nif`. */
static void in(struct netif *nif, struct in6_addr src, struct in6_addr dst, uint8_t proto, uint8_t hops, uint8_t *body,
               uint32_t len)
{
    uint8_t h[40] = { 0x60, 0, 0, 0, (uint8_t)(len >> 8), (uint8_t)len, proto, hops };
    memcpy(h + 8, &src, 16);
    memcpy(h + 24, &dst, 16);
    if (proto == IPPROTO_ICMPV6) {
        body[2] = body[3] = 0;
        uint16_t c = cksum_fold(cksum_partial(body, len, cksum_pseudo6(&src, &dst, IPPROTO_ICMPV6, len)));
        memcpy(body + 2, &c, 2);
    }
    struct mbuf *m = m_getcl();
    m_append(m, h, 40);
    m_append(m, body, len);
    ipv6_input(nif, m);
}

static uint8_t g_ra[600];
static uint32_t g_ra_len;
static void put32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24), b[1] = (uint8_t)(v >> 16), b[2] = (uint8_t)(v >> 8), b[3] = (uint8_t)v; }
static void ra(uint16_t lifetime)
{
    memset(g_ra, 0, sizeof(g_ra));
    g_ra[0] = 134;
    g_ra[4] = 64;
    g_ra[6] = (uint8_t)(lifetime >> 8);
    g_ra[7] = (uint8_t)lifetime;
    g_ra_len = 16;
}
static void ra_prefix(const char *prefix, uint8_t bits, uint8_t flags, uint32_t valid, uint32_t preferred)
{
    uint8_t *o = g_ra + g_ra_len;
    o[0] = 3, o[1] = 4, o[2] = bits, o[3] = flags;
    put32(o + 4, valid);
    put32(o + 8, preferred);
    struct in6_addr p = ip(prefix);
    memcpy(o + 16, &p, 16);
    g_ra_len += 32;
}
static void ra_mtu(uint32_t mtu)
{
    uint8_t *o = g_ra + g_ra_len;
    o[0] = 5, o[1] = 1;
    put32(o + 4, mtu);
    g_ra_len += 8;
}
static void ra_dns(uint32_t life, const char *a, const char *b)
{
    uint8_t *o = g_ra + g_ra_len;
    o[0] = 25, o[1] = b != NULL ? 5 : 3;
    put32(o + 4, life);
    struct in6_addr s = ip(a);
    memcpy(o + 8, &s, 16);
    if (b != NULL) {
        s = ip(b);
        memcpy(o + 24, &s, 16);
    }
    g_ra_len += (uint32_t)o[1] * 8;
}
static void ra_from(const char *router, uint8_t hops) { in(ETH0, ip(router), ip("ff02::1"), IPPROTO_ICMPV6, hops, g_ra, g_ra_len); }

static struct cosmo_netctl_addr6 g_a[COSMO_NETCTL_MAX_ADDRS6];
static struct cosmo_netctl_route6 g_r[COSMO_NETCTL_MAX_ROUTES6];
static struct cosmo_netctl_dns6 g_d[COSMO_NETCTL_MAX_DNS6];
static unsigned addresses(void) { return addr6_list_addresses(g_a, COSMO_NETCTL_MAX_ADDRS6); }
static unsigned routes(void) { return addr6_list_routes(g_r, COSMO_NETCTL_MAX_ROUTES6); }
static unsigned servers(void) { return addr6_list_servers(g_d, COSMO_NETCTL_MAX_DNS6); }
static const struct cosmo_netctl_addr6 *listed(const char *addr)
{
    unsigned n = addresses();
    for (unsigned i = 0; i < n; i++)
        if (is(g_a[i].addr, addr))
            return &g_a[i];
    return NULL;
}

static void tick(uint64_t ns)
{
    g_now += ns;
    addr6_age(g_now);
}

/* The one frame out is an ICMPv6 message of this kind from and to these, its checksum right, its hop limit 255. */
static bool sent(unsigned nif, uint8_t kind, const char *from, const char *to)
{
    const uint8_t *b = g_out[0].b;
    uint32_t len = g_out[0].len - 40;
    return g_out_n == 1 && g_out[0].nif == nif && b[6] == IPPROTO_ICMPV6 && b[7] == 255 && b[40] == kind &&
           is(b + 8, from) && is(b + 24, to) &&
           cksum_fold(cksum_partial(b + 40, len, cksum_pseudo6((const struct in6_addr *)(b + 8),
                                                              (const struct in6_addr *)(b + 24), IPPROTO_ICMPV6, len))) == 0;
}

static void setup(void)
{
    static bool done;
    if (!done)
        mbuf_init();
    done = true;
    for (unsigned i = 1; i <= 3; i++)
        addr6_forget(i, true);
    nd_init();
    memset(g_nifs, 0, sizeof(g_nifs));
    static const char *const names[3] = { "lo", "eth0", "eth1" };
    for (unsigned i = 0; i < 3; i++) {
        struct netif *n = &g_nifs[i];
        memcpy(n->name, names[i], strlen(names[i]));
        n->index = i + 1;
        n->mtu = i == 0 ? 65536 : 1500;
        n->flags = NETIF_UP | (i == 0 ? NETIF_LOOPBACK : i == 1 ? NETIF_AUTOCONF : 0);
        memcpy(n->mac, (const uint8_t[6]){ 2, 0, 0, 0, 0, (uint8_t)i }, 6);
    }
    g_nifs[0].ip6_ll = ip("::1");
    g_nifs[1].ip6_ll = ip("fe80::ff:fe00:1");
    g_nifs[2].ip6_ll = ip("fe80::ff:fe00:2");
    g_out_n = 0;
    g_got = 0;
    g_random = 0;
}

static void clean(void)
{
    for (unsigned i = 1; i <= 3; i++) {
        addr6_forget(i, true);
        nd_flush(&g_nifs[i - 1]);
        ipv4_frag_flush(i);
    }
    EXPECT(addresses() == 0 && routes() == 0 && servers() == 0);
    EXPECT(g_live == 0 && g_refs[0] == 0 && g_refs[1] == 0 && g_refs[2] == 0);
}

/* eth0 up, a router heard, its address taken up: 2001:db8:1::ff:fe00:1 by way of fe80::1. */
static void configured(void)
{
    setup();
    addr6_start(ETH0);
    tick(0);
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 86400, 14400);
    ra_from("fe80::1", 255);
    tick(SEC / 2);
    tick(SEC);
    g_out_n = 0;
}

/* ---- the tests ---- */

static void test_start(void)
{
    setup();
    addr6_start(ETH1);                    /* does not configure itself: nothing */
    tick(0);
    EXPECT(g_out_n == 0 && addresses() == 0);
    g_random = SEC / 2;                   /* somewhere in the first second */
    addr6_start(ETH0);
    addr6_start(ETH0);                    /* twice is once */
    tick(0);
    EXPECT(sent(2, 135, "::", "ff02::1:ff00:1") && is(g_out[0].b + 48, "fe80::ff:fe00:1") && g_out[0].len == 64);
    EXPECT(memcmp(g_out[0].mac, (const uint8_t[]){ 0x33, 0x33, 0xff, 0, 0, 1 }, 6) == 0);
    g_out_n = 0;
    tick(SEC / 2);
    EXPECT(sent(2, 133, "fe80::ff:fe00:1", "ff02::2") && g_out[0].len == 56 &&
           memcmp(g_out[0].b + 48, (const uint8_t[]){ 1, 1, 2, 0, 0, 0, 0, 1 }, 8) == 0);
    /* Again after 4 s, twice, and then after 8, 16 ... an hour, until one answers. */
    static const unsigned waits[] = { 4, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 3600, 3600 };
    for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); i++) {
        g_out_n = 0;
        tick(waits[i] * SEC - 1);
        EXPECT(g_out_n == 0);
        tick(1);
        EXPECT(g_out_n == 1 && g_out[0].b[40] == 133);
    }
    ra(0);
    ra_from("fe80::1", 255);
    g_out_n = 0;
    tick(7200 * SEC);
    EXPECT(g_out_n == 0);
    clean();
}

static void test_advertisement(void)
{
    setup();
    addr6_start(ETH0);
    tick(0);
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 86400, 14400);
    ra_prefix("2001:db8:2::", 48, 0x80, 600, 600);         /* on the link, and no address of it */
    ra_prefix("2001:db8:3::", 60, 0x40, 600, 600);         /* not 64 bits: no address */
    ra_prefix("2001:db8:4::", 64, 0x40, 600, 601);         /* preferred past its life: nothing */
    ra_prefix("fe80::", 64, 0xc0, 600, 600);               /* the link's own: nothing */
    ra_prefix("ff0e::", 64, 0xc0, 600, 600);
    ra_mtu(1400);
    ra_dns(1200, "2001:db8:1::53", "fe80::1");
    ra_from("fe80::1", 255);

    const struct cosmo_netctl_addr6 *a = listed("2001:db8:1::ff:fe00:1");
    EXPECT(a != NULL && a->state == COSMO_NETCTL_ADDR6_TENTATIVE && a->prefix == 64 &&
           a->origin == COSMO_NETCTL_ORIGIN6_ROUTER && a->valid_ms == 86400000 && a->preferred_ms == 14400000 &&
           strcmp(a->ifname, "eth0") == 0);
    EXPECT(addresses() == 2);                              /* and the link-local one, being asked about */
    EXPECT(routes() == 3);
    EXPECT(is(g_r[0].dst, "::") && g_r[0].prefix == 0 && is(g_r[0].gateway, "fe80::1") && g_r[0].expires_ms == 1800000);
    EXPECT(is(g_r[1].dst, "2001:db8:1::") && g_r[1].prefix == 64 && is(g_r[1].gateway, "::"));
    EXPECT(is(g_r[2].dst, "2001:db8:2::") && g_r[2].prefix == 48);
    EXPECT(servers() == 2 && is(g_d[0].addr, "2001:db8:1::53") && is(g_d[1].addr, "fe80::1") && g_d[0].expires_ms == 1200000);
    EXPECT(addr6_link_mtu(2) == 1400 && addr6_link_mtu(3) == 0);

    /* Not ours until the link has been silent for a second. */
    struct in6_addr mine = ip("2001:db8:1::ff:fe00:1"), out;
    EXPECT(!addr6_owns(0, &mine));
    g_out_n = 0;
    tick(SEC / 2);
    EXPECT(sent(2, 135, "::", "ff02::1:ff00:1") && is(g_out[0].b + 48, "2001:db8:1::ff:fe00:1"));
    uint8_t bytes[20] = { 0 };
    in(ETH0, ip("fe80::9"), mine, IPPROTO_UDP, 64, bytes, sizeof(bytes));
    struct in6_addr far = ip("2001:db8:9::9");
    ipv6_source_for(0, &far, &out);
    EXPECT(g_got == 0 && in6_equal(&out, &ETH0->ip6_ll));
    tick(SEC);
    EXPECT(addr6_owns(0, &mine) && listed("2001:db8:1::ff:fe00:1")->state == COSMO_NETCTL_ADDR6_VALID);
    in(ETH0, ip("fe80::9"), mine, IPPROTO_UDP, 64, bytes, sizeof(bytes));
    EXPECT(g_got == 1);
    ipv6_source_for(0, &far, &out);
    EXPECT(in6_equal(&out, &mine));
    struct in6_addr near = ip("fe80::9");
    ipv6_source_for(0, &near, &out);
    EXPECT(in6_equal(&out, &ETH0->ip6_ll));
    ipv6_source_for(0, &mine, &out);
    EXPECT(in6_equal(&out, &mine));

    /* What is not a router's on this link changes nothing: a hop on the way, a sender with a far address, a code, an
     * option of no length or longer than the message, a message cut short, and an interface that does not listen. */
    unsigned na = addresses(), nr = routes();
    ra(1800);
    ra_prefix("2001:db8:5::", 64, 0xc0, 600, 600);
    ra_from("fe80::2", 254);
    ra_from("2001:db8::1", 255);
    g_ra[1] = 1;
    ra_from("fe80::2", 255);
    g_ra[1] = 0;
    g_ra[17] = 0;
    ra_from("fe80::2", 255);
    g_ra[17] = 5;
    ra_from("fe80::2", 255);
    g_ra[17] = 4;
    in(ETH0, ip("fe80::2"), ip("ff02::1"), IPPROTO_ICMPV6, 255, g_ra, 15);
    in(ETH1, ip("fe80::2"), ip("ff02::1"), IPPROTO_ICMPV6, 255, g_ra, g_ra_len);
    EXPECT(addresses() == na && routes() == nr);

    /* Sizes no link of ours has are not taken. */
    ra(1800);
    ra_mtu(1279);
    ra_from("fe80::1", 255);
    ra(1800);
    ra_mtu(1501);
    ra_from("fe80::1", 255);
    EXPECT(addr6_link_mtu(2) == 1400);
    clean();
}

static void test_lives(void)
{
    configured();
    struct in6_addr mine = ip("2001:db8:1::ff:fe00:1"), far = ip("2001:db8:9::9"), out;
    /* One that says it is over: two hours are left (RFC 4862 §5.5.3), and it is no longer chosen for what is new. */
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 0, 0);
    ra_prefix("2001:db8:6::", 64, 0xc0, 86400, 86400);
    ra_from("fe80::1", 255);
    EXPECT(listed("2001:db8:1::ff:fe00:1")->valid_ms == 7200000 && listed("2001:db8:1::ff:fe00:1")->preferred_ms == 0);
    tick(SEC / 2);
    tick(SEC);
    ipv6_source_for(0, &far, &out);
    EXPECT(is(&out, "2001:db8:6::ff:fe00:1"));
    /* Under two hours, a shorter life changes nothing; a longer one does. */
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 60, 60);
    ra_from("fe80::1", 255);
    EXPECT(listed("2001:db8:1::ff:fe00:1")->valid_ms > 7190000);
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 7300, 7300);
    ra_from("fe80::1", 255);
    EXPECT(listed("2001:db8:1::ff:fe00:1")->valid_ms == 7300000);
    /* For ever, listed as all ones. */
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 0xffffffff, 0xffffffff);
    ra_from("fe80::1", 255);
    EXPECT(listed("2001:db8:1::ff:fe00:1")->valid_ms == 0xffffffff);
    /* The router goes: its default route with it, at once when it says so and at its time when it does not. */
    EXPECT(ipv6_route(0, &far) == ETH0);
    netif_put(ETH0);
    ra(0);
    ra_from("fe80::1", 255);
    EXPECT(ipv6_route(0, &far) == NULL);
    ra(30);
    ra_from("fe80::1", 255);
    tick(30 * SEC - 1);
    EXPECT(ipv6_route(0, &far) == ETH0);
    netif_put(ETH0);
    g_now++;
    EXPECT(ipv6_route(0, &far) == NULL);                      /* before the worker has looked */
    /* An address at the end of its life goes, and nobody is told anything for it. */
    tick(86400 * SEC);
    EXPECT(listed("2001:db8:6::ff:fe00:1") == NULL && addr6_owns(0, &mine));
    clean();
}

static void test_duplicates(void)
{
    setup();
    addr6_start(ETH0);
    tick(0);
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 86400, 14400);
    ra_prefix("2001:db8:2::", 64, 0xc0, 86400, 14400);
    ra_prefix("2001:db8:3::", 64, 0xc0, 86400, 14400);
    ra_from("fe80::1", 255);
    tick(SEC / 2);
    struct in6_addr a1 = ip("2001:db8:1::ff:fe00:1"), a2 = ip("2001:db8:2::ff:fe00:1"), a3 = ip("2001:db8:3::ff:fe00:1");
    /* Somebody has the first; somebody asks for the second at the same moment; the third is resolved by a neighbour,
     * who will hear nothing. */
    uint8_t na[32] = { 136, 0, 0, 0, 0x20 };
    memcpy(na + 8, &a1, 16);
    na[24] = 2, na[25] = 1, na[31] = 9;
    in(ETH0, a1, ip("ff02::1"), IPPROTO_ICMPV6, 255, na, 32);
    uint8_t ns[32] = { 135 };
    memcpy(ns + 8, &a2, 16);
    in(ETH0, ip("::"), ip("ff02::1:ff00:1"), IPPROTO_ICMPV6, 255, ns, 32);
    memcpy(ns + 8, &a3, 16);
    ns[24] = 1, ns[25] = 1, ns[31] = 9;
    g_out_n = 0;
    in(ETH0, ip("fe80::9"), ip("ff02::1:ff00:1"), IPPROTO_ICMPV6, 255, ns, 32);
    EXPECT(g_out_n == 0);
    tick(SEC);
    EXPECT(listed("2001:db8:1::ff:fe00:1")->state == COSMO_NETCTL_ADDR6_DUPLICATE && !addr6_owns(0, &a1));
    EXPECT(listed("2001:db8:2::ff:fe00:1")->state == COSMO_NETCTL_ADDR6_DUPLICATE && !addr6_owns(0, &a2));
    EXPECT(listed("2001:db8:3::ff:fe00:1")->state == COSMO_NETCTL_ADDR6_VALID && addr6_owns(0, &a3));
    /* Ours now: whoever asks for it is told, one who has no address by telling everybody. */
    in(ETH0, ip("fe80::9"), ip("ff02::1:ff00:1"), IPPROTO_ICMPV6, 255, ns, 32);
    EXPECT(sent(2, 136, "2001:db8:3::ff:fe00:1", "fe80::9") && g_out[0].b[44] == 0x60 && g_out[0].mac[5] == 9 &&
           memcmp(g_out[0].b + 64, (const uint8_t[]){ 2, 1, 2, 0, 0, 0, 0, 1 }, 8) == 0);
    g_out_n = 0;
    in(ETH0, ip("::"), ip("ff02::1:ff00:1"), IPPROTO_ICMPV6, 255, ns, 32);
    EXPECT(sent(2, 136, "2001:db8:3::ff:fe00:1", "ff02::1") && g_out[0].b[44] == 0x20);
    EXPECT(memcmp(g_out[0].mac, (const uint8_t[]){ 0x33, 0x33, 0, 0, 0, 1 }, 6) == 0);
    /* An address that is in use is not lost to a word against it. */
    memcpy(na + 8, &a3, 16);
    in(ETH0, a3, ip("ff02::1"), IPPROTO_ICMPV6, 255, na, 32);
    in(ETH0, ip("fe80::9"), ip("ff02::1"), IPPROTO_ICMPV6, 255, na, 32);
    EXPECT(addr6_owns(0, &a3));
    clean();
}

static struct mbuf *datagram(uint32_t len)
{
    static uint8_t zeros[3000];
    struct mbuf *m = m_getcl();
    m_append(m, zeros, len);
    return m;
}

static void answers(struct netif *nif, const char *who, uint8_t mac)
{
    uint8_t na[32] = { 136, 0, 0, 0, 0x60 };
    struct in6_addr a = ip(who);
    memcpy(na + 8, &a, 16);
    na[24] = 2, na[25] = 1, na[31] = mac;
    in(nif, a, nif->ip6_ll, IPPROTO_ICMPV6, 255, na, 32);
}

static void test_output(void)
{
    configured();
    struct in6_addr far = ip("2001:db8:9::9"), near = ip("2001:db8:1::7");
    /* Beyond the link by the router; on it, straight there. Both parked until the neighbour answers. */
    EXPECT(ipv6_output(datagram(100), NULL, &far, IPPROTO_UDP, 64) == 0);
    EXPECT(sent(2, 135, "fe80::ff:fe00:1", "ff02::1:ff00:1") && is(g_out[0].b + 48, "fe80::1"));
    g_out_n = 0;
    answers(ETH0, "fe80::1", 0x11);
    EXPECT(g_out_n == 1 && g_out[0].mac[5] == 0x11 && is(g_out[0].b + 24, "2001:db8:9::9") &&
           is(g_out[0].b + 8, "2001:db8:1::ff:fe00:1"));
    g_out_n = 0;
    EXPECT(ipv6_output(datagram(3000), NULL, &near, IPPROTO_UDP, 64) == 0);
    EXPECT(is(g_out[0].b + 48, "2001:db8:1::7"));
    g_out_n = 0;
    answers(ETH0, "2001:db8:1::7", 0x77);
    EXPECT(g_out_n == 3 && g_out[2].mac[5] == 0x77 && g_out[0].b[6] == 44);   /* parked, and sent, all of it */
    struct cosmo_netctl_neigh6 n[COSMO_NETCTL_MAX_NEIGH6];
    EXPECT(nd_list(n, COSMO_NETCTL_MAX_NEIGH6) == 2 && is(n[0].addr, "fe80::1") && n[1].mac[5] == 0x77 &&
           n[0].state == COSMO_NETCTL_NEIGH_REACHABLE && strcmp(n[0].ifname, "eth0") == 0 && nd_list(n, 1) == 1);
    /* What the router says the link takes bounds a packet. */
    ra(1800);
    ra_mtu(1400);
    ra_from("fe80::1", 255);
    g_out_n = 0;
    EXPECT(ipv6_output(datagram(1400), NULL, &near, IPPROTO_UDP, 64) == 0 && g_out_n == 2 && g_out[0].len <= 1400);
    /* Nowhere to go, and to ourselves. */
    addr6_set_auto(ETH0, false);
    EXPECT(ipv6_output(datagram(100), NULL, &far, IPPROTO_UDP, 64) == -ENETUNREACH);
    EXPECT(addresses() == 0 && routes() == 0);
    clean();
}

static void test_by_hand(void)
{
    setup();
    struct in6_addr a = ip("2001:db8:a::5"), b = ip("2001:db8:a::6"), none = ip("::"), net = ip("2001:db8:b::"),
                    gw = ip("2001:db8:a::1"), lan = ip("2001:db8:b::9"), out;
    EXPECT(addr6_set_address(ETH1, &a, 64, true) == 0 && addr6_set_address(ETH1, &a, 64, true) == -EEXIST);
    tick(0);
    EXPECT(sent(3, 135, "::", "ff02::1:ff00:5"));          /* asked about, like any other */
    EXPECT(!addr6_owns(0, &a));
    tick(SEC);
    EXPECT(addr6_owns(0, &a) && listed("2001:db8:a::5")->valid_ms == 0xffffffff);
    EXPECT(addr6_set_address(ETH1, &b, 64, true) == 0 && routes() == 1);
    EXPECT(addr6_set_route(ETH1, &net, 48, &gw, true) == 0 && addr6_set_route(ETH1, &net, 48, &gw, true) == -EEXIST);
    EXPECT(ipv6_route(0, &lan) == ETH1);
    netif_put(ETH1);
    ipv6_source_for(0, &lan, &out);
    EXPECT(in6_equal(&out, &a));
    /* The longest prefix wins; of two as long, the one by hand. */
    struct in6_addr host = ip("2001:db8:b::9"), gw2 = ip("2001:db8:a::2");
    EXPECT(addr6_set_route(ETH1, &host, 128, &gw2, true) == 0);
    g_out_n = 0;
    EXPECT(ipv6_output(datagram(10), NULL, &lan, IPPROTO_UDP, 64) == 0 && is(g_out[0].b + 48, "2001:db8:a::2"));
    EXPECT(addr6_set_route(ETH1, &host, 128, &gw2, false) == 0 && addr6_set_route(ETH1, &host, 128, &gw2, false) == -ENOENT);
    g_out_n = 0;
    EXPECT(ipv6_output(datagram(10), NULL, &lan, IPPROTO_UDP, 64) == 0 && is(g_out[0].b + 48, "2001:db8:a::1"));
    /* The network of two addresses goes with the second. */
    EXPECT(addr6_set_address(ETH1, &a, 64, false) == 0 && routes() == 2 && addr6_set_address(ETH1, &a, 64, false) == -ENOENT);
    EXPECT(addr6_set_address(ETH1, &b, 64, false) == 0 && routes() == 1);
    /* What cannot be: a group, the link's own, the loopback's, an IPv4 one, no prefix, bits past it, lo. */
    static const char *const bad[] = { "ff02::1", "fe80::1", "::1", "::", "::ffff:a00:1" };
    for (unsigned i = 0; i < 5; i++) {
        struct in6_addr x = ip(bad[i]);
        EXPECT(addr6_set_address(ETH1, &x, 64, true) == -EINVAL);
        EXPECT(addr6_set_route(ETH1, &x, 128, &none, true) == -EINVAL);
    }
    EXPECT(addr6_set_address(ETH1, &a, 0, true) == -EINVAL && addr6_set_address(ETH1, &a, 129, true) == -EINVAL);
    EXPECT(addr6_set_address(&g_nifs[0], &a, 64, true) == -EINVAL && addr6_set_auto(ETH1, true) == -EINVAL);
    EXPECT(addr6_set_route(ETH1, &lan, 48, &gw, true) == -EINVAL);
    /* Down takes what routers gave and leaves what a hand did; gone takes all. An interface that is down routes nothing. */
    EXPECT(addr6_set_address(ETH1, &a, 64, true) == 0);
    addr6_forget(3, false);
    EXPECT(addresses() == 1 && routes() == 2);
    ETH1->flags &= ~NETIF_UP;
    EXPECT(ipv6_route(0, &lan) == NULL);
    addr6_forget(3, true);
    EXPECT(addresses() == 0 && routes() == 0);
    clean();
}

static void test_switched_off(void)
{
    configured();
    struct in6_addr hand = ip("2001:db8:1::77");
    EXPECT(addr6_set_address(ETH0, &hand, 64, true) == 0);
    EXPECT(addr6_set_auto(ETH0, false) == 0 && addresses() == 1 && routes() == 1);
    ra(1800);
    ra_prefix("2001:db8:1::", 64, 0xc0, 86400, 14400);
    ra_from("fe80::1", 255);
    addr6_forget(2, false);                                /* down and up: still off */
    addr6_start(ETH0);
    ra_from("fe80::1", 255);
    EXPECT(addresses() == 1 && routes() == 1);
    EXPECT(addr6_set_auto(ETH0, true) == 0);
    ra_from("fe80::1", 255);
    EXPECT(listed("2001:db8:1::ff:fe00:1") != NULL);
    clean();
}

/* A link full of liars: more routers, networks and name servers than anybody has, and then anything at all. */
static void test_bounds(void)
{
    configured();
    struct in6_addr hand = ip("2001:db8:ff::1");
    EXPECT(addr6_set_address(ETH0, &hand, 64, true) == 0);
    for (unsigned i = 0; i < 200; i++) {
        char text[64];
        ra(1800);
        for (unsigned k = 0; k < 8; k++) {
            snprintf(text, sizeof(text), "2001:db8:%x::", 0x100 + i * 8 + k);
            ra_prefix(text, 64, 0xc0, 86400, 86400);
        }
        snprintf(text, sizeof(text), "2001:db8::%x", i + 1);
        ra_dns(1200, text, NULL);
        snprintf(text, sizeof(text), "fe80::%x", i + 1);
        ra_from(text, 255);
    }
    unsigned mine = 0, n = addresses();
    for (unsigned i = 0; i < n; i++)
        mine += g_a[i].origin == COSMO_NETCTL_ORIGIN6_ROUTER;
    EXPECT(mine == 4 && listed("2001:db8:1::ff:fe00:1") != NULL && listed("2001:db8:ff::1") != NULL);
    EXPECT(routes() == 9 && servers() == 3);
    static uint64_t x = 0xC05F5FA2026B0023ull;
    for (unsigned i = 0; i < 200000; i++) {
        uint8_t b[120];
        for (unsigned k = 0; k < sizeof(b); k++) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            b[k] = (uint8_t)(x >> 32);
        }
        uint32_t len = 8 + (uint32_t)(x % 112);
        b[0] = 134, b[1] = 0;
        for (uint32_t at = 16; at + 1 < len; at += 8u * (b[at + 1] ? b[at + 1] : 1)) {
            static const uint8_t kinds[] = { 3, 5, 25, 1, 3, 25 }, lengths[] = { 4, 1, 3, 1, 3, 5 };
            unsigned k = b[at] % 6;
            b[at] = kinds[k];
            b[at + 1] = b[at + 1] % 8 ? lengths[k] : (uint8_t)(b[at + 1] >> 3);
        }
        in(ETH0, ip("fe80::1"), ip("ff02::1"), IPPROTO_ICMPV6, 255, b, len);
        if (i % 16 == 0) {
            g_out_n = 0;
            tick(SEC / 2);
        }
    }
    EXPECT(addresses() <= 6 && routes() <= 9 && servers() <= 3);
    clean();
}

static const struct host_test tests[] = {
    { "addr6 start", test_start },
    { "addr6 advertisement", test_advertisement },
    { "addr6 lives", test_lives },
    { "addr6 duplicates", test_duplicates },
    { "addr6 output", test_output },
    { "addr6 by hand", test_by_hand },
    { "addr6 switched off", test_switched_off },
    { "addr6 bounds", test_bounds },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
