/*
 * test_gve.c - The driver of Google's network adapter (drivers/network/gve.cee)
 * against a simulated device. QEMU has no model of the adapter, so this is
 * where its admin queue, rings and recoveries run without Google's hardware.
 *
 * As test_ena.c: the whole driver is under test, with host.mk turning the
 * register accessors' call sites into the sim_* functions below. The device is
 * written from the headers the driver is written from (FreeBSD's gve(4)) and
 * is strict (`sim_bad`): a field in the wrong byte order, a reserved one set, a
 * queue made before the page list it needs, a buffer given twice or a doorbell
 * in the other order is a failure. Every test runs with each of the three
 * queue formats: g_format says which one the device offers.
 */

#include "harness.h"

#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mbuf.h>
#include <kernel/netif.h>
#include <kernel/object.h>
#include <kernel/thread.h>
#include <kernel/timer.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/pci.h>
#include <drivers/virtio.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gve_module_init(void);
void gve_module_shutdown(void);

/* ---- what the driver holds ---- */

static long g_kmallocs, g_mbufs, g_maps;
static long g_alloc_fail_at;   /* the nth dma_alloc fails (0: none) */
static long g_dma_allocs;

#define DMA_MAX 300
static struct { uint8_t *va; size_t size; uint64_t dma; } g_dma[DMA_MAX];
static uint64_t g_dma_next;
static unsigned g_dma_live;

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    g_kmallocs++;
    return calloc(1, size);
}
void kfree(void *p)
{
    if (p != NULL)
        g_kmallocs--;
    free(p);
}

/* Bus addresses are nothing like the pointers, and a gap lies between allocations. */
void *dma_alloc(struct device *dev, size_t size, dma_addr_t *out, unsigned flags)
{
    (void)flags;
    EXPECT(dev->dma_mask == ~0ull);
    if (g_alloc_fail_at != 0 && ++g_dma_allocs == g_alloc_fail_at)
        return NULL;
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == NULL) {
            g_dma[i].va = aligned_alloc(4096, size);
            memset(g_dma[i].va, 0, size);
            g_dma[i].size = size;
            g_dma[i].dma = g_dma_next;
            g_dma_next += size + 65536;
            g_dma_live++;
            *out = g_dma[i].dma;
            return g_dma[i].va;
        }
    }
    abort();
}

void dma_free(struct device *dev, size_t size, void *va, dma_addr_t dma)
{
    (void)dev;
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == va) {
            EXPECT(g_dma[i].size == size && g_dma[i].dma == dma);
            free(va);
            g_dma[i].va = NULL;
            g_dma_live--;
            return;
        }
    }
    EXPECT(!"dma_free of what was not allocated");
}

int dma_set_mask(struct device *dev, unsigned bits)
{
    dev->dma_mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
    return 0;
}
void dma_sync_for_device(struct device *dev, dma_addr_t dma, size_t len, enum dma_dir dir)
{
    (void)dev; (void)dma; (void)len; (void)dir;
}

struct mbuf *m_getcl(void)
{
    struct mbuf *m = calloc(1, sizeof(*m));
    m->buf = malloc(MCLBYTES);
    m->data = m->buf + NET_HEADROOM;
    m->size = MCLBYTES;
    m->flags = M_PKTHDR;
    g_mbufs++;
    return m;
}
void m_freem(struct mbuf *m)
{
    while (m != NULL) {
        struct mbuf *next = m->next;
        free(m->buf);
        free(m);
        g_mbufs--;
        m = next;
    }
}

/* ---- the device ---- */

enum { GQI_QPL = 2, DQO_RDA = 3, DQO_QPL = 4 };
static unsigned g_format;                 /* what the device of this round offers */
#define DQO (g_format != GQI_QPL)

#define DOORS_SIZE 0x1000u
#define TX_DOOR 17u                       /* the numbers of its doorbells, in words */
#define RX_DOOR 33u
#define TX_IRQ 100u
#define RX_IRQ 101u
#define TX_COUNTER 3u
#define PAGES_MAX 4096

struct list { bool made; uint32_t n; uint64_t page[PAGES_MAX]; };

static struct sim {
    uint8_t mac[6];
    uint32_t status;                      /* 2: reset me, 4: the link */
    uint32_t admin_page, commands;
    char version[64];
    unsigned nversion;
    bool told, configured;
    uint64_t counters, irqs;
    uint32_t mtu_set;
    struct list list[2];                  /* the transmit queue's, the receive queue's */
    bool tx_made, rx_made;
    uint64_t tx_ring, tx_done, rx_ring, rx_done;
    uint32_t tx_given, tx_taken, tx_finished;   /* descriptors, and completions written */
    uint32_t rx_given, rx_taken, rx_finished;
    uint32_t last_report;
    bool posted[65536];
    bool tx_on, rx_on, tx_owed, rx_owed;  /* interrupts let in, and owed */
    bool msix_on;
    unsigned vectors;
    interrupt_handler_fn handler[2];
    void *handler_arg;
    bool pending[2];
    unsigned msis, starts;
    /* what it is told to do wrong */
    bool gone, stuck, hung, reorder, late_reports, stale;
    unsigned refuse_op, mute_op;
    uint32_t refuse_with;
    uint32_t txn, rxn, mtu, ncounters, max_pages, total_extra, bad_mask, formats;
    uint32_t door_tx, door_rx, door_irq, counter;
    uint8_t sent[2048][1600];
    uint32_t sent_len[2048];
    unsigned nsent;
    unsigned maps_refused;
    unsigned sneak;                       /* frames that come just before the receive interrupt is let back in */
} S;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "gve sim, format %u: %s (0x%x)\n", g_format, what, v);
    EXPECT(!"the device was misused");
}

/* The host's address of `len` bytes at bus address `dma`; NULL (and a failure) outside what was allocated. */
static uint8_t *bus(uint64_t dma, size_t len)
{
    for (unsigned i = 0; i < DMA_MAX; i++)
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size)
            return g_dma[i].va + (dma - g_dma[i].dma);
    sim_bad("DMA outside the driver's memory", (uint32_t)dma);
    return NULL;
}
static uint32_t get32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t get16be(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint64_t get64be(const uint8_t *p) { return (uint64_t)get32be(p) << 32 | get32be(p + 4); }
static uint32_t get16le(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint64_t get64le(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void put16be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32be(uint8_t *p, uint32_t v) { put16be(p, v >> 16); put16be(p + 2, v & 0xFFFF); }
static uint32_t swap(uint32_t v) { uint8_t b[4]; memcpy(b, &v, 4); return get32be(b); }

/* `len` bytes at `offset` of a page list, which must not cross a page. */
static uint8_t *paged(struct list *l, uint64_t offset, size_t len)
{
    if (!l->made || offset / 4096 >= l->n || offset % 4096 + len > 4096) {
        sim_bad("an offset outside the page list", (uint32_t)offset);
        return NULL;
    }
    return bus(l->page[offset / 4096] + offset % 4096, len);
}

/* A buffer at a bus address: a DQO device with page lists takes only what lies in one. */
static uint8_t *raw(struct list *l, uint64_t dma, size_t len)
{
    bool in = g_format != DQO_QPL;
    for (uint32_t i = 0; !in && i < l->n; i++)
        in = dma >= l->page[i] && dma + len <= l->page[i] + 4096;
    if (!in)
        sim_bad("a buffer that was not registered", (uint32_t)dma);
    return bus(dma, len);
}

static void raise_irq(unsigned which)
{
    bool *on = which == 0 ? &S.tx_on : &S.rx_on, *owed = which == 0 ? &S.tx_owed : &S.rx_owed;
    *owed = true;
    if (*on && S.handler[which] != NULL) {
        *owed = false;
        if (DQO)
            *on = false;                  /* it masks itself */
        S.pending[which] = true;
    }
}

/* ---- its commands ---- */

static uint32_t describe(const uint8_t *c)
{
    uint8_t *d = bus(get64be(c + 8), 4096), *o;
    static const struct { uint8_t format, id, len; } options[] = { { GQI_QPL, 3, 4 }, { DQO_RDA, 4, 8 }, { DQO_QPL, 7, 8 } };
    unsigned n = 0;
    if (get32be(c + 16) != 1 || get32be(c + 20) != 4096)
        sim_bad("the description's version or room", get32be(c + 16));
    if (d == NULL)
        return 0xFFFFFFF7;
    put32be(d + 4, S.max_pages);
    put16be(d + 10, S.txn);
    put16be(d + 12, S.rxn);
    put16be(d + 14, 4);
    put16be(d + 16, S.mtu);
    put16be(d + 18, S.ncounters);
    put16be(d + 22, S.rxn);
    memcpy(d + 24, S.mac, 6);
    o = d + 40;
    /* One it does not know first, then a jumbo-frames one, then its formats. */
    put16be(o, 0x55); put16be(o + 2, 12); o += 20; n++;
    put16be(o, 8); put16be(o + 2, 8); put32be(o + 8, 4); put16be(o + 12, 8896); o += 16; n++;
    for (unsigned i = 0; i < 3; i++) {
        if ((S.formats & 1u << options[i].format) != 0) {
            put16be(o, options[i].id); put16be(o + 2, options[i].len); put32be(o + 4, S.bad_mask);
            o += 8 + options[i].len; n++;
        }
    }
    put16be(d + 30, n);
    put16be(d + 32, (uint32_t)(o - d) + S.total_extra);
    return 1;
}

static uint32_t queue_said(uint64_t at, uint32_t door, uint32_t counter)
{
    uint8_t *q = bus(at, 64);
    if (q == NULL)
        return 0xFFFFFFF7;
    put32be(q, door);
    put32be(q + 4, counter);
    return 1;
}

static uint32_t answer(uint32_t op, const uint8_t *c)
{
    uint32_t used;                        /* bytes of the command that may be set */
    static const uint8_t none[64];
    switch (op) {
    case 1: used = 24; break;
    case 2: used = 41; break;
    case 3: used = 32; break;
    case 5: used = 52; break;
    case 6: used = 59; break;
    case 0xB: used = 24; break;
    case 0xF: used = 24; break;
    default: sim_bad("a command it does not know", op); return 0xFFFFFFFE;
    }
    if (memcmp(c + used, none, 64 - used) != 0)
        sim_bad("a command's reserved fields", op);
    if (op == S.refuse_op)
        return S.refuse_with != 0 ? S.refuse_with : 0xFFFFFFF7;
    if (op != 0xF && op != 1 && op != 2 && !S.configured)
        sim_bad("a command before the device was configured", op);
    switch (op) {
    case 0xF: {
        const uint8_t *i = bus(get64be(c + 16), 304);
        if (get64be(c + 8) != 304 || i == NULL)
            sim_bad("the driver's description", get32be(c + 12));
        EXPECT(i[0] == 3 && get64be(i + 16) == 0xD && get64be(i + 24) == 0);
        EXPECT(strcmp((const char *)i + 48, "CosmoOS") == 0 && i[176] == 0);
        S.told = true;
        return 1;
    }
    case 1:
        return describe(c);
    case 2: {
        S.counters = get64be(c + 8);
        S.irqs = get64be(c + 16);
        if (S.configured || get32be(c + 24) != S.ncounters || get32be(c + 28) != 2 || get32be(c + 32) != 64 ||
            get32be(c + 36) != 0 || c[40] != g_format || bus(S.counters, 4 * S.ncounters) == NULL)
            sim_bad("the device's configuration", c[40]);
        uint8_t *q = bus(S.irqs, 128);
        put32be(q, S.door_irq != 0 ? S.door_irq : TX_IRQ);
        put32be(q + 64, RX_IRQ);
        S.configured = true;
        return 1;
    }
    case 0xB:
        EXPECT(get32be(c + 8) == 1 && get32be(c + 12) == 0);
        S.mtu_set = (uint32_t)get64be(c + 16);
        return 1;
    case 3: {
        uint32_t id = get32be(c + 8), n = get32be(c + 12);
        struct list *l = &S.list[id == 0 ? 0 : 1];
        const uint8_t *p = bus(get64be(c + 16), 8 * (size_t)n);
        if ((id != 0 && id != 4) || l->made || n == 0 || n > PAGES_MAX || get64be(c + 24) != 4096 || p == NULL || g_format == DQO_RDA)
            sim_bad("a page list", id);
        for (uint32_t i = 0; i < n; i++) {
            l->page[i] = get64be(p + 8 * i);
            if ((l->page[i] & 4095) != 0 || bus(l->page[i], 4096) == NULL)
                sim_bad("a page of a list", i);
        }
        l->n = n;
        l->made = true;
        return 1;
    }
    case 5: {
        S.tx_ring = get64be(c + 24);
        S.tx_done = get64be(c + 40);
        uint32_t want = DQO ? 0xFFFFFFFF : 0, sizes = S.txn << 16 | (DQO ? S.txn : 0);
        if (S.tx_made || get64be(c + 8) != 0 || get32be(c + 32) != want || get32be(c + 36) != 0 ||
            get32be(c + 48) != sizes || bus(S.tx_ring, S.txn * 16) == NULL || (!DQO && S.tx_done != 0) ||
            (DQO && bus(S.tx_done, S.txn * 8) == NULL) || (g_format != DQO_RDA && !S.list[0].made))
            sim_bad("a transmit queue", get32be(c + 48));
        S.tx_made = true;
        return queue_said(get64be(c + 16), S.door_tx != 0 ? S.door_tx : TX_DOOR, S.counter != 0 ? S.counter : TX_COUNTER);
    }
    case 6: {
        S.rx_done = get64be(c + 32);
        S.rx_ring = get64be(c + 40);
        uint32_t want = DQO ? 0xFFFFFFFF : 4;
        if (S.rx_made || get64be(c + 8) != 0 || get32be(c + 16) != 0 || get32be(c + 20) != 1 || get32be(c + 48) != want ||
            get16be(c + 52) != S.rxn || get16be(c + 54) != 2048 || get16be(c + 56) != (DQO ? S.rxn : 0) || c[58] != 0 ||
            bus(S.rx_done, S.rxn * (DQO ? 32 : 64)) == NULL || bus(S.rx_ring, S.rxn * (DQO ? 32 : 8)) == NULL ||
            (g_format != DQO_RDA && !S.list[1].made))
            sim_bad("a receive queue", get32be(c + 52));
        S.rx_made = true;
        return queue_said(get64be(c + 24), S.door_rx != 0 ? S.door_rx : RX_DOOR, 9);
    }
    }
    return 0xFFFFFFFE;
}

static void run_commands(uint32_t upto)
{
    if (S.admin_page == 0 || upto - S.commands > 64) {
        sim_bad("the admin queue's doorbell", upto);
        return;
    }
    while (S.commands != upto) {
        uint8_t *c = bus((uint64_t)S.admin_page * 4096 + S.commands % 64 * 64, 64);
        if (c == NULL)
            return;
        uint32_t op = get32be(c);
        if (get32be(c + 4) != 0)
            sim_bad("a command's status", get32be(c + 4));
        if (op == S.mute_op)
            return;
        put32be(c + 4, answer(op, c));
        S.commands++;
    }
}

/* ---- its transmit queue ---- */

static void took(const uint8_t *p, uint32_t at, uint32_t len)
{
    if (at + len > 1536)
        sim_bad("a frame longer than was allowed", at + len);
    else if (p != NULL)
        memcpy(S.sent[S.nsent % 2048] + at, p, len);
}

static void tx_completion(uint32_t type, uint32_t what)
{
    uint8_t *c = bus(S.tx_done + S.tx_finished % S.txn * 8, 8);
    uint32_t w = type << 11 | (((S.tx_finished / S.txn) & 1) ^ 1) << 15 | what << 16;
    if (c == NULL)
        return;
    memcpy(c, &w, 4);
    S.tx_finished++;
}

static void sim_transmit(void)
{
    uint32_t tags[4096], n = 0;
    bool did = false;
    while (!S.hung && S.tx_taken != S.tx_given) {
        const uint8_t *d = bus(S.tx_ring + S.tx_taken % S.txn * 16, 16);
        if (d == NULL)
            return;
        did = true;
        if (!DQO) {
            uint32_t count = d[3], len = get16be(d + 4), first = get16be(d + 6);
            if (d[0] != 0 || d[1] != 0 || d[2] != 0 || count < 1 || count > 2 || len == 0 || first > len ||
                first != (len < 182 ? len : 182) || (count == 2) != (len > first) || S.tx_given - S.tx_taken < count) {
                sim_bad("a transmit descriptor", get32be(d));
                return;
            }
            took(paged(&S.list[0], get64be(d + 8), first), 0, first);
            if (count == 2) {
                d = bus(S.tx_ring + (S.tx_taken + 1) % S.txn * 16, 16);
                if (d[0] != 0x20 || d[1] != 0 || get32be(d) << 16 != 0 || get16be(d + 4) != 0 || get16be(d + 6) != len - first ||
                    get64be(d + 8) % 64 != 0)
                    sim_bad("a transmit segment", get32be(d + 4));
                took(paged(&S.list[0], get64be(d + 8), len - first), first, len - first);
            }
            S.sent_len[S.nsent++ % 2048] = len;
            S.tx_taken += count;
            uint8_t *counter = bus(S.counters + 4 * TX_COUNTER, 4);
            put32be(counter, S.tx_taken);
            continue;
        }
        static const uint8_t context[16] = { [8] = 4 };
        if (memcmp(d, context, 16) != 0 || S.tx_given - S.tx_taken < 2) {
            sim_bad("a context descriptor", d[8]);
            return;
        }
        d = bus(S.tx_ring + (S.tx_taken + 1) % S.txn * 16, 16);
        uint32_t tag = get16le(d + 12), len = get16le(d + 14);
        if ((d[8] & 0x7F) != (0x0C | 0x20) || d[9] != 0 || get16le(d + 10) != 0 || len == 0 || len > 1536)
            sim_bad("a transmit descriptor", d[8]);
        took(raw(&S.list[0], get64le(d), len), 0, len);
        S.sent_len[S.nsent++ % 2048] = len;
        S.tx_taken += 2;
        tags[n++] = tag;
        if ((d[8] & 0x80) != 0) {
            if (S.tx_taken - 1 - S.last_report < 32)
                sim_bad("two reports asked for too close together", S.tx_taken - S.last_report);
            S.last_report = S.tx_taken - 1;
            if (!S.late_reports)
                tx_completion(4, S.tx_taken % S.txn);
        }
    }
    for (uint32_t i = 0; i < n; i++)
        tx_completion(2, S.reorder ? tags[n - 1 - i] : tags[i]);
    if (did)
        raise_irq(0);
}

/* ---- its receive queue ---- */

static void take_posted(uint32_t v)
{
    if (!DQO) {
        if (v - S.rx_taken > S.rxn)
            sim_bad("more buffers than the queue holds", v);
        S.rx_given = v;
        return;
    }
    if (v % 8 != 0 || v >= S.rxn)
        sim_bad("the receive doorbell", v);
    while (S.rx_given % S.rxn != v) {
        const uint8_t *d = bus(S.rx_ring + S.rx_given % S.rxn * 32, 32);
        static const uint8_t none[16];
        uint32_t id = get16le(d);
        if (memcmp(d + 2, none, 6) != 0 || memcmp(d + 16, none, 16) != 0)
            sim_bad("a buffer's reserved fields", id);
        if (S.posted[id])
            sim_bad("a buffer posted twice", id);
        raw(&S.list[1], get64le(d + 8), 2048);
        S.posted[id] = true;
        S.rx_given++;
        if (S.rx_given - S.rx_taken >= S.rxn)
            sim_bad("more buffers than the queue holds", S.rx_given);
    }
}

static void rx_completion(uint32_t id, uint32_t len, bool last, bool bad)
{
    uint8_t *c = bus(S.rx_done + S.rx_finished % S.rxn * 32, 32);
    uint32_t w[8] = { 1 | (bad ? 1u << 10 : 0) | 0x155u << 16, len | (((S.rx_finished / S.rxn) & 1) ^ 1) << 14 | 54u << 16,
                      1 | (last ? 2u : 0) | 8 | 0xA5u << 8, id | 0xBEEFu << 16, 0x12345678 };
    if (c == NULL)
        return;
    memcpy(c, w, 32);
    S.rx_finished++;
    raise_irq(1);
}

/* Part of a frame off the wire, `last` or not. False when no buffer was posted. */
static bool sim_part(const uint8_t *frame, uint32_t len, bool first, bool last, bool bad)
{
    if (!S.rx_made) {
        EXPECT(!"the receiver is not on");
        return false;
    }
    if (S.rx_taken == S.rx_given)
        return false;
    if (DQO) {
        const uint8_t *d = bus(S.rx_ring + S.rx_taken % S.rxn * 32, 32);
        uint32_t id = get16le(d);
        uint8_t *p = raw(&S.list[1], get64le(d + 8), 2048);
        S.rx_taken++;
        S.posted[id] = false;
        if (p != NULL)
            memcpy(p, frame, len < 2048 ? len : 2048);
        rx_completion(id, len, last, bad);
        return true;
    }
    uint32_t i = S.rx_taken % S.rxn, pad = first ? 2 : 0;
    const uint8_t *slot = bus(S.rx_ring + i * 8, 8);
    uint8_t *p = paged(&S.list[1], get64be(slot), 2048), *c = bus(S.rx_done + i * 64, 64);
    if (p == NULL || c == NULL)
        return false;
    memcpy(p + pad, frame, len + pad < 2048 ? len : 2048 - pad);
    put32be(c + 48, 0x12345678);
    put16be(c + 60, len + pad);
    put16be(c + 62, (S.rx_finished % 7 + 1) | (last ? 0 : 1u << 13) | (bad ? 1u << 11 : 0) | 1u << 7);
    S.rx_taken++;
    S.rx_finished++;
    raise_irq(1);
    return true;
}
static bool sim_receive(const uint8_t *frame, uint32_t len) { return sim_part(frame, len, true, true, false); }

/* A frame that nobody expected yet. */
static void sneak(void)
{
    static const uint8_t f[77] = { 1, 2, 3 };
    if (S.sneak > 0) {
        S.sneak--;
        sim_receive(f, sizeof(f));
    }
}

/* ---- its registers ---- */

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xFFFFFFFFu;
    switch (off) {
    case 0x00: return swap(S.status);
    case 0x08: return swap(4);
    case 0x10: return swap(S.admin_page);
    case 0x18: return swap(S.commands);
    default: sim_bad("a register that is not read", (uint32_t)off); return 0;
    }
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    if (S.gone)
        return;
    v = swap(v);
    switch (off) {
    case 0x10:
        if (v == 0) {
            if (S.stuck)
                return;
            S.list[0].made = S.list[1].made = S.tx_made = S.rx_made = S.configured = S.told = false;
            S.tx_on = S.rx_on = S.tx_owed = S.rx_owed = S.hung = false;
            S.tx_given = S.tx_taken = S.tx_finished = S.rx_given = S.rx_taken = S.rx_finished = S.last_report = S.mtu_set = 0;
            memset(S.posted, 0, sizeof(S.posted));
            S.admin_page = 0;
            S.status &= ~2u;
        } else {
            if (S.admin_page != 0)
                sim_bad("a second admin queue", v);
            S.admin_page = v;
            S.starts++;
        }
        S.commands = S.stale ? 3 : 0;
        return;
    case 0x14: run_commands(v); return;
    default: sim_bad("a register that is not written", (uint32_t)off);
    }
}

void sim_wr8(const void *a, uint64_t off, uint8_t v)
{
    (void)a;
    if (off != 0x1F || S.nversion >= sizeof(S.version) - 1)
        sim_bad("a byte written", (uint32_t)off);
    else
        S.version[S.nversion++] = (char)v;
}

void sim_wd32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    if (S.gone)
        return;
    if (!DQO)
        v = swap(v);
    switch (off / 4) {
    case TX_DOOR:
        if (!S.tx_made || off % 4 != 0 || (DQO && v >= S.txn))
            sim_bad("the transmit doorbell", v);
        S.tx_given = DQO ? S.tx_given + ((v - S.tx_given) & (S.txn - 1)) : v;
        if (S.tx_given - S.tx_taken > S.txn)
            sim_bad("more descriptors than the queue holds", v);
        sim_transmit();
        return;
    case RX_DOOR:
        if (!S.rx_made)
            sim_bad("the receive doorbell", v);
        take_posted(v);
        return;
    case TX_IRQ:
    case RX_IRQ: {
        unsigned which = off / 4 == TX_IRQ ? 0 : 1;
        bool *on = which == 0 ? &S.tx_on : &S.rx_on;
        bool start = v == (DQO ? (which == 0 ? 25u : 10u) << 5 | 1 : 0), again = v == (DQO ? 0x19u : 0xA0000000u);
        if (!DQO && v == 0x40000000u) {
            *on = false;
            return;
        }
        if (!start && !again)
            sim_bad("an interrupt's doorbell", v);
        if (which == 1 && again)
            sneak();
        *on = true;
        if (DQO && (which == 0 ? S.tx_owed : S.rx_owed))
            raise_irq(which);
        if (!DQO)
            S.tx_owed = S.rx_owed = false;   /* what came before this brings none */
        return;
    }
    default:
        sim_bad("a doorbell it does not have", (uint32_t)off);
    }
}

/* ---- PCI ---- */

static struct pci_device g_pdev;
static struct pci_driver *g_driver;
static bool g_no_msi, g_dma_retained;

int pci_register_driver(struct pci_driver *d) { g_driver = d; return 0; }
void pci_unregister_driver(struct pci_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }
uint16_t pci_cfg_read16(const struct pci_device *p, uint16_t off) { (void)p; (void)off; return 0; }
void pci_cfg_write16(const struct pci_device *p, uint16_t off, uint16_t v) { (void)p; (void)off; (void)v; }
uint8_t pci_find_capability(const struct pci_device *p, uint8_t id, uint8_t prev) { (void)p; (void)id; (void)prev; return 0; }
void pci_enable_device(struct pci_device *p, bool master) { (void)p; EXPECT(master); }
vaddr_t pci_map_bar(struct pci_device *p, unsigned bar)
{
    (void)p;
    EXPECT(bar == 0 || bar == 2);
    if (S.maps_refused == bar + 1)
        return 0;
    g_maps++;
    return 0x1000 + bar;   /* never dereferenced */
}
void device_unmap_mmio(vaddr_t va) { EXPECT(va == 0x1000 || va == 0x1002); g_maps--; }
int pci_msi_enable(struct pci_device *p, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    (void)p; (void)fn; (void)arg; (void)name; (void)cpu;
    return -ENODEV;   /* the adapter has only MSI-X */
}
void pci_msi_disable(struct pci_device *p) { (void)p; }
int pci_msix_enable(struct pci_device *p, unsigned want)
{
    (void)p;
    if (g_no_msi)
        return -ENODEV;
    EXPECT(!S.msix_on);
    S.msix_on = true;
    return (int)(want < S.vectors ? want : S.vectors);
}
int pci_msix_request(struct pci_device *p, unsigned index, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    (void)p; (void)name; (void)cpu;
    EXPECT(S.msix_on && index < 2 && S.handler[index] == NULL);
    S.handler[index] = fn;
    S.handler_arg = arg;
    return 77 + (int)index;
}
void pci_msix_disable(struct pci_device *p)
{
    (void)p;
    S.msix_on = S.pending[0] = S.pending[1] = false;
    S.handler[0] = S.handler[1] = NULL;
}
void synchronize_irq(unsigned vector) { EXPECT(vector == 77 || vector == 78); }
void device_retain_dma(struct device *dev) { dev->dma_retained = g_dma_retained = true; }
const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
bool cosmo_drv_selftest(void) { return false; }
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t v) { (void)level; (void)fmt; (void)s; (void)v; }

/* The device API's virtio half is compiled into every module; this driver calls none of it. */
int virtio_register_driver(struct virtio_driver *d) { (void)d; abort(); }

/* The interrupts the device owes, as the kernel would take them: with no lock held. */
static void deliver_irqs(void)
{
    for (unsigned guard = 0; (S.pending[0] || S.pending[1]) && guard < 100; guard++) {
        unsigned which = S.pending[0] ? 0 : 1;
        EXPECT(harness_locks_held() == 0);
        S.pending[which] = false;
        S.msis++;
        S.handler[which](77 + which, NULL, S.handler_arg);
    }
    EXPECT(!S.pending[0] && !S.pending[1]);
}

/* ---- the interface and the threads ---- */

static struct netif *g_nif;
static int g_register_rc;
static struct netif g_eth0;       /* taken: the driver is eth1 */
static unsigned g_received;
static uint8_t g_last[2048];
static uint32_t g_last_len;
static uint32_t g_rx_sum;

static bool g_carrier;   /* the stack's idea of the link: what registration said, then netif_set_carrier */
int netif_register(struct netif *nif)
{
    g_carrier = (nif->flags & NETIF_NOCARRIER) == 0;
    if (g_register_rc != 0)
        return g_register_rc;
    nif->obj.refcount = 1;
    g_nif = nif;
    return 0;
}
void netif_unregister(struct netif *nif) { EXPECT(nif == g_nif); g_nif = NULL; }
void netif_set_up(struct netif *nif, bool up) { EXPECT(nif == g_nif && up); }
void netif_set_carrier(struct netif *nif, bool on) { EXPECT(nif == g_nif); g_carrier = on; }
struct netif *netif_find(const char *name)
{
    if (strcmp(name, "eth0") != 0)
        return NULL;
    g_eth0.obj.refcount++;
    return &g_eth0;
}
void kobject_put(struct kobject *obj)
{
    if (--obj->refcount == 0) {
        struct netif *nif = container_of(obj, struct netif, obj);
        nif->ops->release(nif);
    }
}
void netif_rx(struct netif *nif, struct mbuf *m)
{
    EXPECT(nif == g_nif && m->len == m->pkt.len && m->next == NULL);
    g_received++;
    g_last_len = m->len;
    memcpy(g_last, m->data, m->len);
    for (uint32_t i = 0; i < m->len; i++)
        g_rx_sum = g_rx_sum * 31 + m->data[i];
    m_freem(m);
}

static uint64_t g_spun_us, g_slept_ns;
void udelay(uint64_t us) { g_spun_us += us; }

static void (*g_worker)(void *);
static void *g_worker_arg;
static jmp_buf g_worker_out;
static unsigned g_worker_left;     /* passes to run before test code takes over again */
static bool g_in_worker;
static struct thread *g_thread = (struct thread *)&g_worker;
static bool g_no_threads;

/* 100 ms of the device's time: the interrupts it owes are taken. */
static void device_tick(void)
{
    if (S.msix_on)
        deliver_irqs();
}

void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
    if (ns < 100000000)
        return;   /* a short wait inside a sequence */
    if (g_in_worker && g_worker_left-- == 0)
        longjmp(g_worker_out, 1);
    device_tick();
}
struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int priority)
{
    (void)name; (void)priority;
    if (g_no_threads)
        return NULL;
    g_worker = entry;
    g_worker_arg = arg;
    return g_thread;
}
void thread_exit(int code) { (void)code; longjmp(g_worker_out, 2); }

/* Runs the worker for `passes` passes, or to its end; whether it ended. */
static bool run_worker(unsigned passes)
{
    g_worker_left = passes;
    g_in_worker = true;
    int how = setjmp(g_worker_out);
    if (how == 0)
        g_worker(g_worker_arg);
    g_in_worker = false;
    return how == 2;
}
int thread_join(struct thread *t)
{
    EXPECT(t == g_thread);
    EXPECT(run_worker(1));   /* remove has told it to stop */
    return 0;
}

/* ---- the log ---- */

static char g_log[8192];
static void log_hook(int level, const char *line)
{
    (void)level;
    size_t n = strlen(g_log);
    snprintf(g_log + n, sizeof(g_log) - n, "%s\n", line);
}
static bool logged(const char *text) { return strstr(g_log, text) != NULL; }

/* ---- a test's device ---- */

static void setup(void)
{
    memset(&S, 0, sizeof(S));
    static const uint8_t mac[6] = { 0x42, 0x01, 0x0A, 0x80, 0x12, 0x34 };
    memcpy(S.mac, mac, 6);
    S.status = 4;
    S.vectors = 9;
    S.txn = 512;
    S.rxn = 1024;
    S.mtu = 1460;
    S.ncounters = 16;
    S.max_pages = 1u << 20;
    S.formats = 1u << g_format | (g_format == DQO_RDA ? 1u << DQO_QPL | 1u << GQI_QPL : g_format == DQO_QPL ? 1u << GQI_QPL : 0);
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:00:04.0");
    g_pdev.slot = 4;
    g_pdev.vendor = 0x1AE0;
    g_pdev.device = 0x0042;
    g_pdev.bar[0].size = 0x1000;
    g_pdev.bar[2].size = DOORS_SIZE;
    memset(&g_eth0, 0, sizeof(g_eth0));
    g_eth0.obj.refcount = 1;
    g_alloc_fail_at = g_dma_allocs = 0;
    g_dma_next = 0x7FF00000000;           /* both halves of an address are needed, and the admin queue's page number fits */
    g_no_msi = g_dma_retained = g_no_threads = false;
    g_register_rc = 0;
    g_received = 0;
    g_rx_sum = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    EXPECT(gve_module_init() == 0);
}

static int probe(void) { return g_driver->probe(&g_pdev, &g_driver->ids[0]); }

static void check_nothing_held(void)
{
    EXPECT(g_kmallocs == 0);
    EXPECT(g_mbufs == 0);
    EXPECT(g_maps == 0);
    EXPECT(g_dma_live == 0);
    EXPECT(g_eth0.obj.refcount == 1);
    EXPECT(!S.msix_on);
    EXPECT(harness_locks_held() == 0);
}

static void teardown(void)
{
    g_driver->remove(&g_pdev);
    EXPECT(g_nif == NULL);
    EXPECT(S.admin_page == 0);
    check_nothing_held();
    gve_module_shutdown();
}

static uint8_t pattern(uint32_t seed, uint32_t i) { return (uint8_t)(seed * 131 + i * 7 + (i >> 8)); }

/* A packet of `len` bytes in `parts` buffers. */
static struct mbuf *packet(uint32_t seed, uint32_t len, unsigned parts)
{
    struct mbuf *head = NULL, **at = &head;
    uint32_t done = 0;
    for (unsigned p = 0; p < parts; p++) {
        uint32_t n = p == parts - 1 ? len - done : len / parts;
        struct mbuf *m = m_getcl();
        m->len = n;
        for (uint32_t i = 0; i < n; i++)
            m->data[i] = pattern(seed, done + i);
        done += n;
        *at = m;
        at = &m->next;
    }
    head->pkt.len = len;
    return head;
}

static bool sent_is(unsigned index, uint32_t seed, uint32_t len)
{
    const uint8_t *f = S.sent[index % 2048];
    if (S.sent_len[index % 2048] != len)
        return false;
    for (uint32_t i = 0; i < len; i++)
        if (f[i] != pattern(seed, i))
            return false;
    return true;
}

static int transmit(uint32_t seed, uint32_t len, unsigned parts)
{
    return g_nif->ops->transmit(g_nif, packet(seed, len, parts));
}

static bool receive(uint32_t seed, uint32_t len)
{
    uint8_t f[2048];
    for (uint32_t i = 0; i < len; i++)
        f[i] = pattern(seed, i);
    return sim_receive(f, len);
}

static bool last_is(uint32_t seed, uint32_t len)
{
    if (g_last_len != len)
        return false;
    for (uint32_t i = 0; i < len; i++)
        if (g_last[i] != pattern(seed, i))
            return false;
    return true;
}

/* ---- the tests ---- */

/* Found, asked, told, a frame each way, and stopped. */
static void test_bring_up(void)
{
    static const uint32_t mtus[] = { 1460, 1500, 8896 };
    for (unsigned k = 0; k < 3; k++) {
        setup();
        S.mtu = mtus[k];
        S.reorder = true;
        EXPECT(probe() == 0);
        char line[128];
        snprintf(line, sizeof(line), "gve: pci:00:04.0 is eth1, MAC 42:01:0a:80:12:34, queue format %u, MSI-X vector 78", g_format);
        EXPECT(logged(line));
        EXPECT(logged("gve: eth1: link up"));
        EXPECT(strcmp(S.version, "GVE-CosmoOS-1.0.0\n") == 0);
        EXPECT(S.starts == 1 && S.told && S.mtu_set == (k == 2 ? 1500 : 0));
        EXPECT(g_nif->mtu == (k == 0 ? 1460 : 1500));
        EXPECT(S.rx_given == (DQO ? 256 : S.rxn));
        for (unsigned i = 0; i < 6; i++) {
            static const uint32_t lens[] = { 42, 181, 182, 183, 1000, 1514 };
            EXPECT(transmit(k + i, lens[i], 1 + i % 3) == 0);
            EXPECT(S.nsent == i + 1 && sent_is(i, k + i, lens[i]));
            EXPECT(receive(k + i + 50, lens[i]));
            deliver_irqs();
            EXPECT(g_received == i + 1 && last_is(k + i + 50, lens[i]));
        }
        teardown();
    }
}

/* A device that does not stop: remove leaves its memory and the state alone. */
static void test_stuck_remove(void)
{
    setup();
    EXPECT(probe() == 0);
    struct netif *state = g_nif;
    S.stuck = true;
    g_driver->remove(&g_pdev);
    EXPECT(logged("the device did not stop in 3000 ms"));
    EXPECT(g_dma_retained);
    EXPECT(g_dma_live == (DQO ? 6 + 1 + 2 : 5 + 1 + 16));   /* GQI: a page for each of 1024 buffers, 64 frames */
    EXPECT(g_nif == NULL && !S.msix_on);
    /* The test's own cleaning up of what the driver rightly left. */
    state->ops->release(state);
    for (unsigned i = 0; i < DMA_MAX; i++) {
        free(g_dma[i].va);
        g_dma[i].va = NULL;
    }
    g_dma_live = 0;
    g_maps = 0;
    check_nothing_held();
    gve_module_shutdown();
}

/* Every ring around several times, at the least and the greatest sizes, with frames of every length. */
static void test_ring_wrap(void)
{
    static const uint32_t sizes[][2] = { { 256, 512 }, { 512, 1024 }, { 4096, 4096 } };
    for (unsigned k = 0; k < 3; k++) {
        setup();
        S.txn = sizes[k][0];
        S.rxn = sizes[k][1];
        EXPECT(probe() == 0);
        uint32_t frames = k == 2 ? 9000 : 3000;
        for (uint32_t n = 0; n < frames; n++) {
            uint32_t len = 14 + (n * 37) % 1501;
            S.hung = n % 7 != 6 && n + 1 != frames;   /* seven at a time */
            S.reorder = n % 3 == 0;
            EXPECT(transmit(n, len, 1 + n % 4) == 0);
            if (!S.hung)
                EXPECT(S.nsent == n + 1 && sent_is(n, n, len) && sent_is(n - 5, n - 5, 14 + ((n - 5) * 37) % 1501));
            uint32_t rlen = 60 + (n * 53) % 1455;
            EXPECT(receive(n, rlen));
            if (n % 3 == 0)
                deliver_irqs();
            if (g_received == n + 1)
                EXPECT(last_is(n, rlen));
            if (n % 40 == 0)
                EXPECT(!run_worker(1));
        }
        deliver_irqs();
        EXPECT(!run_worker(1));
        EXPECT(g_received == frames);
        EXPECT(S.starts == 1);
        unsigned capacity = 0;
        EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0);
        EXPECT(capacity == (k == 0 ? (DQO ? 64 : 32) : k == 1 && !DQO ? 64 : 128));
        EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 0);
        teardown();
    }
}

/* A burst that uses every buffer comes up, and the queue goes on after there was none. */
static void test_rx_burst(void)
{
    setup();
    S.rxn = 512;
    EXPECT(probe() == 0);
    uint32_t taken = 0, room = DQO ? 256 : 512;
    for (uint32_t n = 0; n < 600; n++)
        taken += receive(n, 100);
    EXPECT(taken == room);
    deliver_irqs();
    EXPECT(g_received == 256);            /* an interrupt's share */
    EXPECT(!run_worker(5));
    EXPECT(g_received == room);
    EXPECT(receive(7, 200));
    deliver_irqs();
    EXPECT(g_received == room + 1 && last_is(7, 200));
    teardown();
}

/* What must not reach the stack: a frame in parts, whatever its parts are, counts once. */
static void test_rx_bad(void)
{
    setup();
    EXPECT(probe() == 0);
    uint8_t f[2048] = { 0 };
    EXPECT(sim_part(f, 2046, true, false, false) && sim_part(f, 300, false, true, false));
    EXPECT(sim_part(f, 2046, true, false, false) && sim_part(f, 2048, false, false, false) && sim_part(f, 9, false, true, false));
    EXPECT(sim_part(f, 100, true, true, true));      /* one the device found bad */
    EXPECT(sim_receive(f, 10));                      /* no Ethernet header */
    EXPECT(sim_receive(f, 1537));                    /* longer than the MTU allows */
    EXPECT(sim_receive(f, 1536));
    deliver_irqs();
    EXPECT(g_received == 1);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 5);
    EXPECT(receive(3, 64));
    deliver_irqs();
    EXPECT(g_received == 2 && last_is(3, 64));
    EXPECT(S.starts == 1);
    teardown();
}

/* After any restart both directions work. */
static void check_works(void)
{
    unsigned sent = S.nsent, received = g_received;
    for (uint32_t i = 0; i < 40; i++) {
        EXPECT(transmit(90 + i, 300, 1) == 0);
        EXPECT(S.nsent == sent + i + 1 && sent_is(sent + i, 90 + i, 300));
        EXPECT(receive(91 + i, 100));
        deliver_irqs();
        EXPECT(g_received == received + i + 1 && last_is(91 + i, 100));
    }
}

/* A completion that names a frame or a buffer the device does not have is not followed: the device is restarted. */
static void test_bad_numbers(void)
{
    static const uint32_t ids[] = { 256, 65535, 3 };
    for (unsigned k = 0; DQO && k < 3; k++) {
        setup();
        EXPECT(probe() == 0);
        for (unsigned i = 0; i < 4; i++)
            EXPECT(receive(i, 100));
        rx_completion(k == 2 ? 300 : ids[k], 100, true, false);
        deliver_irqs();
        EXPECT(g_received == 4 && !S.rx_on);
        EXPECT(!run_worker(1));
        EXPECT(logged("a receive buffer that was not posted; restarting the device") && S.starts == 2);
        check_works();
        teardown();
    }
    for (unsigned k = 0; k < 4; k++) {
        setup();
        EXPECT(probe() == 0);
        S.hung = true;
        EXPECT(transmit(1, 100, 1) == 0);
        if (DQO)
            tx_completion(2, k == 0 ? 5 : k == 1 ? 127 : k == 2 ? 128 : 65535);
        else
            put32be(bus(S.counters + 4 * TX_COUNTER, 4), k == 0 ? 2 : k == 1 ? 256 : k == 2 ? 0x80000000 : 0xFFFFFFFF);
        raise_irq(0);
        deliver_irqs();
        EXPECT(!run_worker(1));
        EXPECT(logged("a frame that was not sent; restarting the device") && S.starts == 2);
        check_works();
        teardown();
    }
}

/* No buffer free refuses, a refused packet is freed, and the queue goes on. */
static void test_tx_full(void)
{
    setup();
    S.txn = 1024;
    EXPECT(probe() == 0);
    S.hung = true;
    for (uint32_t n = 0; n < 128; n++)
        EXPECT(transmit(n, 1000, 1) == 0);
    EXPECT(transmit(128, 1000, 2) == -ENOBUFS);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 128 && capacity == 128);
    EXPECT(g_mbufs == 0);
    S.hung = false;
    sim_transmit();
    EXPECT(S.nsent == 128);
    EXPECT(transmit(201, 100, 1) == 0);
    EXPECT(S.nsent == 129 && sent_is(128, 201, 100) && sent_is(0, 0, 1000) && sent_is(127, 127, 1000));
    EXPECT(transmit(1, 1537, 1) == -EMSGSIZE);
    EXPECT(g_mbufs == 0);
    deliver_irqs();
    teardown();
}

/* A DQO device that sends frames but does not say how far it read: the ring's room ends before a descriptor is
 * overwritten, and comes back when it says. */
static void test_late_reports(void)
{
    if (!DQO)
        return;
    setup();
    EXPECT(probe() == 0);
    S.late_reports = true;
    unsigned n = 0;
    while (n < 1000 && transmit(n, 100, 1) == 0)
        n++;
    EXPECT(n == 255);                     /* 510 of 512 descriptors */
    deliver_irqs();
    EXPECT(transmit(n, 100, 1) == -ENOBUFS);
    S.late_reports = false;
    tx_completion(4, S.tx_taken % S.txn);
    for (n = 0; n < 1000; n++)
        EXPECT(transmit(n, 100, 1) == 0);
    EXPECT(S.nsent == 1255 && S.starts == 1);
    deliver_irqs();
    teardown();
}

/* A hung transmitter is restarted after 5 s, and so is a device that asks. */
static void test_restarts(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(!run_worker(300));
    EXPECT(S.starts == 1);
    S.hung = true;
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(!run_worker(45));
    EXPECT(!logged("restarting"));
    EXPECT(!run_worker(10));
    EXPECT(logged("eth1: transmit hung; restarting the device") && S.starts == 2);
    check_works();
    for (unsigned k = 0; k < 40; k++) {   /* and the admin queue's 64 entries are used again and again */
        S.status |= 2;
        EXPECT(!run_worker(1));
        EXPECT(logged("a restart asked for by the device; restarting") && S.starts == 3 + k);
        check_works();
    }
    teardown();
}

/* A restart that fails, at any step, is tried again after 10 s, for as long as it takes; meanwhile nothing is sent. */
static void test_try_again(void)
{
    static const unsigned ops[] = { 2, 5, 6, 3 };
    for (unsigned k = 0; k < 12; k++) {
        if (g_format == DQO_RDA && (k == 3 || k == 7))
            continue;                     /* no page lists */
        setup();
        EXPECT(probe() == 0);
        S.status |= 2;
        if (k < 4)
            S.refuse_op = ops[k];
        else if (k < 8)
            S.mute_op = ops[k - 4];
        else if (k == 8)
            S.stuck = true;
        else if (k == 9)
            g_no_msi = true;
        else if (k == 10)
            S.stale = true;
        else
            S.gone = true;
        EXPECT(!run_worker(1));
        EXPECT(logged("a restart asked for by the device; restarting the device"));
        EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
        g_log[0] = '\0';
        EXPECT(!run_worker(210));
        EXPECT(logged("trying again; restarting the device"));
        EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
        S.stuck = g_no_msi = S.gone = S.stale = false;
        S.mute_op = S.refuse_op = 0;
        EXPECT(!run_worker(101));
        check_works();
        teardown();
    }
}

/* The link down and up: nothing is sent without one, and both are logged. */
static void test_link(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(g_carrier);   /* registered with the link it has, so DHCP starts at once */
    S.status = 0;
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    EXPECT(g_mbufs == 0);
    EXPECT(!run_worker(400));
    EXPECT(S.starts == 1);
    S.status = 4;
    g_log[0] = '\0';
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link up"));
    EXPECT(g_carrier);
    check_works();
    teardown();

    setup();                              /* none at boot: probe waits 5 s, then registers anyway */
    S.status = 0;
    g_slept_ns = 0;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 5000000000ull && g_slept_ns < 5500000000ull);
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    S.status = 4;
    EXPECT(!run_worker(1));
    check_works();
    teardown();
}

/* What arrives while the handler runs is not lost, and a lost interrupt costs a pass of the worker. */
static void test_no_lost_interrupt(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(receive(1, 100));
    EXPECT(S.pending[1]);
    EXPECT(receive(2, 100));
    deliver_irqs();
    EXPECT(g_received == 2 && S.rx_on);
    S.rx_on = false;                      /* one that is never delivered */
    EXPECT(receive(3, 100));
    EXPECT(!S.pending[1]);
    EXPECT(!run_worker(1));
    EXPECT(g_received == 3);
    S.rx_on = true;
    for (unsigned k = 1; k <= 3; k++) {   /* what comes between the last look and the doorbell */
        S.sneak = k;
        EXPECT(receive(4, 100));
        deliver_irqs();
        EXPECT(S.sneak == 0 && g_last_len == 77);
    }
    EXPECT(g_received == 3 + 2 + 3 + 4 && S.rx_on);
    teardown();
}

static void refused(int rc, bool stopped)
{
    EXPECT(probe() == rc);
    EXPECT(g_dma_retained == !stopped);
    if (!stopped) {
        EXPECT(g_dma_live > 0);
        for (unsigned i = 0; i < DMA_MAX; i++) {
            free(g_dma[i].va);
            g_dma[i].va = NULL;
        }
        g_dma_live = 0;
    }
    check_nothing_held();
    gve_module_shutdown();
}

/* What probe refuses, and that it then holds nothing, or only what a device that did not stop may still use. */
static void test_probe_failures(void)
{
    setup();
    S.maps_refused = 1;
    refused(-EIO, true);
    setup();
    S.maps_refused = 3;
    refused(-EIO, true);

    setup();
    S.gone = true;
    refused(-EIO, false);
    setup();
    S.stuck = true;
    S.admin_page = 5;                     /* left by the firmware's driver */
    refused(-EIO, false);
    setup();
    S.admin_page = 5;
    EXPECT(probe() == 0);
    teardown();
    setup();
    S.stale = true;
    refused(-EIO, true);

    static const unsigned ops[] = { 0xF, 1, 2, 5, 6, 3 };
    for (unsigned k = 0; k < (g_format == DQO_RDA ? 5 : 6); k++) {
        setup();
        S.refuse_op = ops[k];
        refused(-EIO, true);
        setup();
        S.mute_op = ops[k];
        refused(-EIO, true);
        EXPECT(k == 0 ? logged("does not take this driver (status 0x00000000") : logged("no answer to command"));
    }
    setup();
    S.refuse_op = 0xF;                    /* a device that does not know the question */
    S.refuse_with = 0xFFFFFFFE;
    EXPECT(probe() == 0);
    S.refuse_op = 0;
    teardown();
    setup();
    S.mtu = 8896;                         /* the MTU: not needed */
    S.refuse_op = 0xB;
    EXPECT(probe() == 0);
    S.refuse_op = 0;
    teardown();

    static const struct { uint32_t txn, rxn, mtu, counters, extra, formats, mask; const char *says; } odd[] = {
        { 300, 1024, 1460, 16, 0, 0x1C, 0, "its queues have 300 and 1024 entries" },
        { 128, 1024, 1460, 16, 0, 0x1C, 0, "its queues have 128 and 1024 entries" },
        { 512, 256, 1460, 16, 0, 0x1C, 0, "its queues have 512 and 256 entries" },
        { 512, 8192, 1460, 16, 0, 0x1C, 0, "its queues have 512 and 8192 entries" },
        { 512, 0, 1460, 16, 0, 0x1C, 0, "its queues have 512 and 0 entries" },
        { 512, 1024, 500, 16, 0, 0x1C, 0, "16 counters and an MTU of 500" },
        { 512, 1024, 1460, 0, 0, 0x1C, 0, "0 counters and an MTU of 1460" },
        { 512, 1024, 1460, 16, 5000, 0x1C, 0, "a description of" },
        { 512, 1024, 1460, 16, (uint32_t)-1, 0x1C, 0, "option 4 is past" },
        { 512, 1024, 1460, 16, (uint32_t)-16, 0x1C, 0, "option 4 is past" },
        { 512, 1024, 1460, 16, 0, 0, 0, "no queue format that this driver knows, in 2 options" },
        { 512, 1024, 1460, 16, 0, 0x1C, 1, "no queue format that this driver knows, in 5 options" },
    };
    for (unsigned k = 0; k < sizeof(odd) / sizeof(odd[0]); k++) {
        setup();
        S.txn = odd[k].txn;
        S.rxn = odd[k].rxn;
        S.mtu = odd[k].mtu;
        S.ncounters = odd[k].counters;
        S.total_extra = odd[k].extra;
        S.formats = odd[k].formats;
        S.bad_mask = odd[k].mask;
        refused(-EIO, true);
        EXPECT(logged(odd[k].says));
    }

    if (g_format != DQO_RDA) {
        setup();
        S.max_pages = 100;
        refused(-EIO, true);
        EXPECT(logged("it takes 100 pages of buffers"));
    }

    for (unsigned k = 0; k < 4; k++) {    /* a doorbell or a counter it does not have */
        setup();
        if (k == 0)
            S.door_tx = DOORS_SIZE / 4;
        else if (k == 1)
            S.door_rx = 0xFFFFFFFF;
        else if (k == 2)
            S.door_irq = 0x40000000;
        else
            S.counter = 16;
        refused(-EIO, true);
        EXPECT(logged(k == 3 ? "a counter numbered 16, of 16" : "a doorbell numbered"));
    }

    setup();
    memset(S.mac, 0, 6);
    refused(-ENODEV, true);
    EXPECT(logged("no station address"));

    setup();
    g_dma_next = 1ull << 44;
    refused(-EIO, true);
    EXPECT(logged("past what its register holds"));

    setup();
    g_no_msi = true;
    refused(-ENODEV, true);
    setup();
    S.vectors = 1;
    refused(-ENODEV, true);

    setup();
    g_register_rc = -EEXIST;
    refused(-EEXIST, true);

    for (long k = 1; k <= (DQO ? 6 + 1 + 2 : 5 + 1 + 16); k++) {
        setup();
        g_alloc_fail_at = k;
        refused(-ENOMEM, true);
    }
}

/* With no worker the interface still works. */
static void test_no_worker(void)
{
    setup();
    g_no_threads = true;
    EXPECT(probe() == 0);
    EXPECT(logged("no worker thread"));
    check_works();
    teardown();
    /* No link either: it says that it has one, since nobody would say when one comes. */
    setup();
    S.status = 0;
    g_no_threads = true;
    EXPECT(probe() == 0 && g_carrier);
    teardown();
}

/* Each test with each format. */
#define EACH(name)                                                          \
    static void name##_each(void)                                           \
    {                                                                       \
        for (g_format = GQI_QPL; g_format <= DQO_QPL; g_format++)           \
            name();                                                         \
    }
EACH(test_bring_up)
EACH(test_stuck_remove)
EACH(test_ring_wrap)
EACH(test_rx_burst)
EACH(test_rx_bad)
EACH(test_bad_numbers)
EACH(test_tx_full)
EACH(test_late_reports)
EACH(test_restarts)
EACH(test_try_again)
EACH(test_link)
EACH(test_no_lost_interrupt)
EACH(test_probe_failures)
EACH(test_no_worker)

int main(void)
{
    static const struct host_test tests[] = {
        { "bring-up", test_bring_up_each },
        { "stuck-remove", test_stuck_remove_each },
        { "ring-wrap", test_ring_wrap_each },
        { "rx-burst", test_rx_burst_each },
        { "rx-bad", test_rx_bad_each },
        { "bad-numbers", test_bad_numbers_each },
        { "tx-full", test_tx_full_each },
        { "late-reports", test_late_reports_each },
        { "restarts", test_restarts_each },
        { "try-again", test_try_again_each },
        { "link", test_link_each },
        { "no-lost-interrupt", test_no_lost_interrupt_each },
        { "probe-failures", test_probe_failures_each },
        { "no-worker", test_no_worker_each },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
