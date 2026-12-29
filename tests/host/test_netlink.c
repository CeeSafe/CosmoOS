/*
 * test_netlink.c - Netlink sockets and NETLINK_ROUTE (kernel-services/network/
 * netlink.c and rtnetlink.c) on the host, over real mbufs; the interfaces,
 * addresses, routes and neighbours are lists of the test's:
 *
 *   dumps     every item once, in whole messages of whole datagrams of at
 *             most a page, ended by NLMSG_DONE; of one family; asked for as
 *             musl does, with one byte behind the header
 *   single    a link by its index and by its name, a route looked up
 *   changes   what each asks of the stack, and what is refused: without the
 *             privilege, for no such link, a second address, an attribute
 *             that is not understood
 *   news      told to those who listen for that group, of what changed only
 *   overflow  a full queue is -ENOBUFS once, and nothing is lost quietly
 *   memory    each allocation failing in turn: nothing is lost or kept
 *   noise     60,000 messages with bytes of theirs changed at random
 *
 * Everything allocated is freed at the end, and the address sanitizer watches.
 */

#include "audit_stub.h"
#include "harness.h"

#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/net/ether.h>
#include <kernel/net/inet.h>
#include <kernel/net/ip.h>
#include <kernel/net/udp.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/process.h>
#include <kernel/socket.h>
#include <kernel/thread.h>

#include <uapi/cosmo/netctl.h>

#include <stdio.h>
#include <string.h>

/* stdlib.h's, whose pid_t is not process.h's. */
void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void free(void *p);

int netlink_attach(struct socket *s, int protocol);
void netlink_release(struct socket *s);
int netlink_bind(struct socket *s, const struct netaddr *a);
int64_t netlink_send(struct socket *s, const void *data, size_t len, const struct netaddr *to);
int netlink_setopt(struct socket *s, int opt, int64_t value);
void rtnetlink_init(void);
void rtnetlink_changed(void);

enum { REQUEST = 1, ACK = 4, REPLACE = 0x100, DUMP = 0x300, EXCL = 0x200, CREATE = 0x400, MULTI = 2 };
enum { ERROR = 2, DONE = 3, NEWLINK = 16, DELLINK, GETLINK, SETLINK, NEWADDR = 20, DELADDR, GETADDR,
       NEWROUTE = 24, DELROUTE, GETROUTE, NEWNEIGH = 28, DELNEIGH, GETNEIGH };
struct nlmsghdr { uint32_t len; uint16_t type, flags; uint32_t seq, port; };

#define A(a, b, c, d) IPV4_ADDR(a, b, c, d)

/* ---- memory, and an allocation that fails when g_fail_in counts down to it ---- */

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
    g_live -= p != NULL;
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
    g_live -= p != NULL;
    free(p);
}

/* ---- the program, its credentials, and what locks and waits come to on one thread ---- */

static struct process g_process = { .pid = 41 };
static struct thread g_thread = { .proc = &g_process };
static struct percpu g_percpu = { .current = &g_thread };
static struct credentials g_cred;

struct percpu *arch_percpu_get(void) { return &g_percpu; }
struct process *process_current(void) { return &g_process; }
const struct credentials *cred_current(void) { return &g_cred; }
void mutex_init(struct mutex *m, const char *name) { (void)m, (void)name; }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }

static int g_error;   /* sock_set_error's last */
void sock_wake(struct socket *s) { (void)s; }
struct socket *sock_wake_ref(struct socket *s) { return s; }
void sock_wake_unref(struct socket *s) { (void)s; }
void sock_set_error(struct socket *s, int err) { (void)s; g_error = err; }

int udp_pcb_init(struct udp_pcb *pcb, uint16_t family)
{
    memset(pcb, 0, sizeof(*pcb));
    pcb->local.family = pcb->remote.family = family;
    mbufq_init(&pcb->rxq, 32, "test");
    return 0;
}

/* ---- the network ---- */

static struct netif_info g_if[NETIF_MAX];
static unsigned g_nif;
static struct ipv4_route_info g_route[IPV4_ROUTES_MAX];
static unsigned g_nroute;
static struct cosmo_netctl_addr6 g_addr6[COSMO_NETCTL_MAX_ADDRS6];
static unsigned g_naddr6;
static struct arp_info g_arp[ARP_TABLE_SIZE];
static unsigned g_narp;
static char g_did[160];   /* the last change asked of the stack */

static struct netif g_nifs[NETIF_MAX];
static uint32_t g_net_of[NETIF_MAX];   /* the network each interface is in */

unsigned netif_list(struct netif_info *out, unsigned max)
{
    unsigned n = 0;
    for (unsigned i = 0; i < g_nif; i++)
        if (g_net_of[i] == harness_net && n++ < max)
            out[n - 1] = g_if[i];
    return n;
}

bool netif_info_by_index(unsigned index, struct netif_info *out)
{
    for (unsigned i = 0; i < g_nif; i++)
        if (g_if[i].index == index && g_net_of[i] == harness_net) {
            *out = g_if[i];
            return true;
        }
    return false;
}

static struct netif *nif_at(unsigned i)
{
    g_nifs[i].index = g_if[i].index;
    g_nifs[i].obj.refcount++;
    return &g_nifs[i];
}

struct netif *netif_find(const char *name)
{
    for (unsigned i = 0; i < g_nif; i++)
        if (strcmp(g_if[i].name, name) == 0 && g_net_of[i] == harness_net)
            return nif_at(i);
    return NULL;
}
struct netif *netif_find_index(uint32_t net, unsigned index)
{
    for (unsigned i = 0; i < g_nif; i++)
        if (g_if[i].index == index && g_net_of[i] == net)
            return nif_at(i);
    return NULL;
}

void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    obj->refcount--;
}

#define DID(...) snprintf(g_did, sizeof(g_did), __VA_ARGS__)
#define AND(...) snprintf(g_did + strlen(g_did), sizeof(g_did) - strlen(g_did), __VA_ARGS__)

/* netns.c's, nsfs.c's and netdev.c's: a second network, 5, is process 77's and what file 9 names. */
static int g_held;
static bool g_no_port;   /* a bridge that takes no more */
uint32_t netns_get(uint32_t net) { g_held += net != 0; return net; }   /* the machine's needs no holding */
void netns_put(uint32_t net) { g_held -= net != 0; }
bool netns_nth(uint32_t i, uint32_t *out);
bool netns_nth(uint32_t i, uint32_t *out)
{
    *out = i == 5 ? 5 : 0;   /* a number's low bits are its place */
    g_held += i == 5;
    return i == 0 || i == 5;
}
int nsfs_net_of(int fd, uint32_t pid, uint32_t *out);
int nsfs_net_of(int fd, uint32_t pid, uint32_t *out)
{
    if (fd >= 0 ? fd != 9 : pid != 77)
        return fd >= 0 ? -EBADF : -ESRCH;
    *out = netns_get(5);
    return 0;
}
static int made(uint32_t net, const char *name)
{
    for (unsigned i = 0; i < g_nif; i++)
        if (g_net_of[i] == net && strcmp(g_if[i].name, name) == 0)
            return -EEXIST;
    g_if[g_nif] = (struct netif_info){ .index = g_nif + 1, .mtu = 1500 };
    snprintf(g_if[g_nif].name, sizeof(g_if[g_nif].name), "%s", name);
    g_net_of[g_nif++] = net;
    return 0;
}
int bridge_make(uint32_t net, const char *name, const uint8_t *mac);
int bridge_make(uint32_t net, const char *name, const uint8_t *mac)
{
    AND("bridge %u %s %d;", net, name, mac != NULL ? mac[5] : -1);
    return made(net, name);
}
int veth_make(uint32_t net, const char *name, const uint8_t *mac, uint32_t there, const char *other, const uint8_t *omac);
int veth_make(uint32_t net, const char *name, const uint8_t *mac, uint32_t there, const char *other, const uint8_t *omac)
{
    AND("pair %u %s %d, %u %s %d;", net, name, mac != NULL ? mac[5] : -1, there, other, omac != NULL ? omac[5] : -1);
    int rc = made(net, name);
    return rc != 0 ? rc : made(there, other);
}
int netdev_remove(struct netif *n);
int netdev_remove(struct netif *n)
{
    AND("remove %u;", n->index);
    if (g_if[n - g_nifs].flags & NETIF_LOOPBACK)
        return -EOPNOTSUPP;
    g_net_of[n - g_nifs] = ~0u;
    return 0;
}
int bridge_join(struct netif *b, struct netif *n);
int bridge_join(struct netif *b, struct netif *n) { AND("join %u %u;", b->index, n->index); return g_no_port ? -ENOSPC : 0; }
void bridge_part(struct netif *n);
void bridge_part(struct netif *n) { AND("leave %u;", n->index); }
void bridge_sweep(void);
void bridge_sweep(void) { AND("sweep;"); }
int netif_move(struct netif *n, uint32_t net, const char *name)
{
    AND("move %u %u %s;", n->index, net, name != NULL ? name : "-");
    g_net_of[n - g_nifs] = net;
    return 0;
}
int netif_rename(struct netif *n, const char *name) { AND("rename %u %s;", n->index, name); return 0; }
void netif_set_ipv4(struct netif *n, uint32_t addr, uint32_t mask, uint32_t gw)
{
    AND("ipv4 %u %x/%x via %x", n->index, addr, mask, gw);
    struct netif_info *f = &g_if[n - g_nifs];
    f->addr = addr, f->mask = mask, f->gateway = gw;
}
int netif_set_mtu(struct netif *n, uint32_t mtu)
{
    AND("mtu %u %u", n->index, mtu);
    if (mtu < 576)
        return -EINVAL;
    g_if[n - g_nifs].mtu = mtu;
    return 0;
}
void netif_set_up(struct netif *n, bool up)
{
    AND("up %u %d", n->index, up);
    g_if[n - g_nifs].flags = up ? g_if[n - g_nifs].flags | NETIF_UP : g_if[n - g_nifs].flags & ~(unsigned)NETIF_UP;
}
bool netif_owns_ipv4(uint32_t net, uint32_t a) { EXPECT(net == 0); return a == A(127, 0, 0, 1) || a == g_if[1].addr; }
bool netif_owns_ipv6(uint32_t net, const struct in6_addr *a) { EXPECT(net == 0); return a->s6_addr[0] == 0; }
struct netif *ipv4_route(uint32_t net, uint32_t dst) { EXPECT(net == 0); return dst == A(8, 8, 8, 8) ? nif_at(1) : dst == A(127, 0, 0, 1) ? nif_at(0) : NULL; }
uint32_t ipv4_source_for(uint32_t net, uint32_t dst) { EXPECT(net == 0); return dst == A(127, 0, 0, 1) ? dst : g_if[1].addr; }
unsigned ipv4_route_list(struct ipv4_route_info *out, unsigned max)
{
    memcpy(out, g_route, sizeof(*out) * (g_nroute < max ? g_nroute : max));
    return g_nroute;
}
int ipv4_route_add(uint32_t dst, uint32_t mask, uint32_t gw, unsigned index, bool lease)
{
    DID("route4 add %x/%x via %x dev %u lease %d", dst, mask, gw, index, lease);
    return 0;
}
int ipv4_route_del(uint32_t dst, uint32_t mask, uint32_t gw, unsigned index)
{
    DID("route4 del %x/%x via %x dev %u", dst, mask, gw, index);
    return -ESRCH;
}
unsigned arp_list(struct arp_info *out, unsigned max)
{
    memcpy(out, g_arp, sizeof(*out) * (g_narp < max ? g_narp : max));
    return g_narp;
}
void arp_flush(struct netif *n) { (void)n; }
int arp_set(struct netif *n, uint32_t ip, const uint8_t mac[6], bool fixed)
{
    DID("arp %u %x %02x fixed %d", n->index, ip, mac[5], fixed);
    return 0;
}
bool arp_lookup(const struct netif *n, uint32_t ip, uint8_t mac[6]) { (void)n, (void)mac; return ip == A(10, 0, 2, 2); }
void arp_delete(const struct netif *n, uint32_t ip) { DID("arp del %u %x", n->index, ip); }
struct netif *ipv6_route(uint32_t net, const struct in6_addr *dst) { EXPECT(net == 0); return dst->s6_addr[0] == 0x20 ? nif_at(1) : NULL; }
void ipv6_source_for(uint32_t net, const struct in6_addr *dst, struct in6_addr *src) { EXPECT(net == 0); (void)dst; src->s6_addr[0] = 0x20; }
unsigned nd_list(struct cosmo_netctl_neigh6 *out, unsigned most) { (void)out, (void)most; return 0; }
unsigned addr6_list_addresses(struct cosmo_netctl_addr6 *out, unsigned most)
{
    memcpy(out, g_addr6, sizeof(*out) * (g_naddr6 < most ? g_naddr6 : most));
    return g_naddr6;
}
unsigned addr6_list_routes(struct cosmo_netctl_route6 *out, unsigned most) { (void)out, (void)most; return 0; }
unsigned addr6_route(uint32_t net, const struct in6_addr *dst, struct in6_addr *hop)
{
    EXPECT(net == 0);
    if (hop != NULL)
        *hop = (struct in6_addr){ .s6_addr = { 0xfe, 0x80, [15] = 1 } };
    return dst->s6_addr[0] == 0x20 ? 2 : 0;
}
int addr6_set_address(struct netif *n, const struct in6_addr *a, uint8_t prefix, bool add)
{
    DID("addr6 %u %02x/%u %d", n->index, a->s6_addr[0], prefix, add);
    return add ? 0 : -ENOENT;
}
int addr6_set_route(struct netif *n, const struct in6_addr *d, uint8_t prefix, const struct in6_addr *gw, bool add)
{
    DID("route6 %u %02x/%u via %02x %d", n->index, d->s6_addr[0], prefix, gw->s6_addr[0], add);
    return 0;
}

static struct net_work *g_work;
static bool g_queued;
static void (*g_run)(void *);
void net_work_init(struct net_work *w, void (*run)(void *), void *arg) { (void)arg; g_work = w; g_run = run; }
bool net_work_queue(struct net_work *w)
{
    EXPECT(w == g_work);
    bool was = g_queued;
    g_queued = true;
    return !was;
}

/* What the worker does when it comes round. */
static void worker(void)
{
    if (g_queued) {
        g_queued = false;
        g_run(NULL);
    }
}

static void network(unsigned links)
{
    memset(g_if, 0, sizeof(g_if));
    memset(g_net_of, 0, sizeof(g_net_of));
    g_nif = links;
    g_if[0] = (struct netif_info){ .name = "lo", .index = 1, .flags = NETIF_UP | NETIF_LOOPBACK, .mtu = 65535,
                                   .addr = A(127, 0, 0, 1), .mask = A(255, 0, 0, 0), .ip6_ll = { .s6_addr = { [15] = 1 } } };
    for (unsigned i = 1; i < links; i++) {
        g_if[i] = (struct netif_info){ .index = i + 1, .flags = NETIF_UP, .mtu = 1500, .mac = { 2, 0, 0, 0, 0, (uint8_t)i },
                                       .addr = A(10, 0, 1 + i, 15), .mask = A(255, 255, 255, 0), .gateway = A(10, 0, 1 + i, 2),
                                       .ip6_ll = { .s6_addr = { 0xfe, 0x80, [15] = (uint8_t)i } } };
        snprintf(g_if[i].name, sizeof(g_if[i].name), "eth%u", i - 1);
    }
    g_nroute = 2;
    g_route[0] = (struct ipv4_route_info){ .ifname = "eth0", .dst = A(10, 0, 2, 0), .mask = A(255, 255, 255, 0), .src = g_if[1].addr };
    g_route[1] = (struct ipv4_route_info){ .ifname = "eth0", .gateway = A(10, 0, 2, 2), .src = g_if[1].addr };
    g_naddr6 = 2;
    g_addr6[0] = (struct cosmo_netctl_addr6){ .ifname = "eth0", .addr = { 0xfe, 0x80, [15] = 1 }, .prefix = 64,
                                              .state = COSMO_NETCTL_ADDR6_TENTATIVE, .origin = COSMO_NETCTL_ORIGIN6_LINK };
    g_addr6[1] = (struct cosmo_netctl_addr6){ .ifname = "eth0", .addr = { 0x20, 1, [15] = 9 }, .prefix = 64, .state = 2,
                                              .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .valid_ms = 90000, .preferred_ms = 0 };
    g_narp = 1;
    g_arp[0] = (struct arp_info){ .ifname = "eth0", .ip = A(10, 0, 2, 2), .mac = { 1, 2, 3, 4, 5, 6 }, .complete = true };
    g_cred.privs = ~0u;
    g_error = 0;
    g_did[0] = '\0';
}

/* ---- a program ---- */

/* A socket of harness_net's. */
static void opened(struct socket *s, uint32_t groups)
{
    struct netaddr a = { .family = 16 };
    memset(s, 0, sizeof(*s));
    s->family = 16;
    s->netns = harness_net;
    EXPECT(netlink_attach(s, 0) == 0);
    memcpy(&a.v6.s6_addr[4], &groups, 4);
    EXPECT(netlink_bind(s, &a) == 0);
}

static union { uint8_t b[4096]; struct nlmsghdr h; } g_out;

static void ask(int type, int flags, const void *body, unsigned n)
{
    memset(&g_out, 0, sizeof(g_out));
    g_out.h = (struct nlmsghdr){ 16 + n, (uint16_t)type, (uint16_t)(REQUEST | flags), 7, 0 };
    memcpy(g_out.b + 16, body, n);
}

static void attr(int type, const void *v, unsigned n)
{
    unsigned at = (g_out.h.len + 3) & ~3u;
    uint16_t head[2] = { (uint16_t)(4 + n), (uint16_t)type };
    memcpy(g_out.b + at, head, 4);
    memcpy(g_out.b + at + 4, v, n);
    g_out.h.len = at + 4 + n;
}

/* An attribute of attributes: those that follow, until closed(). */
static unsigned nest(int type)
{
    attr(type, "", 0);
    return g_out.h.len - 4;
}
static void closed(unsigned at)
{
    uint16_t n = (uint16_t)(g_out.h.len - at);
    memcpy(g_out.b + at, &n, 2);
}
static void text(int type, const char *t) { attr(type, t, (unsigned)strlen(t) + 1); }

static void sent(struct socket *s) { EXPECT(netlink_send(s, g_out.b, g_out.h.len, NULL) == (int64_t)g_out.h.len); }

/* One datagram into g_in: its length, 0 when there is none. */
static union { uint8_t b[8192]; struct nlmsghdr h; int32_t w[8]; } g_in;

static unsigned received(struct socket *s, uint32_t groups)
{
    struct mbuf *m = mbufq_dequeue(&s->udp.rxq);
    if (m == NULL)
        return 0;
    unsigned n = m->pkt.len;
    uint32_t told;
    memcpy(&told, &m->pkt.src.v6.s6_addr[4], 4);
    EXPECT(m->pkt.src.family == 16 && told == groups);
    EXPECT(n >= 16 && n <= 4096 && m_copydata(m, 0, n, g_in.b));
    m_freem(m);
    return n;
}

/* The errno that answers the last message; 1 if what came is no such answer. */
static int answered(struct socket *s)
{
    unsigned n = received(s, 0);
    if (n < 36 || g_in.h.type != ERROR || g_in.h.len != n || g_in.h.seq != 7)
        return 1;
    return g_in.w[4];
}

/* Every message in `n` bytes is whole, its attributes too; how many there are of `type`. */
static unsigned whole(unsigned n, int type, unsigned fixed)
{
    unsigned at = 0, found = 0;
    while (at < n) {
        struct nlmsghdr h;
        memcpy(&h, g_in.b + at, 16);
        EXPECT(h.len >= 16 && h.len <= n - at && (h.len % 4 == 0 || h.type == ERROR));
        if (h.len < 16 || h.len > n - at)
            return found;
        found += h.type == type;
        if (h.type == type)
            for (unsigned k = 16 + fixed; k < h.len;) {
                uint16_t size;
                memcpy(&size, g_in.b + at + k, 2);
                EXPECT(size >= 4 && k + size <= h.len);
                if (size < 4)
                    return found;
                k += (size + 3u) & ~3u;
            }
        at += (h.len + 3) & ~3u;
    }
    return found;
}

static unsigned dumped(struct socket *s, int get, const void *body, unsigned len, unsigned fixed)
{
    unsigned n, found = 0, done = 0;
    ask(get, DUMP, body, len);
    sent(s);
    while ((n = received(s, 0)) != 0) {
        EXPECT(!done);
        found += whole(n, get - 2, fixed);
        done += whole(n, DONE, 4);
    }
    EXPECT(done == 1);
    return found;
}

static void test_dumps(void)
{
    static const uint8_t all[16], four = 2, six = 10;
    struct socket s;
    network(12);
    opened(&s, 0);
    EXPECT(dumped(&s, GETLINK, all, 16, 16) == 12);
    EXPECT(dumped(&s, GETADDR, all, 8, 8) == 12 + 12 + 1);
    EXPECT(dumped(&s, GETADDR, &four, 1, 8) == 12);
    EXPECT(dumped(&s, GETADDR, &six, 1, 8) == 13);
    EXPECT(dumped(&s, GETROUTE, &four, 1, 12) == 2);
    EXPECT(dumped(&s, GETROUTE, all, 12, 12) == 2 + 11);   /* and fe80::/64 on each */
    EXPECT(dumped(&s, GETNEIGH, all, 12, 12) == 1);
    netlink_release(&s);
}

static void test_single(void)
{
    struct socket s, t;
    uint32_t link[4] = { 0, 3, 0, 0 }, dst = A(8, 8, 8, 8), away = A(9, 9, 9, 9);
    uint8_t route[12] = { 2, 32 };
    network(4);
    opened(&s, 0);
    opened(&t, 0);
    EXPECT(s.udp.local.v6.s6_addr[0] == 41);   /* the process's number, for its first */
    EXPECT(memcmp(s.udp.local.v6.s6_addr, t.udp.local.v6.s6_addr, 4) != 0);
    ask(GETLINK, 0, link, 16);
    sent(&s);
    EXPECT(whole(received(&s, 0), NEWLINK, 16) == 1 && g_in.w[5] == 3 && g_in.h.port == 41 && g_in.h.flags == 0);
    link[1] = 0;
    ask(GETLINK, ACK, link, 16);
    attr(3, "eth2", 5);
    sent(&s);
    EXPECT(whole(received(&s, 0), NEWLINK, 16) == 1 && g_in.w[5] == 4 && answered(&s) == 0);
    ask(GETLINK, 0, link, 16);
    attr(3, "eth9", 5);
    sent(&s);
    EXPECT(answered(&s) == -ENODEV);
    ask(GETROUTE, 0, route, 12);
    attr(1, &dst, 4);
    sent(&s);
    EXPECT(whole(received(&s, 0), NEWROUTE, 12) == 1);
    ask(GETROUTE, 0, route, 12);
    attr(1, &away, 4);
    sent(&s);
    EXPECT(answered(&s) == -ENETUNREACH);
    /* Two in one send, and one cut short, which nothing answers. */
    ask(GETROUTE, 0, route, 12);
    attr(1, &away, 4);
    memcpy(g_out.b + 36, g_out.b, 36);
    memcpy(g_out.b + 72, g_out.b, 36);
    EXPECT(netlink_send(&s, g_out.b, 100, NULL) == 100);
    EXPECT(answered(&s) == -ENETUNREACH && answered(&s) == -ENETUNREACH && received(&s, 0) == 0);
    netlink_release(&s);
    netlink_release(&t);
    EXPECT(netlink_attach(&s, 77) == -EPROTONOSUPPORT);
}

static int did(struct socket *s, const char *want)
{
    int rc = answered(s);
    if (strcmp(g_did, want) != 0)
        printf("asked \"%s\", expected \"%s\"\n", g_did, want);
    EXPECT(strcmp(g_did, want) == 0);
    g_did[0] = '\0';
    return rc;
}

static void test_changes(void)
{
    struct socket s;
    uint32_t link[4] = { 0, 2, 0, 1 }, mtu = 1400, small = 100, a = A(192, 168, 1, 7), dev = 2, odd = 5;
    uint8_t addr[8] = { 2, 24, 0, 0, 2 }, route[12] = { 2, 24, 0, 0, 254, 4, 0, 1 }, neigh[12] = { 2, 0, 0, 0, 2, 0, 0, 0, 0x80 };
    uint8_t six[16] = { 0x20, 1 }, mac[6] = { 1, 2, 3, 4, 5, 9 };
    network(3);
    opened(&s, 0);
    ask(SETLINK, ACK, link, 16);   /* flags 0 of the change 1: down */
    sent(&s);
    EXPECT(did(&s, "up 2 0") == 0);
    link[3] = 0;
    ask(NEWLINK, ACK, link, 16);
    attr(4, &mtu, 4);
    sent(&s);
    EXPECT(did(&s, "mtu 2 1400") == 0);
    ask(NEWLINK, ACK, link, 16);
    attr(4, &small, 4);
    sent(&s);
    EXPECT(did(&s, "mtu 2 100") == -EINVAL);
    ask(NEWLINK, ACK | CREATE | EXCL, link, 16);
    sent(&s);
    EXPECT(did(&s, "") == -EEXIST);
    ask(NEWLINK, ACK, link, 16);
    attr(5, &odd, 4);   /* IFLA_LINK: one on top of another is not made here */
    sent(&s);
    EXPECT(did(&s, "") == -EOPNOTSUPP);

    ask(NEWADDR, ACK | CREATE | EXCL, addr, 8);
    attr(2, &a, 4);
    sent(&s);
    EXPECT(did(&s, "") == -EOPNOTSUPP);   /* it has one */
    ask(NEWADDR, ACK | REPLACE, addr, 8);
    attr(2, &a, 4);
    sent(&s);
    EXPECT(did(&s, "ipv4 2 701a8c0/ffffff via 0") == 0);
    ask(DELADDR, ACK, addr, 8);
    attr(2, &a, 4);
    sent(&s);
    EXPECT(did(&s, "ipv4 2 0/0 via 0") == 0);
    ask(DELADDR, ACK, addr, 8);
    attr(2, &a, 4);
    sent(&s);
    EXPECT(did(&s, "") == -EADDRNOTAVAIL);
    addr[4] = 77;
    ask(NEWADDR, ACK, addr, 8);
    attr(2, &a, 4);
    sent(&s);
    EXPECT(did(&s, "") == -ENODEV);
    addr[0] = 10, addr[1] = 64, addr[4] = 2;
    ask(NEWADDR, ACK, addr, 8);
    attr(1, six, 16);
    sent(&s);
    EXPECT(did(&s, "addr6 2 20/64 1") == 0);
    addr[1] = 129;
    ask(NEWADDR, ACK, addr, 8);
    attr(1, six, 16);
    sent(&s);
    EXPECT(did(&s, "") == -EINVAL);

    ask(NEWROUTE, ACK | CREATE | EXCL, route, 12);
    attr(1, &a, 4);
    attr(4, &dev, 4);
    sent(&s);
    EXPECT(did(&s, "route4 add 701a8c0/ffffff via 0 dev 2 lease 0") == 0);
    ask(DELROUTE, ACK, route, 12);
    attr(1, &a, 4);
    sent(&s);
    EXPECT(did(&s, "route4 del 701a8c0/ffffff via 0 dev 0") == -ESRCH);
    route[4] = 100;   /* another table */
    ask(NEWROUTE, ACK | CREATE, route, 12);
    attr(1, &a, 4);
    attr(4, &dev, 4);
    sent(&s);
    EXPECT(did(&s, "") == -EOPNOTSUPP);
    memset(route, 0, sizeof(route));
    route[0] = 10;
    ask(NEWROUTE, ACK | CREATE, route, 12);
    attr(5, six, 16);
    sent(&s);
    EXPECT(did(&s, "route6 2 00/0 via 20 1") == 0);

    ask(NEWNEIGH, ACK | CREATE, neigh, 12);
    attr(1, &a, 4);
    attr(2, mac, 6);
    sent(&s);
    EXPECT(did(&s, "arp 2 701a8c0 09 fixed 1") == 0);
    ask(DELNEIGH, ACK, neigh, 12);
    attr(1, &a, 4);
    sent(&s);
    EXPECT(did(&s, "") == -ENOENT);

    g_cred.privs = 0;
    for (int type = NEWLINK; type <= DELNEIGH; type++)
        if (type % 4 != 2) {
            ask(type, ACK, link, 16);
            sent(&s);
            EXPECT(did(&s, "") == -EPERM);
        }
    static const uint8_t all[16];
    EXPECT(dumped(&s, GETLINK, all, 16, 16) == 3);   /* reading takes none */
    for (unsigned i = 0; i < 3; i++)
        EXPECT(g_nifs[i].obj.refcount == 0);
    netlink_release(&s);
}

/* A new link of `kind`; `name` and `peer` may be null, and the peer is in process `pid`'s network, or here for 0. */
static void new_link(const char *name, const char *kind, const char *peer, uint32_t pid, uint32_t flags)
{
    uint32_t link[4] = { 0, 0, flags, flags };
    ask(NEWLINK, ACK | CREATE | EXCL, link, 16);
    if (name != NULL)
        text(3, name);
    unsigned info = nest(18);
    text(1, kind);
    if (peer != NULL) {
        unsigned data = nest(2), other = g_out.h.len;
        static const uint8_t none[16];
        attr(1, none, 16);
        text(3, peer);
        if (pid != 0)
            attr(19, &pid, 4);
        closed(other);
        closed(data);
    }
    closed(info);
}

/* Links that are only software, and networks: made, moved, renamed, joined to a bridge, removed. */
static void test_links(void)
{
    struct socket s;
    uint32_t link[4] = { 0, 2, 0, 0 }, pid = 77, fd = 9, bad = 8, master = 3, none = 0;
    network(3);
    opened(&s, 0);
    new_link("br0", "bridge", NULL, 0, 1);
    sent(&s);
    EXPECT(did(&s, "bridge 0 br0 -1;up 4 1") == 0);
    new_link("br0", "bridge", NULL, 0, 0);
    sent(&s);
    EXPECT(did(&s, "") == -EEXIST);
    new_link(NULL, "bridge", NULL, 0, 0);   /* a name of its own choosing */
    sent(&s);
    EXPECT(did(&s, "bridge 0 bridge0 -1;") == 0);
    new_link("x", "vlan", NULL, 0, 0);
    sent(&s);
    EXPECT(did(&s, "") == -EOPNOTSUPP);
    new_link("v%d", "veth", "eth0", 77, 0);
    sent(&s);
    EXPECT(did(&s, "pair 0 v0 -1, 5 eth0 -1;") == 0);
    new_link("v%d", "veth", "eth0", 78, 0);
    sent(&s);
    EXPECT(did(&s, "") == -ESRCH);
    new_link("v%d", "veth", NULL, 0, 0);
    sent(&s);
    EXPECT(did(&s, "pair 0 v1 -1, 0 veth0 -1;") == 0);
    new_link("veth1", "veth", NULL, 0, 0);   /* the end that is not named is not given the other's name */
    sent(&s);
    EXPECT(did(&s, "pair 0 veth1 -1, 0 veth2 -1;") == 0);
    new_link(NULL, "veth", "veth3", 0, 0);
    sent(&s);
    EXPECT(did(&s, "pair 0 veth4 -1, 0 veth3 -1;") == 0);
    new_link(NULL, "veth", NULL, 0, 0);
    sent(&s);
    EXPECT(did(&s, "pair 0 veth6 -1, 0 veth5 -1;") == 0);
    g_no_port = true;   /* nothing is left of one that cannot be all it was asked to be */
    new_link("v9", "bridge", NULL, 0, 0);
    attr(10, &master, 4);
    sent(&s);
    EXPECT(did(&s, "bridge 0 v9 -1;leave 16;join 3 16;remove 16;") == -ENOSPC);
    g_no_port = false;

    ask(SETLINK, ACK, link, 16);
    attr(10, &master, 4);
    text(3, "lan0");
    sent(&s);
    EXPECT(did(&s, "rename 2 lan0;leave 2;join 3 2;") == 0);
    g_if[1].master = 3;
    ask(SETLINK, ACK, link, 16);
    attr(10, &none, 4);
    sent(&s);
    EXPECT(did(&s, "leave 2;") == 0);
    ask(SETLINK, ACK, link, 16);
    attr(28, &bad, 4);
    sent(&s);
    EXPECT(did(&s, "") == -EBADF);
    ask(SETLINK, ACK, link, 16);
    attr(28, &fd, 4);
    text(3, "eth9");
    sent(&s);
    EXPECT(did(&s, "move 2 5 eth9;sweep;") == 0);
    ask(SETLINK, ACK, link, 16);   /* it is not here any more */
    attr(19, &pid, 4);
    sent(&s);
    EXPECT(did(&s, "") == -ENODEV);
    link[1] = 3;
    ask(DELLINK, ACK, link, 16);
    sent(&s);
    EXPECT(did(&s, "remove 3;") == 0);
    link[1] = 1;
    ask(DELLINK, ACK, link, 16);
    sent(&s);
    EXPECT(did(&s, "remove 1;") == -EOPNOTSUPP);
    EXPECT(g_held == 0 && harness_net == 0);
    for (unsigned i = 0; i < g_nif; i++)
        EXPECT(g_nifs[i].obj.refcount == 0);
    netlink_release(&s);

    /* A socket is its network's: what it lists, and what it hears of. */
    struct socket here, there;
    static const uint8_t all[16];
    network(3);
    g_net_of[2] = 5;
    opened(&here, 1);
    harness_net = 5;
    opened(&there, 1);
    harness_net = 0;
    EXPECT(dumped(&here, GETLINK, all, 16, 16) == 2 && dumped(&there, GETLINK, all, 16, 16) == 1);
    rtnetlink_changed();
    worker();
    while (received(&here, 1) != 0 || received(&there, 1) != 0) {}
    g_if[2].mtu = 1300;
    rtnetlink_changed();
    worker();
    EXPECT(received(&here, 1) == 0 && whole(received(&there, 1), NEWLINK, 16) == 1 && g_in.w[5] == 3);
    g_if[1].mtu = 1300;
    rtnetlink_changed();
    worker();
    EXPECT(received(&there, 1) == 0 && whole(received(&here, 1), NEWLINK, 16) == 1 && g_in.w[5] == 2);
    netlink_release(&here);
    netlink_release(&there);
    EXPECT(g_held == 0 && harness_net == 0);
}

static void test_news(void)
{
    struct socket links, addresses, deaf;
    network(3);
    rtnetlink_changed();
    EXPECT(!g_queued);   /* nobody listens */
    opened(&deaf, 0);
    opened(&links, 1);
    opened(&addresses, 0x10);
    rtnetlink_changed();
    worker();
    EXPECT(received(&links, 1) == 0);   /* nothing had changed */
    g_if[1].mtu = 1300;
    rtnetlink_changed();
    rtnetlink_changed();
    worker();
    EXPECT(whole(received(&links, 1), NEWLINK, 16) == 1 && g_in.w[5] == 2 && received(&links, 1) == 0);
    g_if[2].addr = A(10, 9, 9, 9);
    rtnetlink_changed();
    worker();
    EXPECT(whole(received(&addresses, 0x10), DELADDR, 8) == 1);
    EXPECT(whole(received(&addresses, 0x10), NEWADDR, 8) == 1 && received(&addresses, 0x10) == 0);
    g_nif = 2;   /* the third goes */
    rtnetlink_changed();
    worker();
    EXPECT(whole(received(&links, 1), DELLINK, 16) == 1 && whole(received(&addresses, 0x10), DELADDR, 8) == 1);
    EXPECT(netlink_setopt(&links, 2, 1) == 0 && netlink_setopt(&deaf, 1, 1) == 0 && netlink_setopt(&deaf, 1, 33) == -EINVAL);
    g_if[1].mtu = 1301;
    rtnetlink_changed();
    worker();
    EXPECT(received(&links, 1) == 0 && whole(received(&deaf, 1), NEWLINK, 16) == 1);
    netlink_release(&links);
    netlink_release(&addresses);
    netlink_release(&deaf);
    g_if[1].mtu = 1302;
    rtnetlink_changed();
    EXPECT(!g_queued);
}

static void test_overflow(void)
{
    static const uint8_t all[16];
    struct socket s;
    network(32);
    opened(&s, 0);
    unsigned asked = 0;
    while (g_error == 0 && asked < 10000) {
        ask(GETLINK, DUMP, all, 16);
        sent(&s);
        asked++;
    }
    EXPECT(g_error == -ENOBUFS && asked > 10 && asked < 10000);
    unsigned n, bytes = 0;
    while ((n = received(&s, 0)) != 0)
        bytes += n;
    EXPECT(bytes > 200000);
    g_error = 0;
    EXPECT(dumped(&s, GETLINK, all, 16, 16) == 32 && g_error == 0);
    netlink_release(&s);
}

static void test_memory(void)
{
    static const uint8_t all[16];
    struct socket s;
    network(6);
    opened(&s, 0);
    int k = 0, failed = 0;
    for (;; k++) {
        ask(GETLINK, DUMP | ACK, all, 16);
        g_fail_in = k;
        sent(&s);
        bool ran_out = g_fail_in < 0;
        g_fail_in = -1;
        unsigned n, done = 0;
        while ((n = received(&s, 0)) != 0)
            done += whole(n, DONE, 4);
        EXPECT(done == 1 || g_error == -ENOBUFS || g_in.w[4] == -ENOMEM);   /* told, one way or another */
        failed += done != 1;
        g_error = 0;
        if (!ran_out)
            break;
    }
    EXPECT(k > 5 && failed > 3);
    g_fail_in = 0;
    struct socket t = { .family = 16 };
    EXPECT(netlink_attach(&t, 0) == -ENOMEM);
    g_fail_in = -1;
    netlink_release(&t);
    netlink_release(&s);
}

static void test_noise(void)
{
    static const uint8_t types[] = { NEWLINK, DELLINK, GETLINK, SETLINK, NEWADDR, DELADDR, GETADDR, NEWROUTE, DELROUTE,
                                     GETROUTE, NEWNEIGH, DELNEIGH, GETNEIGH, 200 };
    struct socket s;
    uint64_t r = 0xC05F5FA2026C0001ull;
    network(5);
    opened(&s, 0);
    for (int i = 0; i < 60000; i++) {
        uint8_t body[16] = { (uint8_t)(i & 1 ? 2 : 10), 24 };
        uint32_t word[4] = { A(10, 0, 0, 1), 0x20, 3, 4 };
        ask(types[i % 14], (i / 14 % 2 ? DUMP : 0) | ACK, body, i % 14 < 4 ? 16 : i % 14 < 7 ? 8 : 12);
        for (int k = 0; k < i / 28 % 4; k++)
            attr(1 + (i / 3 + k) % 8, word, i & 1 ? 4 : 16);
        unsigned size = g_out.h.len < 128 ? g_out.h.len : 128;
        for (int k = 0; k < 1 + i % 3; k++) {
            r ^= r << 13, r ^= r >> 7, r ^= r << 17;
            g_out.b[r % size] = (uint8_t)(r >> 32);
        }
        unsigned len = 16 + (unsigned)(r >> 40) % 100;
        uint8_t *exact = malloc(len);   /* the sanitizer sees one byte too many */
        memcpy(exact, g_out.b, len);
        EXPECT(netlink_send(&s, exact, len, NULL) == (int64_t)len);
        free(exact);
        unsigned n;
        while ((n = received(&s, 0)) != 0)
            whole(n, -1, 0);
    }
    for (unsigned i = 0; i < 5; i++)
        EXPECT(g_nifs[i].obj.refcount == 0);
    netlink_release(&s);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "dumps", test_dumps },       { "single", test_single },     { "changes", test_changes },
        { "links", test_links },       { "news", test_news },         { "overflow", test_overflow }, { "memory", test_memory },
        { "noise", test_noise },
    };
    mbuf_init();
    rtnetlink_init();
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    /* What a first listener had noted is kept for the next one: a list for each of the two networks that had one. */
    if (g_live != 2) {
        printf("%ld allocations left\n", g_live);
        rc = 1;
    }
    return rc;
}
