/*
 * netif.h - Network interfaces and the receive path.
 *
 * A driver implements netif_ops and calls netif_rx() from its completion path; the stack never names a driver
 * (invariant 5). All protocol input runs on the network worker thread; output runs on the caller.
 */

#ifndef KERNEL_NETIF_H
#define KERNEL_NETIF_H

#include <kernel/list.h>
#include <kernel/mbuf.h>
#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <kernel/types.h>

#define NETIF_UP       (1u << 0)
#define NETIF_LOOPBACK (1u << 1)
#define NETIF_NOARP    (1u << 2)
#define NETIF_GONE     (1u << 3)   /* netif_unregister ran: no transmit, no receive */
#define NETIF_NODEFAULT (1u << 4)  /* never the machine's default interface (a tap: a point-to-point owner link) */
#define NETIF_FORWARD  (1u << 5)  /* forward IPv4 datagrams arriving here that are not for the host (a tap, never the real NIC) */
#define NETIF_MASQUERADE (1u << 6) /* masquerade flows forwarded from here: rewrite source to the egress address (a tap) */
#define NETIF_MANY     (1u << 8)   /* a bridge: whoever is on its subnet is a guest of its own (a tap has one) */
#define NETIF_AUTOCONF (1u << 7)   /* a NIC driver's interface: IPv4 from fw_cfg opt/cosmo/ipv4, else DHCP (kernel/net/dhcp.h) */
#define NETIF_RP_STRICT (1u << 9)  /* a datagram whose answer would not go out here is dropped (RFC 3704: Linux's rp_filter 1) */
#define NETIF_RP_LOOSE (1u << 10)  /* one whose source nothing here could answer at all is (rp_filter 2) */
#define NETIF_ARP_NOTIFY (1u << 11) /* its address is told to the link when it gets one or comes up (arp_notify) */
#define NETIF_GUEST (1u << 12)     /* /dev/net/port's: a bridge's port or nothing, never an interface of the machine's own */
#define NETIF_NOCARRIER (1u << 13) /* its driver's word: no link (a Wi-Fi interface that has joined no network) */
#define NETIF_DORMANT (1u << 14)   /* set up, and not NETIF_UP only for want of a link: up when the link comes */

/* nif->caps, set by the driver before netif_register (unit 11). */
#define NETIF_CAP_TXCSUM (1u << 0)   /* finishes NET_CSUM_* transport checksums (virtio NEEDS_CSUM) */
#define NETIF_CAP_RXCSUM (1u << 1)   /* may mark received packets M_CSUM_OK */

struct netif;

struct netif_ops {
    /* Takes the packet; any errno. Runs inside a read-side section (docs/kernel/quiesce/): must not sleep. */
    int (*transmit)(struct netif *nif, struct mbuf *m);
    /* Mandatory: the last reference is gone; free the memory the netif is in (netif_release_static for a static one). */
    void (*release)(struct netif *nif);
    /* Optional diagnostic: descriptors handed to the device and not yet completed, and the ring's capacity in
     * `*capacity`. A statistic (racy against the completion path); any context. NULL: unknown. */
    unsigned (*tx_pending)(struct netif *nif, unsigned *capacity);
    void (*remove)(struct netif *nif);   /* takes an interface that is only software away; NULL: a device's stays */
    int (*promisc)(struct netif *nif, bool on);   /* a device's: frames for any address, so it can be a bridge's port. Sleeps */
};

struct netif_stats {
    uint64_t rx_packets, rx_bytes, rx_dropped, rx_errors;
    uint64_t tx_packets, tx_bytes, tx_dropped, tx_errors;
};

struct netif {
    struct kobject obj;
    char name[16];
    unsigned index;
    uint8_t mac[6];
    uint32_t mtu;
    unsigned flags;
    struct netif_ip4 {                  /* named, so CeeSafe can import it (its type-system.md §31.1) */
        uint32_t addr, mask, gateway;   /* network byte order; 0 = unset */
    } ip4;
    struct in6_addr ip6_ll;
    const struct netif_ops *ops;
    void *priv;
    unsigned caps;                      /* NETIF_CAP_* */
    struct netif_stats stats;
    struct list_node link;
    spinlock_t lock;
    uint32_t mtu_max;                   /* the driver's `mtu`, which netif_register keeps: what the device takes */
    uint32_t net; size_t port;           /* the network it is in (netns.cee), and its place in a bridge (netdev.cee) */
};

void net_init(void);          /* mbufs, CPU 0's worker, loopback, protocols */
void net_start_workers(void); /* after SMP bring-up: one pinned worker per online CPU (unit 11) */

/* The registry's capacity: every listing (netif_list's readers, the routes, netctl's interface section) is sized to it,
 * so none can leave an interface out (N32). lo, the NICs and a tap per guest (at most 8) fit with room to spare. */
#define NETIF_MAX 32

/* Register an interface prepared by the driver (name, mac, mtu, ops with transmit and release). Assigns index and the
 * IPv6 link-local address; the registry takes its own reference, the creator keeps reference 1. -EINVAL (bad fields, no
 * release), -EEXIST on a duplicate name, -ENOSPC with NETIF_MAX registered. */
int netif_register(struct netif *nif);
/* Take the interface down for good: no transmit or receive after this returns, no packet of its left in the
 * receive queue or on the worker, its ARP and ND entries gone, the registry's reference dropped. The driver then
 * tears its queues down and drops its own reference; the release frees the memory when the last holder is gone.
 * Sleeps. */
void netif_unregister(struct netif *nif);
void netif_release_static(struct netif *nif);
/* The largest IP datagram the interface sends whole, from NETIF_MTU_MIN to what its driver registered it with; -EINVAL
 * past either. Learnt path MTUs are forgotten; a connection with longer segments cuts them anew at its next send. Thread
 * context. */
#define NETIF_MTU_MIN 576u   /* what IPv4 asks of every link (RFC 791); below 1280 IPv6 has no large segments */
int netif_set_mtu(struct netif *nif, uint32_t mtu);

/* Lookups return a referenced pointer (netif_put when done) or NULL. `net` is a network's number, 0 the machine's
 * (netns.cee); a lookup or a listing without one is of the network that the calling thread acts in. */
struct netif *netif_find(const char *name);
/* The registered interfaces' names, in registration order; returns how many there are (the self-test's census). */
unsigned netif_names(char *buf, size_t n);
struct netif *netif_find_index(uint32_t net, unsigned index);
struct netif *netif_default(uint32_t net);    /* the non-loopback interface that is up, or NULL */
/* The first such interface that has an IPv4 address: IPv4's default route
 * (a NIC still without a lease does not hide a later one that has one). */
struct netif *netif_default_ipv4(uint32_t net);
struct netif *netif_connected(uint32_t net, uint32_t dst);  /* the up interface whose subnet holds dst, longest prefix */
struct netif *netif_loopback(uint32_t net);
bool netif_known(uint32_t net, unsigned index);
uint32_t netif_addr_of(uint32_t net, unsigned index);
int netif_move(struct netif *nif, uint32_t net, const char *name);
int netif_rename(struct netif *nif, const char *name);
struct netif *netif_any_in(uint32_t net);

/* One interface as the listings copy it (/proc/net, the Linux interface ioctls, netctl's interface section;
 * design.md, "Inspecting the stack"): a copy, so a reader formats it with no lock held. The IPv4 triple is read
 * as the packet paths read it (netif_set_ipv4): an address with a mask and gateway that went with an address. */
struct netif_info {
    char name[16];
    unsigned index;
    unsigned flags;                     /* NETIF_* */
    uint32_t mtu;
    uint8_t mac[6];
    uint32_t addr, mask, gateway;       /* network byte order; 0 = unset */
    struct in6_addr ip6_ll;             /* the link-local address; lo's is ::1 */
    struct netif_stats stats;           /* counters, each a whole value, not one instant together */
    uint32_t kind, peer, peer_net, master;   /* NETDEV_* (netdev.cee), the index of a pair's other end and its network, its bridge's */
};
/* Every registered interface in registration order (lo first); writes at
 * most `max` and returns how many there are (at most NETIF_MAX, so a
 * NETIF_MAX array holds them all). Any context. */
unsigned netif_list(struct netif_info *out, unsigned max);
/* One interface by name or by index; false when there is none. */
bool netif_info_by_name(const char *name, struct netif_info *out);
bool netif_info_by_index(unsigned index, struct netif_info *out);

static inline void netif_get(struct netif *nif) { kobject_get(&nif->obj); }
static inline void netif_put(struct netif *nif) { kobject_put(&nif->obj); }
void netif_set_ipv4(struct netif *nif, uint32_t addr, uint32_t mask, uint32_t gateway);
void netif_set_up(struct netif *nif, bool up);
/* The driver's word on its link, for one whose link comes and goes (design.md, "A link that comes and goes"); one that
 * never calls this has a link. Without one an interface that was set up is NETIF_DORMANT, not NETIF_UP. Sleeps. */
void netif_set_carrier(struct netif *nif, bool on);
void netif_set_forward(struct netif *nif, bool on);   /* NETIF_FORWARD: forward not-for-us datagrams that arrive here */
void netif_set_masquerade(struct netif *nif, bool on);   /* NETIF_MASQUERADE: source-NAT flows forwarded from here */
bool netif_owns_ipv4(uint32_t net, uint32_t addr);   /* one of that network's addresses (any interface) */
bool netif_owns_ipv6(uint32_t net, const struct in6_addr *a);

/* Driver -> stack: takes the packet, any context (dropped once GONE).
 * The packet is steered to a CPU's receive queue by its flow hash, so
 * one flow's packets are processed in order by one worker (unit 11). */
void netif_rx(struct netif *nif, struct mbuf *m);
/* The same for a driver whose receive queue is bound to `cpu` (a
 * multi-queue device that steered already): no hash, that CPU's queue. */
void netif_rx_on(struct netif *nif, struct mbuf *m, unsigned cpu);
/* The steering hash: Ethernet (when `ether`) / IPv4 / IPv6 addresses and
 * TCP/UDP ports; 0 for a packet it cannot classify. Reads at most the
 * first 96 bytes; any context. */
uint32_t net_flow_hash(const struct mbuf *m, bool ether);
/* Steering on (the default) or every packet to CPU 0's queue (the
 * architecture before unit 11; the benchmark's baseline). */
void netif_set_steering(bool on);
bool netif_steering(void);
struct net_cpu_stats {
    uint64_t rx_queued, rx_dropped, rx_steered_here, work_runs;
};
bool netif_cpu_stats(unsigned cpu, struct net_cpu_stats *out);   /* false: no such worker */
/* Test hook: called on the worker, inside a read-side section (no blocking), for every received packet before
 * input; return false to take the packet (the hook then owns it). Clearing (fn NULL) returns only after a grace
 * period: the old hook is no longer running anywhere and its `arg` may be freed. Thread context. */
typedef bool (*netif_rx_hook_fn)(struct netif *nif, struct mbuf *m, void *arg);
void netif_set_rx_hook(netif_rx_hook_fn fn, void *arg);
#if CONFIG_DEBUG
/* Test seams around an active worker and the unregister worker barrier.
 * Clear these only after the parked worker and unregister thread have joined. */
typedef void (*netif_test_worker_hook_fn)(struct netif *nif, void *arg);
void netif_test_worker_hooks_set(netif_test_worker_hook_fn input, netif_test_worker_hook_fn barrier, void *arg);
#endif
/* Stack -> driver: takes the packet. Thread context; -ENETUNREACH when
 * down, -ENODEV once unregistered. */
int netif_transmit(struct netif *nif, struct mbuf *m);
/* Test hook: the number of receive packets from `nif` waiting in the
 * per-CPU queues (other interfaces' are not counted). */
unsigned netif_rxq_count(const struct netif *nif);
/* The driver's view of its transmit ring: `tx_pending` when the driver
 * has one and the interface is not GONE, else false. A statistic; read
 * inside the read-side section that keeps the ring alive. */
bool netif_tx_pending(struct netif *nif, unsigned *pending, unsigned *capacity);

/* Where a send spends its time: while the probe is set, netif_transmit times each call the setting thread makes
 * into the named interface's transmit (the ring write and, on a device model that transmits synchronously, the
 * backend behind it) and counts the ones the driver refused for want of a descriptor. Other threads' and other
 * interfaces' sends are not counted. For net-nicbench, which reads it around each send to split the send's cost
 * into the stack's share and the driver's; off by default so no other boot pays the clock reads. */
struct netif_tx_probe {
    uint64_t calls;         /* transmits timed */
    uint64_t ns_total;      /* inside the driver, summed */
    uint64_t ns_max;        /* the longest one */
    uint64_t refused;       /* -ENOBUFS: the ring was full */
};
#if CONFIG_SELFTEST
void netif_tx_probe_set(struct netif *nif);    /* an interface: zero and start, for the calling thread; NULL: stop */
void netif_tx_probe_read(struct netif_tx_probe *out);
#else
/* No self-tests: nothing times anything, and a reader sees zeros. */
static inline void netif_tx_probe_set(struct netif *nif) { (void)nif; }
static inline void netif_tx_probe_read(struct netif_tx_probe *out)
{
    out->calls = out->ns_total = out->ns_max = out->refused = 0;
}
#endif

/* Deferred work on the worker thread (timers hand off through this). */
typedef void (*net_work_fn)(void *arg);
struct net_work {
    struct list_node link;
    net_work_fn fn;
    void *arg;
    uint32_t queued;    /* claimed atomically by net_work_queue: on at most one CPU's list (a u32, which CeeSafe
                         * shares atomically with C) */
};
void net_work_init(struct net_work *w, net_work_fn fn, void *arg);
bool net_work_queue(struct net_work *w);      /* any context; true if newly queued, false while already queued */
/* Thread context, not on a worker: returns once every running worker has finished what it had started -- a
 * packet it had dequeued, a work item it was running -- and everything queued to it before the call. A reference
 * a worker took while it ran (TCP's and UDP's wake references on a socket) has been put. */
void net_workers_barrier(void);

/* Test hook for the loopback path: called for every packet before it
 * is queued; return false to drop it. */
typedef bool (*lo_filter_fn)(struct mbuf *m, void *arg);
void loopback_set_filter(lo_filter_fn fn, void *arg);

void loopback_init(void);
void netif_dump(void);

#endif /* KERNEL_NETIF_H */
