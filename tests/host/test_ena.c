/*
 * test_ena.c - The Elastic Network Adapter driver (drivers/network/ena.cee)
 * against a simulated device. QEMU has no model of the adapter, so this is
 * where its command queue, rings and recoveries run without Amazon's hardware.
 *
 * As test_rtl8168.c: the whole driver is under test, with host.mk turning the
 * two register accessors' call sites into the sim_* functions below. The
 * device is written from the description the driver is written from (FreeBSD's
 * ena(4)) and is strict (`sim_bad`): a register read from the BAR when the
 * device wants it read through memory, a reserved field set, a queue made
 * before the host said what it is, an entry with the wrong phase or a buffer
 * given twice is a failure. It finishes frames out of order, starts them at an
 * offset, names buffers it was not given, falls silent, asks for a reset and
 * refuses commands when told to.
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

int ena_module_init(void);
void ena_module_shutdown(void);

/* ---- what the driver holds ---- */

static long g_kmallocs, g_mbufs, g_maps;
static long g_alloc_fail_at;   /* the nth dma_alloc fails (0: none) */
static long g_dma_allocs;

#define DMA_MAX 64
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
    EXPECT(dev->dma_mask == (1ull << 48) - 1);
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

#define BAR_SIZE 0x4000u
#define TX_CQ 5u          /* the numbers it gives its queues */
#define RX_CQ 9u
#define RX_SQ 6u
#define TX_DOOR 0x1000u   /* and where their registers are */
#define RX_DOOR 0x1020u
#define TX_UNMASK 0x1040u
#define RX_UNMASK 0x1060u

struct ring { uint64_t base; uint32_t size, given, done; bool made; };

static struct sim {
    uint8_t mac[6];
    uint32_t aq_lo, aq_hi, acq_lo, acq_hi, aenq_lo, aenq_hi, answer_lo, answer_hi;
    bool admin_up, resetting, plain;      /* plain: registers are read from the BAR */
    uint32_t commands, events, event_credit;
    uint32_t ctl, last_reason;
    struct ring txsq, txcq, rxsq, rxcq;   /* given: descriptors by the driver, or completions by the device; done: taken */
    bool host_told, no_ext, link, unmasked, owed;
    uint32_t groups, mtu;
    bool posted[256];
    bool msix_on, requested, msi_pending;
    unsigned vectors;                     /* in its table */
    interrupt_handler_fn handler;
    void *handler_arg;
    unsigned msis, resets;
    /* what it is told to do wrong */
    bool gone, silent, hung, reorder, stuck, no_link_event;
    unsigned refuse_op, refuse_feature;   /* a command answered with an error */
    unsigned mute_op;                     /* or not at all */
    uint32_t depth, caps, door;           /* what it says */
    uint32_t table_least, table_log;
    bool table_set;
    uint32_t offset;                      /* where a frame starts in its buffer */
    unsigned ticks;
    uint8_t sent[2048][1600];
    uint32_t sent_len[2048];
    unsigned nsent;
    unsigned maps_refused;
} S;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "ena sim: %s (0x%x)\n", what, v);
    EXPECT(!"the device was misused");
}

static bool link_up(void) { return S.link; }

/* The host's address of `len` bytes at bus address `dma`; NULL (and a failure) outside what was allocated. */
static uint8_t *bus(uint64_t dma, size_t len)
{
    for (unsigned i = 0; i < DMA_MAX; i++)
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size)
            return g_dma[i].va + (dma - g_dma[i].dma);
    sim_bad("DMA outside the driver's memory", (uint32_t)dma);
    return NULL;
}
static uint64_t at48(uint32_t lo, uint32_t hi)
{
    if (hi > 0xFFFF)
        sim_bad("an address of more than 48 bits", hi);
    return lo | (uint64_t)hi << 32;
}
static uint32_t phase(uint32_t count, uint32_t size) { return (count / size + 1) & 1; }

static void owe(void)
{
    S.owed = true;
    if (S.unmasked && S.requested) {
        S.unmasked = S.owed = false;   /* it masks itself */
        S.msi_pending = true;
    }
}

/* ---- its events ---- */

static void event(uint32_t group, uint32_t data)
{
    if (!S.admin_up || S.resetting || (S.groups & 1u << group) == 0)
        return;
    if (S.events == S.event_credit) {
        sim_bad("no room for an event", S.events);
        return;
    }
    uint8_t *e = bus(at48(S.aenq_lo, S.aenq_hi) + S.events % 16 * 64, 64);
    uint32_t w[16] = { group, phase(S.events, 16), 1, 2, data };
    if (e == NULL)
        return;
    memcpy(e + 8, w + 2, 56);
    memcpy(e, w, 4);
    memcpy(e + 4, w + 1, 4);
    S.events++;
}

/* ---- its commands ---- */

static uint32_t register_value(uint32_t off)
{
    switch (off) {
    case 0x00: return 0x0200;
    case 0x04: return 0x03010002;
    case 0x08: return S.caps;
    case 0x58: return S.resetting ? 0x09 : 0x01;
    default: sim_bad("a register that is not read", off); return 0;
    }
}

static uint8_t answer(const uint32_t *c, uint32_t *r)
{
    uint32_t op = c[0] >> 16 & 0xFF, feature = c[4] >> 8 & 0xFF;
    bool table = op == 9 && feature == 12;
    if ((c[0] >> 24 & 0xFE) != (table ? 4 : 0))
        sim_bad("a command's flags", c[0]);
    if (op == S.refuse_op && (feature == S.refuse_feature || op < 8))
        return 5;
    if (op == 8) {
        if ((c[1] | c[2] | c[3]) != 0 || (c[4] & 0xFF0000FF) != 0)
            sim_bad("a question's fields", c[4]);
        switch (feature) {
        case 1:
            r[4] = 1u << 1 | 1u << 2 | 1u << 11 | (S.table_log != 0 ? 1u << 12 : 0) | 1u << 14 | 1u << 26 | 1u << 28 | (S.no_ext ? 0 : 1u << 7);
            r[6] = 48;
            memcpy(&r[8], S.mac, 6);
            r[10] = 9216;
            return 0;
        case 2:
            r[2] = 8; r[3] = S.depth; r[4] = 16; r[5] = 1024;
            return 0;
        case 7:
            if (S.no_ext || c[4] >> 16 != 1)
                return 4;
            r[2] = 1; r[3] = r[4] = r[5] = r[6] = 8;
            r[7] = 1024; r[8] = 1024; r[9] = S.depth; r[10] = 8192;
            r[11] = 96; r[12] = 19 | 19 << 16;
            return 0;
        case 11:
            r[2] = 0x1F;
            r[3] = 0x07;
            return 0;
        case 12:
            EXPECT(c[4] >> 16 == 1);
            r[2] = S.table_least | S.table_log << 16;
            return 0;
        case 26:
            r[2] = 0xFF;
            return 0;
        default:
            return 4;
        }
    }
    if (op == 9) {
        if ((!table && (c[1] | c[2] | c[3]) != 0) || (c[4] & 0xFFFF00FF) != 0)
            sim_bad("a setting's fields", c[4]);
        switch (feature) {
        case 12: {
            const uint8_t *t = bus(at48(c[2], c[3]), c[1]);
            if (c[5] != 0 || c[6] < S.table_least || c[6] > S.table_log || c[7] != 0xFFFFFFFF || c[1] != 4u << c[6] ||
                !S.rxsq.made)
                sim_bad("a receive table", c[6]);
            for (uint32_t i = 0; t != NULL && i < 1u << c[6]; i++) {
                uint32_t w;
                memcpy(&w, t + 4 * i, 4);
                if (w != RX_SQ)
                    sim_bad("a receive table's entry", w);
            }
            S.table_set = true;
            return 0;
        }
        case 14:
            S.mtu = c[5];
            return 0;
        case 26:
            S.groups = c[6];
            if (!S.no_link_event)
                event(0, link_up());
            return 0;
        case 28: {
            const uint8_t *h = bus(at48(c[5], c[6]), 4096);
            uint32_t w;
            if (h == NULL || (c[5] & 4095) != 0)
                return 5;
            memcpy(&w, h + 172, 4);
            EXPECT(w == 2 && h[0] != 0);
            EXPECT(strcmp((const char *)h + 4, "CosmoOS") == 0);
            memcpy(&w, h + 184, 4);
            EXPECT(w == (0x0200 | 0x0328u << 16));
            memcpy(&w, h + 192, 4);
            EXPECT(w == 0);
            S.host_told = true;
            return 0;
        }
        default:
            return 4;
        }
    }
    if (op == 3) {
        bool tx = (c[1] >> 8 & 0x1F) == 2;
        struct ring *q = tx ? &S.txcq : &S.rxcq;
        uint64_t base = at48(c[3], c[4]);
        if (!S.host_told)
            return 5;
        if ((c[1] & 0xE0FF) != 0x20 || (!tx && (c[1] >> 8 & 0x1F) != 4) || c[1] >> 16 != 256 || c[2] != 1 ||
            (base & 4095) != 0 || q->made)
            sim_bad("a completion queue", c[1]);
        *q = (struct ring){ .base = base, .size = 256, .made = true };
        r[2] = (tx ? TX_CQ : RX_CQ) | 256u << 16;
        r[4] = 0x2000;
        r[5] = S.door != 0 && !tx ? S.door : tx ? TX_UNMASK : RX_UNMASK;
        return 0;
    }
    if (op == 1) {
        bool tx = (c[1] & 0xFF) == 1 << 5;
        struct ring *q = tx ? &S.txsq : &S.rxsq;
        uint64_t base = at48(c[3], c[4]);
        if ((!tx && (c[1] & 0xFF) != 2 << 5) || (c[1] >> 8) != 0x010100 || (c[2] & 0xFFFF) != (tx ? TX_CQ : RX_CQ) ||
            c[2] >> 16 != 256 || (base & 4095) != 0 || q->made || !(tx ? &S.txcq : &S.rxcq)->made)
            sim_bad("a submission queue", c[1]);
        *q = (struct ring){ .base = base, .size = 256, .made = true };
        memset(S.posted, 0, sizeof(S.posted));
        r[2] = tx ? 3 : RX_SQ;
        r[3] = tx ? TX_DOOR : RX_DOOR;
        return 0;
    }
    sim_bad("a command it does not know", op);
    return 3;
}

static void run_commands(uint32_t tail)
{
    while (S.admin_up && (S.commands & 0xFFFF) != tail) {
        uint32_t c[16], r[16] = { 0 };
        uint8_t *q = bus(at48(S.aq_lo, S.aq_hi) + S.commands % 32 * 64, 64);
        uint8_t *a = bus(at48(S.acq_lo, S.acq_hi) + S.commands % 32 * 64, 64);
        if (q == NULL || a == NULL)
            return;
        memcpy(c, q, 64);
        if ((c[0] >> 24 & 1) != phase(S.commands, 32) || (c[0] & 0xFFFF) != S.commands % 32)
            sim_bad("a command's phase or number", c[0]);
        c[0] &= ~(1u << 24);
        uint8_t status = answer(c, r);
        S.commands++;
        if ((c[0] >> 16 & 0xFF) == S.mute_op)
            return;
        r[0] = (c[0] & 0xFFFF) | (uint32_t)status << 16 | phase(S.commands - 1, 32) << 24;
        r[1] = (S.commands & 0xFFFF) << 16;
        memcpy(a + 4, r + 1, 60);
        memcpy(a, r, 4);
    }
}

/* ---- its queues ---- */

static void finish(uint32_t id)
{
    uint8_t *c = bus(S.txcq.base + S.txcq.given % 256 * 8, 8);
    uint32_t w[2] = { id | phase(S.txcq.given, 256) << 24, 3 };
    if (c == NULL)
        return;
    memcpy(c + 4, w + 1, 4);
    memcpy(c, w, 4);
    S.txcq.given++;
}

static void sim_transmit(void)
{
    uint32_t ids[256], n = 0;
    while (!S.hung && S.txsq.done != S.txsq.given) {
        uint32_t w[4];
        uint8_t *d = bus(S.txsq.base + S.txsq.done % 256 * 16, 16);
        if (d == NULL)
            return;
        memcpy(w, d, 16);
        if ((w[0] >> 24 & 1) != phase(S.txsq.done, 256) || (w[0] & 0xFEFF0000) != (1u << 26 | 1u << 27 | 1u << 28))
            sim_bad("a transmit descriptor", w[0]);
        uint32_t len = w[0] & 0xFFFF, id = w[1] >> 22;
        if ((w[1] & 0x3FFFFF) != 0 || (w[3] & 0xFFFF0000) != 0 || len == 0 || len > 1536)
            sim_bad("a transmit descriptor's fields", w[1]);
        const uint8_t *p = bus(at48(w[2], w[3] & 0xFFFF), len);
        if (p == NULL)
            return;
        memcpy(S.sent[S.nsent % 2048], p, len);
        S.sent_len[S.nsent++ % 2048] = len;
        ids[n++] = id;
        S.txsq.done++;
    }
    for (uint32_t i = 0; i < n; i++)
        finish(S.reorder ? ids[n - 1 - i] : ids[i]);
    if (n > 0)
        owe();
}

static void take_posted(uint32_t tail)
{
    while ((S.rxsq.given & 0xFFFF) != tail) {
        uint32_t w[4];
        uint8_t *d = bus(S.rxsq.base + S.rxsq.given % 256 * 16, 16);
        if (d == NULL)
            return;
        memcpy(w, d, 16);
        if (w[0] != (2048 | (0x1Cu | phase(S.rxsq.given, 256)) << 24) || w[1] > 254 || (w[3] & 0xFFFF0000) != 0)
            sim_bad("a receive descriptor", w[0]);
        if (S.posted[w[1] & 0xFF])
            sim_bad("a buffer posted twice", w[1]);
        S.posted[w[1] & 0xFF] = true;
        S.rxsq.given++;
        if (S.rxsq.given - S.rxsq.done > 255)
            sim_bad("more buffers than the queue holds", S.rxsq.given);
    }
}

#define WHOLE (1u << 26 | 1u << 27)
#define FIRST (1u << 26)
#define LAST (1u << 27)

static void rx_done(uint32_t status, uint32_t len, uint32_t id, uint32_t offset)
{
    uint8_t *c = bus(S.rxcq.base + S.rxcq.given % 256 * 16, 16);
    uint32_t w[4] = { status | phase(S.rxcq.given, 256) << 24 | 1u << 30, len | id << 16, 0x12345678, 4 | offset << 16 };
    if (c == NULL)
        return;
    memcpy(c + 4, w + 1, 12);
    memcpy(c, w, 4);
    S.rxcq.given++;
    owe();
}

/* A frame off the wire. False when no buffer was posted. */
static bool sim_receive_as(const uint8_t *frame, uint32_t len, uint32_t how)
{
    if (!S.rxsq.made || S.resetting) {
        EXPECT(!"the receiver is not on");
        return false;
    }
    if (S.rxsq.done == S.rxsq.given || (S.table_log != 0 && !S.table_set))
        return false;
    uint32_t w[4];
    uint8_t *d = bus(S.rxsq.base + S.rxsq.done % 256 * 16, 16);
    if (d == NULL)
        return false;
    memcpy(w, d, 16);
    uint8_t *p = bus(at48(w[2], w[3]), 2048);
    if (p == NULL)
        return false;
    S.rxsq.done++;
    S.posted[w[1]] = false;
    memcpy(p + S.offset, frame, S.offset + len <= 2048 ? len : 2048 - S.offset);
    rx_done(how, len, w[1], S.offset);
    return true;
}
static bool sim_receive(const uint8_t *frame, uint32_t len) { return sim_receive_as(frame, len, WHOLE); }

/* ---- its registers ---- */

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xFFFFFFFFu;
    if (!S.plain)
        sim_bad("a register read from the BAR", (uint32_t)off);
    return register_value((uint32_t)off);
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    if (S.gone)
        return;
    switch (off) {
    case 0x10: S.aq_lo = v; return;
    case 0x14: S.aq_hi = v; return;
    case 0x20: S.acq_lo = v; return;
    case 0x24: S.acq_hi = v; return;
    case 0x38: S.aenq_lo = v; return;
    case 0x3C: S.aenq_hi = v; return;
    case 0x18:
    case 0x28:
        if (v != (32 | 64u << 16))
            sim_bad("the command queue's size", v);
        S.admin_up = true;
        return;
    case 0x34:
        if (v != (16 | 64u << 16))
            sim_bad("the event queue's size", v);
        return;
    case 0x2C: run_commands(v); return;
    case 0x40:
        if (v - S.events > 16)
            sim_bad("the event queue's doorbell", v);
        S.event_credit = v;
        return;
    case 0x4C:
        if (v != 1)
            sim_bad("the interrupt mask", v);
        return;
    case 0x54:
        if ((v & 1) != 0) {
            S.last_reason = v >> 28;
            if (S.stuck)
                return;
            memset(&S.txsq, 0, sizeof(S.txsq));
            memset(&S.rxsq, 0, sizeof(S.rxsq));
            memset(&S.txcq, 0, sizeof(S.txcq));
            memset(&S.rxcq, 0, sizeof(S.rxcq));
            S.table_set = S.admin_up = S.host_told = S.unmasked = S.owed = S.hung = false;
            S.commands = S.events = S.event_credit = S.groups = S.mtu = 0;
            S.answer_lo = S.answer_hi = 0;
            S.resetting = true;
            S.resets++;
        } else {
            S.resetting = false;
        }
        return;
    case 0x5C: {
        uint8_t *r = bus(at48(S.answer_lo, S.answer_hi), 8);
        uint32_t value = register_value(v >> 16);
        if (r == NULL)
            return;
        memcpy(r + 4, &value, 4);
        value = (v & 0xFFFF) | (v & 0xFFFF0000);
        memcpy(r, &value, 4);
        return;
    }
    case 0x60: S.answer_lo = v; return;
    case 0x64: S.answer_hi = v; return;
    case TX_DOOR:
        if (!S.txsq.made || (v - S.txsq.given & 0xFFFF) > 255)
            sim_bad("the transmit doorbell", v);
        S.txsq.given += v - S.txsq.given & 0xFFFF;
        sim_transmit();
        return;
    case RX_DOOR:
        if (!S.rxsq.made)
            sim_bad("the receive doorbell", v);
        take_posted(v);
        return;
    case TX_UNMASK:
        if (v != 1u << 30 || !S.txcq.made)
            sim_bad("the interrupt's register", v);
        S.unmasked = true;
        if (S.owed)
            owe();
        return;
    default:
        sim_bad("a register that is not written", (uint32_t)off);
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
    if (bar != 0 || S.maps_refused > 0)
        return 0;
    g_maps++;
    return 0x1000;   /* never dereferenced */
}
void device_unmap_mmio(vaddr_t va) { EXPECT(va == 0x1000); g_maps--; }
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
    EXPECT(S.msix_on && index == 1);
    S.handler = fn;
    S.handler_arg = arg;
    S.requested = true;
    return 77;
}
void pci_msix_disable(struct pci_device *p) { (void)p; S.msix_on = S.requested = S.msi_pending = false; }
void synchronize_irq(unsigned vector) { EXPECT(vector == 77); }
void device_retain_dma(struct device *dev) { dev->dma_retained = g_dma_retained = true; }
const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
bool cosmo_drv_selftest(void) { return false; }
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t v) { (void)level; (void)fmt; (void)s; (void)v; }

/* The device API's virtio half is compiled into every module; this driver calls none of it. */
int virtio_register_driver(struct virtio_driver *d) { (void)d; abort(); }

/* The interrupts the device owes, as the kernel would take them: with no lock held. */
static void deliver_irqs(void)
{
    for (unsigned guard = 0; S.msi_pending && guard < 100; guard++) {
        EXPECT(harness_locks_held() == 0);
        S.msi_pending = false;
        S.msis++;
        S.handler(77, NULL, S.handler_arg);
    }
    EXPECT(!S.msi_pending);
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

/* 100 ms of the device's time: a sign of life each second, and the interrupts it owes are taken. */
static void device_tick(void)
{
    if (++S.ticks % 10 == 0 && !S.silent && !S.gone)
        event(4, 0);
    if (S.requested)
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
    static const uint8_t mac[6] = { 0x0A, 0x58, 0x4C, 0x68, 0x12, 0x34 };
    memcpy(S.mac, mac, 6);
    S.link = true;
    S.vectors = 9;
    S.depth = 1024;
    S.caps = 3u << 1 | 48u << 8 | 5u << 16;
    S.table_log = 7;
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:03:05.0");
    g_pdev.bus = 3;
    g_pdev.slot = 5;
    g_pdev.vendor = 0x1D0F;
    g_pdev.device = 0xEC20;
    g_pdev.bar[0].size = BAR_SIZE;
    memset(&g_eth0, 0, sizeof(g_eth0));
    g_eth0.obj.refcount = 1;
    g_alloc_fail_at = g_dma_allocs = 0;
    g_dma_next = 0x7FFF00000000;       /* a queue needs both halves of its address */
    g_no_msi = g_dma_retained = g_no_threads = false;
    g_register_rc = 0;
    g_received = 0;
    g_rx_sum = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    EXPECT(ena_module_init() == 0);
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
    unsigned resets = S.resets;
    g_driver->remove(&g_pdev);
    EXPECT(g_nif == NULL);
    EXPECT(S.resets == resets + 1 && S.last_reason == 11);
    check_nothing_held();
    ena_module_shutdown();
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

/* Found, asked, told, a frame each way, and stopped: reading registers either way, and with the older question about
 * queues. */
static void test_bring_up(void)
{
    for (unsigned k = 0; k < 4; k++) {
        static const uint32_t tables[] = { 7, 0, 10, 12 };
        setup();
        S.table_log = tables[k];
        S.plain = (k & 1) != 0;
        g_pdev.revision = S.plain ? 1 : 0;
        S.no_ext = (k & 2) != 0;
        S.reorder = true;
        EXPECT(probe() == 0);
        EXPECT(logged("ena: pci:03:05.0 is eth1, MAC 0a:58:4c:68:12:34, MSI-X vector 77"));
        EXPECT(logged("ena: eth1: link up"));
        EXPECT(S.resets == 1 && S.last_reason == 0);
        EXPECT(S.mtu == 1500 && S.groups == (1u << 0 | 1u << 1 | 1u << 4 | 1u << 7));
        EXPECT(S.rxsq.given == 255);
        EXPECT(transmit(k, 1514, 3) == 0);
        EXPECT(S.nsent == 1 && sent_is(0, k, 1514));
        EXPECT(transmit(k, 42, 2) == 0);           /* as short as it is: the device pads */
        EXPECT(S.nsent == 2 && sent_is(1, k, 42));
        EXPECT(receive(k + 50, 1514));
        deliver_irqs();
        EXPECT(g_received == 1 && last_is(k + 50, 1514));
        teardown();
    }
}

/* A reset that never comes: the device may still run, so remove leaves its memory and the state alone. */
static void test_stuck_remove(void)
{
    setup();
    EXPECT(probe() == 0);
    struct netif *state = g_nif;
    S.stuck = true;
    g_driver->remove(&g_pdev);
    EXPECT(logged("the reset did not start in 300 ms (reason 11)"));
    EXPECT(g_dma_retained);
    EXPECT(g_dma_live == 1 + 16 + 8);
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
    ena_module_shutdown();
}

/* Every queue around several times, with frames of every size, finished in and out of order. */
static void test_ring_wrap(void)
{
    setup();
    EXPECT(probe() == 0);
    for (uint32_t n = 0; n < 1500; n++) {
        uint32_t len = 14 + (n * 37) % 1501;
        S.hung = n % 7 != 6;   /* seven at a time */
        S.reorder = n % 3 == 0;
        S.offset = n % 5 * 2;
        EXPECT(transmit(n, len, 1 + n % 4) == 0);
        if (!S.hung)
            EXPECT(S.nsent == n + 1 && sent_is(n, n, len) && sent_is(n - 6, n - 6, 14 + ((n - 6) * 37) % 1501));
        uint32_t rlen = 60 + (n * 53) % 1455;
        EXPECT(receive(n, rlen));
        if (n % 3 == 0)
            deliver_irqs();
        if (g_received == n + 1)
            EXPECT(last_is(n, rlen));
        if (n % 40 == 0)
            EXPECT(!run_worker(1));
    }
    S.hung = false;
    EXPECT(transmit(7, 60, 1) == 0);
    deliver_irqs();
    EXPECT(g_received == 1500);
    EXPECT(S.msis < 1500);
    EXPECT(S.resets == 1);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0 && capacity == 128);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 0);
    teardown();
}

/* A burst that uses every buffer comes up in one interrupt's rounds, and the queue goes on after there was none. */
static void test_rx_burst(void)
{
    setup();
    EXPECT(probe() == 0);
    unsigned taken = 0;
    for (uint32_t n = 0; n < 300; n++)
        taken += receive(n, 100);
    EXPECT(taken == 255);
    deliver_irqs();
    EXPECT(g_received == 255);
    EXPECT(receive(7, 200));
    deliver_irqs();
    EXPECT(g_received == 256 && last_is(7, 200));
    teardown();
}

/* What must not reach the stack. */
static void test_rx_bad(void)
{
    setup();
    EXPECT(probe() == 0);
    uint8_t f[2048] = { 0 };
    EXPECT(sim_receive_as(f, 1500, FIRST));   /* the first buffer of a longer frame */
    EXPECT(sim_receive_as(f, 300, LAST));     /* and its last */
    EXPECT(sim_receive_as(f, 10, WHOLE));     /* no Ethernet header */
    EXPECT(sim_receive_as(f, 1537, WHOLE));   /* longer than the MTU allows */
    S.offset = 250;                           /* and past its buffer's end */
    EXPECT(sim_receive_as(f, 1536, WHOLE));
    EXPECT(sim_receive_as(f, 1799, WHOLE));
    S.offset = 0;
    deliver_irqs();
    EXPECT(g_received == 1);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 5);
    EXPECT(receive(3, 64));
    deliver_irqs();
    EXPECT(g_received == 2 && last_is(3, 64));
    EXPECT(S.resets == 1);
    teardown();
}

/* After any restart both directions work. */
static void check_works(void)
{
    EXPECT(!run_worker(2));   /* the link's event */
    unsigned sent = S.nsent, received = g_received;
    EXPECT(transmit(90, 100, 1) == 0);
    EXPECT(S.nsent == sent + 1 && sent_is(sent, 90, 100));
    EXPECT(receive(91, 100));
    deliver_irqs();
    EXPECT(g_received == received + 1 && last_is(91, 100));
}

/* A completion that names a buffer the device does not have, either way, is not followed: the device is restarted. */
static void test_bad_numbers(void)
{
    static const uint32_t ids[] = { 255, 256, 65535 };
    for (unsigned k = 0; k < 3; k++) {
        setup();
        EXPECT(probe() == 0);
        EXPECT(receive(1, 100));
        rx_done(WHOLE, 100, ids[k], 0);
        deliver_irqs();
        EXPECT(g_received == 1 && !S.unmasked);
        EXPECT(!run_worker(1));
        EXPECT(logged("a receive buffer that was not posted; restarting the device") && S.last_reason == 4);
        check_works();
        teardown();
    }
    for (unsigned k = 0; k < 4; k++) {
        setup();
        EXPECT(probe() == 0);
        S.hung = true;
        EXPECT(transmit(1, 100, 1) == 0);
        finish(k == 0 ? 5 : k == 1 ? 127 : k == 2 ? 128 : 65535);
        owe();
        deliver_irqs();
        EXPECT(!run_worker(1));
        EXPECT(logged("a frame that was not sent; restarting the device") && S.last_reason == 5);
        check_works();
        teardown();
    }
}

/* No buffer free refuses, a refused packet is freed, and the queue goes on. */
static void test_tx_full(void)
{
    setup();
    EXPECT(probe() == 0);
    S.hung = true;
    for (uint32_t n = 0; n < 128; n++)
        EXPECT(transmit(n, 100, 1) == 0);
    EXPECT(transmit(128, 100, 2) == -ENOBUFS);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 128);
    EXPECT(g_mbufs == 0);
    S.hung = false;
    sim_transmit();
    EXPECT(S.nsent == 128);
    EXPECT(transmit(201, 100, 1) == 0);
    EXPECT(S.nsent == 129 && sent_is(128, 201, 100) && sent_is(0, 0, 100) && sent_is(127, 127, 100));
    EXPECT(transmit(1, 1537, 1) == -EMSGSIZE);
    EXPECT(g_mbufs == 0);
    deliver_irqs();
    teardown();
}

/* A hung transmitter is restarted after 5 s. */
static void test_tx_hang(void)
{
    setup();
    EXPECT(probe() == 0);
    S.hung = true;
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(!run_worker(45));
    EXPECT(!logged("restarting"));
    EXPECT(!run_worker(10));
    EXPECT(logged("eth1: transmit hung; restarting the device"));
    EXPECT(S.resets == 2 && S.last_reason == 3);
    check_works();
    teardown();
}

/* So is a device that stops saying that it lives, after 6 s, and one that asks. */
static void test_silent(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(!run_worker(300));
    EXPECT(S.resets == 1);
    S.silent = true;
    EXPECT(!run_worker(45));
    EXPECT(S.resets == 1);
    EXPECT(!run_worker(20));
    EXPECT(logged("no sign of life; restarting the device") && S.resets == 2 && S.last_reason == 1);
    S.silent = false;
    check_works();
    event(7, 0);
    EXPECT(!run_worker(1));
    EXPECT(logged("a restart asked for by the device; restarting") && S.resets == 3);
    check_works();
    event(1, 0);
    EXPECT(!run_worker(1));
    EXPECT(S.resets == 4);
    check_works();
    teardown();
}

/* A restart that fails, at any step, is tried again after 10 s, for as long as it takes; meanwhile nothing is sent. */
static void test_try_again(void)
{
    for (unsigned k = 0; k < 7; k++) {
        setup();
        EXPECT(probe() == 0);
        S.silent = true;
        switch (k) {
        case 0: S.stuck = true; break;
        case 1: S.mute_op = 8; break;
        case 2: S.refuse_op = 3; break;
        case 3: S.refuse_op = 1; break;
        case 4: S.refuse_op = 9; S.refuse_feature = 26; break;
        case 5: g_no_msi = true; break;
        default: S.gone = true; break;
        }
        EXPECT(!run_worker(70));
        EXPECT(logged("no sign of life; restarting the device"));
        EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
        g_log[0] = '\0';
        EXPECT(!run_worker(210));
        EXPECT(logged("trying again; restarting the device"));
        EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
        S.stuck = g_no_msi = S.gone = S.silent = false;
        S.mute_op = S.refuse_op = S.refuse_feature = 0;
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
    S.link = false;
    event(0, 0);
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    EXPECT(g_mbufs == 0);
    EXPECT(!run_worker(400));
    EXPECT(S.resets == 1);
    S.link = true;
    event(0, 1);
    g_log[0] = '\0';
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link up"));
    EXPECT(g_carrier);
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(S.nsent == 1);
    for (unsigned i = 0; i < 100; i++) {   /* the event queue around, several at a time */
        for (unsigned k = 0; k <= i % 12; k++)
            event(k % 2 == 0 ? 0 : 4, 1);
        EXPECT(!run_worker(1));
    }
    EXPECT(S.resets == 1);
    teardown();
}

/* No link at boot: probe waits 5 s, then registers anyway. */
static void test_no_link(void)
{
    setup();
    S.link = false;
    S.no_link_event = true;
    g_slept_ns = 0;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 5000000000ull && g_slept_ns < 5500000000ull);
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    event(0, 1);
    EXPECT(!run_worker(1));
    EXPECT(transmit(1, 100, 1) == 0);
    teardown();
}

/* A completion that arrives while the handler runs brings the interrupt again, once it is let back in. */
static void test_no_lost_interrupt(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(receive(1, 100));
    EXPECT(S.msi_pending);
    EXPECT(receive(2, 100));       /* masked now: owed */
    EXPECT(S.owed);
    deliver_irqs();
    EXPECT(g_received == 2);
    S.unmasked = false;            /* one that is never delivered costs a pass of the worker */
    S.owed = false;
    EXPECT(receive(3, 100));
    EXPECT(!S.msi_pending);
    EXPECT(!run_worker(1));
    EXPECT(g_received == 3);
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
    ena_module_shutdown();
}

/* What probe refuses, and that it then holds nothing, or only what a device that did not stop may still use. */
static void test_probe_failures(void)
{
    setup();
    S.maps_refused = 1;
    refused(-EIO, true);

    setup();
    S.plain = S.gone = true;
    g_pdev.revision = 1;
    refused(-EIO, false);

    setup();
    S.gone = true;
    refused(-EIO, false);

    setup();
    S.stuck = true;
    refused(-EIO, false);

    static const uint32_t caps[] = { 48u << 8, 3u << 1 | 31u << 8, 3u << 1 | 40u << 8 };   /* no time limit; addresses */
    for (unsigned k = 0; k < 3; k++) {
        setup();
        S.caps = caps[k];
        refused(-EIO, k != 0);
    }

    static const struct { unsigned op, feature; } commands[] = { { 8, 1 }, { 8, 7 }, { 8, 12 }, { 8, 26 },
                                                                    { 9, 26 }, { 9, 12 }, { 3, 0 }, { 1, 0 } };
    for (unsigned k = 0; k < 8; k++) {
        setup();
        S.refuse_op = commands[k].op;
        S.refuse_feature = commands[k].feature;
        refused(-EIO, true);
        setup();
        S.mute_op = commands[k].op;
        refused(-EIO, true);
        EXPECT(logged("no answer to command"));
    }

    setup();
    S.refuse_op = 9;               /* the host's page, without which this device makes no queue */
    S.refuse_feature = 28;
    refused(-EIO, true);

    setup();
    S.refuse_op = 9;               /* the MTU: not needed */
    S.refuse_feature = 14;
    EXPECT(probe() == 0);
    S.refuse_op = 0;
    teardown();

    setup();
    S.depth = 128;
    refused(-EIO, true);
    EXPECT(logged("its queues have 128 entries, and 256 are needed"));

    setup();
    S.table_least = S.table_log = 11;
    refused(-EIO, true);
    EXPECT(logged("its receive table has 2^11 entries, more than 2^10"));

    static const uint32_t doors[] = { BAR_SIZE, BAR_SIZE - 2, 0xFFFFFFFC, 0x1001 };
    for (unsigned k = 0; k < 4; k++) {
        setup();
        S.door = doors[k];
        refused(-EIO, true);
    }

    setup();
    memset(S.mac, 0, 6);
    refused(-ENODEV, true);
    EXPECT(logged("no station address"));

    setup();
    g_no_msi = true;
    refused(-ENODEV, true);

    setup();
    S.vectors = 1;
    refused(-ENODEV, true);

    setup();
    g_register_rc = -EEXIST;
    refused(-EEXIST, true);

    for (long k = 1; k <= 1 + 16 + 8; k++) {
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
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(S.nsent == 1);
    deliver_irqs();
    teardown();
    /* No link either: it says that it has one, since nobody would say when one comes. */
    setup();
    S.link = false;
    g_no_threads = true;
    EXPECT(probe() == 0 && g_carrier);
    teardown();
}

int main(void)
{
    static const struct host_test tests[] = {
        { "bring-up", test_bring_up },
        { "stuck-remove", test_stuck_remove },
        { "ring-wrap", test_ring_wrap },
        { "rx-burst", test_rx_burst },
        { "rx-bad", test_rx_bad },
        { "bad-numbers", test_bad_numbers },
        { "tx-full", test_tx_full },
        { "tx-hang", test_tx_hang },
        { "silent", test_silent },
        { "try-again", test_try_again },
        { "link", test_link },
        { "no-link", test_no_link },
        { "no-lost-interrupt", test_no_lost_interrupt },
        { "probe-failures", test_probe_failures },
        { "no-worker", test_no_worker },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
