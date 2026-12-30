/*
 * test_netdev.c - Networks of their own and the interfaces that are only software (kernel-services/network/netns.cee,
 * netdev.cee, with netif.cee, loopback.cee and mbuf.cee themselves) on the host: roadmap 2.0's container networks
 * (docs/kernel-services/network/netns.md). Frames go through the receive queue as in the kernel: its worker, and the
 * thread that ends networks, are run by the test until they would sleep.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/net/ether.h>
#include <kernel/net/fw.h>
#include <kernel/net/ip.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/sched.h>
#include <kernel/thread.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the CeeSafe files export to one another. */
uint32_t netns_here(void);
uint32_t netns_act(uint32_t net);
void netns_put(uint32_t net);
void net_start_workers(void);
int netns_make(uint32_t *out);
uint32_t netns_count(void);
uint32_t netns_enter(uint32_t net);
bool netns_nth(uint32_t i, uint32_t *out);
int netif_move(struct netif *nif, uint32_t net, const char *name);
int netif_rename(struct netif *nif, const char *name);
int veth_make(uint32_t net, const char *name, const uint8_t *mac, uint32_t there, const char *other, const uint8_t *omac);
int bridge_make(uint32_t net, const char *name, const uint8_t *mac);
int bridge_join(struct netif *bridge, struct netif *nif);
void bridge_part(struct netif *nif);
void bridge_sweep(void);
int netdev_remove(struct netif *nif);
int bridge_attach(const char *name, struct netif *tap, const uint8_t *mac);
void bridge_detach(struct netif *tap);
bool netdev_forwards(void);
void netdev_set_forwards(bool on);
void netdev_addressed(struct netif *nif);

/* ---- memory ---- */

static long g_live, g_cached;
static int g_fail_in = -1;

void *kmalloc(size_t size, unsigned flags)
{
    if (g_fail_in >= 0 && g_fail_in-- == 0)
        return NULL;
    g_live++;
    void *p = malloc(size);
    memset(p, flags & KMEM_ZERO ? 0 : 0xa5, size);
    return p;
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}
struct kmem_cache *kmem_cache_create(const char *name, size_t size, size_t align)
{
    (void)align;
    struct kmem_cache *c = calloc(1, sizeof(*c));
    c->name = name;
    c->object_size = size;
    return c;
}
void *kmem_cache_alloc(struct kmem_cache *c, unsigned flags) { (void)flags; g_cached++; return malloc(c->object_size); }
void kmem_cache_free(struct kmem_cache *c, void *p) { (void)c; g_cached -= p != NULL; free(p); }

/* ---- threads: one that calls, and two that are run until they would sleep ---- */

static struct percpu g_percpu;
static struct thread g_me, g_worker_thread, g_ender_thread;
static uint64_t g_now = 1000000000ull;
static void (*g_worker)(void *);
static void *g_worker_arg;
static void (*g_ender)(void *);
static jmp_buf g_sleep;

struct percpu *arch_percpu_get(void) { return &g_percpu; }
void preempt_enable(void) { g_percpu.preempt_count--; }
void quiesce_read_lock_debug(void) {}
void quiesce_read_unlock_debug(void) {}
void synchronize_quiesce(void) {}
unsigned cpu_count(void) { return 1; }
uint64_t clock_now_ns(void) { return g_now += 1000; }
uint64_t clock_since_ns(uint64_t then) { return g_now > then ? g_now - then : 0; }

struct thread *thread_create_on(void (*entry)(void *arg), void *arg, const char *name, int priority, cpumask_t mask)
{
    (void)name, (void)priority, (void)mask;
    g_worker = entry;
    g_worker_arg = arg;
    return &g_worker_thread;
}
struct thread *thread_create(void (*entry)(void *arg), void *arg, const char *name, int priority)
{
    (void)arg, (void)name, (void)priority;
    g_ender = entry;
    return &g_ender_thread;
}
void thread_put(struct thread *t) { (void)t; }
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_one(struct waitqueue *wq) { (void)wq; return 0; }
void waitqueue_prepare(struct waitqueue *wq, struct wait_entry *e) { (void)wq, (void)e; }
void waitqueue_finish(struct waitqueue *wq, struct wait_entry *e) { (void)wq, (void)e; }
void sched_block_current(void) { longjmp(g_sleep, 1); }

/* One inside another, too: who ends a network waits for the worker. */
static void run(void (*entry)(void *), void *arg, struct thread *as)
{
    struct thread *was = g_percpu.current;
    jmp_buf outer;
    memcpy(outer, g_sleep, sizeof(outer));
    g_percpu.current = as;
    if (setjmp(g_sleep) == 0)
        entry(arg);
    memcpy(g_sleep, outer, sizeof(outer));
    g_percpu.current = was;
}

void mutex_init(struct mutex *m, const char *name) { (void)name; m->owner = NULL; }
void mutex_lock(struct mutex *m) { EXPECT(m->owner == NULL); m->owner = &g_me; }   /* nobody else could give it up */
void mutex_unlock(struct mutex *m) { EXPECT(m->owner != NULL); m->owner = NULL; }
void completion_init(struct completion *c, const char *name) { (void)c, (void)name; }
void complete(struct completion *c) { (void)c; }
void wait_for_completion(struct completion *c) { (void)c; run(g_worker, g_worker_arg, &g_worker_thread); }

void kobject_init(struct kobject *obj, const struct kobject_type *type)
{
    memset(obj, 0, sizeof(*obj));
    obj->type = type;
    obj->refcount = 1;
}
void kobject_track_code(struct kobject *obj, uintptr_t code) { (void)obj, (void)code; }
void kobject_get(struct kobject *obj) { EXPECT(obj->refcount > 0); obj->refcount++; }
void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    if (--obj->refcount == 0)
        obj->type->release(obj);
}

/* ---- the rest of the stack ---- */

bool fwcfg_get_string(const char *key, char *buf, size_t len) { (void)key, (void)buf, (void)len; return false; }
int dhcp_client_start(struct netif *nif) { (void)nif; return 0; }
void dhcp_client_stop(struct netif *nif) { (void)nif; }
void dhcp_client_kick(struct netif *nif) { (void)nif; }
bool dhcp_client_restart(struct netif *nif) { (void)nif; return false; }
void arp_flush(struct netif *nif) { (void)nif; }
void nd_flush(struct netif *nif) { (void)nif; }
void ipv4_routes_drop(uint32_t index, bool lease_only) { (void)index, (void)lease_only; }
void ipv4_frag_flush(uint32_t index) { (void)index; }
void ipv4_pmtu_flush(void) {}
void ipv6_pmtu_flush(void);
void ipv6_pmtu_flush(void) {}
bool addr6_owns(uint32_t net, const struct in6_addr *a);
bool addr6_owns(uint32_t net, const struct in6_addr *a) { (void)net, (void)a; return false; }
void addr6_start(struct netif *nif);
void addr6_start(struct netif *nif) { (void)nif; }
void addr6_forget(uint32_t index, bool everything);
void addr6_forget(uint32_t index, bool everything) { (void)index, (void)everything; }
void addr6_renamed(uint32_t index, const uint8_t *name);
void addr6_renamed(uint32_t index, const uint8_t *name) { (void)index, (void)name; }
void addr6_disable(void);
void addr6_disable(void) {}
void arp_init(void) {}
void nd_init(void) {}
void udp_init(void) {}
void tcp_init(void) {}
void socket_init(void) {}
void sched_dump_register(const char *name, void (*fn)(void)) { (void)name, (void)fn; }
void ipv4_input(struct netif *nif, struct mbuf *m) { (void)nif; m_freem(m); }
void ipv6_input(struct netif *nif, struct mbuf *m) { (void)nif; m_freem(m); }
void random_get_bytes(void *buf, size_t len)
{
    static uint8_t n;
    for (size_t i = 0; i < len; i++)
        ((uint8_t *)buf)[i] = (uint8_t)(0xff - n++);
}

/* What reached an interface: its name, and the frame's first byte after the header. */
static char g_heard[400];
static struct netif *g_came;   /* the interface that the next frames came in by, NULL for what is made here */
void ether_input(struct netif *nif, struct mbuf *m)
{
    uint8_t b[ETH_HLEN + 1];
    EXPECT(m_copydata(m, 0, sizeof(b), b) && m->pkt.rcvif == nif && !(m->flags & M_CSUM_OK) == (g_came != NULL) && m->pkt.net == nif->net);
    size_t n = strlen(g_heard);
    snprintf(g_heard + n, sizeof(g_heard) - n, "%s:%c ", nif->name, b[ETH_HLEN]);
    m_freem(m);
}

static int g_fw;       /* networks with a firewall */
static char g_guests[100];
int fw_net_begin(uint32_t net);
int fw_net_begin(uint32_t net)
{
    EXPECT(net != 0);
    if (g_fail_in >= 0 && g_fail_in-- == 0)
        return -ENOMEM;
    g_fw++;
    return 0;
}
static bool g_no_wall;   /* the network that ends had not got so far */
void fw_net_end(uint32_t net);
void fw_net_end(uint32_t net) { EXPECT(net != 0); g_fw -= !g_no_wall; }
void fw_bridge_attach(uint32_t subnet, uint32_t mask, uint32_t gateway)
{
    size_t n = strlen(g_guests);
    snprintf(g_guests + n, sizeof(g_guests) - n, "+%x/%x %x;", subnet, mask, gateway);
}
void fw_bridge_purge(uint32_t subnet, uint32_t mask);
void fw_bridge_purge(uint32_t subnet, uint32_t mask)
{
    size_t n = strlen(g_guests);
    snprintf(g_guests + n, sizeof(g_guests) - n, "-%x/%x;", subnet, mask);
}
void nat_subnet_purge(uint32_t subnet, uint32_t mask);
void nat_subnet_purge(uint32_t subnet, uint32_t mask) { EXPECT(strlen(g_guests) != 0 && subnet == 0x10a && mask == 0xffffff); }

/* ---- */

static void setup(void)
{
    static bool once;
    g_percpu.current = &g_me;
    if (!once) {
        once = true;
        net_init();
        net_start_workers();
    }
    g_heard[0] = g_guests[0] = '\0';
    g_fail_in = -1;
}

static struct netif *found(uint32_t net, const char *name)
{
    uint32_t was = netns_act(net);
    struct netif *n = netif_find(name);
    netns_act(was);
    if (n != NULL)
        netif_put(n);   /* the registry's reference holds it: nothing else runs here */
    return n;
}

static bool send(struct netif *n, const uint8_t dst[6], char what)
{
    uint8_t b[60] = { 0 };
    memcpy(b, dst, 6);
    memcpy(b + 6, n->mac, 6);
    b[12] = 8;
    b[ETH_HLEN] = (uint8_t)what;
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL && m_append(m, b, sizeof(b)) == 0);
    m->pkt.net = n->net;
    m->pkt.csum_flags = 0;
    m->pkt.rcvif = g_came;
    int rc = netif_transmit(n, m);
    for (int i = 0; i < 4; i++)   /* as many interfaces as a frame passes here */
        run(g_worker, g_worker_arg, &g_worker_thread);
    return rc == 0;
}

static bool heard(const char *want)
{
    bool ok = strcmp(g_heard, want) == 0;
    if (!ok)
        printf("heard \"%s\", expected \"%s\"\n", g_heard, want);
    g_heard[0] = '\0';
    return ok;
}

static unsigned interfaces(uint32_t net)
{
    static struct netif_info all[NETIF_MAX];
    uint32_t was = netns_act(net);
    unsigned n = netif_list(all, NETIF_MAX);
    netns_act(was);
    return n;
}

static const uint8_t ALL[6] = { 255, 255, 255, 255, 255, 255 };

static void test_pair(void)
{
    setup();
    long live = g_live;
    unsigned was = interfaces(0);
    EXPECT(veth_make(0, "a0", NULL, 0, "b0", NULL) == 0);
    struct netif *a = found(0, "a0"), *b = found(0, "b0");
    EXPECT(a != NULL && b != NULL && a->mtu == 1500 && b->mtu == 1500 && !(a->flags & NETIF_UP) && !(b->flags & NETIF_UP));
    EXPECT((a->mac[0] & 3) == 2 && (b->mac[0] & 3) == 2 && memcmp(a->mac, b->mac, 6) != 0);
    netif_set_up(a, true);
    EXPECT(!send(a, b->mac, '1') && heard(""));   /* the other end is down */
    netif_set_up(b, true);
    EXPECT(send(a, b->mac, '2') && heard("b0:2 ") && send(b, a->mac, '3') && heard("a0:3 "));
    struct netif_info info;
    EXPECT(netif_info_by_index(a->index, &info) && info.peer == b->index && info.kind == 1 && info.peer_net == 0);
    EXPECT(veth_make(0, "a0", NULL, 0, "c0", NULL) == -EEXIST && veth_make(0, "c0", NULL, 0, "a0", NULL) == -EEXIST);
    EXPECT(veth_make(0, "c0", NULL, 0, "c0", NULL) == -EEXIST && found(0, "c0") == NULL && interfaces(0) == was + 2);
    netif_get(b);
    EXPECT(netdev_remove(b) == 0 && found(0, "a0") == NULL && found(0, "b0") == NULL);
    EXPECT(netdev_remove(b) == 0);   /* once is enough */
    netif_put(b);
    EXPECT(g_live == live && g_cached == 0);
    for (int i = 0; i < 2; i++) {
        g_fail_in = i;
        EXPECT(veth_make(0, "a0", NULL, 0, "b0", NULL) == -ENOMEM && g_live == live);
    }
    g_fail_in = -1;
    struct netif *lo = found(0, "lo");
    EXPECT(netdev_remove(lo) == -EOPNOTSUPP && interfaces(0) == was);
}

static void test_bridge(void)
{
    setup();
    long live = g_live;
    EXPECT(bridge_make(0, "br", NULL) == 0);
    struct netif *br = found(0, "br"), *p[3], *h[3];
    for (int i = 0; i < 3; i++) {
        char pn[4] = { 'p', (char)('0' + i) }, hn[4] = { 'h', (char)('0' + i) };
        EXPECT(veth_make(0, pn, NULL, 0, hn, NULL) == 0);
        p[i] = found(0, pn);
        h[i] = found(0, hn);
        netif_set_up(p[i], true);
        netif_set_up(h[i], true);
        EXPECT(bridge_join(br, p[i]) == 0);
    }
    EXPECT(bridge_join(br, p[0]) == -EBUSY && bridge_join(br, br) == -ELOOP && bridge_join(p[0], h[0]) == -EOPNOTSUPP);
    EXPECT(bridge_join(br, found(0, "lo")) == -EOPNOTSUPP);
    struct netif_info info;
    EXPECT(netif_info_by_index(p[1]->index, &info) && info.master == br->index);

    EXPECT(send(h[0], h[1]->mac, 'a') && heard(""));   /* the bridge is down */
    netif_set_up(br, true);
    EXPECT(send(h[0], h[1]->mac, 'b') && heard("h1:b h2:b "));   /* nobody has heard of h1 yet */
    EXPECT(send(h[1], h[0]->mac, 'c') && heard("h0:c ") && send(h[0], h[1]->mac, 'd') && heard("h1:d "));
    EXPECT(send(h[2], ALL, 'e') && (heard("br:e h0:e h1:e ")));
    EXPECT(send(h[2], br->mac, 'f') && heard("br:f "));
    EXPECT(send(br, h[1]->mac, 'g') && heard("h1:g ") && send(br, ALL, 'h') && heard("h0:h h1:h h2:h "));
    netif_set_up(p[2], false);
    EXPECT(send(h[0], ALL, 'i') && heard("br:i h1:i "));
    netif_set_up(p[2], true);
    /* What came in from elsewhere is as good as it was: whoever gets it looks at its checksum. */
    g_came = h[2];
    EXPECT(send(h[0], h[1]->mac, 'q') && heard("h1:q "));
    g_came = NULL;
    /* What it knows, it knows for five minutes, and while that port is one. */
    g_now += 301ull * 1000000000ull;
    EXPECT(send(h[0], h[1]->mac, 'j') && heard("h1:j h2:j "));
    EXPECT(send(h[1], h[0]->mac, 'k') && heard("h0:k "));
    bridge_part(p[1]);
    bridge_part(p[1]);
    EXPECT(send(h[0], h[1]->mac, 'l') && heard("h2:l "));
    EXPECT(send(h[1], h[0]->mac, 'm') && heard("p1:m "));   /* its own frames are the machine's again */
    EXPECT(bridge_join(br, p[1]) == 0);
    /* A port that goes leaves by itself. */
    netdev_remove(h[2]);
    EXPECT(send(h[0], ALL, 'n') && heard("br:n h1:n "));

    /* Forwarding: its subnet are guests while the machine forwards, and it has an address. */
    netdev_set_forwards(true);
    EXPECT(g_guests[0] == '\0' && netdev_forwards());
    netif_set_ipv4(br, IPV4_ADDR(10, 1, 0, 1), IPV4_ADDR(255, 255, 255, 0), 0);
    EXPECT(strcmp(g_guests, "+10a/ffffff 100010a;") == 0 && (br->flags & NETIF_FORWARD) && (br->flags & NETIF_MASQUERADE));
    g_guests[0] = '\0';
    netdev_set_forwards(true);
    netdev_addressed(br);
    EXPECT(g_guests[0] == '\0');   /* nothing has changed: whoever has set rules keeps them */
    netif_set_ipv4(br, IPV4_ADDR(10, 1, 0, 2), IPV4_ADDR(255, 255, 255, 0), 0);
    EXPECT(strcmp(g_guests, "-10a/ffffff;+10a/ffffff 200010a;") == 0 && (br->flags & NETIF_FORWARD) && (br->flags & NETIF_MASQUERADE));
    g_guests[0] = '\0';
    netdev_set_forwards(false);
    EXPECT(strcmp(g_guests, "-10a/ffffff;") == 0 && !(br->flags & NETIF_FORWARD) && !(br->flags & NETIF_MASQUERADE));
    netdev_set_forwards(true);
    g_guests[0] = '\0';
    EXPECT(netdev_remove(br) == 0 && strcmp(g_guests, "-10a/ffffff;") == 0 && p[0]->port == 0 && p[1]->port == 0);
    netdev_set_forwards(false);
    EXPECT(send(h[0], ALL, 'o') && heard("p0:o "));
    netdev_remove(p[0]);
    netdev_remove(h[1]);
    EXPECT(g_live == live && g_cached == 0);
}

/* A device's interface, which is no network's to end. */
static int dev_sends(struct netif *nif, struct mbuf *m) { (void)nif; m_freem(m); return 0; }
static const struct netif_ops g_dev_ops = { .transmit = dev_sends, .release = netif_release_static };
static struct netif g_dev[3];

/* One whose driver can take every frame, as a network card's does: what went out by it is written down. */
static char g_wire[200];
static int g_promisc, g_promisc_rc, g_wire_sums;
static int card_sends(struct netif *nif, struct mbuf *m)
{
    uint8_t c;
    (void)nif;
    EXPECT(m_copydata(m, ETH_HLEN, 1, &c));
    size_t n = strlen(g_wire);
    snprintf(g_wire + n, sizeof(g_wire) - n, "%c ", c);
    g_wire_sums += m->pkt.csum_flags != 0;
    m_freem(m);
    return 0;
}
static int card_promisc(struct netif *nif, bool on)
{
    (void)nif;
    EXPECT(on || g_promisc == 1);
    if (g_promisc_rc != 0)
        return g_promisc_rc;
    g_promisc = on;
    return 0;
}
static const struct netif_ops g_card_ops = { .transmit = card_sends, .release = netif_release_static, .promisc = card_promisc };

static bool wire(const char *want)
{
    bool ok = strcmp(g_wire, want) == 0;
    if (!ok)
        printf("on the wire \"%s\", expected \"%s\"\n", g_wire, want);
    g_wire[0] = '\0';
    return ok;
}

/* A frame that the card took from the wire, `size` bytes. */
static void arrives(struct netif *card, const uint8_t dst[6], const uint8_t src[6], char what, size_t size)
{
    static uint8_t b[1600];
    memcpy(b, dst, 6);
    memcpy(b + 6, src, 6);
    b[12] = 8;
    b[ETH_HLEN] = (uint8_t)what;
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL && m_append(m, b, (uint32_t)size) == 0);
    g_came = card;
    netif_rx(card, m);
    for (int i = 0; i < 4; i++)
        run(g_worker, g_worker_arg, &g_worker_thread);
    g_came = NULL;
}

static bool sends(struct netif *n, const uint8_t dst[6], const uint8_t src[6], char what, uint32_t size)
{
    static uint8_t b[1600];
    memcpy(b, dst, 6);
    memcpy(b + 6, src, 6);
    b[12] = 8;
    b[ETH_HLEN] = (uint8_t)what;
    struct mbuf *m = m_getcl();
    EXPECT(m != NULL && m_append(m, b, size) == 0);
    int rc = netif_transmit(n, m);
    for (int i = 0; i < 4; i++)
        run(g_worker, g_worker_arg, &g_worker_thread);
    return rc == 0;
}

/* A card as a port (NET-17): the machine keeps its place on that network, and a guest gets one of its own there. */
static void test_bridge_card(void)
{
    static const uint8_t FAR[6] = { 2, 0, 0, 0, 0, 9 }, OTHER[6] = { 2, 0, 0, 0, 0, 8 };
    static struct netif card;
    setup();
    long live = g_live;
    g_wire[0] = '\0';
    card = (struct netif){ .name = "eth0", .mac = { 2, 0, 0, 0, 0, 1 }, .mtu = 1500, .ops = &g_card_ops };
    EXPECT(netif_register(&card) == 0 && bridge_make(0, "br", NULL) == 0 && veth_make(0, "p", NULL, 0, "g", NULL) == 0);
    struct netif *br = found(0, "br"), *p = found(0, "p"), *g = found(0, "g");
    netif_set_up(&card, true);
    netif_set_up(br, true);
    netif_set_up(p, true);
    netif_set_up(g, true);
    EXPECT(bridge_join(br, p) == 0);

    /* A driver that cannot, one that fails, and one that is a port already. */
    g_dev[0] = (struct netif){ .name = "plain", .mtu = 1500, .ops = &g_dev_ops };
    EXPECT(netif_register(&g_dev[0]) == 0 && bridge_join(br, &g_dev[0]) == -EOPNOTSUPP);
    netif_unregister(&g_dev[0]);
    g_promisc_rc = -EIO;
    EXPECT(bridge_join(br, &card) == -EIO && card.port == 0 && g_promisc == 0);
    g_promisc_rc = 0;
    EXPECT(bridge_join(br, &card) == 0 && g_promisc == 1 && bridge_join(br, &card) == -EBUSY && g_promisc == 1);

    /* The guest and the wire: neither passes through the machine's own interface. */
    EXPECT(send(g, FAR, 'a') && wire("a ") && heard(""));
    arrives(&card, g->mac, FAR, 'b', 60);
    EXPECT(heard("g:b ") && wire(""));
    arrives(&card, ALL, FAR, 'c', 60);
    EXPECT(heard("eth0:c br:c g:c ") && wire(""));   /* and none of it goes back */
    EXPECT(send(g, ALL, 'd') && wire("d ") && heard("eth0:d br:d "));
    arrives(&card, FAR, OTHER, 'e', 60);
    EXPECT(heard("") && wire(""));   /* between two others on the wire, once both are known */

    /* The machine's own place: what is for it, by the wire and from the guest; and what it sends. */
    arrives(&card, card.mac, FAR, 'f', 60);
    EXPECT(heard("eth0:f ") && send(g, card.mac, 'g') && heard("eth0:g ") && wire(""));
    EXPECT(send(&card, FAR, 'h') && wire("h ") && heard("") && send(&card, g->mac, 'i') && wire("") && heard("g:i "));
    EXPECT(send(&card, ALL, 'j') && wire("j ") && heard("g:j "));
    uint8_t nobody[6] = { 2, 9, 9, 9, 9, 9 };
    EXPECT(send(&card, nobody, 'k') && wire("k ") && heard("g:k "));
    /* Nobody else has the machine's address, and nobody learns that it is elsewhere. */
    EXPECT(sends(g, FAR, card.mac, 'l', 60) && wire("") && heard("") && send(&card, FAR, 'm') && wire("m ") && heard(""));
    /* A frame that the card cannot send. */
    EXPECT(sends(g, FAR, g->mac, 'n', ETH_HLEN + 1500) && wire("n ") && sends(g, FAR, g->mac, 'o', ETH_HLEN + 1501) && wire(""));
    EXPECT(g_wire_sums == 0);

    /* A bridge that is down is no obstacle for the machine; a guest has nothing then. */
    netif_set_up(br, false);
    arrives(&card, card.mac, FAR, 'p', 60);
    EXPECT(heard("eth0:p ") && send(&card, FAR, 'q') && wire("q ") && send(g, FAR, 'r') && wire("") && heard(""));
    netif_set_up(br, true);
    /* A bridge that goes lets the card go, which hears only its own again. */
    EXPECT(netdev_remove(br) == 0 && card.port == 0 && g_promisc == 0);
    arrives(&card, card.mac, FAR, 's', 60);
    EXPECT(heard("eth0:s ") && send(&card, FAR, 't') && wire("t ") && heard(""));
    /* A card that goes leaves by itself. */
    EXPECT(bridge_make(0, "br", NULL) == 0 && bridge_join(found(0, "br"), &card) == 0 && g_promisc == 1);
    netif_unregister(&card);
    EXPECT(g_promisc == 0 && netdev_remove(found(0, "br")) == 0 && netdev_remove(p) == 0);
    EXPECT(g_live == live && g_cached == 0);
}

/* Guests on a card's network (netport.cee): its bridge comes with the first and goes with the last. */
static int guest_sends(struct netif *nif, struct mbuf *m)
{
    size_t n = strlen(g_heard);
    uint8_t c;
    EXPECT(m_copydata(m, ETH_HLEN, 1, &c));
    snprintf(g_heard + n, sizeof(g_heard) - n, "%s>%c ", nif->name, c);
    m_freem(m);
    return 0;
}
static const struct netif_ops g_guest_ops = { .transmit = guest_sends, .release = netif_release_static };

static void test_guests(void)
{
    static const uint8_t FAR[6] = { 2, 0, 0, 0, 0, 9 };
    static const uint8_t G[2][6] = { { 2, 5, 5, 5, 5, 1 }, { 2, 5, 5, 5, 5, 3 } };
    static struct netif card, plain, port[2];
    setup();
    long live = g_live;
    unsigned was = interfaces(0);
    g_wire[0] = '\0';
    card = (struct netif){ .name = "eth0", .mac = { 2, 0, 0, 0, 0, 1 }, .mtu = 1500, .ops = &g_card_ops };
    plain = (struct netif){ .name = "eth1", .mac = { 2, 0, 0, 0, 0, 2 }, .mtu = 1500, .ops = &g_dev_ops };
    EXPECT(netif_register(&card) == 0 && netif_register(&plain) == 0);
    netif_set_up(&card, true);
    for (int i = 0; i < 2; i++) {
        port[i] = (struct netif){ .mac = { 2, 0, 0, 0, 1, (uint8_t)i }, .mtu = 1500, .flags = NETIF_NODEFAULT, .ops = &g_guest_ops };
        snprintf(port[i].name, sizeof(port[i].name), "port%d", i);
        EXPECT(netif_register(&port[i]) == 0);
        netif_set_up(&port[i], true);
    }
    /* What cannot be, and leaves nothing behind. */
    EXPECT(bridge_attach("eth9", &port[0], G[0]) == -ENODEV && bridge_attach("eth1", &port[0], G[0]) == -EOPNOTSUPP);
    EXPECT(bridge_attach("lo", &port[0], G[0]) == -EOPNOTSUPP);
    g_promisc_rc = -EIO;
    EXPECT(bridge_attach("eth0", &port[0], G[0]) == -EIO && card.port == 0);
    g_promisc_rc = 0;
    g_fail_in = 0;
    EXPECT(bridge_attach("eth0", &port[0], G[0]) == -ENOMEM);
    g_fail_in = -1;
    EXPECT(port[0].port == 0 && g_promisc == 0 && interfaces(0) == was + 4);

    EXPECT(bridge_attach("eth0", &port[0], G[0]) == 0 && g_promisc == 1 && card.port != 0);
    struct netif *br = found(0, "br-eth0");
    EXPECT(br != NULL && (br->flags & NETIF_UP) != 0 && bridge_attach("eth0", &port[0], G[0]) == -EBUSY);
    EXPECT(bridge_attach("br-eth0", &port[1], G[1]) == 0 && interfaces(0) == was + 5);
    arrives(&card, ALL, FAR, 'a', 60);
    EXPECT(strstr(g_heard, "eth0:a ") && strstr(g_heard, "port0>a ") && strstr(g_heard, "port1>a ") && strlen(g_heard) == 23);
    g_heard[0] = '\0';
    uint8_t one[6] = { 2, 5, 5, 5, 5, 1 }, two[6] = { 2, 5, 5, 5, 5, 3 };
    arrives(&port[0], FAR, one, 'b', 60);
    EXPECT(wire("b ") && heard(""));
    arrives(&port[1], one, two, 'c', 60);
    EXPECT(wire("") && heard("port0>c "));
    arrives(&port[1], card.mac, two, 'd', 60);
    EXPECT(wire("") && heard("eth0:d ") && send(&card, two, 'e') && heard("port1>e ") && wire(""));

    bridge_detach(&port[0]);
    EXPECT(port[0].port == 0 && card.port != 0 && found(0, "br-eth0") == br);
    bridge_detach(&port[1]);
    EXPECT(card.port == 0 && g_promisc == 0 && found(0, "br-eth0") == NULL && interfaces(0) == was + 4);
    bridge_detach(&port[1]);   /* once is enough */

    /* A bridge that somebody else made stays, and one that is taken away under a guest is no harm to it. */
    EXPECT(bridge_make(0, "br-eth0", NULL) == 0 && bridge_attach("eth0", &port[0], G[0]) == 0 && found(0, "br-0") != NULL);
    netdev_remove(found(0, "br-0"));
    EXPECT(port[0].port == 0 && card.port == 0);
    bridge_detach(&port[0]);
    EXPECT(bridge_join(found(0, "br-eth0"), &card) == 0 && bridge_attach("eth0", &port[0], G[0]) == 0 && found(0, "br-0") == NULL);
    bridge_detach(&port[0]);
    EXPECT(card.port != 0 && netdev_remove(found(0, "br-eth0")) == 0 && g_promisc == 0);
    /* An address that somebody has there: the card's, another guest's, the bridge's. It is given back with its guest. */
    EXPECT(bridge_attach("eth0", &port[0], card.mac) == -EADDRINUSE && card.port == 0 && found(0, "br-eth0") == NULL);
    EXPECT(bridge_attach("eth0", &port[0], G[0]) == 0 && bridge_attach("eth0", &port[1], G[0]) == -EADDRINUSE);
    EXPECT(bridge_attach("eth0", &port[1], found(0, "br-eth0")->mac) == -EADDRINUSE && port[1].port == 0);
    bridge_detach(&port[0]);
    EXPECT(bridge_attach("eth0", &port[1], G[0]) == 0);
    /* The bridge goes with its last guest however that one leaves, and when a stranger to it was the last. */
    bridge_part(&port[1]);
    EXPECT(card.port == 0 && g_promisc == 0 && found(0, "br-eth0") == NULL);
    EXPECT(bridge_attach("eth0", &port[1], G[0]) == 0 && veth_make(0, "v", NULL, 0, "w", NULL) == 0);
    EXPECT(bridge_join(found(0, "br-eth0"), found(0, "v")) == 0);
    bridge_detach(&port[1]);
    EXPECT(card.port != 0 && netdev_remove(found(0, "v")) == 0);
    EXPECT(card.port == 0 && found(0, "br-eth0") == NULL && interfaces(0) == was + 4);
    /* And when that stranger is moved to another network, by whoever moved it (rtnetlink). */
    EXPECT(bridge_attach("eth0", &port[1], G[0]) == 0 && veth_make(0, "v", NULL, 0, "w", NULL) == 0);
    struct netif *v = found(0, "v");
    EXPECT(bridge_join(found(0, "br-eth0"), v) == 0);
    bridge_sweep();
    bridge_detach(&port[1]);
    EXPECT(card.port != 0 && g_promisc == 1 && netif_move(v, 0, "u") == 0 && v->port == 0);
    bridge_sweep();
    EXPECT(card.port == 0 && g_promisc == 0 && found(0, "br-eth0") == NULL && netdev_remove(v) == 0 && interfaces(0) == was + 4);
    EXPECT((port[0].flags & NETIF_GUEST) != 0 && (port[1].flags & NETIF_GUEST) != 0 && (card.flags & NETIF_GUEST) == 0);
    netif_unregister(&port[0]);
    netif_unregister(&port[1]);
    netif_unregister(&plain);
    netif_unregister(&card);
    EXPECT(g_live == live && g_cached == 0 && interfaces(0) == was);
}

static void test_networks(void)
{
    setup();
    long live = g_live;
    unsigned was = interfaces(0);
    uint32_t one = 0, two = 0, held = 0;
    EXPECT(netns_make(&one) == 0 && netns_make(&two) == 0 && one != 0 && two != one && netns_count() == 2 && g_fw == 2);
    struct netif *lo = found(one, "lo");
    EXPECT(lo != NULL && lo != found(two, "lo") && lo != found(0, "lo") && !(lo->flags & NETIF_UP) && interfaces(one) == 1);
    EXPECT(netns_nth(one & 127, &held) && held == one);
    netns_put(held);
    EXPECT(!netns_nth(100, &held));

    /* The same names in each; a pair from one to the other, and a bridge that takes only its own network's. */
    EXPECT(veth_make(one, "e", NULL, two, "e", NULL) == 0 && bridge_make(0, "br", NULL) == 0);
    struct netif *a = found(one, "e"), *b = found(two, "e"), *br = found(0, "br");
    EXPECT(a != b && a->net == one && b->net == two && found(0, "e") == NULL && bridge_join(br, a) == -EINVAL);
    struct netif_info info;
    uint32_t back = netns_act(one);
    EXPECT(netif_info_by_index(a->index, &info) && info.peer == b->index && info.peer_net == two);
    EXPECT(!netif_info_by_index(b->index, &info));
    netns_act(back);
    netif_set_up(a, true);
    netif_set_up(b, true);
    EXPECT(send(a, b->mac, '1') && heard("e:1 "));
    /* Moved: down, without its address, by another name where that is taken, and off its bridge. */
    netif_set_ipv4(a, IPV4_ADDR(10, 0, 0, 1), IPV4_ADDR(255, 0, 0, 0), 0);
    EXPECT(netif_owns_ipv4(one, IPV4_ADDR(10, 0, 0, 1)) && !netif_owns_ipv4(0, IPV4_ADDR(10, 0, 0, 1)));
    EXPECT(netif_move(a, 0, "lo") == -EEXIST && netif_move(a, 0, "a b") == -EINVAL && netif_move(a, 0, NULL) == 0);
    EXPECT(found(0, "e") == a && a->net == 0 && !(a->flags & NETIF_UP) && a->ip4.addr == 0 && bridge_join(br, a) == 0);
    EXPECT(netif_rename(a, "br") == -EEXIST && netif_rename(a, "x") == 0 && netif_rename(a, "") == -EINVAL);
    netif_set_up(a, true);
    netif_set_ipv4(a, IPV4_ADDR(10, 0, 0, 1), IPV4_ADDR(255, 0, 0, 0), 0);
    /* What is refused changes nothing. */
    EXPECT(netif_move(a, one, "lo") == -EEXIST && netif_move(a, one, "a/b") == -EINVAL && (a->flags & NETIF_UP) && a->port != 0 &&
           a->ip4.addr == IPV4_ADDR(10, 0, 0, 1) && netif_move(br, one, NULL) == -EINVAL && br->net == 0 &&
           netif_move(lo, 0, "lo1") == -EINVAL && lo->net == one);
    EXPECT(netif_rename(a, "y") == -EBUSY && netif_move(a, one, "z") == 0 && a->port == 0 && found(one, "z") == a);

    /* The end of one: what is only software goes, the other end in another network too; a device comes back. */
    for (unsigned i = 0; i < 2; i++) {
        g_dev[i] = (struct netif){ .name = "dev", .mtu = 1500, .net = i == 0 ? 0 : one, .ops = &g_dev_ops, .mac = { 2, 9, 9, 9, 9, (uint8_t)i } };
        EXPECT(netif_register(&g_dev[i]) == 0);
    }
    char name[16];
    g_dev[2] = (struct netif){ .name = "a b", .mtu = 1500, .ops = &g_dev_ops, .mac = { 2, 9, 9, 9, 9, 2 } };
    EXPECT(netif_register(&g_dev[2]) == -EINVAL);
    snprintf(g_dev[2].name, sizeof(g_dev[2].name), "dev%u", g_dev[1].index);
    EXPECT(netif_register(&g_dev[2]) == 0);   /* so that one is taken too */
    EXPECT(interfaces(one) == 3 && interfaces(two) == 2);
    g_me.netns = one;
    g_me.netacts = one;
    EXPECT(netns_here() == one && netns_enter(0) == one && netns_here() == 0);
    netns_put(one);
    EXPECT(netns_count() == 2);   /* that is the thread's */
    run(g_ender, NULL, &g_ender_thread);
    snprintf(name, sizeof(name), "dev%u", g_dev[1].index + 1);
    EXPECT(netns_count() == 1 && g_fw == 1 && interfaces(two) == 1 && found(0, name) == &g_dev[1] && found(0, "dev") == &g_dev[0]);
    EXPECT(!netns_nth(one & 127, &held));
    netns_put(two);
    run(g_ender, NULL, &g_ender_thread);
    EXPECT(netns_count() == 0 && g_fw == 0);
    for (unsigned i = 0; i < 3; i++) {
        netif_unregister(&g_dev[i]);
        netif_put(&g_dev[i]);
    }
    netdev_remove(br);
    EXPECT(g_live == live && g_cached == 0 && interfaces(0) == was);

    /* Its place is another number's next. */
    EXPECT(netns_make(&two) == 0 && (two & 127) == (one & 127) && two != one);
    netns_put(two);
    run(g_ender, NULL, &g_ender_thread);

    /* As many as there are places, and none for lack of memory: nothing stays. */
    static uint32_t many[127];
    for (unsigned i = 0; i < 127; i++)
        EXPECT(netns_make(&many[i]) == 0);
    EXPECT(netns_make(&one) == -ENOSPC && netns_count() == 127);
    for (unsigned i = 0; i < 127; i++)
        netns_put(many[i]);
    run(g_ender, NULL, &g_ender_thread);
    EXPECT(netns_count() == 0 && g_fw == 0 && g_live == live);
    for (int i = 0; i < 2; i++) {
        g_fail_in = i;
        EXPECT(netns_make(&one) == -ENOMEM);
        g_no_wall = i == 0;
        run(g_ender, NULL, &g_ender_thread);
        g_no_wall = false;
        EXPECT(netns_count() == 0 && g_fw == 0 && g_live == live);
    }
    g_fail_in = -1;
}

int main(void)
{
    static const struct host_test tests[] = {
        { "a pair", test_pair },
        { "a bridge", test_bridge },
        { "a bridge with a card", test_bridge_card },
        { "guests of a card", test_guests },
        { "networks", test_networks },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
