/*
 * tcp_peer.c - CosmoOS's TCP with a real peer, for tools/tcp-linux-peer.py:
 * the stack is the host tests' (tests/fuzz/shim_net.c), its clock the
 * machine's, and its cable a TAP device that the script made and hands over
 * open. Every frame is held for a while on the way, and some are lost.
 *
 *   tcp_peer FD send|receive BYTES DELAY_MS LOSE_ONE_IN
 */

#include <kernel/net/ether.h>
#include <kernel/net/inet.h>
#include <kernel/net/ip.h>
#include <kernel/net/tcp.h>
#include <kernel/socket.h>

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "shim_net.h"

#define US IPV4_ADDR(10, 99, 0, 2)
#define THEM IPV4_ADDR(10, 99, 0, 1)

static const uint8_t k_mac[6] = { 0x52, 0x54, 0x00, 0x99, 0x00, 0x02 };
static struct fz_netif g_if;
static int g_tap;
static uint64_t g_delay;
static unsigned g_lose;
static uint64_t g_lost;

struct frame { uint64_t at; uint32_t len; bool in; uint8_t data[1600]; };
#define RING 65536u
static struct frame *g_ring[RING];   /* one delay for all: first in, first out */
static unsigned g_head, g_tail;

void tcp_test_state_change(struct tcp_pcb *p, enum tcp_state from, enum tcp_state to) { (void)p; (void)from; (void)to; }

static uint64_t real_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static uint8_t byte_at(uint64_t i) { return (uint8_t)((i % 1048573 * 0x9e3779b97f4a7c15ull) >> 56); }

static void hold(const uint8_t *data, uint32_t len, bool in)
{
    static uint64_t rng = 0xC05F5FA2026C1223ull;
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    if (g_lose != 0 && len > 500 && rng % g_lose == 0) {
        g_lost++;
        return;
    }
    if (g_tail - g_head == RING || len > sizeof(g_ring[0]->data))
        return;
    struct frame *f = malloc(sizeof(*f));
    f->at = real_ns() + g_delay;
    f->len = len;
    f->in = in;
    memcpy(f->data, data, len);
    g_ring[g_tail++ % RING] = f;
}

static void on_frame(struct fz_netif *f, const uint8_t *frame, uint32_t len) { (void)f; hold(frame, len, false); }

/* What is due on the cable, to its end; what waits on the TAP device, onto the cable; the timers. */
static void turn(uint64_t zero)
{
    static uint8_t buf[2048];
    uint64_t now = real_ns();
    if (now - zero > fz_now())
        fz_clock_advance(now - zero - fz_now());
    ssize_t n;
    for (unsigned k = 0; k < 64 && (n = read(g_tap, buf, sizeof(buf))) > 0; k++)
        hold(buf, (uint32_t)n, true);
    while (g_head != g_tail && g_ring[g_head % RING]->at <= now) {
        struct frame *f = g_ring[g_head++ % RING];
        if (f->in)
            fz_deliver(&g_if, f->data, f->len);
        else if (write(g_tap, f->data, f->len) < 0)
            g_lost++;
        free(f);
    }
    fz_run_work();
}

static void rest(void)
{
    uint64_t now = real_ns();
    uint64_t wait = 1000000;
    if (g_head != g_tail)
        wait = g_ring[g_head % RING]->at > now ? g_ring[g_head % RING]->at - now : 0;
    if (wait >= 1000000) {
        struct pollfd pf = { .fd = g_tap, .events = POLLIN };
        poll(&pf, 1, 1);
    } else if (wait > 50000) {
        nanosleep(&(struct timespec){ 0, (long)wait / 2 }, NULL);
    }
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: tcp_peer FD send|receive BYTES DELAY_MS LOSE_ONE_IN\n");
        return 2;
    }
    g_tap = atoi(argv[1]);
    bool sending = strcmp(argv[2], "send") == 0;
    uint64_t total = strtoull(argv[3], NULL, 0);
    g_delay = strtoull(argv[4], NULL, 0) * 1000000ull;
    g_lose = (unsigned)strtoul(argv[5], NULL, 0);
    fz_net_init();
    fz_random_seed(real_ns());
    fz_netif_register(&g_if, "tap0", k_mac, US, IPV4_ADDR(255, 255, 255, 0), THEM, 0);
    g_if.on_frame = on_frame;

    static struct socket ls, cs;
    static const struct kobject_type type = { .name = "peer" };
    kobject_init(&ls.obj, &type);
    kobject_init(&cs.obj, &type);
    struct tcp_pcb *p = tcp_pcb_new(COSMO_AF_INET), *c = NULL;
    p->sock = &ls;
    struct netaddr a;
    memset(&a, 0, sizeof(a));
    a.family = COSMO_AF_INET;
    a.port = 9000;
    if (sending) {
        a.v4 = THEM;
        tcp_connect(p, &a);
        c = p;
    } else {
        tcp_bind(p, &a);
        tcp_listen(p, 4);
    }
    printf("ready\n");
    fflush(stdout);

    uint64_t zero = real_ns() - fz_now(), start = 0, at = 0, wrong = 0, last = real_ns();
    static uint8_t buf[1 << 16];
    bool shut = false, over = false;
    while (!over) {
        turn(zero);
        if (c == NULL && (c = tcp_accept(p, &cs)) != NULL)
            c->sock = &cs;
        uint64_t was = at;
        if (c != NULL && tcp_state_of(c) >= TCP_ESTABLISHED) {
            if (start == 0)
                start = real_ns();
            while (sending && at < total) {
                size_t want = sizeof(buf) < total - at ? sizeof(buf) : (size_t)(total - at);
                for (size_t i = 0; i < want; i++)
                    buf[i] = byte_at(at + i);
                int64_t w = tcp_send(c, buf, want);
                if (w <= 0)
                    break;
                at += (uint64_t)w;
            }
            if (sending && at == total && !shut)
                shut = tcp_shutdown_write(c) == 0;
            over = sending && shut && c->snd_una == c->snd_max;
            int64_t r;
            while (!sending && (r = tcp_recv(c, buf, sizeof(buf), &over)) > 0)
                for (int64_t i = 0; i < r; i++)
                    wrong += buf[i] != byte_at(at++);
        }
        if (at != was)
            last = real_ns();
        if (real_ns() - last > 20000000000ull) {
            printf("WRONG: nothing moved for 20 s, at %llu bytes\n", (unsigned long long)at);
            return 1;
        }
        rest();
    }
    uint64_t ns = real_ns() - start;
    struct tcp_stats st;
    tcp_get_stats(&st);
    if (at != total || wrong != 0) {
        printf("WRONG: %llu bytes, %llu of them wrong\n", (unsigned long long)at, (unsigned long long)wrong);
        return 1;
    }
    printf("%llu ms, %llu kB/s; %llu frames lost, %llu sent again, %llu recoveries, %llu timeouts\n",
           (unsigned long long)(ns / 1000000), (unsigned long long)(total * 1000000ull / ns), (unsigned long long)g_lost,
           (unsigned long long)st.retransmits, (unsigned long long)st.recoveries, (unsigned long long)st.rto_fires);
    fflush(stdout);
    tcp_close(c);
    for (uint64_t t = real_ns(); real_ns() - t < 500000000ull + 4 * g_delay;) {   /* the two FINs cross */
        turn(zero);
        rest();
    }
    return 0;
}
