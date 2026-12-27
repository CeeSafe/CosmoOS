/*
 * tcp.h - TCP (RFC 793 with RFC 6298 timers, RFC 5681 congestion control
 * basics, RFC 5961 blind-attack protection, a SYN cache with cookies,
 * keepalive and out-of-order reassembly; RFC 7323's window scaling and
 * timestamps, RFC 2018's selective acknowledgement, RFC 6675's recovery). One spinlock per pcb and one for
 * the hashed table; see docs/kernel-services/network/design.md,
 * "Hardening and per-connection locking".
 */

#ifndef KERNEL_NET_TCP_H
#define KERNEL_NET_TCP_H

#include <kernel/list.h>
#include <kernel/mbuf.h>
#include <kernel/net/inet.h>
#include <kernel/net/ip.h>
#include <kernel/net/tcp_ranges_types.h>
#include <kernel/net/tcp_ring_types.h>
#include <kernel/spinlock.h>
#include <kernel/timer.h>

struct tcp_hdr {
    uint16_t sport;
    uint16_t dport;
    uint32_t seq;
    uint32_t ack;
    uint8_t  doff;       /* data offset in words << 4 */
    uint8_t  flags;
    uint16_t win;
    uint16_t cksum;
    uint16_t urg;
} __packed;
#define TH_FIN 0x01
#define TH_SYN 0x02
#define TH_RST 0x04
#define TH_PSH 0x08
#define TH_ACK 0x10
#define TCP_HDR_LEN(h) ((unsigned)((h)->doff >> 4) * 4u)

enum tcp_state {
    TCP_CLOSED,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_CLOSING,
    TCP_LAST_ACK,
    TCP_TIME_WAIT,
};

#define TCP_SNDBUF      65536u                   /* a ring as it starts; both grow (tcp_ring.cee) */
#define TCP_RCVBUF      65536u
#define TCP_MSS_V4      1460u
#define TCP_MSS_V6      1440u
#define TCP_MSS_LO      16396u                   /* 16 KiB of data and the timestamps */
#define TCP_MAX_REXMIT  8u
#define TCP_RTO_MIN_NS  (200ull * 1000000ull)
#define TCP_RTO_MAX_NS  (60ull * 1000000000ull)
#define TCP_RTO_INIT_NS (1000ull * 1000000ull)
#define TCP_DELACK_NS   (40ull * 1000000ull)
#define TCP_TIMEWAIT_NS (2ull * 1000000000ull)
#define TCP_MAX_BACKLOG 128u
#define TCP_MAX_WINDOW  65535u                   /* the header's field; more needs a scale */
#define TCP_HASH_SIZE   256u                     /* table buckets, keyed by local port */
#define TCP_SYNCACHE_SIZE   64u                  /* half-open connections remembered per listener */
#define TCP_SYNCACHE_TTL_NS (8ull * 1000000000ull)
#define TCP_FIN_WAIT2_NS    (60ull * 1000000000ull)   /* an orphaned FIN_WAIT_2 ends after this */
#define TCP_KEEPIDLE_NS     (7200ull * 1000000000ull)
#define TCP_KEEPINTVL_NS    (75ull * 1000000000ull)
#define TCP_KEEPCNT         9u
#define TCP_CHALLENGE_PER_SEC 100u               /* RFC 5961 challenge ACKs, host-wide */

struct socket;

/* One half-open connection a listener remembers (design.md, "Passive open"). */
struct tcp_syn_entry {
    struct netaddr remote, local;
    uint32_t iss, irs;
    uint16_t peer_mss, path_mss;
    uint8_t  peer_scale;           /* TCP_SCALE_NONE: the SYN had none */
    bool     peer_sack, peer_ts; uint32_t ts_recent, ts_off;   /* the options its SYN had; its timestamp, our clock's start */
    uint64_t ts_ns;                /* 0 = free */
};

struct tcp_syncache {
    struct tcp_syn_entry e[TCP_SYNCACHE_SIZE];
};

struct tcp_pcb {
    spinlock_t lock;               /* this pcb's state; docs: lock order listener -> child -> table */
    uint32_t refs;                 /* atomic: the state machine, the table, the socket, the accept queue,
                                      each lookup in flight, each queued work item */
#if CONFIG_DEBUG
    /* Live while the pcb is, poisoned as it is freed: a timer callback
     * held across the free reads the mark instead of whatever the
     * allocator hands out next
     * (docs/audit/next-subsystem-lifetime-windows.md). */
    uint32_t test_mark;
#endif
    enum tcp_state state;
    struct netaddr local, remote;
    /* send side */
    uint32_t iss, snd_una, snd_nxt, snd_wnd, snd_wl1, snd_wl2, snd_max;
    uint32_t max_sndwnd;   /* the largest window the peer has offered (sender silly-window avoidance) */
    uint16_t mss;                  /* negotiated: min(peer's option, path_mss) */
    uint16_t path_mss;             /* what this end can send on the path: TCP_MSS_LO when the peer is this
                                      host, else the family default. Fixed when the connection is set up
                                      (tcp_path_mss), so nothing under the TCP lock consults the netif
                                      registry (invariant N5). */
    struct netbuf sndbuf;          /* bytes from snd_una onward */
    uint32_t snd_most, rcv_most;   /* how far each ring may grow */
    uint8_t snd_scale, rcv_scale;  /* window scales, 0 unless both SYNs had the option */
    bool scale_ok, sack_ok, ts_ok; uint32_t ts_off, ts_recent; uint64_t ts_recent_ns; uint32_t last_ack, undo_cwnd, undo_ssthresh, undo_stamp;   /* agreed in the handshake; RFC 7323's words */
    /* receive side */
    uint32_t irs, rcv_nxt, rcv_wnd;
    uint32_t rcv_adv;              /* the right edge of the window the peer was last told */
    struct netbuf rcvbuf;
    /* congestion and RTT */
    uint32_t cwnd, ssthresh;
    unsigned dupacks;
    struct tcp_loss loss;
    uint64_t srtt_ns, rttvar_ns, rto_ns;
    uint32_t rtt_seq;
    uint64_t rtt_start_ns;
    bool rtt_pending;
    struct tcp_reasm ooo;
    /* the receive buffer's growth: what the reader took since rcv_mark_ns, against the handshake's round trip */
    uint32_t rcv_seen;
    uint64_t rcv_mark_ns, rcv_rtt_ns;
    /* timers (interrupt context) hand off to the worker */
    struct timer rexmit, delack, timewait, keep;
    bool rexmit_on;                /* the retransmission timer runs */
    unsigned rexmit_count;
#if CONFIG_SELFTEST
    uint64_t rexmit_armed_ns;   /* when the retransmission timer was last armed (rto_wait_ns) */
#endif
    uint64_t last_rx_ns;           /* last acceptable segment; keepalive idles from here */
    unsigned keep_probes;          /* unanswered keepalive probes */
    uint32_t keep_idle_s, keep_intvl_s, keep_cnt, opts; uint64_t corked_ns;   /* setsockopt's (tcp.cee): 0 the default; since when a cork holds data */
    bool delack_pending, fin_queued, fin_sent, fin_rcvd;
    bool killed;                   /* pcb_kill_locked ran: the state machine's reference is spoken for */
    bool ack_now;                  /* a pure acknowledgement is wanted on the next output (not merely owed to the timer) */
    /* passive open */
    struct tcp_pcb *listener;       /* a queued child's listener; cleared by accept or the listener's close */
    struct list_node accept_link;   /* in listener->accept_queue */
    struct list_node accept_queue;  /* established children waiting for accept */
    struct tcp_syncache *syncache;  /* listeners only */
    unsigned backlog, nr_queued;
    /* bookkeeping */
    struct socket *sock;
    struct list_node hash_link;    /* the table bucket for local.port; empty when not in the table */
    struct net_use use;            /* how it holds that port */
    bool passive;                  /* a listener's child: its port stays free for the next listener */
    /* Reported by send/recv/poll, and by SO_ERROR through ksock_error.
     * Written only under pcb->lock and only with __atomic_store_n, because
     * two readers run without that lock -- output_result's fast path and
     * ksock_error, which must not take it (invariant N21). Readers holding
     * the lock may read it plainly; readers without it use an atomic load.
     * Sticky: never cleared on being read, so every later call on a dead
     * connection keeps failing rather than reporting end-of-file. */
    int error;                     /* Every state-machine error ends the
                                      pcb; the firewall's OUTPUT verdict is the one a *live*
                                      synchronized connection can carry, and the only one that is
                                      cleared again (tcp.c, output_result) */
    uint64_t retransmits, segs_in, segs_out;
    struct net_work work;
    unsigned work_flags;
};

#if CONFIG_DEBUG
/*
 * Hold a given pcb's next timer callback *before* it takes its
 * reference on the pcb, which is the only placement that tests synchronous cancellation
 * rather than reference counting
 * (docs/audit/next-subsystem-lifetime-windows.md).
 */
void tcp_test_hold_callback(struct tcp_pcb *pcb);   /* hold only `pcb`'s next callback; NULL disarms */
unsigned tcp_test_callback_passed(void);            /* other pcbs' callbacks let through while armed */
bool tcp_test_callback_entered(void);
void tcp_test_release_callback(void);
unsigned tcp_test_callback_saw_dead(void);
unsigned tcp_test_callback_checked(void);
unsigned tcp_test_callback_cpu(void);   /* where the held callback ran: the placement is the whole hazard */
void tcp_test_arm_rexmit(struct tcp_pcb *pcb, uint64_t ns);
/* Hold client port `sport`'s bare ACK to listener port `dport`
 * unprocessed; deliver it later (docs/audit/next-subsystem-accept-order.md).
 * Delivering disarms. */
void tcp_test_hold_ack(uint16_t dport, uint16_t sport);
bool tcp_test_ack_held(void);
bool tcp_test_deliver_held_ack(void);   /* false: nothing was held */
#endif

void tcp_init(void);
struct tcp_pcb *tcp_pcb_new(uint16_t family);
/* The largest segment this host can send to `remote`: TCP_MSS_LO when the
 * peer is this host (delivery through `lo`), else the family default. Reads
 * the netif registry; call it before taking the TCP lock, never under it. */
uint16_t tcp_path_mss(uint32_t net, uint16_t family, const struct netaddr *remote);
/* Release the pcb from the socket side: FIN when connected, RST when
 * data is unread, immediate free when closed. The pcb may linger in
 * TIME_WAIT and free itself. */
void tcp_close(struct tcp_pcb *pcb);
int tcp_bind(struct tcp_pcb *pcb, const struct netaddr *local);
bool tcp_port_in_use(uint16_t family, uint16_t port, const struct netaddr *addr);  /* NAT port coordination */
int tcp_listen(struct tcp_pcb *pcb, unsigned backlog);
/* Take an established child off the accept queue, or NULL. */
/* Dequeue an established child, attached to `owner` under the lock, or NULL. */
struct tcp_pcb *tcp_accept(struct tcp_pcb *pcb, struct socket *owner);
int tcp_connect(struct tcp_pcb *pcb, const struct netaddr *remote);   /* sends SYN; completion via sock_wake */
/* Copy into the send buffer and transmit; returns bytes taken (may be
 * fewer than len when the buffer is full, 0 when it is full), -EAGAIN
 * while the handshake is still running. */
int64_t tcp_send(struct tcp_pcb *pcb, const void *data, size_t len);
/* Copy out of the receive buffer; 0 with peer_closed set at EOF. */
int64_t tcp_recv(struct tcp_pcb *pcb, void *data, size_t len, bool *peer_closed);
/* What tcp_recv would return, left where it is. */
int64_t tcp_peek(struct tcp_pcb *pcb, void *data, size_t len, bool *peer_closed);
int tcp_shutdown_write(struct tcp_pcb *pcb);
/* After a shutdown: the peer has everything, the FIN too, or the connection is over. */
bool tcp_all_acked(struct tcp_pcb *pcb);
uint32_t tcp_send_space(struct tcp_pcb *pcb);
/* Accessors for the socket layer's wait conditions (lock-free reads). */
bool tcp_accept_ready(struct tcp_pcb *pcb);
enum tcp_state tcp_state_of(struct tcp_pcb *pcb);
uint32_t tcp_recv_avail(struct tcp_pcb *pcb);
/* COSMO_IO_* bits for the pcb alone (the socket layer adds its shutdown state). */
unsigned tcp_ready(struct tcp_pcb *pcb);
int tcp_setopt(struct tcp_pcb *pcb, int level, int opt, int64_t value);   /* ksock_setopt's TCP half */
int64_t tcp_getopt(struct tcp_pcb *pcb, int level, int opt);              /* the value, or -errno */

void tcp_input(struct netif *nif, struct mbuf *m, const struct ipv4_hdr *ip4, const struct ipv6_hdr *ip6);
/* An ICMP "fragmentation needed" quoting a segment of ours: lower the
 * connection's MSS to fit `mtu` and retransmit. False (and nothing done)
 * unless the connection exists and the quoted sequence number is in
 * flight (RFC 5927); the caller records the path MTU only then. Called on
 * the network worker. */
bool tcp_pmtu_notify(uint32_t net, const struct netaddr *local, const struct netaddr *remote, uint32_t seq, uint16_t mtu);
/* Test hooks: keepalive parameters and the orphaned FIN_WAIT_2 timeout (0 = default). */
void tcp_set_keepalive(uint64_t idle_ns, uint64_t intvl_ns, unsigned cnt);
void tcp_set_fin_wait2(uint64_t ns);

struct tcp_stats {
    uint64_t segs_in, segs_out, retransmits, bad_cksum, rsts_in, rsts_out, conns_active, conns_passive,
        conns_established, dropped_no_pcb, out_of_order, timeouts;
    uint64_t syn_cached, syn_cookies_sent, syn_cookies_ok, syn_bad_ack, challenge_acks, ooo_queued, ooo_dropped,
        keepalive_probes, fin_wait2_timeouts, pmtu_updates;
    uint64_t quiet_dropped;   /* M_FW_QUIET segments no connection accepted: freed, nothing sent */
    /* The firewall's OUTPUT verdict, carried back into the connection
     * (design.md, "A refused segment is the connection's business"). */
    uint64_t out_refused;     /* segments the chain refused (a retransmission counts again) */
    uint64_t out_aborted;     /* connections ended by a refusal: they were still opening */
    uint64_t out_recorded;    /* verdicts recorded on a synchronized connection */
    uint64_t out_cleared;     /* recorded verdicts cleared by a later segment that left */
    uint64_t syn_refused;     /* half-open SYN-cache entries dropped: the SYN-ACK was refused */
    /* Where a slow transfer's time went (net-bench; docs/testing/flakes.md).
     * `retransmits` is both kinds; these separate them. Counted in
     * CONFIG_SELFTEST builds only: 0 in a release kernel. */
    uint64_t rto_fires;       /* retransmission timeouts that resent */
    uint64_t fast_retransmits; /* third duplicate ACK */
    uint64_t rto_backoff_max; /* the largest backoff any fire reached (rexmit_count; 1 = no backoff yet) */
    uint64_t rto_wait_ns;     /* CONFIG_SELFTEST: summed, the time each firing timer ran -- from its arm,
                               * with data unacknowledged, to its fire: what senders spent waiting on it */
    uint64_t recoveries;      /* losses recovered without the timer: the third duplicate ACK, or SACK's word */
    uint64_t sack_rexmits;    /* segments sent again because the peer's SACK showed the hole */
    uint64_t buffers_grown, old_stamps, not_lost;   /* rings made larger; segments dropped for an old timestamp (PAWS); what was sent again and had only been late */
};
void tcp_get_stats(struct tcp_stats *out);

/* One connection or listener as tcp_list copies it (/proc/net/tcp and
 * tcp6). A statistic: the table lock is held, never a pcb's (the order is
 * pcb, then table), so the queue lengths are relaxed reads of fields a
 * pcb's lock guards, each a whole value. The remote end is read only
 * once the state is past CLOSED (acquire), after which connect never
 * writes it again; a CLOSED pcb is listed with its remote end zero. */
struct tcp_sock_info {
    struct netaddr local, remote;
    enum tcp_state state;
    uint32_t txq, rxq;   /* bytes not yet acknowledged, bytes not yet read; a listener's backlog and queued children */
};
/* Every pcb of `family` in the table (bound, listening or connected,
 * TIME_WAIT included), chosen under the lock so another family's cannot
 * crowd it out of `max`; writes at most `max` and returns how many there
 * are. */
unsigned tcp_list(struct tcp_sock_info *out, unsigned max, uint16_t family);
#if CONFIG_SELFTEST
void tcp_test_reset_rto_backoff_max(void);   /* net-bench: the maximum per round */
/* NET-6: mark the SYN-cookie secret as drawn before the pool seeded; whether
 * the secret now in use was drawn from a seeded pool; a cookie made now. */
void tcp_test_cookie_mark_unseeded(void);
bool tcp_test_cookie_seeded(void);
uint32_t tcp_test_cookie_make(void);
#endif
const char *tcp_state_name(enum tcp_state s);

#endif /* KERNEL_NET_TCP_H */
