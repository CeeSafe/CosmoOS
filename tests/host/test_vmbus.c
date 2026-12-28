/*
 * test_vmbus.c - VMBus with its disks and network adapters (drivers/vmbus/)
 * against a simulated Hyper-V: the hypercalls, the synthetic interrupt
 * controller's pages, the channel messages, the rings, a SCSI controller and a
 * network adapter. Neither QEMU's emulation nor a CI runner has a Hyper-V, so
 * this is where the drivers run without one.
 *
 * Both files are under test whole and unchanged. The host is written from the
 * descriptions the drivers are written from (FreeBSD's sys/dev/hyperv, BSD-2)
 * and is strict: a page number outside what the driver allocated, a message
 * too short for the real host, a ring overwritten, a piece of the receive
 * buffer given back twice or a slot reused while the host has it is a failure.
 * It does its work, and interrupts, only while the driver sleeps or the test
 * says so (host_run): what a driver may not assume is that an answer has come.
 */

#include "harness.h"

#include <kernel/blk.h>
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
#include <kernel/vmm.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void vmbus_init(void);

#define PG 4096u

/* ---- the kernel's services ---- */

static long g_mbufs;
static long g_alloc_fail_at, g_allocs;   /* the nth allocation of either kind fails (0: none) */
static uint64_t g_now;
static char g_log[65536];
static size_t g_log_len;

#define DMA_MAX 256
static struct { uint8_t *va; size_t size; uint64_t pa; } g_dma[DMA_MAX];
static unsigned g_ndma;
static uint64_t g_pa_next;
static void *g_heap[256];
static unsigned g_nheap;

static bool alloc_fails(void) { return g_alloc_fail_at != 0 && ++g_allocs == g_alloc_fail_at; }

void *kzalloc(size_t size)
{
    if (alloc_fails())
        return NULL;
    EXPECT(g_nheap < 256);
    return g_heap[g_nheap++] = calloc(1, size);
}
void kfree(void *p)
{
    for (unsigned i = 0; i < g_nheap; i++)
        if (g_heap[i] == p) {
            g_heap[i] = NULL;
            free(p);
            return;
        }
    EXPECT(p == NULL);
}
void *dma_alloc(struct device *dev, size_t size, dma_addr_t *out, unsigned flags)
{
    EXPECT(dev == NULL && flags == 1 && size % PG == 0);
    if (alloc_fails())
        return NULL;
    if (g_ndma == DMA_MAX) { fprintf(stderr, "%s", g_log); abort(); }
    g_dma[g_ndma].va = aligned_alloc(PG, size);
    memset(g_dma[g_ndma].va, 0, size);
    g_dma[g_ndma].size = size;
    g_dma[g_ndma].pa = g_pa_next;
    *out = g_pa_next;
    g_pa_next += size + 16 * PG;   /* a gap, so a wrong page number names nothing */
    return g_dma[g_ndma++].va;
}
void dma_free(struct device *dev, size_t size, void *va, dma_addr_t pa)
{
    (void)dev;
    for (unsigned i = 0; i < g_ndma; i++)
        if (g_dma[i].va == va) {
            EXPECT(g_dma[i].size == size && g_dma[i].pa == pa);
            free(va);
            g_dma[i].va = NULL;
            g_dma[i].size = 0;
            return;
        }
    EXPECT(!"dma_free of what was not allocated");
}

static void host_run(void);
static void keep_line(int level, const char *line)
{
    size_t n = strlen(line);
    (void)level;
    if (g_log_len + n + 2 < sizeof(g_log)) {
        memcpy(g_log + g_log_len, line, n);
        g_log_len += n;
        g_log[g_log_len++] = '\n';
        g_log[g_log_len] = '\0';
    }
}
static bool logged(const char *what) { return strstr(g_log, what) != NULL; }

uint64_t clock_now_ns(void) { return g_now; }
void thread_sleep_ns(uint64_t ns)
{
    g_now += ns;
    host_run();
}
static struct percpu g_cpu0;
struct percpu *arch_percpu_get(void) { return &g_cpu0; }
cpumask_t thread_pin_self(void) { return 0xF; }
void thread_set_affinity_self(cpumask_t a) { EXPECT(a == 0xF); }

static interrupt_handler_fn g_handler;
static void *g_handler_arg;
int irq_request_msi(interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu, uint32_t devid, struct irq_msi_msg *msg)
{
    (void)name; (void)cpu; (void)devid; (void)msg;
    g_handler = fn;
    g_handler_arg = arg;
    return 0x55;
}

struct mbuf *m_getcl(void)
{
    if (alloc_fails())
        return NULL;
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

/* ---- the network stack's side ---- */

static struct netif *g_nifs[4], g_taken;
static unsigned g_nnifs;
static uint8_t g_rx[4096][1700];
static uint32_t g_rx_len[4096];
static unsigned g_nrx;
static bool g_eth0_taken;
static int g_register_rc;

struct netif *netif_find(const char *name)
{
    if (g_eth0_taken && strcmp(name, "eth0") == 0)
        return &g_taken;
    for (unsigned i = 0; i < g_nnifs; i++)
        if (strcmp(g_nifs[i]->name, name) == 0)
            return g_nifs[i];
    return NULL;
}
void kobject_put(struct kobject *o) { (void)o; }
int netif_register(struct netif *nif)
{
    EXPECT(nif->ops != NULL && nif->ops->transmit != NULL && nif->ops->release != NULL && nif->mtu == 1500);
    EXPECT(nif->flags == NETIF_AUTOCONF && nif->caps == 0 && g_nnifs < 4);
    if (g_register_rc == 0)
        g_nifs[g_nnifs++] = nif;
    return g_register_rc;
}
void netif_set_up(struct netif *nif, bool up) { EXPECT(up && nif == g_nifs[g_nnifs - 1]); }
void netif_rx(struct netif *nif, struct mbuf *m)
{
    EXPECT(g_nnifs > 0 && nif == g_nifs[0] && m->next == NULL && m->len == m->pkt.len && m->len <= 1600);
    memcpy(g_rx[g_nrx % 4096], m->data, m->len);
    g_rx_len[g_nrx++ % 4096] = m->len;
    m_freem(m);
}

/* ---- the block layer's side ---- */

static struct blkdev *g_disks[8];
static unsigned g_ndisks;
int blk_register(struct blkdev *bd, const char *prefix)
{
    EXPECT(g_ndisks < 8 && strcmp(prefix, "sd") == 0);
    snprintf(bd->name, sizeof(bd->name), "sd%c", 'a' + (int)g_ndisks);
    g_disks[g_ndisks++] = bd;
    return 0;
}
static int g_bio_status;
static bool g_bio_done;
void bio_complete(struct bio *b, int status)
{
    (void)b;
    g_bio_status = status;
    g_bio_done = true;
}
static int blk_do(struct blkdev *bd, uint64_t sector, uint32_t n, void *buf, enum bio_dir dir)
{
    struct bio b;
    memset(&b, 0, sizeof(b));
    b.dev = bd;
    b.sector = sector;
    b.nsectors = n;
    b.dir = dir;
    b.buf = buf;
    g_bio_done = false;
    int rc = bd->ops->submit(bd, &b);
    if (rc)
        return rc;
    for (unsigned i = 0; i < 1000 && !g_bio_done; i++)
        host_run();
    EXPECT(g_bio_done);
    return g_bio_status;
}
int blk_read(struct blkdev *bd, uint64_t s, uint32_t n, void *buf) { return blk_do(bd, s, n, buf, BIO_READ); }
int blk_write(struct blkdev *bd, uint64_t s, uint32_t n, const void *buf) { return blk_do(bd, s, n, (void *)(uintptr_t)buf, BIO_WRITE); }
int blk_flush(struct blkdev *bd) { return blk_do(bd, 0, 0, NULL, BIO_FLUSH); }

/* ---- the host ---- */

static uint32_t get32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t get16(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint64_t get64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void put16(void *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(void *p, uint64_t v) { memcpy(p, &v, 8); }

static uint32_t g_rng;
static uint32_t rnd(uint32_t n)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)g_rng * n) >> 32);
}

/* The host's address of `len` bytes at physical `pa`: a failure outside what the driver allocated. */
static uint8_t *phys(uint64_t pa, size_t len)
{
    for (unsigned i = 0; i < g_ndma; i++)
        if (g_dma[i].va != NULL && pa >= g_dma[i].pa && pa + len <= g_dma[i].pa + g_dma[i].size)
            return g_dma[i].va + (pa - g_dma[i].pa);
    EXPECT(!"the host was given an address the driver does not own");
    abort();
}

enum { DISK = 1, NET = 2 };
#define SECTIONS 606u   /* of 1728 bytes, in 1 MiB, as a real host answers */
#define SECTION 1728u

struct chan {
    unsigned kind, relid, connection;
    bool open, signalled;
    unsigned signals;              /* how often the guest signalled it */
    uint32_t ring_gpadl, down;
    /* the network adapter's */
    uint32_t version, ndis_minor, rx_gpadl;
    bool configured, filter_set;
    uint32_t filter;
    uint8_t held[SECTIONS];        /* the piece is the guest's until it answers */
    uint64_t packets[4096];        /* packet n (its id is n + 1) holds pieces first .. first + count - 1; 0: answered */
    unsigned npackets;
    uint8_t sent[256][1700];
    uint32_t sent_len[256];
    unsigned nsent;
};

struct gpadl { uint32_t handle, relid, count, have; uint64_t pfn[512]; };

static struct {
    bool present;                  /* a Hyper-V at all */
    uint64_t msr[256];
    struct chan ch[4];
    unsigned nch;
    struct gpadl gpadl[16];
    unsigned ngpadl;
    uint8_t msg[64][240];
    uint32_t msg_len[64];
    unsigned msg_head, msg_tail;
    uint32_t vmbus_max;            /* the newest protocol taken */
    uint32_t nvs_max;
    bool contacted;
    /* faults */
    bool paused;                   /* reads no channel's ring */
    bool refuse_gpadl_net, refuse_open, refuse_buffer;
    uint32_t sections;             /* what the receive buffer's answer says */
    uint32_t fail_oid;
    bool silent_rndis;
    int late;                      /* 1: an RNDIS answer is held back; 2: one is, and comes just before the next */
    uint8_t held_back[128];
    uint32_t held_len;
    bool answer_first;             /* an RNDIS answer before the request's completion */
    bool media_down;
    uint8_t disk[4 << 20], cd[1 << 20];
    unsigned flushes;
    bool short_read;
    unsigned posts_busy;           /* HvPostMessage says "no buffers" this many times */
} H;

static uint8_t g_hypercall_page[PG];
uint64_t hv_hypercall_page(void) { return (uint64_t)(uintptr_t)g_hypercall_page; }
struct vm_space kernel_space;
bool arch_mmu_query(const struct arch_mmu_context *ctx, vaddr_t va, paddr_t *pa, vm_prot_t *prot, vm_cache_t *cache, size_t *size)
{
    (void)ctx; (void)prot; (void)cache; (void)size;
    EXPECT(va == (vaddr_t)(uintptr_t)g_hypercall_page);
    *pa = 0x7000;
    return true;
}
void hv_cpuid(uint32_t leaf, uint32_t *r)
{
    memset(r, 0, 16);
    if (leaf == 1)
        r[2] = H.present ? 1u << 31 : 0;
    else if (leaf == 0x40000000) {
        r[0] = 0x4000000B;
        memcpy(&r[1], "Microsoft Hv", 12);
    } else if (leaf == 0x40000001)
        r[0] = 0x31237648;
    else if (leaf == 0x40000003)
        r[0] = 0xffff;
}
uint64_t hv_rdmsr(uint32_t msr) { return H.msr[msr - 0x40000000]; }
static uint8_t *simp(void) { return phys(H.msr[0x83] & ~0xfffull, PG) + 2 * 256; }

static void next_message(void)
{
    uint8_t *slot = simp();
    if (get32(slot) != 0 || H.msg_head == H.msg_tail)
        return;
    memset(slot, 0, 256);
    slot[4] = (uint8_t)H.msg_len[H.msg_head % 64];
    memcpy(slot + 16, H.msg[H.msg_head % 64], 240);
    H.msg_head++;
    slot[5] = H.msg_head != H.msg_tail;
    put32(slot, 1);
}
void hv_wrmsr(uint32_t msr, uint64_t v)
{
    EXPECT(msr - 0x40000000 < 256);
    H.msr[msr - 0x40000000] = v;
    if (msr == 0x40000084)
        next_message();
}
static void post(const uint8_t *m, uint32_t len)
{
    EXPECT(H.msg_tail - H.msg_head < 64 && len <= 240);
    memset(H.msg[H.msg_tail % 64], 0, 240);
    memcpy(H.msg[H.msg_tail % 64], m, len);
    H.msg_len[H.msg_tail++ % 64] = len;
}

static struct chan *by_relid(uint32_t relid)
{
    for (unsigned i = 0; i < H.nch; i++)
        if (H.ch[i].relid == relid)
            return &H.ch[i];
    EXPECT(!"a channel that was not offered");
    abort();
}
static struct gpadl *by_handle(uint32_t handle)
{
    for (unsigned i = 0; i < H.ngpadl; i++)
        if (H.gpadl[i].handle == handle)
            return &H.gpadl[i];
    EXPECT(!"a GPADL that was not made");
    abort();
}

static void guest_message(const uint8_t *m, uint32_t len)
{
    uint8_t r[240] = { 0 };
    uint32_t kind = get32(m);
    switch (kind) {
    case 14:   /* INITIATE_CONTACT */
        EXPECT(len == 40 && m[16] == 2);
        put32(r, 15);
        r[8] = get32(m + 8) <= H.vmbus_max;
        put32(r + 12, 0x77);
        H.contacted = r[8];
        post(r, 16);
        break;
    case 3: {  /* REQUESTOFFERS */
        static const uint8_t scsi[16] = { 0xd9, 0x63, 0x61, 0xba, 0xa1, 0x04, 0x29, 0x4d, 0xb6, 0x05, 0x72, 0xe2, 0xff, 0xb1, 0xdc, 0x7f };
        static const uint8_t net[16] = { 0x63, 0x51, 0x61, 0xf8, 0x3e, 0xdf, 0xc5, 0x46, 0x91, 0x3f, 0xf2, 0xd2, 0xf9, 0x65, 0xed, 0x0e };
        EXPECT(H.contacted);
        for (unsigned i = 0; i < H.nch; i++) {
            memset(r, 0, sizeof(r));
            put32(r, 1);
            memcpy(r + 8, H.ch[i].kind == DISK ? scsi : net, 16);
            r[24] = (uint8_t)i;
            put32(r + 184, H.ch[i].relid);
            put32(r + 192, H.ch[i].connection);
            post(r, 196);
        }
        memset(r, 0, sizeof(r));
        put32(r, 4);
        post(r, 8);
        break;
    }
    case 8: {  /* GPADL_HEADER */
        struct gpadl *g = &H.gpadl[H.ngpadl++];
        EXPECT(H.ngpadl <= 16);
        g->relid = get32(m + 8);
        g->handle = get32(m + 12);
        (void)by_relid(g->relid);
        g->count = (get16(m + 16) - 8u) / 8;
        EXPECT(get16(m + 18) == 1 && get32(m + 20) == g->count * PG && get32(m + 24) == 0 && g->count <= 512);
        g->have = 0;
        for (uint32_t at = 28; at + 8 <= len; at += 8)
            g->pfn[g->have++] = get64(m + at);
        EXPECT(g->have == (g->count < 26 ? g->count : 26));
        break;
    }
    case 9: {  /* GPADL_BODY */
        struct gpadl *g = by_handle(get32(m + 12));
        EXPECT(g == &H.gpadl[H.ngpadl - 1] && g->have < g->count && get32(m + 8) == 1 + (g->have - 26) / 28);
        for (uint32_t at = 16; at + 8 <= len; at += 8)
            g->pfn[g->have++] = get64(m + at);
        EXPECT(g->have <= g->count);
        break;
    }
    case 5: {  /* OPENCHANNEL */
        struct chan *c = by_relid(get32(m + 8));
        struct gpadl *g = by_handle(get32(m + 16));
        EXPECT(len == 148 && !c->open && g->relid == c->relid && g->have == g->count && get32(m + 24) == g->count / 2);
        c->ring_gpadl = g->handle;
        c->down = get32(m + 24);
        c->open = !(H.refuse_open && c->kind == NET);
        put32(r, 6);
        put32(r + 8, c->relid);
        put32(r + 12, get32(m + 12));
        put32(r + 16, c->open ? 0 : 0xC000009A);
        post(r, 20);
        break;
    }
    default:
        EXPECT(!"a message the host does not know");
    }
    if (kind == 8 || kind == 9) {
        struct gpadl *g = &H.gpadl[H.ngpadl - 1];
        if (g->have == g->count) {
            for (uint32_t i = 0; i < g->count; i++)
                (void)phys(g->pfn[i] << 12, PG);
            put32(r, 10);
            put32(r + 8, g->relid);
            put32(r + 12, g->handle);
            put32(r + 16, H.refuse_gpadl_net && g->count == 256 ? 0xC000009A : 0);
            post(r, 20);
        }
    }
}

uint64_t hv_hypercall(uint64_t control, uint64_t input, uint64_t output)
{
    EXPECT((H.msr[1] & 1) != 0 && output == 0);
    if (control == 0x5C) {
        if (H.posts_busy > 0) {
            H.posts_busy--;
            return 0x13;
        }
        const uint8_t *p = phys(input, 256);
        EXPECT(get32(p) == (H.contacted ? 0x77u : 4u) && get32(p + 8) == 1 && get32(p + 12) <= 240);
        guest_message(p + 16, get32(p + 12));
        return 0;
    }
    EXPECT(control == (0x5D | 1u << 16));
    for (unsigned i = 0; i < H.nch; i++)
        if (H.ch[i].connection == input) {
            H.ch[i].signalled = true;
            H.ch[i].signals++;
            return 0;
        }
    EXPECT(!"a signal on no channel");
    return 1;
}

/* ---- rings, by the pages the guest named ---- */

static uint8_t *ring_page(struct chan *c, unsigned page) { return phys(by_handle(c->ring_gpadl)->pfn[page] << 12, PG); }
static uint8_t *ring_byte(struct chan *c, bool to_guest, uint32_t at)
{
    return ring_page(c, (to_guest ? c->down : 0) + 1 + at / PG) + at % PG;
}
static uint32_t ring_size(struct chan *c) { return (c->down - 1) * PG; }

/* One packet to the guest; false when its ring is full. */
static bool to_guest(struct chan *c, uint16_t type, uint16_t flags, uint64_t id, const uint8_t *body, uint32_t offset, uint32_t len)
{
    uint8_t p[8192] = { 0 };
    uint32_t total = (offset + len + 7) & ~7u, size = ring_size(c);
    uint8_t *h = ring_page(c, c->down);
    uint32_t w = get32(h), r = get32(h + 4), room = w >= r ? size - (w - r) : r - w;
    EXPECT(total + 8 <= sizeof(p) && w < size && r < size);
    if (total + 8 >= room)
        return false;
    put16(p, type);
    put16(p + 2, (uint16_t)(offset / 8));
    put16(p + 4, (uint16_t)(total / 8));
    put16(p + 6, flags);
    put64(p + 8, id);
    memcpy(p + 16, body, offset - 16 + len);
    put64(p + total, (uint64_t)w << 32);
    for (uint32_t i = 0; i < total + 8; i++)
        *ring_byte(c, true, (w + i) % size) = p[i];
    put32(h, (w + total + 8) % size);
    uint8_t *flags_page = phys(H.msr[0x82] & ~0xfffull, PG) + 2 * 256;
    flags_page[c->relid / 8] |= (uint8_t)(1u << (c->relid % 8));
    return true;
}

static void completion(struct chan *c, uint64_t id, const uint8_t *body, uint32_t len) { EXPECT(to_guest(c, 11, 0, id, body, 16, len)); }

/* ---- the SCSI controller ---- */

static void scsi(struct chan *c, uint64_t id, const uint8_t *v, uint64_t pa, uint32_t bytes)
{
    uint8_t a[64];
    memcpy(a, v, 64);
    uint32_t op = get32(v);
    put32(a, 1);
    put32(a + 8, 0);
    if (op == 9)
        put32(a + 8, get16(v + 12) == 0x0602 ? 0xC0000001 : 0);
    if (op == 3) {
        const uint8_t *cdb = v + 28;
        uint8_t lun = v[19], data[65536];
        uint8_t *medium = lun == 0 ? H.disk : lun == 1 ? H.cd : NULL;
        uint32_t block = lun == 0 ? 512 : 2048, blocks = lun == 0 ? sizeof(H.disk) / 512 : sizeof(H.cd) / 2048;
        uint32_t n = 0;
        bool ok = medium != NULL;
        memset(data, 0, sizeof(data));
        if (ok && cdb[0] == 0x12) {
            data[0] = lun == 0 ? 0 : 5;
            n = 36;
        } else if (ok && cdb[0] == 0x25) {
            uint32_t last = blocks - 1;
            for (int i = 0; i < 4; i++) {
                data[i] = (uint8_t)(last >> (24 - 8 * i));
                data[4 + i] = (uint8_t)(block >> (24 - 8 * i));
            }
            n = 8;
        } else if (ok && (cdb[0] == 0x28 || cdb[0] == 0x2A)) {
            uint32_t lba = (uint32_t)cdb[2] << 24 | (uint32_t)cdb[3] << 16 | (uint32_t)cdb[4] << 8 | cdb[5];
            n = ((uint32_t)cdb[7] << 8 | cdb[8]) * block;
            EXPECT(n == bytes && (uint64_t)lba * block + n <= (uint64_t)blocks * block);
            if (cdb[0] == 0x28)
                memcpy(data, medium + (size_t)lba * block, n);
            else
                memcpy(medium + (size_t)lba * block, phys(pa, n), n);
        } else if (ok && cdb[0] == 0x35)
            H.flushes++;
        else
            ok = false;
        a[14] = ok ? 0x01 : 0x04;
        a[15] = ok ? 0 : 2;
        if (ok && cdb[0] != 0x2A && n > 0) {
            if (H.short_read && cdb[0] == 0x28) {
                n -= 512;
                a[14] = 0x12;
            }
            memcpy(phys(pa, n), data, n);
        }
        put32(a + 24, n);
    }
    completion(c, id, a, 64);
}

/* ---- the network adapter ---- */

static uint8_t *section(struct chan *c, unsigned i) { return phys(by_handle(c->rx_gpadl)->pfn[0] << 12, 1 << 20) + i * SECTION; }

/* Takes `n` free pieces in a row, or -1. */
static int take(struct chan *c, unsigned n)
{
    for (unsigned i = 0; i + n <= SECTIONS; i++) {
        unsigned k = 0;
        while (k < n && !c->held[i + k])
            k++;
        if (k == n) {
            memset(c->held + i, 1, n);
            return (int)i;
        }
        i += k;
    }
    return -1;
}

/* A packet that names `n` pieces from `first`, of the lengths given. */
static bool pieces(struct chan *c, unsigned first, unsigned n, const uint32_t *len, uint32_t mtype)
{
    uint8_t body[4200] = { 0 };
    put16(body, 0xcafe);
    put32(body + 4, n);
    for (unsigned i = 0; i < n; i++) {
        put32(body + 8 + 8 * i, len[i]);
        put32(body + 12 + 8 * i, (first + i) * SECTION);
    }
    put32(body + 8 + 8 * n, 107);
    put32(body + 12 + 8 * n, mtype);
    EXPECT(c->npackets < 4096);
    c->packets[c->npackets++] = (uint64_t)n << 32 | first;
    if (to_guest(c, 7, 1, c->npackets, body, 24 + 8 * n, 40))
        return true;
    c->packets[--c->npackets] = 0;
    memset(c->held + first, 0, n);
    return false;
}

static void rndis_answer(struct chan *c, const uint8_t *m, uint32_t len)
{
    int s = take(c, 1);
    EXPECT(s >= 0);
    memcpy(section(c, (unsigned)s), m, len);
    EXPECT(pieces(c, (unsigned)s, 1, &len, 1));
}

static void rndis_control(struct chan *c, const uint8_t *m, uint32_t len)
{
    uint8_t a[128] = { 0 };
    uint32_t kind = get32(m), alen = 16;
    EXPECT(get32(m + 4) == len && get32(m + 8) != 0);
    put32(a, kind | 0x80000000u);
    put32(a + 8, get32(m + 8));
    if (H.silent_rndis)
        return;
    if (kind == 2) {
        EXPECT(len == 24 && get32(m + 12) == 1 && get32(m + 16) == 0 && get32(m + 20) >= 1558);
        put32(a + 16, 1);
        put32(a + 32, 8);
        put32(a + 36, 0x4000);
        alen = 52;
    } else if (kind == 4) {
        uint32_t oid = get32(m + 12), n = 4;
        uint8_t v[8] = { 0 };
        EXPECT(len == 28 && get32(m + 16) == 0);
        if (get32(m + 20) != 20)
            put32(a + 12, 0xC0010015);   /* the real host's quirk */
        if (oid == 0x01010101) {
            static const uint8_t mac[6] = { 0x00, 0x15, 0x5d, 0x01, 0x02, 0x03 };
            memcpy(v, mac, 6);
            n = 6;
        } else if (oid == 0x00010114)
            put32(v, H.media_down);
        else if (oid == 0x00010107)
            put32(v, 100000000);
        else
            put32(a + 12, 0xC00000BB);
        put32(a + 16, n);
        put32(a + 20, 16);
        memcpy(a + 24, v, n);
        alen = 24 + n;
        if (oid == H.fail_oid)
            put32(a + 12, 0xC0000001);
    } else if (kind == 5) {
        EXPECT(len == 32 && get32(m + 12) == 0x0001010E && get32(m + 16) == 4 && get32(m + 20) == 20);
        c->filter = get32(m + 28);
        c->filter_set = true;
        if (H.fail_oid == 0x0001010E)
            put32(a + 12, 0xC0000001);
    } else
        EXPECT(!"an RNDIS request the host does not know");
    put32(a + 4, alen);
    if (H.late == 1) {
        memcpy(H.held_back, a, alen);
        H.held_len = alen;
        H.late = 2;
        return;
    }
    if (H.late == 2) {
        H.late = 0;
        rndis_answer(c, H.held_back, H.held_len);
    }
    rndis_answer(c, a, alen);
}

static void nvs_inband(struct chan *c, uint64_t id, uint16_t flags, const uint8_t *m, uint32_t len)
{
    uint8_t a[40] = { 0 };
    EXPECT(len >= 32);   /* the real host never answers a shorter one */
    switch (get32(m)) {
    case 1:
        EXPECT((flags & 1) != 0 && get32(m + 4) == get32(m + 8));
        put32(a, 2);
        if (get32(m + 4) <= H.nvs_max) {
            c->version = get32(m + 4);
            put32(a + 12, 1);
        } else
            put32(a + 12, 2);
        completion(c, id, a, 40);
        break;
    case 125:
        EXPECT((flags & 1) == 0 && c->version != 0 && get32(m + 4) == 1514 && get64(m + 12) == 0);
        c->configured = true;
        break;
    case 100:
        EXPECT((flags & 1) == 0 && c->configured && get32(m + 4) == 6);
        c->ndis_minor = get32(m + 8);
        break;
    case 101:
        EXPECT((flags & 1) != 0 && c->ndis_minor != 0 && get16(m + 8) == 0xcafe && by_handle(get32(m + 4))->count == 256);
        c->rx_gpadl = get32(m + 4);
        put32(a, 102);
        put32(a + 4, H.refuse_buffer ? 2 : 1);
        put32(a + 8, H.sections == 0 ? 2 : 1);
        put32(a + 16, SECTION);
        put32(a + 20, H.sections);
        put32(a + 24, H.sections * SECTION);
        completion(c, id, a, 40);
        break;
    default:
        EXPECT(!"an NVS message the host does not know");
    }
}

static void nvs_direct(struct chan *c, uint64_t id, const uint8_t *m, uint64_t pa, uint32_t bytes)
{
    uint8_t a[40] = { 0 };
    const uint8_t *r = phys(pa, bytes);
    EXPECT(get32(m) == 107 && get32(m + 8) == 0xffffffffu && get32(m + 12) == 0 && c->rx_gpadl != 0);
    EXPECT((pa & 0xfff) + bytes <= PG);
    put32(a, 108);
    put32(a + 4, 1);
    if (get32(m + 4) == 1) {
        uint8_t copy[256];
        EXPECT(bytes <= sizeof(copy));
        memcpy(copy, r, bytes);
        if (H.answer_first)
            rndis_control(c, copy, bytes);
        completion(c, id, a, 40);
        if (!H.answer_first)
            rndis_control(c, copy, bytes);
        return;
    }
    EXPECT(get32(r) == 1 && get32(r + 4) == bytes && get32(r + 8) == 36 && get32(r + 12) == bytes - 44);
    for (unsigned i = 16; i < 44; i++)
        EXPECT(r[i] == 0);
    memcpy(c->sent[c->nsent % 256], r + 44, bytes - 44);
    c->sent_len[c->nsent++ % 256] = bytes - 44;
    completion(c, id, a, 40);
}

static void answered(struct chan *c, uint64_t id, const uint8_t *m, uint32_t len)
{
    EXPECT(len == 40 && get32(m) == 108 && get32(m + 4) == 1 && id >= 1 && id <= c->npackets && c->packets[id - 1] != 0);
    uint32_t first = (uint32_t)c->packets[id - 1], n = (uint32_t)(c->packets[id - 1] >> 32);
    for (unsigned i = 0; i < n; i++) {
        EXPECT(c->held[first + i]);
        c->held[first + i] = 0;
        memset(section(c, first + i), 0xEE, SECTION);   /* the host's again: a late read would show */
    }
    c->packets[id - 1] = 0;
}

static void from_guest(struct chan *c)
{
    uint8_t *h = ring_page(c, 0);
    uint32_t size = ring_size(c), r = get32(h + 4);
    while (get32(h) != r) {
        uint8_t p[512];
        for (unsigned i = 0; i < 16; i++)
            p[i] = *ring_byte(c, false, (r + i) % size);
        uint32_t offset = get16(p + 2) * 8u, total = get16(p + 4) * 8u;
        EXPECT(total <= sizeof(p) - 8 && offset >= 16 && offset < total);
        for (unsigned i = 0; i < total + 8; i++)
            p[i] = *ring_byte(c, false, (r + i) % size);
        EXPECT(get64(p + total) == (uint64_t)r << 32);
        uint16_t type = get16(p), flags = get16(p + 6);
        uint64_t id = get64(p + 8);
        r = (r + total + 8) % size;
        put32(h + 4, r);
        if (type == 11) {
            EXPECT(c->kind == NET);
            answered(c, id, p + offset, total - offset);
        } else if (type == 6 && c->kind == NET)
            nvs_inband(c, id, flags, p + offset, total - offset);
        else if (type == 6)
            scsi(c, id, p + offset, 0, 0);
        else {
            EXPECT(type == 9 && flags == 1 && get32(p + 20) == 1);
            uint32_t bytes = get32(p + 24), at = get32(p + 28), n = (offset - 32) / 8;
            EXPECT(n == (at + bytes + PG - 1) / PG);
            for (uint32_t i = 1; i < n; i++)
                EXPECT(get64(p + 32 + 8 * i) == get64(p + 32) + i);
            if (c->kind == NET)
                nvs_direct(c, id, p + offset, (get64(p + 32) << 12) + at, bytes);
            else
                scsi(c, id, p + offset, (get64(p + 32) << 12) + at, bytes);
        }
    }
}

static void interrupt_guest(void)
{
    if (g_handler != NULL && (H.msr[0x92] & (1u << 16)) == 0) {
        EXPECT((H.msr[0x92] & 0xff) == 0x55 && (H.msr[0x80] & 1) != 0);
        g_handler(0x55, NULL, g_handler_arg);
    }
}

static void host_run(void)
{
    if (!H.present || (H.msr[0x83] & 1) == 0)
        return;
    next_message();
    for (unsigned i = 0; i < H.nch && !H.paused; i++)
        if (H.ch[i].open && H.ch[i].signalled) {
            H.ch[i].signalled = false;
            from_guest(&H.ch[i]);
        }
    interrupt_guest();
}

/* ---- the tests ---- */

static void reset(void)
{
    for (unsigned i = 0; i < g_ndma; i++)
        free(g_dma[i].va);
    for (unsigned i = 0; i < g_nheap; i++)
        free(g_heap[i]);
    g_ndma = g_nheap = g_nnifs = g_ndisks = g_nrx = 0;
    g_alloc_fail_at = g_allocs = 0;
    g_log_len = 0;
    g_log[0] = '\0';
    g_pa_next = 0x100000;
    g_eth0_taken = false;
    g_register_rc = 0;
    memset(&H, 0, sizeof(H));
    H.present = true;
    H.vmbus_max = 0x00050003;
    H.nvs_max = 0x60001;
    H.sections = SECTIONS;
    H.nch = 2;
    H.ch[0].kind = NET;   /* offered first: the disks still come first */
    H.ch[0].relid = 9;
    H.ch[0].connection = 0x10009;
    H.ch[1].kind = DISK;
    H.ch[1].relid = 70;
    H.ch[1].connection = 0x10070;
    for (unsigned i = 0; i < sizeof(H.disk); i++)
        H.disk[i] = (uint8_t)(i * 31 + (i >> 9));
    for (unsigned i = 0; i < sizeof(H.cd); i++)
        H.cd[i] = (uint8_t)(i * 17 + (i >> 11));
}

static struct netif *nic(void) { return g_nifs[0]; }
static struct chan *net(void) { return &H.ch[0]; }
static void settle(void) { for (unsigned i = 0; i < 6; i++) host_run(); }
static unsigned held(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SECTIONS; i++)
        n += net()->held[i];
    return n;
}

static struct mbuf *frame_of(const uint8_t *data, uint32_t len, bool split)
{
    struct mbuf *m = m_getcl();
    uint32_t first = split && len > 1 ? 1 + rnd(len - 1) : len;
    memcpy(m->data, data, first);
    m->len = first;
    m->pkt.len = len;
    if (first < len) {
        m->next = m_getcl();
        memcpy(m->next->data, data + first, len - first);
        m->next->len = len - first;
    }
    return m;
}

/* A frame from the wire, as the host writes one: `pad` bytes of the host's own between the header and the data. */
static uint32_t host_frame(unsigned at, const uint8_t *data, uint32_t len, uint32_t pad)
{
    uint8_t *s = section(net(), at);
    memset(s, 0, 44);
    put32(s, 1);
    put32(s + 4, 44 + pad + len);
    put32(s + 8, 36 + pad);
    put32(s + 12, len);
    put32(s + 28, pad ? 36 : 0);
    put32(s + 32, pad);
    memcpy(s + 44 + pad, data, len);
    return 44 + pad + len;
}

static void check_disks(void)
{
    static uint8_t buf[65536], was[65536];
    EXPECT(g_ndisks == 2 && !g_disks[0]->read_only && g_disks[1]->read_only);
    EXPECT(g_disks[0]->capacity == sizeof(H.disk) / 512 && g_disks[0]->sector_size == 512);
    EXPECT(g_disks[1]->capacity == sizeof(H.cd) / 2048 && g_disks[1]->sector_size == 2048);
    EXPECT(blk_read(g_disks[0], 17, 128, buf) == 0 && memcmp(buf, H.disk + 17 * 512, 65536) == 0);
    EXPECT(blk_read(g_disks[1], 3, 2, buf) == 0 && memcmp(buf, H.cd + 3 * 2048, 4096) == 0);
    for (unsigned i = 0; i < sizeof(was); i++)
        was[i] = (uint8_t)rnd(256);
    EXPECT(blk_write(g_disks[0], 1000, 128, was) == 0 && memcmp(was, H.disk + 1000 * 512, 65536) == 0);
    EXPECT(blk_flush(g_disks[0]) == 0 && H.flushes == 1);
    EXPECT(blk_read(g_disks[0], 1000, 128, buf) == 0 && memcmp(was, buf, 65536) == 0);
    H.short_read = true;
    EXPECT(blk_read(g_disks[0], 0, 8, buf) == -EIO);
    H.short_read = false;
}

static void test_no_hyperv(void)
{
    reset();
    H.present = false;
    vmbus_init();
    EXPECT(g_nnifs == 0 && g_ndisks == 0 && g_ndma == 0 && g_nheap == 0);
}

static void test_bring_up(void)
{
    static const uint32_t nvs[] = { 0x60001, 0x60000, 0x50000, 0x40000, 0x30002 };
    for (unsigned i = 0; i < 5; i++)
        for (unsigned first = 0; first < 2; first++) {
            reset();
            H.nvs_max = nvs[i];
            H.vmbus_max = 0x00050003 - i % 4;
            H.answer_first = first != 0;
            H.posts_busy = 3;
            vmbus_init();
            settle();
            EXPECT(g_nnifs == 1 && strcmp(nic()->name, "eth0") == 0);
            EXPECT(memcmp(nic()->mac, "\x00\x15\x5d\x01\x02\x03", 6) == 0);
            EXPECT(net()->version == nvs[i] && net()->ndis_minor == (nvs[i] > 0x40000 ? 30 : 1) && net()->filter == 0xD);
            /* A bridge's port hears frames for any address; the filter is the plain one again when it leaves. */
            EXPECT(nic()->ops->promisc(nic(), true) == 0 && net()->filter == 0x2D && nic()->ops->promisc(nic(), false) == 0 && net()->filter == 0xD);
            H.fail_oid = 0x0001010E;
            EXPECT(nic()->ops->promisc(nic(), true) == -EIO);
            /* An answer that comes too late is not the next request's, which the host refuses. */
            H.late = 1;
            EXPECT(nic()->ops->promisc(nic(), false) == -EIO && H.late == 2);
            EXPECT(nic()->ops->promisc(nic(), true) == -EIO && H.late == 0);
            H.fail_oid = 0;
            settle();
            EXPECT(logged("netvsc: channel 9 is eth0, MAC 00:15:5d:01:02:03, link up, 10000 Mb/s") && held() == 0);
            check_disks();
        }
    reset();
    g_eth0_taken = true;
    vmbus_init();
    EXPECT(g_nnifs == 1 && strcmp(nic()->name, "eth1") == 0);
}

/* Each thing the host may refuse leaves no interface, and the disks as they were. */
static void test_refusals(void)
{
    for (unsigned k = 0; k < 11; k++) {
        reset();
        switch (k) {
        case 0: H.nvs_max = 2; break;
        case 1: H.refuse_gpadl_net = true; break;
        case 2: H.refuse_open = true; break;
        case 3: H.refuse_buffer = true; break;
        case 4: H.sections = 0; break;          /* two sections, not one */
        case 5: H.sections = 100000; break;     /* more answers than the ring has room for */
        case 6: H.fail_oid = 0x01010101; break;
        case 7: H.fail_oid = 0x00010114; break;
        case 8: H.fail_oid = 0x0001010E; break;
        case 9: H.silent_rndis = true; break;
        default: g_register_rc = -ENOSPC; break;
        }
        vmbus_init();
        settle();
        EXPECT(g_nnifs == 0 && logged("channel 9"));
        check_disks();
    }
    reset();
    H.fail_oid = 0x00010107;   /* no speed to be had: an adapter all the same */
    vmbus_init();
    EXPECT(g_nnifs == 1 && logged("0 Mb/s"));
    reset();
    H.vmbus_max = 0x00040000;
    vmbus_init();
    EXPECT(g_nnifs == 0 && g_ndisks == 0 && logged("takes no protocol"));
}

static void test_no_memory(void)
{
    long total;
    reset();
    g_alloc_fail_at = -1;
    vmbus_init();
    total = g_allocs;
    EXPECT(g_nnifs == 1 && total > 80);
    for (long n = 1; n <= total; n++) {
        reset();
        g_alloc_fail_at = n;
        vmbus_init();
        settle();
    }
}

static void test_transmit(void)
{
    static uint8_t f[256][1700];
    reset();
    vmbus_init();
    for (unsigned round = 0; round < 200; round++) {
        unsigned n = 1 + rnd(64), from = net()->nsent;
        uint32_t len[64];
        for (unsigned i = 0; i < n; i++) {
            len[i] = 14 + rnd(1501);
            for (unsigned k = 0; k < len[i]; k++)
                f[i][k] = (uint8_t)rnd(256);
            EXPECT(nic()->ops->transmit(nic(), frame_of(f[i], len[i], rnd(2) != 0)) == 0);
        }
        unsigned cap = 0;
        EXPECT(nic()->ops->tx_pending(nic(), &cap) == n && cap == 64);
        settle();
        EXPECT(nic()->ops->tx_pending(nic(), &cap) == 0 && net()->nsent == from + n);
        for (unsigned i = 0; i < n; i++)
            EXPECT(net()->sent_len[(from + i) % 256] == len[i] && memcmp(net()->sent[(from + i) % 256], f[i], len[i]) == 0);
    }
    EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 1514, true)) == 0);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 1515, true)) == -EMSGSIZE);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 0, false)) == -EINVAL);
    settle();
    /* A host that takes nothing: every slot goes out, and no more. */
    H.paused = true;
    for (unsigned i = 0; i < 64; i++)
        EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 60, false)) == 0);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 60, false)) == -ENOBUFS);
    H.paused = false;
    settle();
    EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 60, false)) == 0);
    settle();
    EXPECT(g_mbufs == 0);
}

/* Hyper-V stops reading the rings of a guest that sends many signals it does not need, for seconds: one is due only
 * when the host had read everything before the packet, and does not mask them. */
static void test_signals(void)
{
    static const uint8_t f[60] = { 1, 2, 3 };
    reset();
    vmbus_init();
    settle();
    uint8_t *h = ring_page(net(), 0);
    unsigned before = net()->signals, from = net()->nsent;
    H.paused = true;
    for (unsigned i = 0; i < 64; i++)
        EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    EXPECT(net()->signals == before + 1);
    H.paused = false;
    settle();
    EXPECT(net()->nsent == from + 64);
    /* The host is at the ring already: it masks signals, and looks once more after it has cleared the mask. */
    before = net()->signals;
    put32(h + 8, 1);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    EXPECT(net()->signals == before && !net()->signalled);
    put32(h + 8, 0);
    net()->signalled = true;
    settle();
    EXPECT(net()->nsent == from + 65);
    /* Read empty again: the next packet needs its signal. */
    before = net()->signals;
    EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    EXPECT(net()->signals == before + 1);
    settle();
    EXPECT(net()->nsent == from + 66 && g_mbufs == 0);
}

static void test_receive(void)
{
    static uint8_t f[64][1700];
    reset();
    vmbus_init();
    settle();
    for (unsigned round = 0; round < 1200; round++) {
        unsigned n = 1 + rnd(40), from = g_nrx;
        uint32_t len[64], out[64];
        int at = take(net(), n);
        EXPECT(at >= 0);
        for (unsigned i = 0; i < n; i++) {
            len[i] = 14 + rnd(1501);
            for (unsigned k = 0; k < len[i]; k++)
                f[i][k] = (uint8_t)rnd(256);
            out[i] = host_frame((unsigned)at + i, f[i], len[i], rnd(3) * 16);
        }
        EXPECT(pieces(net(), (unsigned)at, n, out, 0));
        settle();
        EXPECT(g_nrx == from + n && held() == 0);
        for (unsigned i = 0; i < n; i++)
            EXPECT(g_rx_len[(from + i) % 4096] == len[i] && memcmp(g_rx[(from + i) % 4096], f[i], len[i]) == 0);
    }
    /* Every piece in use at once, each in a packet of its own, and a host that reads no answer: there is room for
     * all of them beside a ring that transmits have filled as far as they may. */
    H.paused = true;
    for (unsigned i = 0; i < 64; i++)
        EXPECT(nic()->ops->transmit(nic(), frame_of(f[0], 60, false)) == 0);
    unsigned from = g_nrx;
    for (unsigned i = 0; i < SECTIONS; i++) {
        int at = take(net(), 1);
        uint32_t out = host_frame((unsigned)at, f[0], 100, 0);
        EXPECT(at >= 0 && pieces(net(), (unsigned)at, 1, &out, 0));
        host_run();
    }
    EXPECT(g_nrx == from + SECTIONS && held() == SECTIONS && nic()->stats.rx_errors == 0);
    H.paused = false;
    settle();
    EXPECT(held() == 0 && g_mbufs == 0 && nic()->stats.rx_dropped == 0);
}

/* What the host must not send: dropped or counted, answered all the same, and never read past the buffer. */
static void test_bad_input(void)
{
    static uint8_t f[1700];
    reset();
    vmbus_init();
    settle();
    for (unsigned round = 0; round < 3000; round++) {
        int at = take(net(), 1);
        uint32_t len = 14 + rnd(1501), out = host_frame((unsigned)at, f, len, 0);
        uint8_t *s = section(net(), (unsigned)at);
        unsigned was = g_nrx;
        bool good = false;
        switch (rnd(8)) {
        case 0: put32(s + 8, rnd(2) ? 0xfffffff8u : 100000 + rnd(1u << 30)); break;   /* the data's offset */
        case 1: put32(s + 12, len + 1 + rnd(rnd(2) ? 16 : 1u << 31)); break;           /* its length */
        case 2: put32(s + 8, rnd(36)); break;                                          /* inside the header */
        case 3: out = rnd(44); break;                                                  /* a piece too short */
        case 4: put32(s, 3 + rnd(1u << 30)); put32(s + 8, 0x12345); break;             /* another type */
        case 5: put32(s + 12, rnd(14)); break;                                         /* less than a header */
        case 6: put32(s, 0x80000004); put32(s + 8, rnd(5)); break;                     /* an answer to nothing */
        default: good = true;
        }
        EXPECT(at >= 0 && pieces(net(), (unsigned)at, 1, &out, 0));
        settle();
        EXPECT(held() == 0 && g_nrx == was + good);
    }
    /* A packet that names what is not in the buffer, more pieces than it has room to name, or no RNDIS message. */
    for (unsigned k = 0; k < 6; k++) {
        uint8_t body[80] = { 0 };
        unsigned was = g_nrx;
        /* The first: a whole frame, but for the buffer's end. */
        uint8_t *tail = section(net(), 0) + (1 << 20) - 100;
        put32(tail, 1);
        put32(tail + 8, 36);
        put32(tail + 12, 156);
        put16(body, 0xcafe);
        put32(body + 4, k == 1 ? 1000000 : k == 2 ? 0xffffffffu : 1);
        put32(body + 8, k == 3 ? 0xffffffffu : 200);
        put32(body + 12, k == 0 ? (1 << 20) - 100 : k == 3 ? 16 : k == 4 ? 0xfffffff0u : 0);
        put32(body + 16, k == 5 ? 100 : 107);
        net()->packets[net()->npackets++] = 1ull << 32 | 600;
        net()->held[600] = 1;
        EXPECT(to_guest(net(), 7, 1, net()->npackets, body, 32, 40));
        settle();
        EXPECT(g_nrx == was && held() == 0);
    }
    /* Notices the driver has no use for, a completion of nothing, and one of a slot already back. */
    uint8_t note[40] = { 0 };
    put32(note, 134);
    EXPECT(to_guest(net(), 6, 0, 0, note, 16, 40));
    completion(net(), 0, note, 40);
    completion(net(), 5, note, 40);
    completion(net(), 65, note, 40);
    settle();
    unsigned cap;
    EXPECT(nic()->ops->tx_pending(nic(), &cap) == 0);
    for (unsigned i = 0; i < 64; i++)
        EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == -ENOBUFS);
    settle();
    EXPECT(g_mbufs == 0);
}

static void link_says(uint32_t status)
{
    uint8_t m[20] = { 0 };
    put32(m, 7);
    put32(m + 4, 20);
    put32(m + 8, status);
    rndis_answer(net(), m, 20);
    settle();
}

static void test_link(void)
{
    static uint8_t f[60];
    reset();
    H.media_down = true;
    vmbus_init();
    EXPECT(g_nnifs == 1 && logged("link down, 10000"));
    EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == -ENETUNREACH);
    link_says(0x4001000B);
    EXPECT(logged("netvsc: eth0: link up") && nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    link_says(0x4001000C);
    EXPECT(logged("netvsc: eth0: link down") && nic()->ops->transmit(nic(), frame_of(f, 60, false)) == -ENETUNREACH);
    link_says(0x40010018);   /* a change of network: nothing to do */
    link_says(0x4001000B);
    EXPECT(nic()->ops->transmit(nic(), frame_of(f, 60, false)) == 0);
    settle();
    EXPECT(net()->nsent == 2 && g_mbufs == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "no-hyperv", test_no_hyperv }, { "bring-up", test_bring_up }, { "refusals", test_refusals },
        { "no-memory", test_no_memory }, { "transmit", test_transmit }, { "signals", test_signals },
        { "receive", test_receive }, { "bad-input", test_bad_input }, { "link", test_link },
    };
    g_rng = 20261223;
    harness_klog_hook = keep_line;
    harness_klog_min = KLOG_ERROR;   /* the refusals warn, as they should */
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    reset();
    return rc;
}
