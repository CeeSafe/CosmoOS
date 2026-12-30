/*
 * test_rtl8125.c - The RTL8125 driver (drivers/network/rtl8125.cee) against a
 * simulated device. QEMU has no model of the chip, so this is where the
 * driver's register sequences, rings and recoveries run without hardware.
 *
 * As test_rtl8168.c: the whole driver is under test, with host.mk turning the
 * six register accessors' call sites into the sim_* functions below, and the
 * device is strict (`sim_bad`). It is written from the description the driver
 * is written from (OpenBSD's rge(4)): a configuration register written while
 * locked, a receive descriptor of the other format, an address the device has
 * written over and the driver not put back, DMA outside what the driver
 * allocated or a reset without the drain before it is a failure.
 *
 * What the driver writes to bring each chip up is also counted and summed
 * (`g_chips`). Those writes were compared one by one with what rge(4)'s own
 * functions write to the same device
 * (docs/audit/2026-12-23-rtl8125-report.md); the sum keeps them so.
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

int rtl8125_module_init(void);
void rtl8125_module_shutdown(void);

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

static struct sim {
    uint32_t hwrev;
    uint8_t mac[6];
    uint8_t reg[0x8000];
    uint16_t mcu[0x8000], phy[0x8000], ephy[128];   /* the registers behind registers */
    uint32_t csi[1024];
    uint32_t mcu_at, phy_at, ephy_at, csi_at;       /* what was asked for last; bit 31 as a read shows it */
    uint32_t rxi, txi;
    bool link;               /* the cable */
    bool negotiated;
    unsigned aneg_ticks;     /* until negotiation is done */
    unsigned negotiations;
    bool msi_enabled, msi_pending;
    interrupt_handler_fn handler;
    void *handler_arg;
    unsigned msis;
    unsigned lose_kicks;     /* transmit requests to ignore */
    bool hung;               /* the transmitter does nothing until a reset */
    bool reset_stuck;        /* CMD_RESET never clears */
    bool phy_stuck;          /* nor the PHY's */
    bool gone;               /* off the bus */
    unsigned resets, writes, setups;
    uint32_t sum;            /* of the writes that set the chip up */
    bool stop_request;       /* COMMAND's stop bit was written since the last reset */
    uint8_t sent[1024][1600];
    uint32_t sent_len[1024];
    unsigned nsent;
    uint16_t cfg[2048];      /* PCI configuration space, 16-bit words */
    unsigned maps_refused;
} S;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "rtl8125 sim: %s (0x%x)\n", what, v);
    EXPECT(!"the device was misused");
}

/* One write of the chip's setting up: what kind, where, and what. */
static void noted(uint32_t kind, uint32_t at, uint32_t v)
{
    uint32_t word[3] = { kind, at, v };
    for (unsigned i = 0; i < 3; i++)
        S.sum = (S.sum ^ word[i]) * 16777619u + (S.sum >> 19);
    S.setups++;
}

static uint32_t get32(unsigned o) { uint32_t v; memcpy(&v, S.reg + o, 4); return v; }
static uint16_t get16(unsigned o) { uint16_t v; memcpy(&v, S.reg + o, 2); return v; }
static void put32(unsigned o, uint32_t v) { memcpy(S.reg + o, &v, 4); }
static void put16(unsigned o, uint16_t v) { memcpy(S.reg + o, &v, 2); }

/* The chips whose receive descriptors are 16 bytes, not 32. */
static bool second(void) { return (S.hwrev & 0x7CF00000) != 0x60900000 && (S.hwrev & 0x7CF00000) != 0x64100000; }

/* The host's address of `len` bytes at bus address `dma`; NULL (and a failure) outside what was allocated. */
static uint8_t *bus(uint64_t dma, size_t len)
{
    for (unsigned i = 0; i < DMA_MAX; i++)
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size)
            return g_dma[i].va + (dma - g_dma[i].dma);
    sim_bad("DMA outside the driver's memory", (uint32_t)dma);
    return NULL;
}

static void raise_isr(uint32_t cause)
{
    uint32_t old = get32(0x3C);
    put32(0x3C, old | cause);
    if ((cause & ~old & get32(0x38)) != 0 && S.msi_enabled)
        S.msi_pending = true;
}

static bool sim_link(void) { return S.link && S.negotiated; }
static void phystat(void) { put16(0x6C, sim_link() ? 0x0403 : 0); }

static void sim_reset(void)
{
    if ((get32(0x44) & 0x3F) != 0 || (S.reg[0xF2] & 0x08) == 0 || !S.stop_request)
        sim_bad("a reset with the receiver open, or no request to stop", get32(0x44));
    uint8_t cfg2 = S.reg[0x53], cfg5 = S.reg[0x56], cfg1 = S.reg[0x52];
    memset(S.reg, 0, 0x100);
    S.reg[0x52] = cfg1;
    S.reg[0x53] = cfg2;
    S.reg[0x56] = cfg5;
    S.reg[0xD3] = 0x30;
    put16(0xD2, get16(0xD2) | 0x0200);
    S.reg[0xF2] = 0x08;   /* the receive gate shut */
    S.rxi = S.txi = 0;
    S.hung = false;
    S.stop_request = false;
    S.resets++;
    phystat();
}

static void sim_transmit(void)
{
    if ((S.reg[0x37] & 0x04) == 0) {
        sim_bad("a transmit request with the transmitter off", S.reg[0x37]);
        return;
    }
    uint64_t ring = get32(0x20) | (uint64_t)get32(0x24) << 32;
    if ((ring & 0xFF) != 0)
        sim_bad("the transmit ring's alignment", (uint32_t)ring);
    bool any = false;
    while (!S.hung && sim_link()) {
        uint8_t *d = bus(ring + S.txi * 32, 32);
        uint32_t o[8];
        uint64_t addr;
        if (d == NULL)
            return;
        memcpy(o, d, 32);
        memcpy(&addr, d + 8, 8);
        if ((o[0] & 0x80000000u) == 0)
            break;
        uint32_t len = o[0] & 0xFFFF;
        if ((o[0] & 0x3FFF0000) != 0x30000000 || (o[1] | o[4] | o[5] | o[6] | o[7]) != 0)
            sim_bad("a transmit descriptor's flags", o[0]);
        if (len < 60 || len > 1536)
            sim_bad("a transmit length", len);
        const uint8_t *p = bus(addr, len);
        if (p == NULL)
            return;
        memcpy(S.sent[S.nsent % 1024], p, len);
        S.sent_len[S.nsent++ % 1024] = len;
        o[0] &= ~0x80000000u;
        memcpy(d, &o[0], 4);
        S.txi = (o[0] & 0x40000000) != 0 ? 0 : S.txi + 1;
        if (S.txi >= 1024) {
            sim_bad("a transmit ring with no end", S.txi);
            return;
        }
        any = true;
    }
    if (any)
        raise_isr(0x0004);
}

#define WHOLE 1u
#define FAULTY 2u
#define FIRST 4u
#define LAST 8u

/* A frame off the wire: `total` bytes with the CRC. False when no descriptor was free. */
static bool sim_receive_as(const uint8_t *frame, uint32_t total, unsigned how)
{
    bool v2 = second();
    if ((S.reg[0x37] & 0x08) == 0 || (S.reg[0xF2] & 0x08) != 0) {
        EXPECT(!"the receiver is not on");
        return false;
    }
    if (((get32(0x44) & 0x01000000) == 0) != v2 || ((S.reg[0xD8] & 0x02) != 0) != v2)
        sim_bad("the receive descriptors' format", get32(0x44));
    if (total > (get16(0xDA) & 0x3FFFu))
        return true;   /* longer than the driver accepts: never seen */
    unsigned size = v2 ? 16 : 32, at = v2 ? 0 : 16, last = size - 4;
    uint64_t ring = get32(0xE4) | (uint64_t)get32(0xE8) << 32;
    if ((ring & 0xFF) != 0)
        sim_bad("the receive ring's alignment", (uint32_t)ring);
    uint8_t *d = bus(ring + S.rxi * size, size);
    uint32_t status;
    uint64_t addr;
    if (d == NULL)
        return false;
    memcpy(&status, d + last, 4);
    memcpy(&addr, d + at, 8);
    if ((status & 0x80000000u) == 0) {
        raise_isr(0x0010);
        return false;
    }
    if ((status & 0x3FFF) < total || (status & 7) != 0 || (addr & 7) != 0)
        sim_bad("a receive buffer", status);
    uint8_t *p = bus(addr, status & 0x3FFF);
    if (p == NULL)
        return false;
    memcpy(p, frame, total - 4);
    memset(p + total - 4, 0xCC, 4);   /* the CRC, which must not reach the stack */
    status = (status & 0x40000000) | total;
    if ((how & (WHOLE | FIRST)) != 0)
        status |= v2 ? 0x20000000 : 0x02000000;
    if ((how & (WHOLE | LAST)) != 0)
        status |= v2 ? 0x10000000 : 0x01000000;
    if ((how & FAULTY) != 0)
        status |= v2 ? 0x00400000 : 0x00100000;
    memset(d, 0xEE, last);   /* the device's own words go where the address was */
    memcpy(d + last, &status, 4);
    S.rxi = (status & 0x40000000) != 0 ? 0 : S.rxi + 1;
    raise_isr((how & FAULTY) != 0 ? 0x0002 : 0x0001);
    return true;
}
static bool sim_receive(const uint8_t *frame, uint32_t len) { return sim_receive_as(frame, len + 4, WHOLE); }

static uint16_t phy_value(uint32_t reg)
{
    if (reg == 0xA420)
        return (S.reg[0x6F] & 0xC0) == 0xC0 ? 3 : 2;                        /* runs, or asleep */
    if (reg == 0xB800)
        return (S.phy[0xB820 / 2] & 0x10) != 0 ? 0x0040 : 0;                /* held for a patch */
    if (reg == 0xA400)
        return S.phy_stuck ? 0x8000 : S.phy[0xA400 / 2] & 0x7FFF;
    return S.phy[reg / 2];
}

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xFFFFFFFFu;
    switch (off) {
    case 0x40: return S.hwrev | 0x800;
    case 0x64: return S.csi[(S.csi_at & 0xFFF) / 4];
    case 0x68: return S.csi_at;
    case 0x80: return S.ephy_at | S.ephy[(S.ephy_at >> 16) & 0x7F];
    case 0xB0: return S.mcu[S.mcu_at];
    case 0xB8: return (S.phy_at & 0xFFFF0000u) | phy_value((S.phy_at >> 16 & 0x7FFF) << 1);
    default: return get32((unsigned)off);
    }
}
uint16_t sim_rd16(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xFFFF;
    if (off == 0xE2 && S.stop_request)
        return 0x0103;   /* its queues are empty */
    return get16((unsigned)off);
}
uint8_t sim_rd8(const void *a, uint64_t off)
{
    (void)a;
    return S.gone ? 0xFF : S.reg[off];
}

static void phy_write(uint32_t reg, uint16_t v)
{
    S.phy[reg / 2] = v;
    if (reg != 0xA400 || (v & 0x8000) == 0)
        return;
    S.negotiated = false;
    S.aneg_ticks = 0;
    if ((v & 0x1200) != 0x1200)
        sim_bad("a reset of the PHY without negotiation", v);
    uint16_t slow = S.phy[0xA408 / 2] & 0x0DE0, gig = S.phy[0xA412 / 2] & 0x0300, fast = S.phy[0xA5D4 / 2] & 0x0080;
    if ((slow & 0x01E0) != 0 || gig != 0 || fast != 0) {
        if (slow != 0x0DE0 || gig != 0x0300 || fast != 0x0080 || (S.phy[0xB820 / 2] & 0x10) != 0)
            sim_bad("what is advertised", slow | gig | fast);
        S.aneg_ticks = 3;
        S.negotiations++;
    }
    phystat();
}

static void config_write(uint64_t off)
{
    if ((off < 6 || (off >= 0x51 && off <= 0x56)) && (S.reg[0x50] & 0xC0) != 0xC0)
        sim_bad("a configuration register written while locked", (uint32_t)off);
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    S.writes++;
    if (S.gone)
        return;
    bool put = (v & 0x80000000u) != 0;
    uint32_t reg = (v >> 16 & 0x7FFF) << 1;
    switch (off) {
    case 0x3C:
        put32(0x3C, get32(0x3C) & ~v);
        return;
    case 0x68:
        if (put) {
            S.csi[(v & 0xFFF) / 4] = get32(0x64);
            noted(4, v & 0xFFF, get32(0x64));
        }
        S.csi_at = v ^ 0x80000000u;   /* done at once */
        return;
    case 0x80:
        if (put) {
            S.ephy[v >> 16 & 0x7F] = (uint16_t)v;
            noted(3, v >> 16 & 0x7F, v & 0xFFFF);
        }
        S.ephy_at = (v ^ 0x80000000u) & 0xFFFF0000u;
        return;
    case 0xB0:
        S.mcu_at = reg / 2;
        if (put) {
            S.mcu[reg / 2] = (uint16_t)v;
            noted(1, reg, v & 0xFFFF);
        }
        return;
    case 0xB8:
        if (put) {
            phy_write(reg, (uint16_t)v);
            noted(2, reg, v & 0xFFFF);
        }
        S.phy_at = (v ^ 0x80000000u) & 0xFFFF0000u;
        return;
    default:
        break;
    }
    config_write(off);
    if (off != 0x20 && off != 0x24 && off != 0xE4 && off != 0xE8 && off > 4)   /* neither the test's addresses */
        noted(32, (uint32_t)off, v);
    put32((unsigned)off, v);
    if (off == 0x38 && (get32(0x3C) & v) != 0 && S.msi_enabled)
        S.msi_pending = true;   /* unmasking a cause already there */
}

void sim_wr16(const void *a, uint64_t off, uint16_t v)
{
    (void)a;
    S.writes++;
    if (S.gone)
        return;
    if (off == 0x90) {
        if (v != 0x0001)
            sim_bad("the transmit request", v);
        if (S.lose_kicks > 0)
            S.lose_kicks--;
        else
            sim_transmit();
        return;
    }
    noted(16, (uint32_t)off, v);
    put16((unsigned)off, v);
}

void sim_wr8(const void *a, uint64_t off, uint8_t v)
{
    (void)a;
    S.writes++;
    if (S.gone)
        return;
    noted(8, (uint32_t)off, v);
    if (off == 0x37) {
        if ((S.reg[0x37] & 0x10) != 0)
            return;   /* still at its reset */
        if ((v & 0x80) != 0)
            S.stop_request = true;
        if ((v & 0x10) != 0) {
            sim_reset();
            if (S.reset_stuck)
                S.reg[0x37] = 0x10;
            return;
        }
        if ((v & 0x0C) != 0 && (v & 0x80) == 0 && !S.stop_request) {
            if ((get32(0x20) | get32(0x24)) == 0 || (get32(0xE4) | get32(0xE8)) == 0)
                sim_bad("the engines on with no rings", v);
            if ((get32(0x44) & 0x0F) == 0 || (S.reg[0xF2] & 0x08) != 0)
                sim_bad("the engines on before the receiver is configured", v);
        }
        S.reg[0x37] = v & 0x0C;
        return;
    }
    config_write(off);
    S.reg[off] = v;
}

/* ---- PCI ---- */

static struct pci_device g_pdev;
static struct pci_driver *g_driver;
static bool g_no_msi, g_dma_retained;

int pci_register_driver(struct pci_driver *d) { g_driver = d; return 0; }
void pci_unregister_driver(struct pci_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }
uint16_t pci_cfg_read16(const struct pci_device *p, uint16_t off) { (void)p; return S.cfg[off / 2]; }
void pci_cfg_write16(const struct pci_device *p, uint16_t off, uint16_t v) 
{
    (void)p;
    if (off >= 0x100)
        noted(5, off, v);
    S.cfg[off / 2] = v;
}
uint8_t pci_find_capability(const struct pci_device *p, uint8_t id, uint8_t prev)
{
    (void)p; (void)prev;
    return id == 0x10 ? 0x40 : id == 0x01 ? 0x20 : 0;
}
void pci_enable_device(struct pci_device *p, bool master)
{
    (void)p;
    EXPECT(master);
    EXPECT((S.cfg[0x24 / 2] & 3) == 0);   /* in D0 first */
}
vaddr_t pci_map_bar(struct pci_device *p, unsigned bar)
{
    (void)p;
    if (bar != 2 || S.maps_refused > 0)
        return 0;
    g_maps++;
    return 0x1000;   /* never dereferenced */
}
void device_unmap_mmio(vaddr_t va) { EXPECT(va == 0x1000); g_maps--; }
int pci_msi_enable(struct pci_device *p, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    (void)p; (void)name; (void)cpu;
    if (g_no_msi)
        return -ENODEV;
    S.handler = fn;
    S.handler_arg = arg;
    S.msi_enabled = true;
    return 77;
}
void pci_msi_disable(struct pci_device *p) { (void)p; S.msi_enabled = false; S.msi_pending = false; }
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

/* 100 ms of the device's time: negotiation goes on, and the interrupts it owes are taken. */
static void device_tick(void)
{
    if (S.aneg_ticks > 0 && --S.aneg_ticks == 0 && S.link) {
        S.negotiated = true;
        phystat();
    }
    if (S.msi_enabled)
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

#define REV_8125B 0x64100000u

static void setup(uint32_t hwrev)
{
    memset(&S, 0, sizeof(S));
    S.hwrev = hwrev;
    static const uint8_t mac[6] = { 0x00, 0xE0, 0x4C, 0x68, 0x12, 0x34 };
    memcpy(S.mac, mac, 6);
    memcpy(S.reg + 0x19E0, S.mac, 6);
    memset(S.reg, 0x5A, 6);            /* what a driver before this one left */
    S.link = true;
    for (unsigned i = 0; i < 0x8000; i++) {
        S.mcu[i] = (uint16_t)(i * 40503u >> 4);
        S.phy[i] = (uint16_t)(i * 48271u >> 3);
    }
    for (unsigned i = 0; i < 128; i++)
        S.ephy[i] = (uint16_t)(i * 30011u);
    S.phy[0xB820 / 2] &= (uint16_t)~0x10;
    S.csi[0x98 / 4] = 0x12345678;
    S.cfg[0x24 / 2] = 0x0103;          /* D3hot, PME enabled */
    S.cfg[(0x40 + 16) / 2] = 0x0143;   /* ASPM L0s and L1, CLKREQ, and a bit to keep */
    S.cfg[0x70E / 2] = 0x3F55;
    S.reg[0x52] = 0x10;
    S.reg[0x53] = 0x80;
    S.reg[0x56] = 0x01;
    S.reg[0xD3] = 0xB0;                /* in its management firmware's hands */
    S.reg[0x37] = 0x0C;                /* left running by the firmware's network boot */
    put32(0x44, 0x0E);
    phystat();
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:03:00.0");
    g_pdev.vendor = 0x10EC;
    g_pdev.device = 0x8125;
    memset(&g_eth0, 0, sizeof(g_eth0));
    g_eth0.obj.refcount = 1;
    g_alloc_fail_at = g_dma_allocs = 0;
    g_dma_next = 0x7FFF00000000;       /* a ring needs both halves of its address */
    g_no_msi = g_dma_retained = g_no_threads = false;
    g_register_rc = 0;
    g_received = 0;
    g_rx_sum = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    EXPECT(rtl8125_module_init() == 0);
}

static int probe(void) { return g_driver->probe(&g_pdev, &g_driver->ids[0]); }

static void check_nothing_held(void)
{
    EXPECT(g_kmallocs == 0);
    EXPECT(g_mbufs == 0);
    EXPECT(g_maps == 0);
    EXPECT(g_dma_live == 0);
    EXPECT(g_eth0.obj.refcount == 1);
    EXPECT(!S.msi_enabled);
    EXPECT(harness_locks_held() == 0);
}

static void teardown(void)
{
    g_driver->remove(&g_pdev);
    EXPECT(g_nif == NULL);
    EXPECT(S.reg[0x37] == 0);
    EXPECT(get32(0x38) == 0);
    check_nothing_held();
    rtl8125_module_shutdown();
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
    const uint8_t *f = S.sent[index % 1024];
    uint32_t wire = len < 60 ? 60 : len;
    if (S.sent_len[index % 1024] != wire)
        return false;
    for (uint32_t i = 0; i < wire; i++)
        if (f[i] != (i < len ? pattern(seed, i) : 0))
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

static const struct {
    uint32_t rev;
    const char *name;
    unsigned setups;   /* the writes that probe sets the chip up with */
    uint32_t sum;
} g_chips[] = {
    { 0x60900000, "RTL8125A ", 370, 0xCE9ACDB7 },
    { 0x64100000, "RTL8125B ", 230, 0x01DE2E7B },
    { 0x68100000, "RTL8125BP ", 222, 0xE4B2480C },
    { 0x68800000, "RTL8125D ", 360, 0xCF97FFF2 },
    { 0x68900000, "RTL8125D ", 258, 0xB559CA02 },
};

/* Every revision: found, named, set up as rge(4) does, a frame each way, and stopped. */
static void test_every_chip(void)
{
    for (unsigned c = 0; c < sizeof(g_chips) / sizeof(g_chips[0]); c++) {
        setup(g_chips[c].rev);
        EXPECT(probe() == 0);
        if (S.setups != g_chips[c].setups || S.sum != g_chips[c].sum)
            fprintf(stderr, "chip %u: %u writes, sum 0x%08x\n", c, S.setups, S.sum);
        EXPECT(S.setups == g_chips[c].setups && S.sum == g_chips[c].sum);
        EXPECT(logged(g_chips[c].name));
        EXPECT(logged("is eth1, MAC 00:e0:4c:68:12:34"));
        EXPECT(logged("link up, 2500 Mb/s, full duplex"));
        EXPECT(memcmp(S.reg, S.mac, 6) == 0);
        EXPECT((get32(0x44) & 0x3F) == 0x0E);                       /* unicast to us, multicast, broadcast */
        EXPECT(get32(0x08) == 0xFFFFFFFF && get32(0x0C) == 0xFFFFFFFF);
        EXPECT((S.reg[0x53] & 0x80) == 0 && (S.reg[0x56] & 1) == 0);
        EXPECT((S.reg[0x50] & 0xC0) == 0);                          /* locked again */
        EXPECT((S.reg[0xD3] & 0x80) == 0);                          /* out of the management firmware's hands */
        EXPECT((S.phy[0xB820 / 2] & 0x10) == 0);                    /* the PHY's processor let go */
        EXPECT((S.cfg[(0x40 + 16) / 2]) == 0x0040);                 /* ASPM and CLKREQ off, the rest kept */
        EXPECT((S.cfg[0x24 / 2] & 3) == 0);
        EXPECT(transmit(c, 1514, 3) == 0);
        EXPECT(S.nsent == 1 && sent_is(0, c, 1514));
        EXPECT(receive(c + 50, 1514));
        deliver_irqs();
        EXPECT(g_received == 1 && last_is(c + 50, 1514));
        teardown();
    }
}

/* A reset that never completes: the engines may still run, so remove leaves their memory and the state alone. */
static void test_stuck_remove(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    struct netif *state = g_nif;
    S.reset_stuck = true;
    g_driver->remove(&g_pdev);
    EXPECT(logged("reset never completed"));
    EXPECT(g_dma_retained);
    EXPECT(g_dma_live == 1 + 16 + 8);
    EXPECT(g_nif == NULL && !S.msi_enabled);
    /* The test's own cleaning up of what the driver rightly left. */
    state->ops->release(state);
    for (unsigned i = 0; i < DMA_MAX; i++) {
        free(g_dma[i].va);
        g_dma[i].va = NULL;
    }
    g_dma_live = 0;
    g_maps = 0;
    check_nothing_held();
    rtl8125_module_shutdown();
}

/* Both rings around several times, with frames of every size. */
static void ring_wrap_on(uint32_t rev)
{
    setup(rev);
    EXPECT(probe() == 0);
    for (uint32_t n = 0; n < 1000; n++) {
        uint32_t len = 14 + (n * 37) % 1501;
        EXPECT(transmit(n, len, 1 + n % 4) == 0);
        EXPECT(S.nsent == n + 1 && sent_is(n, n, len));
        uint32_t rlen = 60 + (n * 53) % 1455;
        EXPECT(receive(n, rlen));
        if (n % 3 == 0)
            deliver_irqs();
        if (g_received == n + 1)
            EXPECT(last_is(n, rlen));
    }
    deliver_irqs();
    EXPECT(g_received == 1000);
    EXPECT(S.msis < 1000);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0 && capacity == 128);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 0);
    teardown();
}
static void test_ring_wrap(void) { ring_wrap_on(REV_8125B); ring_wrap_on(0x68100000); }   /* either format */

/* A burst that fills the receive ring comes up in one interrupt's rounds, and the ring goes on after an overrun. */
static void rx_burst_on(uint32_t rev)
{
    setup(rev);
    EXPECT(probe() == 0);
    unsigned taken = 0;
    for (uint32_t n = 0; n < 300; n++)
        taken += receive(n, 100);
    EXPECT(taken == 256);
    deliver_irqs();
    EXPECT(g_received == 256);
    EXPECT(receive(7, 200));
    deliver_irqs();
    EXPECT(g_received == 257 && last_is(7, 200));
    teardown();
}
static void test_rx_burst(void) { rx_burst_on(REV_8125B); rx_burst_on(0x68100000); }   /* either format */

/* What must not reach the stack. */
static void rx_bad_on(uint32_t rev)
{
    setup(rev);
    EXPECT(probe() == 0);
    uint8_t f[2048] = { 0 };
    EXPECT(sim_receive_as(f, 100, WHOLE | FAULTY));
    EXPECT(sim_receive_as(f, 1536, FIRST));   /* the first part of a longer frame */
    EXPECT(sim_receive_as(f, 300, LAST));     /* and its last */
    EXPECT(sim_receive_as(f, 10, WHOLE));     /* no Ethernet header */
    EXPECT(sim_receive_as(f, 1537, WHOLE));   /* longer than RXMAXSIZE: the device keeps it */
    deliver_irqs();
    EXPECT(g_received == 0);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_errors, __ATOMIC_RELAXED) == 1);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED) == 3);
    EXPECT(receive(3, 64));
    deliver_irqs();
    EXPECT(g_received == 1 && last_is(3, 64));
    teardown();
}
static void test_rx_bad(void) { rx_bad_on(REV_8125B); rx_bad_on(0x68100000); }   /* either format */

/* A full transmit ring refuses, a refused packet is freed, and the ring goes on. */
static void test_tx_full(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    S.hung = true;
    for (uint32_t n = 0; n < 128; n++)
        EXPECT(transmit(n, 100, 1) == 0);
    EXPECT(transmit(128, 100, 2) == -ENOBUFS);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 128);
    EXPECT(g_mbufs == 0);
    S.hung = false;
    EXPECT(transmit(200, 100, 1) == -ENOBUFS);   /* its reclaim repeats the request, and the ring empties */
    EXPECT(S.nsent == 128);
    EXPECT(transmit(201, 100, 1) == 0);
    EXPECT(S.nsent == 129 && sent_is(128, 201, 100) && sent_is(0, 0, 100) && sent_is(127, 127, 100));
    EXPECT(transmit(1, 1537, 1) == -EMSGSIZE);
    EXPECT(g_mbufs == 0);
    deliver_irqs();
    teardown();
}

/* A transmit request the device lost is repeated by the worker, without a restart. */
static void test_lost_request(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    S.lose_kicks = 1;
    EXPECT(transmit(9, 400, 1) == 0);
    EXPECT(S.nsent == 0);
    unsigned resets = S.resets;
    EXPECT(!run_worker(1));
    EXPECT(S.nsent == 1 && sent_is(0, 9, 400));
    EXPECT(S.resets == resets);
    teardown();
}

/* A hung transmitter is restarted after 5 s, and both directions work again. */
static void test_tx_hang(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    unsigned negotiations = S.negotiations;
    S.hung = true;
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(!run_worker(45));
    EXPECT(!logged("restarting"));
    EXPECT(!run_worker(10));
    EXPECT(logged("eth1: transmit hung; restarting the device"));
    EXPECT(S.negotiations == negotiations + 1);   /* the PHY is set up again too */
    EXPECT(!run_worker(4));
    EXPECT(transmit(2, 100, 1) == 0);
    EXPECT(S.nsent == 1 && sent_is(0, 2, 100));
    EXPECT(receive(3, 100));
    deliver_irqs();
    EXPECT(g_received == 1 && last_is(3, 100));
    teardown();
}

/* A PCI error: interrupts stay off until the worker has restarted the device. */
static void test_system_error(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    raise_isr(0x8000);
    deliver_irqs();
    EXPECT(get32(0x38) == 0);
    EXPECT(!run_worker(1));
    EXPECT(logged("PCI system error; restarting the device"));
    EXPECT(get32(0x38) != 0);
    EXPECT(receive(4, 80));
    deliver_irqs();
    EXPECT(g_received == 1);
    teardown();
}

/* Off the bus: one line, no endless resets, and remove keeps the memory (nothing says the device stopped). */
static void test_gone(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    S.hung = true;
    EXPECT(transmit(1, 100, 1) == 0);
    S.gone = true;
    EXPECT(!run_worker(200));
    EXPECT(logged("link down"));
    EXPECT(!logged("restarting"));
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    S.gone = false;   /* so that the test can end */
    phystat();
    teardown();
}

/* The cable out and in: no transmit without a link, negotiation tried again every 17 s, both logged. */
static void test_link(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    EXPECT(g_carrier);   /* registered with the link it has, so DHCP starts at once */
    S.link = S.negotiated = false;
    phystat();
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    EXPECT(g_mbufs == 0);
    unsigned negotiations = S.negotiations;
    EXPECT(!run_worker(400));
    EXPECT(S.negotiations == negotiations + 2);
    S.link = true;
    S.aneg_ticks = 1;
    g_log[0] = '\0';
    EXPECT(!run_worker(3));
    EXPECT(logged("eth1: link up, 2500 Mb/s, full duplex"));
    EXPECT(g_carrier);
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(S.nsent == 1);
    put16(0x6C, 0x0A);   /* 100 Mb/s, half duplex */
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link up, 100 Mb/s, half duplex"));
    EXPECT(g_carrier);
    teardown();
}

/* No cable at boot: probe waits 5 s, then registers anyway. */
static void test_no_cable(void)
{
    setup(REV_8125B);
    S.link = false;
    g_slept_ns = 0;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 5000000000ull && g_slept_ns < 5500000000ull);
    EXPECT(logged("eth1: link down"));
    teardown();
}

/* A cause that arrives while the handler runs is not lost, though the device sends no MSI for it. */
static void test_no_lost_interrupt(void)
{
    setup(REV_8125B);
    EXPECT(probe() == 0);
    EXPECT(receive(1, 100));
    EXPECT(S.msi_pending);
    EXPECT(receive(2, 100));       /* the same cause again: no edge */
    deliver_irqs();
    EXPECT(g_received == 2);
    EXPECT(get32(0x3C) == 0);
    put32(0x38, 0);                /* masked, as while the handler runs */
    EXPECT(receive(3, 100));
    EXPECT(!S.msi_pending);
    sim_wr32(NULL, 0x38, 0x800F);  /* and unmasked with the cause there */
    deliver_irqs();
    EXPECT(g_received == 3);
    teardown();
}

/* What probe refuses, and that it then holds nothing. */
static void test_probe_failures(void)
{
    setup(0x64900000);   /* an RTL8126: not this driver's, and not touched */
    S.writes = 0;
    EXPECT(probe() == -ENODEV);
    EXPECT(S.writes == 0);
    EXPECT(logged("unknown chip (TXCFG 0x64900800)"));
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    S.gone = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    S.maps_refused = 1;
    EXPECT(probe() == -EIO);
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    S.reset_stuck = true;
    EXPECT(probe() == -EIO);
    EXPECT(g_dma_retained);
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    S.phy_stuck = true;
    EXPECT(probe() == -EIO);
    EXPECT(logged("the PHY's reset never completed"));
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    memset(S.reg + 0x19E0, 0, 6);
    EXPECT(probe() == -ENODEV);
    EXPECT(logged("no station address"));
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    g_no_msi = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    rtl8125_module_shutdown();

    setup(REV_8125B);
    g_register_rc = -EEXIST;
    EXPECT(probe() == -EEXIST);
    EXPECT(S.reg[0x37] == 0);
    check_nothing_held();
    rtl8125_module_shutdown();

    for (long k = 1; k <= 1 + 16 + 8; k++) {
        setup(REV_8125B);
        g_alloc_fail_at = k;
        EXPECT(probe() == -ENOMEM);
        check_nothing_held();
        rtl8125_module_shutdown();
    }
}

/* With no worker the interface still works. */
static void test_no_worker(void)
{
    setup(REV_8125B);
    g_no_threads = true;
    EXPECT(probe() == 0);
    EXPECT(logged("no worker thread"));
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(S.nsent == 1);
    deliver_irqs();
    teardown();
    /* No link either: it says that it has one, since nobody would say when one comes. */
    setup(REV_8125B);
    S.link = S.negotiated = false;
    g_no_threads = true;
    EXPECT(probe() == 0 && g_carrier);
    teardown();
}

int main(void)
{
    static const struct host_test tests[] = {
        { "every-chip", test_every_chip },
        { "stuck-remove", test_stuck_remove },
        { "ring-wrap", test_ring_wrap },
        { "rx-burst", test_rx_burst },
        { "rx-bad", test_rx_bad },
        { "tx-full", test_tx_full },
        { "lost-request", test_lost_request },
        { "tx-hang", test_tx_hang },
        { "system-error", test_system_error },
        { "gone", test_gone },
        { "link", test_link },
        { "no-cable", test_no_cable },
        { "no-lost-interrupt", test_no_lost_interrupt },
        { "probe-failures", test_probe_failures },
        { "no-worker", test_no_worker },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
