/*
 * test_igb.c - The igb driver (drivers/network/igb.cee) against a simulated
 * device. QEMU has a model of the 82576, and the driver is booted on it; here
 * run the other adapters, whose resets, PHYs and speeds differ, and what that
 * model does not do or cannot be told to: a PHY the firmware keeps, a hung
 * transmitter, another port's reset, a device that leaves the bus.
 *
 * The whole driver is under test, as the module is built: host.mk turns the
 * two register accessors' call sites into the sim_* functions below and
 * changes nothing else. The device is written from the description the driver
 * is written from (the BSDs' register headers and what their drivers do) and
 * is strict: DMA outside what the driver allocated, a descriptor out of place,
 * a frame shorter or longer than it should be, a tail written while its queue is off, a reset while
 * the device runs or the PHY touched without its semaphore is a failure
 * (`sim_bad`). Reading its interrupt causes clears them.
 *
 * Kernel services are stubs that count what the driver holds, so every test
 * ends by checking that nothing is left.
 */

#include "harness.h"

#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mbuf.h>
#include <kernel/net/cksum.h>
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

int igb_module_init(void);
void igb_module_shutdown(void);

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

static unsigned g_csums_done;
bool m_csum_complete(struct mbuf *m)
{
    g_csums_done++;
    m->pkt.csum_flags = 0;
    return true;
}

/* ---- the device ---- */

enum { CTRL_RST = 0x04000000, CTRL_DEV_RST = 0x20000000 };
enum { TXDW = 0x1, LSC = 0x4, RXO = 0x40, RXT0 = 0x80 };
#define DRSTA 0x40000000u
#define Q_ENABLE 0x02000000u

static struct sim {
    uint16_t device;
    bool old, i225;          /* the 82576 family; the I225 family */
    unsigned port;
    uint8_t mac[6];
    uint32_t ctrl, ctrl_ext, link_mode, rctl, tctl, phpm, dmacr, ims, icr, ral, rah, eitr, rxcsum, srrctl;
    uint32_t txdctl, rxdctl, tdlen, rdlen, tdh, tdt, rdh, rdt;
    uint64_t tdba, rdba;
    uint32_t context[4];     /* the last context descriptor */
    uint32_t swsm, swfw, mdic;
    bool fw_semaphore;       /* the firmware never lets the semaphore go */
    bool phy_dead;
    uint16_t phy[32], mmd_at, mmd_reg;
    uint16_t multigbt;       /* MMD 7, register 32 */
    unsigned negotiations;
    bool link;
    uint32_t speed;
    bool half;
    bool msi_enabled, msi_pending;
    interrupt_handler_fn handler;
    void *handler_arg;
    unsigned msis;
    bool hung;               /* the transmitter does nothing until a reset */
    bool gone;               /* off the bus */
    bool no_queue;           /* a queue does not start */
    bool no_map;
    unsigned resets, starts, writes;
    uint8_t sent[1024][1600];
    uint32_t sent_len[1024];
    uint32_t sent_csum[1024];   /* the checksum's place << 16 | where its sum starts; 0 for none */
    unsigned nsent;
} S;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "igb sim: %s (0x%x)\n", what, v);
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

static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void raise_cause(uint32_t cause)
{
    uint32_t before = S.icr & S.ims;
    S.icr |= cause;
    if ((S.icr & S.ims & ~before) != 0 && S.msi_enabled)
        S.msi_pending = true;
}

static uint32_t phy_mask(void)
{
    static const uint32_t mask[4] = { 0x02, 0x04, 0x20, 0x40 };
    return mask[S.port];
}

/* What the adapter loads after a reset. */
static void sim_defaults(void)
{
    S.ctrl = 0x00000200 | (S.link_mode ? 0 : 0x800);   /* speed forced, as some boards' settings have it */
    S.ctrl_ext = S.link_mode;
    S.rctl = S.tctl = S.ims = S.txdctl = S.rxdctl = S.srrctl = S.eitr = 0;
    S.tdh = S.tdt = S.rdh = S.rdt = 0;
    S.phpm = 0x20 | 0x01;
    S.dmacr = 0x80000000;
    memcpy(&S.ral, S.mac, 4);
    S.rah = 0x80000000u | S.mac[4] | S.mac[5] << 8;
    S.hung = false;
}

static void sim_reset(uint32_t v)
{
    if ((v & (S.i225 ? CTRL_RST : CTRL_DEV_RST)) != 0)
        sim_bad("the other family's reset", v);
    if (S.rctl != 0 || (S.tctl & 2) != 0 || S.ims != 0 || (S.ctrl & 4) == 0)
        sim_bad("a reset while the device runs", S.rctl);
    S.resets++;
    sim_defaults();
    S.icr = DRSTA;
}

static uint32_t sim_status(void)
{
    uint32_t v = S.port << 2;
    if ((S.ctrl & 4) == 0)
        v |= 0x00080000;
    bool follows = (S.ctrl & 0x40) != 0 && (S.ctrl & 0x1800) == 0 && (S.old || (S.phpm & 0x20) == 0);
    if (S.link && follows) {
        v |= 2 | (S.half ? 0 : 1);
        v |= S.speed == 2500 ? 0x00400080 : S.speed == 1000 ? 0x80 : S.speed == 100 ? 0x40 : 0;
    }
    return v;
}

static void sim_mdic(uint32_t v)
{
    uint32_t reg = v >> 16 & 31, phy = v >> 21 & 31, op = v >> 26 & 3;
    if ((S.swfw & phy_mask()) == 0)
        sim_bad("the PHY touched without its semaphore", S.swfw);
    if (phy != (S.i225 ? 0 : 1) || (op != 1 && op != 2))
        sim_bad("a PHY access", v);
    S.mdic = v;
    if (S.phy_dead) {
        S.mdic |= 0x50000000;
        return;
    }
    if (op == 1) {
        uint16_t w = (uint16_t)v;
        if (reg == 13 && (w & 0x4000) == 0)
            S.mmd_at = w;
        else if (reg == 14 && (S.phy[13] & 0x4000) == 0)
            S.mmd_reg = w;
        else if (reg == 14 && S.phy[13] == 0x4007 && S.mmd_at == 7 && S.mmd_reg == 0x20)
            S.multigbt = w;
        else if (reg == 14)
            sim_bad("an MMD access", w);
        S.phy[reg] = w;
        if (reg == 0 && (w & 0x1200) == 0x1200) {
            S.negotiations++;
            S.phy[0] &= ~0x0200;
        }
    } else {
        uint16_t w = reg == 14 ? S.multigbt : S.phy[reg];
        S.mdic = (v & 0xFFFF0000) | w;
    }
    S.mdic |= 0x10000000;
}

static void sim_transmit(void)
{
    while (!S.hung && S.tdh != S.tdt) {
        uint8_t *d = bus(S.tdba + S.tdh * 16, 16);
        uint32_t w2 = get32(d + 8), w3 = get32(d + 12);
        if ((w2 & 0x20300000) == 0x20200000) {   /* a context */
            for (unsigned i = 0; i < 4; i++)
                S.context[i] = get32(d + i * 4);
            if ((S.context[0] >> 9) != 14 || S.context[1] != 0 || (w2 & ~0x20200C00u) != 0 || w3 != 0)
                sim_bad("a transmit context", w2);
        } else {
            uint32_t len = w2 & 0xFFFF;
            if ((w2 & 0xFFFF0000) != 0x2B300000 || w3 >> 14 != len || (w3 & 0x3FFF & ~0x200u) != 0)
                sim_bad("a transmit descriptor's flags", w2);
            if (len < 17 || len > 1536 || (S.tctl & 8) == 0)   /* PSP: the device pads */
                sim_bad("a transmit length", len);
            if (!S.link)
                sim_bad("a frame sent with no link", 0);
            const uint8_t *p = bus(get64(d), len);
            if (p == NULL)
                return;
            memcpy(S.sent[S.nsent % 1024], p, len);
            uint32_t start = 14 + (S.context[0] & 511);
            uint32_t field = start + ((S.context[2] & 0x800) != 0 ? 16 : 6);
            bool v4 = p[12] == 8 && p[13] == 0;
            if (((S.context[2] & 0x400) != 0) != v4)
                sim_bad("the IP version", S.context[2]);
            S.sent_csum[S.nsent % 1024] = (w3 & 0x200) != 0 ? field << 16 | start : 0;
            S.sent_len[S.nsent++ % 1024] = len;
            put32(d + 12, 1);                    /* done */
            raise_cause(TXDW);
        }
        S.tdh = (S.tdh + 1) % (S.tdlen / 16);
    }
}

/* Part of a frame into the next receive buffer, with the write-back's status. False when the driver has given none. */
static bool sim_receive_part(const uint8_t *data, uint32_t len, uint32_t status)
{
    if ((S.rctl & 2) == 0 || (S.rxdctl & Q_ENABLE) == 0 || S.rdh == S.rdt) {
        raise_cause(RXO);
        return false;
    }
    uint8_t *d = bus(S.rdba + S.rdh * 16, 16);
    if (get64(d + 8) != 0 || (get64(d) & 127) != 0)
        sim_bad("a receive descriptor", get32(d + 8));
    uint8_t *p = bus(get64(d), (S.srrctl & 0x7F) * 1024);
    if (p == NULL)
        return false;
    memcpy(p, data, len);
    put32(d, 0xDEADBEEF);                        /* the packet's type, and its hash */
    put32(d + 4, 0x12345678);
    put32(d + 8, status | 1);
    put32(d + 12, 0x00640000 | len);             /* a VLAN's word above the length */
    S.rdh = (S.rdh + 1) % (S.rdlen / 16);
    raise_cause(RXT0);
    return true;
}
/* A whole frame, as a device that checked nothing reports it. */
static bool sim_receive(const uint8_t *frame, uint32_t len) { return sim_receive_part(frame, len, 2); }

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    uint32_t v;
    if (S.gone)
        return 0xFFFFFFFFu;
    switch (off) {
    case 0x0000: return S.ctrl;
    case 0x0008: return sim_status();
    case 0x0010: return S.device == 0x157B ? 0 : 0x200;   /* a part with no settings memory never says it is done */
    case 0x0018: return S.ctrl_ext;
    case 0x0020: return S.mdic;
    case 0x0100: return S.rctl;
    case 0x00C0:
        v = S.icr;
        S.icr = 0;
        return v;
    case 0x0400: return S.tctl;
    case 0x0E14:
        if (S.old)
            sim_bad("a register the 82576 lacks", (uint32_t)off);
        return S.phpm;
    case 0x2508:
        if (S.old || S.i225)
            sim_bad("a register this adapter lacks", (uint32_t)off);
        return S.dmacr;
    case 0x2828: return S.no_queue ? S.rxdctl & ~Q_ENABLE : S.rxdctl;
    case 0x3828: return S.txdctl;
    case 0x5400: return S.ral;
    case 0x5404: return S.rah;
    case 0x5B50:
        v = S.swsm;
        S.swsm |= 1;     /* reading it takes it */
        return v;
    case 0x5B5C: return S.swfw;
    default: sim_bad("a register read", (uint32_t)off); return 0;
    }
}

static void set64(uint64_t *at, bool high, uint32_t v)
{
    *at = high ? (*at & 0xFFFFFFFFull) | (uint64_t)v << 32 : (*at & ~0xFFFFFFFFull) | v;
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    S.writes++;
    if (S.gone)
        return;
    bool txq = off >= 0x3800 && off <= 0x3810, rxq = off >= 0x2800 && off <= 0x2810;
    if ((txq && (S.txdctl & Q_ENABLE) != 0) || (rxq && (S.rxdctl & Q_ENABLE) != 0))
        sim_bad("a running queue moved", (uint32_t)off);
    switch (off) {
    case 0x0000:
        if ((v & (CTRL_RST | CTRL_DEV_RST)) != 0)
            sim_reset(v);
        else
            S.ctrl = v;
        break;
    case 0x0018: S.ctrl_ext = v; break;
    case 0x0020: sim_mdic(v); break;
    case 0x00D0:
        S.ims |= v;
        if ((S.icr & S.ims) != 0 && S.msi_enabled)
            S.msi_pending = true;
        break;
    case 0x00D8: S.ims &= ~v; break;
    case 0x0100: S.rctl = v; break;
    case 0x0170: case 0x2160: case 0x2168: EXPECT(v == 0); break;
    case 0x0400: S.tctl = v; break;
    case 0x0E14: S.phpm = v; break;
    case 0x1680: S.eitr = v; break;
    case 0x2508: S.dmacr = v; break;
    case 0x2800: set64(&S.rdba, false, v); break;
    case 0x2804: set64(&S.rdba, true, v); break;
    case 0x2808: S.rdlen = v; break;
    case 0x280C: S.srrctl = v; break;
    case 0x2810: S.rdh = v; break;
    case 0x2818:
        if (v >= S.rdlen / 16 || (v != 0 && (S.rxdctl & Q_ENABLE) == 0))
            sim_bad("the receive tail", v);
        S.rdt = v;
        break;
    case 0x2828:
        if ((v & Q_ENABLE) != 0) {
            if ((S.rdba & 127) != 0 || S.rdlen == 0 || S.rdlen % 128 != 0 || bus(S.rdba, S.rdlen) == NULL ||
                S.srrctl != 0x02000002)
                sim_bad("the receive ring", S.rdlen);
            S.starts++;
        }
        S.rxdctl = v;
        break;
    case 0x3800: set64(&S.tdba, false, v); break;
    case 0x3804: set64(&S.tdba, true, v); break;
    case 0x3808: S.tdlen = v; break;
    case 0x3810: S.tdh = v; break;
    case 0x3818:
        if (v >= S.tdlen / 16 || (v != 0 && ((S.tctl & 2) == 0 || (S.txdctl & Q_ENABLE) == 0)))
            sim_bad("the transmit tail", v);
        S.tdt = v;
        sim_transmit();
        break;
    case 0x3828:
        if ((v & Q_ENABLE) != 0 &&
            ((S.tdba & 127) != 0 || S.tdlen == 0 || S.tdlen % 128 != 0 || bus(S.tdba, S.tdlen) == NULL))
            sim_bad("the transmit ring", S.tdlen);
        S.txdctl = v;
        break;
    case 0x5000: S.rxcsum = v; break;
    case 0x5400: S.ral = v; break;
    case 0x5404: S.rah = v; break;
    case 0x5B50: S.swsm = S.fw_semaphore ? v & ~2u : v; break;
    case 0x5B5C:
        if ((S.swsm & 3) != 3)
            sim_bad("SW_FW_SYNC written without the semaphore", S.swsm);
        S.swfw = v;
        break;
    default: sim_bad("a register written", (uint32_t)off);
    }
}

/* ---- PCI ---- */

static struct pci_device g_pdev;
static struct pci_driver *g_driver;
static bool g_no_msi, g_dma_retained;

int pci_register_driver(struct pci_driver *d) { g_driver = d; return 0; }
void pci_unregister_driver(struct pci_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }
uint16_t pci_cfg_read16(const struct pci_device *p, uint16_t off) { (void)p; (void)off; abort(); }
void pci_cfg_write16(const struct pci_device *p, uint16_t off, uint16_t v) { (void)p; (void)off; (void)v; abort(); }
uint8_t pci_find_capability(const struct pci_device *p, uint8_t id, uint8_t prev) { (void)p; (void)id; (void)prev; abort(); }
void pci_enable_device(struct pci_device *p, bool master) { (void)p; EXPECT(master); }
vaddr_t pci_map_bar(struct pci_device *p, unsigned bar)
{
    (void)p;
    EXPECT(bar == 0);
    if (S.no_map)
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
static bool g_last_verified;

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
    g_last_verified = (m->flags & M_CSUM_OK) != 0;
    memcpy(g_last, m->data, m->len);
    m_freem(m);
}


static uint64_t g_slept_ns;
static void (*g_worker)(void *);
static void *g_worker_arg;
static jmp_buf g_worker_out;
static unsigned g_worker_left;     /* passes to run before test code takes over again */
static bool g_in_worker;
static struct thread *g_thread = (struct thread *)&g_worker;
static bool g_no_threads;

void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
    if (ns < 100000000)
        return;   /* a short wait inside a sequence */
    if (g_in_worker && g_worker_left-- == 0)
        longjmp(g_worker_out, 1);
    if (S.msi_enabled)
        deliver_irqs();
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

static uint64_t g_spun_us;
void udelay(uint64_t us) { g_spun_us += us; }

/* ---- a test's device ---- */

static void setup_as(uint16_t device, unsigned port)
{
    memset(&S, 0, sizeof(S));
    static const uint8_t mac[6] = { 0xA0, 0x36, 0x9F, 0x68, 0x12, 0x34 };
    memcpy(S.mac, mac, 6);
    S.device = device;
    static const uint16_t i225[] = { 0x15F2, 0x15F3, 0x15F7, 0x15F8, 0x0D9F, 0x3100, 0x3101, 0x5502,
                                     0x125B, 0x125C, 0x125D, 0x125E, 0x3102, 0x5503 };
    for (unsigned i = 0; i < sizeof(i225) / sizeof(i225[0]); i++)
        S.i225 |= device == i225[i];
    S.old = device == 0x10C9 || device == 0x10E8 || device == 0x1526 || device == 0x150A;
    S.port = port;
    S.link = true;
    S.speed = 1000;
    S.phy[9] = 0x0F00;
    S.phy[0] = 0x0800;   /* powered down, as an earlier driver may leave it */
    sim_defaults();
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:0b:00.0");
    g_pdev.vendor = 0x8086;
    g_pdev.device = device;
    memset(&g_eth0, 0, sizeof(g_eth0));
    g_eth0.obj.refcount = 1;
    g_alloc_fail_at = g_dma_allocs = 0;
    g_dma_next = 0x7FFF00000000ull;
    g_no_msi = g_dma_retained = g_no_threads = false;
    g_register_rc = 0;
    g_received = 0;
    g_csums_done = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    EXPECT(igb_module_init() == 0);
}
static void setup(void) { setup_as(0x10C9, 0); }

static const struct pci_id *row_of(uint16_t device)
{
    for (const struct pci_id *id = g_driver->ids; id->flags != 0xFFFFFFFFu; id++)
        if (id->vendor == 0x8086 && id->device == device)
            return id;
    return NULL;
}
static int probe(void) { return g_driver->probe(&g_pdev, row_of(S.device)); }

static void check_nothing_held(void)
{
    EXPECT(g_kmallocs == 0);
    EXPECT(g_mbufs == 0);
    EXPECT(g_maps == 0);
    EXPECT(g_dma_live == 0);
    EXPECT(g_eth0.obj.refcount == 1);
    EXPECT(!S.msi_enabled);
    EXPECT(S.swfw == 0);
    EXPECT(harness_locks_held() == 0);
}

static void teardown(void)
{
    unsigned resets = S.resets;
    g_driver->remove(&g_pdev);
    EXPECT(g_nif == NULL);
    EXPECT(S.rctl == 0 && (S.tctl & 2) == 0 && S.ims == 0 && S.resets == resets + 1);
    EXPECT((S.ctrl_ext & 0x10000000) == 0);
    check_nothing_held();
    igb_module_shutdown();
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
    uint32_t wire = len < 17 ? 17 : len;   /* the device pads the rest */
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

static uint64_t dropped(void) { return __atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED); }

/* ---- the tests ---- */

/* Every adapter it says it drives, with its own reset, PHY and name: brought up, a frame each way. */
static void test_adapters(void)
{
    static const struct { uint16_t device; const char *line; } model[] = {
        { 0x10C9, "82576 is eth1, MAC a0:36:9f:68:12:34" }, { 0x10E8, "82576 is" }, { 0x1526, "82576 is" },
        { 0x150A, "82576 is" }, { 0x150E, "82580 is" }, { 0x1516, "82580 is" }, { 0x1521, "I350 is" },
        { 0x1546, "I350 is" }, { 0x1533, "I210 is" }, { 0x1534, "I210 is" }, { 0x1535, "I210 is" },
        { 0x157B, "I210 is" }, { 0x1539, "I211 is" }, { 0x15F2, "I225 is" }, { 0x15F3, "I225 is" },
        { 0x15F7, "I220 is" }, { 0x15F8, "I225 is" }, { 0x0D9F, "I225 is" }, { 0x3100, "I225 is" },
        { 0x3101, "I225 is" }, { 0x5502, "I225 is" }, { 0x125B, "I226 is" }, { 0x125C, "I226 is" },
        { 0x125D, "I226 is" }, { 0x125E, "I221 is" }, { 0x3102, "I226 is" }, { 0x5503, "I226 is" },
    };
    unsigned rows = 0;
    for (unsigned i = 0; i < sizeof(model) / sizeof(model[0]); i++) {
        setup_as(model[i].device, i % 4);
        S.speed = S.i225 ? 2500 : 1000;
        const struct pci_id *row = row_of(model[i].device);
        EXPECT(row != NULL);
        for (rows = 0; g_driver->ids[rows].flags != 0xFFFFFFFFu; rows++)
            ;
        EXPECT(g_driver->probe(&g_pdev, row) == 0);
        EXPECT(logged(model[i].line));
        EXPECT(logged(S.i225 ? "link up, 2500 Mb/s, full duplex" : "link up, 1000 Mb/s, full duplex"));
        EXPECT(S.negotiations == 1 && S.phy[0] == 0x1000 && S.phy[4] == 0x01E1 && S.phy[9] == 0x0E00);
        EXPECT(S.multigbt == (S.i225 ? 0x80 : 0) && (S.phy[13] & 0x4000) == 0);
        EXPECT(S.rctl == 0x04008012 && (S.tctl & 0xFFA) == 0xFA);
        EXPECT((S.ctrl_ext & 0x10000000) != 0 && S.rxcsum == 0x300 && S.eitr == 200);
        EXPECT((S.phpm & 0x01) != 0);
        EXPECT((S.dmacr >> 31) == (S.old || S.i225));
        EXPECT(g_nif->caps == (NETIF_CAP_TXCSUM | NETIF_CAP_RXCSUM));
        EXPECT(transmit(i, 1514, 3) == 0);
        EXPECT(S.nsent == 1 && sent_is(0, i, 1514));
        EXPECT(receive(i + 50, 1514));
        deliver_irqs();
        EXPECT(g_received == 1 && last_is(i + 50, 1514) && !g_last_verified);
        teardown();
    }
    EXPECT(rows == sizeof(model) / sizeof(model[0]));
}

/* Both rings around many times, with frames of every size. */
static void test_ring_wrap(void)
{
    setup();
    EXPECT(probe() == 0);
    for (uint32_t n = 0; n < 2000; n++) {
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
    EXPECT(g_received == 2000);
    EXPECT(S.msis < 2000);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0 && capacity == 127);
    EXPECT(dropped() == 0);
    EXPECT(S.starts == 1);
    teardown();
}

/* A burst that takes every receive descriptor comes up in one interrupt's rounds, and the ring goes on after it. */
static void test_rx_burst(void)
{
    setup();
    EXPECT(probe() == 0);
    unsigned taken = 0, msis = S.msis;
    for (uint32_t n = 0; n < 300; n++)
        taken += receive(n, 100);
    EXPECT(taken == 255);
    deliver_irqs();
    EXPECT(g_received == 255 && S.msis == msis + 1);
    for (uint32_t n = 0; n < 700; n++) {
        EXPECT(receive(n, 200));
        deliver_irqs();
        EXPECT(last_is(n, 200));
    }
    EXPECT(g_received == 955);
    teardown();
}

/* What must not reach the stack, and that its buffers go back. */
static void test_rx_bad(void)
{
    setup();
    EXPECT(probe() == 0);
    uint8_t f[2048] = { 0 };
    for (unsigned n = 0; n < 100; n++) {
        EXPECT(sim_receive_part(f, 100, 0x80000002));    /* an error */
        EXPECT(sim_receive_part(f, 2048, 0));            /* a frame's first part, */
        EXPECT(sim_receive_part(f, 2048, 0));            /* another */
        EXPECT(sim_receive_part(f, 300, 2));             /* and its last, which looks like a frame */
        EXPECT(sim_receive_part(f, 10, 2));              /* no Ethernet header */
        EXPECT(sim_receive_part(f, 1537, 2));            /* longer than the MTU allows */
        deliver_irqs();
    }
    EXPECT(g_received == 0);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_errors, __ATOMIC_RELAXED) == 100);
    EXPECT(dropped() == 300);
    EXPECT(receive(3, 64));
    deliver_irqs();
    EXPECT(g_received == 1 && last_is(3, 64));
    teardown();
}

static struct mbuf *asking(uint32_t seed, uint32_t len, unsigned flags, unsigned start, unsigned offset)
{
    struct mbuf *m = packet(seed, len, 1);
    m->data[12] = seed % 2 != 0 ? 0x08 : 0x86;   /* IPv4, or IPv6 */
    m->data[13] = seed % 2 != 0 ? 0x00 : 0xDD;
    m->pkt.csum_flags = (uint16_t)flags;
    m->pkt.csum_start = (uint16_t)start;
    m->pkt.csum_offset = (uint16_t)offset;
    return m;
}

/* Checksums: asked of the device where the context can say it, finished here where it cannot, and believed of a
 * received TCP or UDP packet. */
static void test_checksums(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(g_nif->ops->transmit(g_nif, asking(1, 200, NET_CSUM_TCP, 34, 16)) == 0);
    EXPECT(S.sent_csum[0] == (50u << 16 | 34) && g_csums_done == 0);
    EXPECT(g_nif->ops->transmit(g_nif, asking(2, 1400, NET_CSUM_UDP, 14 + 511, 6)) == 0);
    EXPECT(S.sent_csum[1] == (531u << 16 | 525) && g_csums_done == 0);
    EXPECT(g_nif->ops->transmit(g_nif, asking(3, 1400, NET_CSUM_UDP, 14 + 512, 6)) == 0);   /* headers too long */
    EXPECT(S.nsent == 3 && S.sent_csum[2] == 0 && g_csums_done == 1);
    EXPECT(g_nif->ops->transmit(g_nif, asking(4, 1400, NET_CSUM_UDP, 54, 2)) == 0);         /* neither's place */
    EXPECT(S.sent_csum[3] == 0 && g_csums_done == 2);
    EXPECT(g_nif->ops->transmit(g_nif, asking(5, 1400, NET_CSUM_TCP, 14, 16)) == 0);        /* no IP header */
    EXPECT(S.sent_csum[4] == 0 && g_csums_done == 3);
    EXPECT(transmit(6, 100, 1) == 0 && S.sent_csum[5] == 0);

    static const struct { uint32_t status; bool verified; } rx[] = {
        { 0x62, true },            /* IPv4, TCP, both right */
        { 0x12, true },            /* IPv6, UDP, right */
        { 0x20000062, false },     /* TCP, wrong */
        { 0x40000062, false },     /* the IPv4 header, wrong */
        { 0x42, false },           /* neither TCP nor UDP */
        { 0x02, false },           /* not looked at */
    };
    uint8_t f[100] = { 0 };
    for (unsigned i = 0; i < sizeof(rx) / sizeof(rx[0]); i++) {
        EXPECT(sim_receive_part(f, 100, rx[i].status));
        deliver_irqs();
        EXPECT(g_received == i + 1 && g_last_verified == rx[i].verified);
    }
    teardown();
}

/* A full transmit ring refuses, a refused packet is freed, and the ring goes on. */
static void test_tx_full(void)
{
    setup();
    EXPECT(probe() == 0);
    S.hung = true;
    for (uint32_t n = 0; n < 127; n++)
        EXPECT(transmit(n, 100, 1) == 0);
    EXPECT(transmit(127, 100, 2) == -ENOBUFS);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 127);
    EXPECT(g_mbufs == 0);
    S.hung = false;
    sim_transmit();
    EXPECT(S.nsent == 127);
    EXPECT(transmit(201, 100, 1) == 0);   /* its reclaim makes the room, before the interrupt is taken */
    EXPECT(S.nsent == 128 && sent_is(127, 201, 100) && sent_is(0, 0, 100) && sent_is(126, 126, 100));
    EXPECT(transmit(1, 1537, 1) == -EMSGSIZE);
    EXPECT(g_mbufs == 0);
    deliver_irqs();
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0);
    teardown();
}

static void works_again(unsigned starts)
{
    unsigned sent = S.nsent, received = g_received;
    EXPECT(S.starts == starts && S.ims != 0);
    EXPECT(transmit(77, 100, 1) == 0);
    EXPECT(S.nsent == sent + 1 && sent_is(sent, 77, 100));
    EXPECT(receive(78, 100));
    deliver_irqs();
    EXPECT(g_received == received + 1 && last_is(78, 100));
}

/* A hung transmitter is restarted after 5 s, and both directions work again. */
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
    works_again(2);
    teardown();
}

/* Another port reset the whole device: started over, on the 82576 and on the I225. */
static void test_device_reset(void)
{
    static const uint16_t device[] = { 0x10C9, 0x15F3 };
    for (unsigned i = 0; i < 2; i++) {
        setup_as(device[i], 1);
        EXPECT(probe() == 0);
        EXPECT(receive(1, 100));
        raise_cause(DRSTA);
        deliver_irqs();
        EXPECT(g_received == 0);
        EXPECT(!run_worker(1));
        EXPECT(logged("eth1: the device was reset; restarting the device"));
        EXPECT(memcmp(&S.ral, S.mac, 4) == 0 && S.negotiations == 2);
        works_again(2);
        /* A bridge's port hears frames for any address, after a restart too, and only its own when it has left. */
        EXPECT(g_nif->ops->promisc(g_nif, true) == 0 && S.rctl == 0x0400801A);
        raise_cause(DRSTA);
        deliver_irqs();
        EXPECT(!run_worker(1) && S.negotiations == 3 && S.rctl == 0x0400801A);
        EXPECT(g_nif->ops->promisc(g_nif, false) == 0 && S.rctl == 0x04008012);
        raise_cause(DRSTA);
        deliver_irqs();
        EXPECT(g_nif->ops->promisc(g_nif, true) == 0);   /* while the device waits for its restart */
        EXPECT(!run_worker(1) && S.negotiations == 4 && S.rctl == 0x0400801A);
        teardown();
    }
}

/* A device whose queues do not start again is left alone: one line, and remove still ends cleanly. */
static void test_no_restart(void)
{
    setup();
    EXPECT(probe() == 0);
    S.no_queue = true;
    raise_cause(DRSTA);
    deliver_irqs();
    EXPECT(!run_worker(100));
    EXPECT(logged("the queues did not start again"));
    EXPECT(S.starts == 2 && S.ims == 0);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    teardown();
}

/* Off the bus: one line, no endless resets, and remove keeps the memory (nothing says the device stopped). */
static void test_gone(void)
{
    setup();
    EXPECT(probe() == 0);
    struct netif *state = g_nif;
    S.hung = true;
    EXPECT(transmit(1, 100, 1) == 0);
    S.gone = true;
    S.msi_pending = true;     /* one already on its way */
    deliver_irqs();
    EXPECT(!run_worker(200));
    EXPECT(logged("link down"));
    EXPECT(!logged("restarting"));
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    g_driver->remove(&g_pdev);
    EXPECT(g_dma_retained && g_dma_live == 1 + 16 + 8);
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
    igb_module_shutdown();
}

/* The link taken away and back, with the device's word for it and without, at each speed. */
static void test_link(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(g_carrier);   /* registered with the link it has, so DHCP starts at once */
    S.link = false;
    raise_cause(LSC);
    deliver_irqs();
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    EXPECT(g_mbufs == 0);
    S.link = true;
    S.speed = 100;
    S.half = true;
    EXPECT(!run_worker(5));
    EXPECT(!logged("100 Mb/s"));
    EXPECT(!run_worker(10));
    EXPECT(logged("eth1: link up, 100 Mb/s, half duplex"));
    EXPECT(g_carrier);
    EXPECT(transmit(1, 100, 1) == 0 && S.nsent == 1);
    S.speed = 10;
    S.half = false;
    raise_cause(LSC);
    deliver_irqs();
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: link up, 10 Mb/s, full duplex"));
    EXPECT(g_carrier);
    teardown();
}

/* No link at boot: probe waits three seconds, then registers anyway. */
static void test_no_link(void)
{
    setup();
    S.link = false;
    g_slept_ns = 0;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 3000000000ull && g_slept_ns < 3500000000ull);
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    teardown();
}

/* The PHY: a semaphore an earlier driver left is taken back; one the firmware keeps, or a PHY that does not answer,
 * costs a line and the port still works, as the adapter set it. */
static void test_phy(void)
{
    setup();
    S.swsm = 3;
    EXPECT(probe() == 0);
    EXPECT(S.negotiations == 1 && !logged("PHY"));
    teardown();

    setup_as(0x1521, 3);
    S.swfw = 0x40u << 16;     /* this port's PHY, the firmware's */
    EXPECT(probe() == 0);
    EXPECT(S.negotiations == 0 && logged("the firmware keeps the PHY (0x400000)"));
    EXPECT(transmit(1, 100, 1) == 0 && S.nsent == 1);
    S.swfw = 0x02u << 16;     /* another port's does not matter */
    raise_cause(DRSTA);
    deliver_irqs();
    EXPECT(!run_worker(1));
    EXPECT(S.negotiations == 1);
    S.swfw = 0;
    teardown();

    setup();
    S.fw_semaphore = true;
    EXPECT(probe() == 0);
    EXPECT(S.negotiations == 0 && logged("the firmware keeps the PHY (0x0)"));
    teardown();

    setup();
    S.phy_dead = true;
    EXPECT(probe() == 0);
    EXPECT(logged("the PHY does not answer"));
    EXPECT(transmit(1, 100, 1) == 0 && S.nsent == 1);
    teardown();
}

/* An MSI that never comes costs a pass of the worker; what came in before interrupts were on is not lost. */
static void test_no_lost_interrupt(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(receive(1, 100));
    S.msi_pending = false;
    EXPECT(!run_worker(1));
    EXPECT(g_received == 1);
    EXPECT(receive(2, 100));
    deliver_irqs();
    S.msi_pending = false;
    (void)sim_rd32(NULL, 0xC0);
    EXPECT(receive(3, 100) && S.msi_pending);
    deliver_irqs();
    EXPECT(g_received == 3);
    teardown();
}

/* What probe refuses, and that it then holds nothing. */
static void test_probe_failures(void)
{
    static const uint32_t mode[] = { 0x00400000, 0x00800000, 0x00C00000 };
    for (unsigned i = 0; i < 3; i++) {
        setup_as(0x1521, 0);
        S.link_mode = S.ctrl_ext = mode[i];   /* a backplane, SGMII, fibre: not touched */
        EXPECT(probe() == -ENODEV);
        EXPECT(S.writes == 0);
        EXPECT(logged("not a twisted-pair port"));
        check_nothing_held();
        igb_module_shutdown();
    }

    setup();
    const struct pci_id other = { .vendor = 0x8086, .device = 0x10D3 };
    EXPECT(g_driver->probe(&g_pdev, &other) == -ENODEV);
    EXPECT(S.writes == 0);
    check_nothing_held();
    igb_module_shutdown();

    setup();
    S.gone = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    igb_module_shutdown();

    setup();
    S.no_map = true;
    EXPECT(probe() == -EIO);
    EXPECT(S.writes == 0);
    check_nothing_held();
    igb_module_shutdown();

    setup();
    memset(S.mac, 0, 6);
    EXPECT(probe() == -ENODEV);
    EXPECT(logged("no station address"));
    check_nothing_held();
    igb_module_shutdown();

    setup();
    g_no_msi = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    igb_module_shutdown();

    setup();
    S.no_queue = true;
    EXPECT(probe() == -EIO);
    EXPECT(logged("the queues did not start"));
    check_nothing_held();
    igb_module_shutdown();

    setup();
    g_register_rc = -EEXIST;
    EXPECT(probe() == -EEXIST);
    EXPECT(S.rctl == 0 && S.ims == 0);
    check_nothing_held();
    igb_module_shutdown();

    for (long k = 1; k <= 1 + 16 + 8; k++) {
        setup();
        g_alloc_fail_at = k;
        EXPECT(probe() == -ENOMEM);
        check_nothing_held();
        igb_module_shutdown();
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
        { "adapters", test_adapters },
        { "ring-wrap", test_ring_wrap },
        { "rx-burst", test_rx_burst },
        { "rx-bad", test_rx_bad },
        { "checksums", test_checksums },
        { "tx-full", test_tx_full },
        { "tx-hang", test_tx_hang },
        { "device-reset", test_device_reset },
        { "no-restart", test_no_restart },
        { "gone", test_gone },
        { "link", test_link },
        { "no-link", test_no_link },
        { "phy", test_phy },
        { "no-lost-interrupt", test_no_lost_interrupt },
        { "probe-failures", test_probe_failures },
        { "no-worker", test_no_worker },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
