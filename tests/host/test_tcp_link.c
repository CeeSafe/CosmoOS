/*
 * test_tcp_link.c - What TCP carries over a link that is slow, far, or loses
 * packets (docs/kernel-services/network/testing.md, "Over a link"). Both
 * ends are the host's one stack: a client connects to a peer on the link,
 * and every frame to the peer comes back, its addresses exchanged, as the
 * peer's -- to the listener what the client sent, to the client what the
 * listener's child did. Between the two lies a link with a rate, a delay, a
 * queue, and a rule for what it loses or delays. The clock is the shim's,
 * so a transfer of 40 MB over 40 ms takes the test no time, and every run
 * is the same.
 *
 * Each case checks every byte, that the stack leaves nothing behind, and
 * how long the transfer took on the link's clock.
 */

#include <kernel/net/cksum.h>
#include <kernel/net/ether.h>
#include <kernel/net/inet.h>
#include <kernel/net/ip.h>
#include <kernel/net/tcp.h>
#include <kernel/socket.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "netpkt.h"
#include "shim_net.h"

#define IP_HOST IPV4_ADDR(10, 0, 2, 15)
#define IP_PEER IPV4_ADDR(10, 0, 2, 2)
#define MASK IPV4_ADDR(255, 255, 255, 0)
#define MB 1000000ull
#define MS 1000000ull
#define TCP_AT (NP_ETH + NP_IPV4)

static const uint8_t k_mac_host[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static const uint8_t k_mac_peer[6] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x02 };

struct link {
    const char *name;
    uint64_t rate;              /* bytes a second */
    uint64_t delay_ns;          /* one way */
    unsigned queue;             /* frames waiting for the wire at most */
    unsigned lose;              /* one data segment in this many is lost; 0: none */
    unsigned burst_at, burst;   /* `burst` data segments in a row from this one are lost */
    unsigned late;              /* one data segment in this many arrives 3 ms later than its place */
    bool plain;                 /* options but the MSS are lost on the way: a middlebox, or an old peer */
    uint64_t bytes;
    uint64_t reader_rate;       /* what the reader takes a second; 0: all there is */
    uint64_t least_rate;        /* what the transfer has to reach */
    unsigned most_timeouts;
    uint32_t mtu;               /* the host's interface takes this many bytes, 0: 1500 */
    uint64_t mtu_at;            /* from when the reader has so much */
};

struct frame {
    uint64_t at;
    uint32_t len;
    uint8_t data[1600];
};
#define FRAMES 8192u
static struct frame *g_sky[FRAMES];   /* on their way, sorted by arrival */
static unsigned g_nsky;
static const struct link *g_link;
static uint64_t g_wire_free[2];
static uint64_t g_seen, g_lost, g_rng;
static uint64_t g_detour_at, g_detour_ns;   /* from this data segment on (0: never), every frame takes so much longer */

static struct fz_netif g_if;

static uint32_t g_mtu_step;           /* once at the link's MTU: so much less at every segment as long as it allows */
static unsigned g_falls;              /* the times it was made less */
static uintptr_t g_fall_top, g_fall_low;   /* the stack at the highest and the lowest of them */

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

void tcp_test_state_change(struct tcp_pcb *pcb, enum tcp_state from, enum tcp_state to)
{
    (void)pcb;
    (void)from;
    (void)to;
}

/* Every option but the MSS made a no-op. */
static void strip(uint8_t *t)
{
    unsigned hlen = (unsigned)(t[12] >> 4) * 4u;
    for (unsigned i = 20; i < hlen && t[i] != 0;) {
        unsigned n = t[i] == 1 ? 1 : t[i + 1];
        if (t[i] != 2)
            memset(t + i, 1, n);
        i += n;
    }
}

/* The host sent a frame: across the link, back as the peer's. */
static void on_frame(struct fz_netif *f, const uint8_t *frame, uint32_t len)
{
    (void)f;
    if (len < TCP_AT + NP_TCP || np_get16(frame + 12) != ETH_P_IP || frame[NP_ETH + 9] != IPPROTO_TCP)
        return;
    EXPECT(np_check_checksums(frame, len) == 0);
    EXPECT(len <= NP_ETH + g_if.nif.mtu);
    if (g_mtu_step != 0 && g_if.nif.mtu <= g_link->mtu && len == NP_ETH + g_if.nif.mtu &&
        g_if.nif.mtu >= 576 + g_mtu_step) {
        uintptr_t here = (uintptr_t)__builtin_frame_address(0);
        EXPECT(netif_set_mtu(&g_if.nif, g_if.nif.mtu - g_mtu_step) == 0);   /* the rest of its batch is too long */
        g_fall_top = g_falls == 0 || here > g_fall_top ? here : g_fall_top;
        g_fall_low = g_falls == 0 || here < g_fall_low ? here : g_fall_low;
        g_falls++;
    }
    const uint8_t *ip = frame + NP_ETH;
    uint32_t iplen = np_get16(ip + 2);
    const uint8_t *t = frame + TCP_AT;
    unsigned dir = np_get16(t) == 80;
    if ((t[13] & 4) == 0)   /* each end's marks, from the listener's answer to the SYN on; a reset may have no pcb */
        EXPECT(ip[1] == (dir ? 0x10 : 0x28) && ip[8] == (dir ? 33 : 50));
    uint32_t data = iplen - NP_IPV4 - (uint32_t)(t[12] >> 4) * 4u;

    uint64_t now = fz_now();
    uint64_t start = g_wire_free[dir] > now ? g_wire_free[dir] : now;
    uint64_t wire = (uint64_t)(len + 24) * 1000000000ull / g_link->rate;
    if ((start - now) / (1538ull * 1000000000ull / g_link->rate) >= g_link->queue) {
        g_lost++;   /* the queue is full */
        return;
    }
    g_wire_free[dir] = start + wire;
    uint64_t at = start + wire + g_link->delay_ns;
    if (g_detour_at != 0 && g_seen >= g_detour_at)
        at += g_detour_ns;
    if (data != 0) {
        g_seen++;
        if ((g_link->lose != 0 && next() % g_link->lose == 0) ||
            (g_seen >= g_link->burst_at && g_seen < g_link->burst_at + g_link->burst)) {
            g_lost++;
            return;
        }
        if (g_link->late != 0 && next() % g_link->late == 0)
            at += 3 * MS;
    }
    EXPECT(g_nsky < FRAMES);
    if (g_nsky == FRAMES)
        return;
    struct frame *fr = malloc(sizeof(*fr));
    fr->at = at;
    fr->len = NP_ETH + iplen;
    memcpy(fr->data, frame, fr->len);
    memcpy(fr->data, k_mac_host, 6);
    memcpy(fr->data + 6, k_mac_peer, 6);
    memcpy(fr->data + NP_ETH + 12, ip + 16, 4);   /* the addresses exchanged: both checksums stay right */
    memcpy(fr->data + NP_ETH + 16, ip + 12, 4);
    if (g_link->plain) {
        strip(fr->data + TCP_AT);
        np_fix_checksums(fr->data, fr->len);
    }
    unsigned i = g_nsky++;
    for (; i > 0 && g_sky[i - 1]->at > at; i--)
        g_sky[i] = g_sky[i - 1];
    g_sky[i] = fr;
}

/* The next thing that happens, a frame's arrival or a timer; false when there is none within a minute. A reader with a
 * rate of its own looks every 2 ms. */
static bool step(void)
{
    uint64_t look = fz_now() + 2 * MS;
    if (g_link->reader_rate != 0 && (g_nsky == 0 || g_sky[0]->at > look)) {
        fz_clock_advance(look - fz_now());
        return true;
    }
    if (g_nsky == 0)
        return fz_fire_until(60000 * MS, 1) != 0;
    struct frame *fr = g_sky[0];
    if (fr->at > fz_now())
        fz_clock_advance(fr->at - fz_now());   /* the timers due before it fire, and may send: still behind it */
    if (g_sky[0] != fr)
        return true;
    memmove(&g_sky[0], &g_sky[1], --g_nsky * sizeof(g_sky[0]));
    fz_deliver(&g_if, fr->data, fr->len);
    fz_run_work();
    free(fr);
    return true;
}

static uint8_t byte_at(uint64_t i) { return (uint8_t)((i * 0x9e3779b97f4a7c15ull) >> 56); }

static const struct kobject_type g_sock_type = { .name = "test-socket" };

static struct tcp_pcb *with_sock(struct tcp_pcb *p, struct socket *s)
{
    memset(s, 0, sizeof(*s));
    kobject_init(&s->obj, &g_sock_type);
    s->tcp = p;
    if (p != NULL)
        p->sock = s;
    return p;
}

static struct netaddr addr(uint32_t ip, uint16_t port)
{
    struct netaddr a;
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET;
    a.v4 = ip;
    a.port = port;
    return a;
}

static void run(const struct link *l)
{
    static struct socket ls, cs, ss;
    static uint8_t buf[65536], got[65536];
    size_t baseline = fz_allocs_live();
    g_link = l;
    g_rng = 0xC05F5FA2026C1223ull;
    g_seen = g_lost = 0;
    g_wire_free[0] = g_wire_free[1] = 0;
    fz_random_seed(7);
    fz_netif_register(&g_if, "fz0", k_mac_host, IP_HOST, MASK, IP_PEER, 0);
    g_if.on_frame = on_frame;
    uint8_t f[128];
    fz_deliver(&g_if, f, (uint32_t)np_frame_arp(f, eth_broadcast, k_mac_peer, 1, k_mac_peer, IP_PEER, eth_broadcast, IP_HOST));
    fz_run_work();
    if (l->mtu != 0 && l->mtu_at == 0)
        EXPECT(netif_set_mtu(&g_if.nif, l->mtu) == 0);

    struct tcp_pcb *listener = with_sock(tcp_pcb_new(COSMO_AF_INET), &ls);
    struct tcp_pcb *client = with_sock(tcp_pcb_new(COSMO_AF_INET), &cs);
    struct netaddr here = addr(0, 80), there = addr(IP_PEER, 80);
    EXPECT(tcp_bind(listener, &here) == 0);
    EXPECT(tcp_listen(listener, 4) == 0);
    EXPECT(net_use_setopt(&listener->use, 0, 1, 0x10) == 0 && net_use_setopt(&listener->use, 0, 2, 33) == 0);
    EXPECT(net_use_setopt(&client->use, 0, 1, 0x28) == 0 && net_use_setopt(&client->use, 0, 2, 50) == 0);
    struct tcp_stats s0, s1;
    tcp_get_stats(&s0);
    EXPECT(tcp_connect(client, &there) == 0);
    struct tcp_pcb *server = NULL;
    for (unsigned i = 0; i < 1000 && server == NULL; i++) {
        EXPECT(step());
        server = with_sock(tcp_accept(listener, &ss), &ss);
    }
    EXPECT(server != NULL);
    if (server == NULL)
        return;

    uint64_t t0 = fz_now(), sent = 0, taken = 0, wrong = 0, largest = 0;
    bool closed = false;
    while (!closed) {
        if (l->mtu != 0 && taken >= l->mtu_at && g_if.nif.mtu > l->mtu)
            EXPECT(netif_set_mtu(&g_if.nif, l->mtu) == 0);
        while (sent < l->bytes) {
            size_t n = sizeof(buf) - sent % sizeof(buf);
            if (n > l->bytes - sent)
                n = (size_t)(l->bytes - sent);
            for (size_t i = 0; i < n; i++)
                buf[i] = byte_at(sent + i);
            int64_t took = tcp_send(client, buf, n);
            EXPECT(took >= 0);
            if (took <= 0)
                break;
            sent += (uint64_t)took;
            if (sent == l->bytes)
                EXPECT(tcp_shutdown_write(client) == 0 && !tcp_all_acked(client));
        }
        if (!step()) {
            EXPECT(!"the transfer stopped");
            break;
        }
        bool over = false;
        int64_t seen = tcp_peek(server, got, 100, &over);   /* a look: the bytes that come next, and they stay */
        for (int64_t i = 0; i < seen; i++)
            wrong += got[i] != byte_at(taken + (uint64_t)i);
        EXPECT(seen == (int64_t)(tcp_recv_avail(server) < 100 ? tcp_recv_avail(server) : 100));
        EXPECT(over == (seen == 0 && server->fin_rcvd) && (!over || taken == l->bytes));
        for (;;) {
            uint64_t may = l->reader_rate == 0 ? sizeof(got) : (fz_now() - t0) * l->reader_rate / 1000000000ull - taken;
            if (may == 0)
                break;
            int64_t n = tcp_recv(server, got, may < sizeof(got) ? (size_t)may : sizeof(got), &closed);
            EXPECT(n >= 0);
            if (n <= 0)
                break;
            for (int64_t i = 0; i < n; i++)
                wrong += got[i] != byte_at(taken + (uint64_t)i);
            taken += (uint64_t)n;
        }
        uint64_t held = tcp_recv_avail(server);
        largest = held > largest ? held : largest;
    }
    uint64_t ns = fz_now() - t0;
    for (unsigned i = 0; i < 10000 && !tcp_all_acked(client) && step(); i++)
        ;
    EXPECT(tcp_all_acked(client));
    tcp_get_stats(&s1);
    uint64_t rate = taken * 1000000000ull / (ns ? ns : 1);
    printf("  %-28s %5llu MB in %6llu ms: %6llu kB/s; %llu lost, %llu sent again, %llu timeouts\n", l->name,
           (unsigned long long)(taken / MB), (unsigned long long)(ns / MS), (unsigned long long)(rate / 1000),
           (unsigned long long)g_lost, (unsigned long long)(s1.retransmits - s0.retransmits),
           (unsigned long long)(s1.rto_fires - s0.rto_fires));
    EXPECT(taken == l->bytes);
    EXPECT(wrong == 0);
    if (getenv("TCP_LINK_MEASURE") == NULL) {   /* set to measure another build's TCP */
        EXPECT(rate >= l->least_rate);
        EXPECT(s1.rto_fires - s0.rto_fires <= l->most_timeouts);
    }

    tcp_close(server);
    tcp_close(client);
    tcp_close(listener);
    for (unsigned i = 0; i < 1000000 && (fz_allocs_live() != baseline || g_nsky != 0); i++)
        if (!step())
            break;
    fz_netif_unregister_all();
    struct mbuf_stats ms;
    mbuf_get_stats(&ms);
    EXPECT(ms.mbufs_alive == 0 && ms.clusters_alive == 0);
    EXPECT(fz_allocs_live() == baseline);
    EXPECT(fz_sock_wake_refs() == 0);
    EXPECT(harness_locks_held() == 0);
}

#define MBIT(n) ((uint64_t)(n) * 1000000ull / 8)
#define LAN MBIT(1000), 100000ull, 1000

static void test_far(void)
{
    static const struct link far[] = {
        { "100 Mbit/s, 40 ms", MBIT(100), 20 * MS, 1000, 0, 0, 0, 0, false, 20 * MB, 0, 9 * MB, 0, 0, 0 },
        { "1 Gbit/s, 20 ms", MBIT(1000), 10 * MS, 4000, 0, 0, 0, 0, false, 60 * MB, 0, 60 * MB, 0, 0, 0 },
        { "1 Gbit/s, 0.2 ms", LAN, 0, 0, 0, 0, false, 20 * MB, 0, 100 * MB, 0, 0, 0 },
        { "10 Mbit/s, 2 ms, short queue", MBIT(10), 1 * MS, 32, 0, 0, 0, 0, false, 10 * MB, 0, 1100000, 0, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(far) / sizeof(far[0]); i++)
        run(&far[i]);
}

static void test_losses(void)
{
    static const struct link lossy[] = {
        { "one in 1000 lost, 40 ms", MBIT(100), 20 * MS, 1000, 1000, 0, 0, 0, false, 20 * MB, 0, 1 * MB, 2, 0, 0 },
        { "one in 100 lost, 10 ms", MBIT(100), 5 * MS, 1000, 100, 0, 0, 0, false, 10 * MB, 0, 1 * MB, 20, 0, 0 },
        { "20 in a row lost, 40 ms", MBIT(100), 20 * MS, 1000, 0, 5000, 20, 0, false, 20 * MB, 0, 4 * MB, 0, 0, 0 },
        { "one in 100 is 3 ms late", MBIT(100), 5 * MS, 1000, 0, 0, 0, 100, false, 20 * MB, 0, 8 * MB, 0, 0, 0 },
        /* The last 30 of 3,425 segments and their FIN: 20 lost, the FIN out already when the holes show. */
        { "20 of the last 30 lost", MBIT(100), 20 * MS, 1000, 0, 3396, 20, 0, false, 5 * MB, 0, 4 * MB, 0, 0, 0 },
        { "one in 20 lost, 2 ms", MBIT(100), 1 * MS, 1000, 20, 0, 0, 0, false, 2 * MB, 0, 100000, 200, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(lossy) / sizeof(lossy[0]); i++)
        run(&lossy[i]);
}

static void test_plain(void)
{
    static const struct link plain[] = {
        { "a peer without the options", MBIT(100), 20 * MS, 1000, 0, 0, 0, 0, true, 10 * MB, 0, 1500000, 0, 0, 0 },
        { "and one in 500 lost", MBIT(100), 5 * MS, 1000, 500, 0, 0, 0, true, 10 * MB, 0, 1 * MB, 5, 0, 0 },
        { "and 20 in a row lost", MBIT(100), 5 * MS, 1000, 0, 3000, 20, 0, true, 10 * MB, 0, 1 * MB, 5, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); i++)
        run(&plain[i]);
}

/* The way becomes much longer than the retransmission timeout, as when a route changes to a satellite's: the timer runs
 * before each acknowledgement comes, so all is sent twice, and what is sent twice can be timed by its echo alone. */
static void test_detour(void)
{
    static const struct link detour[] = {
        { "from 10 ms to 1 second", MBIT(100), 5 * MS, 4000, 0, 0, 0, 0, false, 10 * MB, 0, 250000, 1, 0, 0 },
        { "and without the options", MBIT(100), 5 * MS, 4000, 0, 0, 0, 0, true, 2 * MB, 0, 80000, 3, 0, 0 },
    };
    g_detour_at = 1000;
    g_detour_ns = 495 * MS;
    run(&detour[0]);
    run(&detour[1]);
    g_detour_at = 0;
}

static void test_slow_reader(void)
{
    static const struct link slow = { "a reader of 1 MB/s", MBIT(100), 20 * MS, 1000, 0, 0, 0, 0, false, 5 * MB, 1 * MB,
                                      900000, 0, 0, 0 };
    run(&slow);
}

/* A link that takes less than Ethernet's 1500 bytes: from the start, and from the middle of a transfer, when what was
 * cut for the longer frames is cut again. */
static void test_mtu(void)
{
    static const struct link narrow[] = {
        { "an MTU of 1400", MBIT(100), 20 * MS, 1000, 0, 0, 0, 0, false, 10 * MB, 0, 6 * MB, 0, 1400, 0 },
        { "1400 after 3 MB", MBIT(100), 20 * MS, 1000, 0, 0, 0, 0, false, 10 * MB, 0, 2 * MB, 0, 1400, 3 * MB },
        { "576 after 3 MB", MBIT(100), 20 * MS, 4000, 0, 0, 0, 0, false, 10 * MB, 0, 2 * MB, 0, 576, 3 * MB },
    };
    for (unsigned i = 0; i < sizeof(narrow) / sizeof(narrow[0]); i++)
        run(&narrow[i]);
}

/* An MTU that falls again at the first segment of each new size, from the first flight on, whose segments all go in one
 * batch: the connection cuts what is left of it anew every time, and the stack it takes does not grow with the times. */
static void test_mtu_falls(void)
{
    static const struct link falling = { "1400, and 20 less at each", MBIT(100), 20 * MS, 4000, 0, 0, 0, 0, false, 10 * MB,
                                         0, 2 * MB, 0, 1400, 0 };
    g_falls = 0;
    g_mtu_step = 20;
    run(&falling);
    g_mtu_step = 0;
    printf("  %u falls, %zu bytes of stack between them\n", g_falls, (size_t)(g_fall_top - g_fall_low));
    EXPECT(g_falls == (1400 - 576) / 20);
    EXPECT(g_fall_top - g_fall_low < 1024);   /* a send, an acknowledgement or a timer started them */
}

/* A set of sequence numbers against one flag a byte, around the wrap; and what a sender would do with it. */
static void test_ranges(void)
{
    enum { SPAN = 4000, BASE = 0xffffff00u };
    static bool has[SPAN];
    g_rng = 0xC05F5FA2026C1224ull;
    for (unsigned round = 0; round < 300; round++) {
        struct tcp_ranges s;
        memset(&s, 0, sizeof(s));
        memset(has, 0, sizeof(has));
        unsigned low = 0;
        for (unsigned op = 0; op < 60; op++) {
            if (next() % 8 == 0) {
                low += (unsigned)(next() % 200);
                if (low >= SPAN - 200)
                    break;
                tcp_ranges_trim(&s, BASE + low);
                memset(has, 0, low);
            } else {
                unsigned from = low + (unsigned)(next() % (SPAN - low)), n = 1 + (unsigned)(next() % 60), fresh = 0;
                if (from + n > SPAN)
                    n = SPAN - from;
                for (unsigned i = from; i < from + n; i++)
                    fresh += !has[i];
                uint32_t before = s.n, got = tcp_ranges_add(&s, BASE + from, BASE + from + n);
                EXPECT(got == fresh || (got == 0 && before == 32u));
                if (got != 0 || fresh == 0)
                    memset(has + from, 1, n);
            }
            unsigned k = 0, held = 0;
            for (unsigned i = 0; i < SPAN;) {
                if (!has[i]) {
                    i++;
                    continue;
                }
                unsigned to = i;
                while (to < SPAN && has[to])
                    to++;
                EXPECT(k < s.n && s.r[k].from == BASE + i && s.r[k].to == BASE + to);
                held += to - i;
                k++;
                i = to;
            }
            EXPECT(k == s.n);
            EXPECT(tcp_ranges_below(&s, BASE + SPAN) == held);

            /* RFC 6675 by its words: a byte is lost when more than two segments' bytes, or three ranges, lie above. */
            uint32_t plan[4], high = low + (uint32_t)(next() % (SPAN - low)), mss = 100;
            tcp_ranges_plan(&s, BASE + low, BASE + SPAN, BASE + high, mss, plan);
            unsigned pipe = 0, first = SPAN, above = 0, ranges = 0;
            for (unsigned i = SPAN; i-- > low;) {
                if (has[i]) {
                    above++;
                    ranges += i + 1 == SPAN || !has[i + 1];
                    /* a range counts whole: its lower bytes are above nothing that is missing within it */
                    continue;
                }
                bool lost = above > 2 * mss || ranges >= 3;
                pipe += !lost || i < high;
                if (lost && i >= high)
                    first = i;
            }
            EXPECT(plan[0] == pipe);
            EXPECT(plan[2] != 0 ? plan[1] == BASE + first : first == SPAN);
        }
    }
}

/* A ring that grows while it is used, against a plain array. */
static void test_ring(void)
{
    static uint8_t in[1 << 16], out[1 << 16];
    size_t baseline = fz_allocs_live();
    struct netbuf nb;
    g_rng = 0xC05F5FA2026C1225ull;
    EXPECT(tcp_ring_init(&nb) == 0);
    uint64_t put = 0, got = 0;
    for (unsigned op = 0; op < 4000; op++) {
        uint32_t n = (uint32_t)(next() % sizeof(in));
        if (next() % 3 != 0) {
            for (uint32_t i = 0; i < n; i++)
                in[i] = byte_at(put + i);
            uint32_t took = tcp_ring_put(&nb, in, n);
            EXPECT(took == (n < nb.size - (uint32_t)(put - got) ? n : nb.size - (uint32_t)(put - got)));
            put += took;
        } else {
            n = n < nb.len ? n : nb.len;
            tcp_ring_peek(&nb, 0, out, n);
            for (uint32_t i = 0; i < n; i++)
                if (out[i] != byte_at(got + i)) {
                    EXPECT(!"the ring's bytes");
                    break;
                }
            tcp_ring_drop(&nb, n);
            got += n;
        }
        EXPECT(nb.len == put - got);
        if (op % 500 == 499 && nb.size < 4u << 20) {
            uint32_t was = nb.size;
            uint8_t **spare = tcp_ring_spare(was, was * 2);
            EXPECT(spare != NULL);
            EXPECT(tcp_ring_attach(&nb, was, was * 2, spare, nb.len));
            EXPECT(nb.size == was * 2 && tcp_ring_held() == nb.size - 65536u);
            spare = tcp_ring_spare(was, was * 2);   /* another that comes too late */
            EXPECT(!tcp_ring_attach(&nb, was, was * 2, spare, nb.len));
        }
    }
    EXPECT(nb.size == 4u << 20 && tcp_ring_spare(nb.size, nb.size * 2) == NULL);
    tcp_ring_free(&nb);
    EXPECT(tcp_ring_held() == 0 && fz_allocs_live() == baseline);
}

static const struct host_test tests[] = {
    { "tcp-ranges", test_ranges },
    { "tcp-ring", test_ring },
    { "tcp-link-far", test_far },
    { "tcp-link-losses", test_losses },
    { "tcp-link-plain", test_plain },
    { "tcp-link-detour", test_detour },
    { "tcp-link-slow-reader", test_slow_reader },
    { "tcp-link-mtu", test_mtu },
    { "tcp-link-mtu-falls", test_mtu_falls },
};

int main(void)
{
    fz_net_init();
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
