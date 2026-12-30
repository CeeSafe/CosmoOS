/*
 * test_vmxnet3.c - The vmxnet3 driver (drivers/network/vmxnet3.cee) against a
 * simulated device. QEMU has a model of VMware's adapter, and the driver is
 * booted on it; here run what that model does not do or cannot be told to:
 * stopped queues, completions out of place, descriptors skipped, a hung
 * transmitter, a device that leaves the bus.
 *
 * The whole driver is under test, as the module is built: host.mk turns the
 * two register accessors' call sites into the sim_* functions below and
 * changes nothing else. The device is written from the description the driver
 * is written from (the BSDs' if_vmxreg.h and what their drivers do) and is
 * strict: shared memory it could not run from, DMA outside what the driver
 * allocated, a descriptor out of place, a frame of another length than the
 * stack's (the device pads a short one, and QEMU's counts the driver's padding
 * into the checksum it finishes) or a queue used while stopped is a failure (`sim_bad`). It masks its interrupt when it raises
 * it and raises it once more for what came in while it was masked.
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

int vmxnet3_module_init(void);
void vmxnet3_module_shutdown(void);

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

/* Where the shared memory's fields are (if_vmxreg.h). */
enum { DS_LEN = 720, QS_LEN = 256 };

struct sim_ring { uint64_t at; uint32_t len, next, gen; };

static struct sim {
    uint32_t revisions, revision, upt;
    uint8_t mac[6];
    uint32_t macl, mach;     /* the address filtered on, as the driver wrote it */
    uint64_t dsa;
    uint32_t answer;         /* what reading the command register gives */
    bool active;
    struct sim_ring tx, txc, rx[2], rxc;
    uint32_t rxmode;
    bool filter_set;
    bool imask, owed;        /* the interrupt masked; and wanted since */
    bool link;
    uint32_t speed;
    bool msi_enabled, msi_pending;
    interrupt_handler_fn handler;
    void *handler_arg;
    unsigned msis;
    bool hung;               /* the transmitter does nothing until a reset */
    bool gone;               /* off the bus */
    uint32_t refuse;         /* what ENABLE answers */
    unsigned resets, enables, writes, links_read;
    uint32_t rxh[2];
    unsigned rxh_writes;
    uint8_t sent[1024][1600];
    uint32_t sent_len[1024];
    uint32_t sent_csum[1024];   /* the checksum's place << 16 | where its sum starts; 0 for none */
    unsigned nsent;
    unsigned maps_refused;
} S;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "vmxnet3 sim: %s (0x%x)\n", what, v);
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

static uint8_t *shared(unsigned off) { return bus(S.dsa, DS_LEN) + off; }
static uint8_t *txq(void) { return bus(get64(shared(40)), 2 * QS_LEN); }
static uint8_t *rxq(void) { return txq() + QS_LEN; }

static void raise_irq(void)
{
    S.owed = true;
    if (S.imask || !S.active || (get32(shared(108)) & 1) != 0 || !S.msi_enabled)
        return;
    S.owed = false;
    S.imask = true;   /* automask */
    S.msi_pending = true;
}

static void raise_event(uint32_t event)
{
    put32(shared(696), get32(shared(696)) | event);
    raise_irq();
}

static struct sim_ring ring_of(const uint8_t *at, const uint8_t *len)
{
    struct sim_ring r = { get64(at), get32(len), 0, 1 };
    if ((r.at & 511) != 0)
        sim_bad("a ring's alignment", (uint32_t)r.at);
    if (r.len == 0 || r.len % 32 != 0 || r.len > 4096)
        sim_bad("a ring's length", r.len);
    bus(r.at, (size_t)r.len * 16);
    return r;
}
static uint8_t *ring_at(const struct sim_ring *r) { return bus(r->at + r->next * 16, 16); }
static void ring_step(struct sim_ring *r)
{
    if (++r->next == r->len) {
        r->next = 0;
        r->gen ^= 1;
    }
}

static uint32_t sim_enable(void)
{
    if (S.active)
        sim_bad("ENABLE while enabled", 0);
    if (S.refuse != 0)
        return S.refuse;
    if ((S.dsa & 7) != 0 || bus(S.dsa, DS_LEN) == NULL)
        return 1;
    if (get32(shared(0)) != 0xBABEFEE1u || get32(shared(8)) == 0 || (get32(shared(12)) & 3) == 0 ||
        (get32(shared(16)) & 1) == 0 || get32(shared(20)) != 1)
        sim_bad("the shared memory's head", get32(shared(0)));
    uint64_t q = get64(shared(40));
    if ((q & 127) != 0 || get32(shared(52)) != 2 * QS_LEN || shared(62)[0] != 1 || shared(63)[0] != 1)
        sim_bad("the queues", get32(shared(52)));
    if (get32(shared(56)) != 1500 || shared(60)[0] == 0)
        sim_bad("the MTU or a frame's buffers", get32(shared(56)));
    if (shared(80)[0] != 1 || shared(81)[0] != 1 || shared(82)[0] != 0 || txq()[72] != 0 || rxq()[72] != 0)
        sim_bad("the interrupts", shared(81)[0]);
    S.tx = ring_of(txq() + 16, txq() + 56);
    S.txc = ring_of(txq() + 32, txq() + 64);
    S.rx[0] = ring_of(rxq() + 16, rxq() + 56);
    S.rx[1] = ring_of(rxq() + 24, rxq() + 60);
    S.rxc = ring_of(rxq() + 32, rxq() + 64);
    if (S.txc.len != S.tx.len || S.rxc.len < S.rx[0].len + S.rx[1].len)
        sim_bad("a completion ring's length", S.rxc.len);
    if (memcmp(&S.macl, S.mac, 4) != 0 || S.mach != (uint32_t)(S.mac[4] | S.mac[5] << 8))
        sim_bad("the station address", S.macl);
    S.active = true;
    S.enables++;
    return 0;
}

static void sim_command(uint32_t cmd)
{
    S.answer = 0;
    switch (cmd) {
    case 0xCAFE0000: S.answer = sim_enable(); break;
    case 0xCAFE0001: S.active = false; break;
    case 0xCAFE0002:
        if (S.active)
            sim_bad("RESET before DISABLE", 0);
        S.dsa = 0;
        S.imask = true;
        S.owed = S.hung = S.filter_set = false;
        S.rxmode = 0;
        S.resets++;
        break;
    case 0xCAFE0003: S.rxmode = get32(shared(120)); break;
    case 0xCAFE0004: S.filter_set = true; break;
    case 0xF00D0000: break;
    case 0xF00D0002:
        S.answer = S.link ? S.speed << 16 | 1 : 0;
        S.links_read++;
        break;
    case 0xF00D0003: memcpy(&S.answer, S.mac, 4); break;
    case 0xF00D0004: S.answer = S.mac[4] | S.mac[5] << 8; break;
    default: sim_bad("a command", cmd);
    }
}

static void tx_complete(uint32_t index)
{
    uint8_t *c = ring_at(&S.txc);
    put32(c, index);
    put32(c + 12, S.txc.gen << 31);
    ring_step(&S.txc);
}

static void sim_transmit(void)
{
    bool any = false;
    if (!S.active) {
        sim_bad("the transmit head written with the queue stopped", 0);
        return;
    }
    while (!S.hung) {
        const uint8_t *d = ring_at(&S.tx);
        uint32_t w2 = get32(d + 8), w3 = get32(d + 12), len = w2 & 0x3FFF;
        if ((w2 >> 14 & 1) != S.tx.gen)
            break;
        if ((w3 & 0x3000) != 0x3000 || (w3 & 0xFFFFC000) != 0 || (w2 & 0x00038000) != 0)
            sim_bad("a transmit descriptor's flags", w3);
        if (len < 14 || len > 1536)
            sim_bad("a transmit length", len);
        if (!S.link)
            sim_bad("a frame sent with no link", 0);
        uint32_t mode = w3 >> 10 & 3, start = w3 & 0x3FF, place = w2 >> 18;
        if (mode == 0 ? start != 0 || place != 0 : mode != 2 || place < start || place + 2 > len)
            sim_bad("a transmit descriptor's checksum", w3);
        const uint8_t *p = bus(get64(d), len);
        if (p == NULL)
            return;
        memcpy(S.sent[S.nsent % 1024], p, len);
        S.sent_csum[S.nsent % 1024] = mode == 2 ? place << 16 | start : 0;
        S.sent_len[S.nsent++ % 1024] = len;
        tx_complete(S.tx.next);
        ring_step(&S.tx);
        any = true;
    }
    if (any)
        raise_irq();
}

static void rx_complete(uint32_t w0, uint32_t w2, uint32_t w3)
{
    uint8_t *c = ring_at(&S.rxc);
    put32(c, w0);
    put32(c + 4, 0);
    put32(c + 8, w2);
    put32(c + 12, w3 | S.rxc.gen << 31);
    ring_step(&S.rxc);
}

/* Part of a frame into the next buffer of ring `ring`. False when the driver has given none. */
static bool sim_receive_part(unsigned ring, const uint8_t *data, uint32_t len, uint32_t w0, uint32_t w2, uint32_t w3)
{
    EXPECT(S.active);
    struct sim_ring *r = &S.rx[ring];
    const uint8_t *d = ring_at(r);
    uint32_t give = get32(d + 8);
    if (give >> 31 != r->gen)
        return false;
    if ((give & 0x3FFF) < len || (give >> 14 & 1) != ring || (give & 0x7FFF8000) != 0 || (get64(d) & 127) != 0)
        sim_bad("a receive descriptor", give);
    uint8_t *p = bus(get64(d), give & 0x3FFF);
    if (p == NULL)
        return false;
    memcpy(p, data, len);
    rx_complete(w0 | ring << 16 | r->next, w2 | len, w3);
    ring_step(r);
    raise_irq();
    return true;
}
/* A whole frame, as a device that checked nothing reports it. */
static bool sim_receive(const uint8_t *frame, uint32_t len)
{
    return sim_receive_part(0, frame, len, 0x4000C000, 0, 0x00800000);
}
/* A descriptor the device passes over without a word. */
static void sim_skip(void)
{
    EXPECT(get32(ring_at(&S.rx[0]) + 8) >> 31 == S.rx[0].gen);
    ring_step(&S.rx[0]);
}

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xFFFFFFFFu;
    switch (off) {
    case 0x10000: return S.revisions;
    case 0x10008: return S.upt;
    case 0x10020: return S.answer;
    default: sim_bad("a register read", (uint32_t)off); return 0;
    }
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    S.writes++;
    if (S.gone)
        return;
    switch (off) {
    case 0x000:
        S.imask = (v & 1) != 0;
        if (!S.imask && S.owed)
            raise_irq();
        break;
    case 0x600:
        if (v >= S.tx.len)
            sim_bad("the transmit head", v);
        sim_transmit();
        break;
    case 0x800: case 0xA00: S.rxh[off == 0xA00] = v; S.rxh_writes++; break;
    case 0x10000: S.revision = v; break;
    case 0x10008: EXPECT(v == 1); break;
    case 0x10010: S.dsa = (S.dsa & ~0xFFFFFFFFull) | v; break;
    case 0x10018: S.dsa = (S.dsa & 0xFFFFFFFFull) | (uint64_t)v << 32; break;
    case 0x10020: sim_command(v); break;
    case 0x10028: S.macl = v; break;
    case 0x10030: S.mach = v; break;
    case 0x10040: put32(shared(696), get32(shared(696)) & ~v); break;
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
    EXPECT(bar < 2);
    if (S.maps_refused == bar + 1)
        return 0;
    g_maps++;
    return 0x1000 * (bar + 1);   /* never dereferenced */
}
void device_unmap_mmio(vaddr_t va) { EXPECT(va == 0x1000 || va == 0x2000); g_maps--; }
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

/* ---- a test's device ---- */

static void setup(void)
{
    memset(&S, 0, sizeof(S));
    static const uint8_t mac[6] = { 0x00, 0x0C, 0x29, 0x68, 0x12, 0x34 };
    memcpy(S.mac, mac, 6);
    S.revisions = 0x0F;   /* four revisions, as a recent ESXi offers */
    S.upt = 1;
    S.link = true;
    S.speed = 10000;
    S.imask = true;
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:0b:00.0");
    g_pdev.vendor = 0x15AD;
    g_pdev.device = 0x07B0;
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
    EXPECT(vmxnet3_module_init() == 0);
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
    unsigned resets = S.resets;
    g_driver->remove(&g_pdev);
    EXPECT(g_nif == NULL);
    EXPECT(!S.active && S.dsa == 0 && S.imask && S.resets == resets + 1);
    check_nothing_held();
    vmxnet3_module_shutdown();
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
    if (S.sent_len[index % 1024] != len)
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

static uint64_t dropped(void) { return __atomic_load_n(&g_nif->stats.rx_dropped, __ATOMIC_RELAXED); }

/* ---- the tests ---- */

/* Brought up on each revision, a frame each way, and what the device was told. */
static void test_up(void)
{
    static const struct { uint32_t offered, chosen; const char *line; } rev[] = {
        { 0x01, 1, "revision 1 is eth1, MAC 00:0c:29:68:12:34" },
        { 0x03, 2, "revision 2 is eth1, MAC 00:0c:29:68:12:34" },
        { 0x7F, 2, "revision 2 is eth1" },
    };
    for (unsigned i = 0; i < 3; i++) {
        setup();
        S.revisions = rev[i].offered;
        EXPECT(probe() == 0);
        EXPECT(S.revision == rev[i].chosen);
        EXPECT(logged(rev[i].line));
        EXPECT(logged("link up, 10000 Mb/s"));
        EXPECT(S.rxmode == 0x0F && S.filter_set);   /* us, broadcast, every multicast */
        EXPECT(get32(shared(136)) == 1);            /* VLAN 0 */
        EXPECT(g_nif->caps == (NETIF_CAP_TXCSUM | NETIF_CAP_RXCSUM));
        EXPECT(!S.imask);
        EXPECT(transmit(i, 1514, 3) == 0);
        EXPECT(S.nsent == 1 && sent_is(0, i, 1514));
        EXPECT(receive(i + 50, 1514));
        deliver_irqs();
        EXPECT(g_received == 1 && last_is(i + 50, 1514) && !g_last_verified);
        EXPECT(!S.imask);
        teardown();
    }
}

/* Every ring around several times, so that each generation comes both ways, with frames of every size. */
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
    EXPECT(S.enables == 1);
    teardown();
}

/* A burst that takes every receive descriptor comes up in one interrupt's rounds, and the ring goes on after it. */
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
    EXPECT(S.msis == 2);   /* the second for what came in while it was masked */
    for (uint32_t n = 0; n < 700; n++) {
        EXPECT(receive(n, 200));
        deliver_irqs();
        EXPECT(last_is(n, 200));
    }
    EXPECT(g_received == 955);
    teardown();
}

/* What must not reach the stack, and that its buffers go back in both rings. */
static void test_rx_bad(void)
{
    setup();
    EXPECT(probe() == 0);
    uint8_t f[2048] = { 0 };
    for (unsigned n = 0; n < 100; n++) {
        EXPECT(sim_receive_part(0, f, 100, 0xC000, 0x4000, 0));    /* an error */
        EXPECT(sim_receive_part(0, f, 1536, 0x8000, 0, 0));        /* a frame's first part, */
        EXPECT(sim_receive_part(1, f, 1536, 0, 0, 0));             /* another */
        EXPECT(sim_receive_part(1, f, 300, 0x4000, 0, 0));         /* and its last, in ring 2 */
        EXPECT(sim_receive_part(0, f, 10, 0xC000, 0, 0));          /* no Ethernet header */
        deliver_irqs();
    }
    EXPECT(g_received == 0);
    EXPECT(__atomic_load_n(&g_nif->stats.rx_errors, __ATOMIC_RELAXED) == 100);
    EXPECT(dropped() == 200);
    EXPECT(receive(3, 64));
    deliver_irqs();
    EXPECT(g_received == 1 && last_is(3, 64));
    EXPECT(!logged("restarting"));
    teardown();
}

/* A descriptor the device passed over goes back with the next one, however often. */
static void test_rx_skipped(void)
{
    setup();
    EXPECT(probe() == 0);
    for (uint32_t n = 0; n < 1000; n++) {
        for (unsigned k = 0; k < n % 4; k++)
            sim_skip();
        EXPECT(receive(n, 90));
        deliver_irqs();
        EXPECT(g_received == n + 1 && last_is(n, 90));
    }
    teardown();
}

/* The receive heads are written when the device asks, and only then. */
static void test_rx_heads(void)
{
    setup();
    EXPECT(probe() == 0);
    unsigned writes = S.rxh_writes;
    EXPECT(receive(1, 90));
    deliver_irqs();
    EXPECT(S.rxh_writes == writes);
    rxq()[0] = 1;
    EXPECT(receive(2, 90));
    deliver_irqs();
    EXPECT(S.rxh_writes == writes + 2);
    EXPECT(S.rxh[0] == 1 && S.rxh[1] == 31);   /* the descriptor given next, which the device does not have */
    teardown();
}

/* Checksums: asked of the device where the descriptor can say it, finished here where it cannot, and believed of a
 * received TCP or UDP packet that is no fragment. */
static void test_checksums(void)
{
    setup();
    EXPECT(probe() == 0);
    struct mbuf *m = packet(1, 200, 2);
    m->pkt.csum_flags = NET_CSUM_TCP;
    m->pkt.csum_start = 34;
    m->pkt.csum_offset = 16;
    EXPECT(g_nif->ops->transmit(g_nif, m) == 0);
    EXPECT(S.sent_csum[0] == (50u << 16 | 34) && g_csums_done == 0);
    m = packet(2, 1400, 1);
    m->pkt.csum_flags = NET_CSUM_UDP;
    m->pkt.csum_start = 1023;
    m->pkt.csum_offset = 6;
    EXPECT(g_nif->ops->transmit(g_nif, m) == 0);
    EXPECT(S.sent_csum[1] == (1029u << 16 | 1023) && g_csums_done == 0);
    m = packet(3, 1400, 1);
    m->pkt.csum_flags = NET_CSUM_UDP;
    m->pkt.csum_start = 1024;
    m->pkt.csum_offset = 6;
    EXPECT(g_nif->ops->transmit(g_nif, m) == 0);
    EXPECT(S.nsent == 3 && S.sent_csum[2] == 0 && g_csums_done == 1);
    EXPECT(transmit(4, 100, 1) == 0 && S.sent_csum[3] == 0);

    static const struct { uint32_t w0, w3; bool verified; } rx[] = {
        { 0xC000, 0x002D0000, true },         /* IPv4, TCP, both right */
        { 0xC000, 0x00130000, true },         /* IPv6, UDP, right */
        { 0xC000, 0x002C0000, false },        /* TCP, wrong */
        { 0x4000C000, 0x002D0000, false },    /* not looked at */
        { 0xC000, 0x006D0000, false },        /* a fragment */
        { 0xC000, 0x00290000, false },        /* neither TCP nor UDP */
    };
    uint8_t f[100] = { 0 };
    for (unsigned i = 0; i < sizeof(rx) / sizeof(rx[0]); i++) {
        EXPECT(sim_receive_part(0, f, 100, rx[i].w0, 0, rx[i].w3));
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

static void works_again(void)
{
    unsigned sent = S.nsent, received = g_received;
    EXPECT(S.enables == 2 && !S.imask);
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
    works_again();
    teardown();
}

/* A queue the device stopped: the interrupt stays off until the worker has restarted the device, and says why. */
static void test_queue_error(void)
{
    setup();
    EXPECT(probe() == 0);
    txq()[80] = 1;
    put32(txq() + 84, 0x80000002);
    raise_event(2);
    deliver_irqs();
    EXPECT(S.imask && get32(shared(696)) == 0);
    EXPECT(!run_worker(1));
    EXPECT(logged("eth1: the device stopped the transmit queue, error 0x80000002"));
    EXPECT(!logged("the receive queue"));
    EXPECT(logged("eth1: queue error; restarting the device"));
    works_again();
    teardown();
}

/* Completions no working device sends: nothing is delivered or freed by them, and the device is restarted. */
static void test_bad_completions(void)
{
    for (unsigned k = 0; k < 4; k++) {
        setup();
        EXPECT(probe() == 0);
        if (k == 0)
            rx_complete(0xC000 | 256, 100, 0);              /* past ring 1's end */
        else if (k == 1)
            rx_complete(0xC000 | 1 << 16 | 32, 100, 0);     /* past ring 2's */
        else if (k == 2)
            tx_complete(0);                                 /* nothing was sent */
        else {
            S.hung = true;
            EXPECT(transmit(1, 100, 1) == 0);
            tx_complete(5);                                 /* not the oldest */
        }
        raise_irq();
        deliver_irqs();
        EXPECT(g_received == 0 && S.imask);
        EXPECT(!run_worker(1));
        EXPECT(logged("a completion out of place; restarting the device"));
        works_again();
        teardown();
    }
}

/* A device that will not start again is left alone: one line, and remove still ends cleanly. */
static void test_no_restart(void)
{
    setup();
    EXPECT(probe() == 0);
    S.refuse = 7;
    raise_event(1);
    deliver_irqs();
    EXPECT(!run_worker(100));
    EXPECT(logged("the device refused to start again (0x7)"));
    EXPECT(S.enables == 1 && S.resets == 2);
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
    EXPECT(!run_worker(200));
    EXPECT(logged("link down"));
    EXPECT(!logged("restarting"));
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    g_driver->remove(&g_pdev);
    EXPECT(g_dma_retained && g_dma_live == 1 + 18 + 8);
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
    vmxnet3_module_shutdown();
}

/* The link taken away and back, with the device's word for it and without. */
static void test_link(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(g_carrier);   /* registered with the link it has, so DHCP starts at once */
    unsigned reads = S.links_read;
    S.link = false;
    raise_event(4);
    deliver_irqs();
    EXPECT(!run_worker(1));
    EXPECT(S.links_read == reads + 1);
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    EXPECT(g_mbufs == 0);
    S.link = true;
    S.speed = 1000;
    EXPECT(!run_worker(5));
    EXPECT(!logged("1000 Mb/s\n") || S.links_read == reads + 1);
    EXPECT(!run_worker(10));
    EXPECT(logged("eth1: link up, 1000 Mb/s"));
    EXPECT(g_carrier);
    EXPECT(transmit(1, 100, 1) == 0 && S.nsent == 1);
    teardown();
}

/* No link at boot: probe waits a second, then registers anyway. */
static void test_no_link(void)
{
    setup();
    S.link = false;
    g_slept_ns = 0;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 1000000000ull && g_slept_ns < 1500000000ull);
    EXPECT(logged("eth1: link down"));
    EXPECT(!g_carrier);
    teardown();
}

/* What comes in while the interrupt is masked raises it once it is unmasked; an MSI that never comes costs a pass. */
static void test_no_lost_interrupt(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(receive(1, 100));
    EXPECT(S.msi_pending && S.imask);
    EXPECT(receive(2, 100));
    deliver_irqs();
    EXPECT(g_received == 2 && !S.imask);
    S.imask = true;
    EXPECT(receive(3, 100));
    EXPECT(!S.msi_pending);
    sim_wr32(NULL, 0, 0);
    deliver_irqs();
    EXPECT(g_received == 3);
    EXPECT(receive(4, 100));
    S.msi_pending = false;   /* lost, with the interrupt masked */
    EXPECT(!run_worker(1));
    EXPECT(g_received == 4);
    teardown();
}

/* What probe refuses, and that it then holds nothing. */
static void test_probe_failures(void)
{
    setup();
    S.revisions = 0x8;   /* a device that no longer offers what this driver knows: not touched */
    EXPECT(probe() == -ENODEV);
    EXPECT(S.writes == 0);
    EXPECT(logged("unknown device revision (0x8, UPT 0x1)"));
    check_nothing_held();
    vmxnet3_module_shutdown();

    setup();
    S.gone = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    vmxnet3_module_shutdown();

    for (unsigned bar = 1; bar <= 2; bar++) {
        setup();
        S.maps_refused = bar;
        EXPECT(probe() == -EIO);
        EXPECT(S.writes == 0);
        check_nothing_held();
        vmxnet3_module_shutdown();
    }

    setup();
    memset(S.mac, 0, 6);
    EXPECT(probe() == -ENODEV);
    EXPECT(logged("no station address"));
    check_nothing_held();
    vmxnet3_module_shutdown();

    setup();
    g_no_msi = true;
    EXPECT(probe() == -ENODEV);
    check_nothing_held();
    vmxnet3_module_shutdown();

    setup();
    S.refuse = 1;
    EXPECT(probe() == -EIO);
    EXPECT(logged("the device refused to start (0x1)"));
    check_nothing_held();
    vmxnet3_module_shutdown();

    setup();
    g_register_rc = -EEXIST;
    EXPECT(probe() == -EEXIST);
    EXPECT(!S.active);
    check_nothing_held();
    vmxnet3_module_shutdown();

    for (long k = 1; k <= 1 + 18 + 8; k++) {
        setup();
        g_alloc_fail_at = k;
        EXPECT(probe() == -ENOMEM);
        check_nothing_held();
        vmxnet3_module_shutdown();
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
        { "up", test_up },
        { "ring-wrap", test_ring_wrap },
        { "rx-burst", test_rx_burst },
        { "rx-bad", test_rx_bad },
        { "rx-skipped", test_rx_skipped },
        { "rx-heads", test_rx_heads },
        { "checksums", test_checksums },
        { "tx-full", test_tx_full },
        { "tx-hang", test_tx_hang },
        { "queue-error", test_queue_error },
        { "bad-completions", test_bad_completions },
        { "no-restart", test_no_restart },
        { "gone", test_gone },
        { "link", test_link },
        { "no-link", test_no_link },
        { "no-lost-interrupt", test_no_lost_interrupt },
        { "probe-failures", test_probe_failures },
        { "no-worker", test_no_worker },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
