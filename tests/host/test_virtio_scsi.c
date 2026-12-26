/*
 * test_virtio_scsi.c - The virtio SCSI driver (drivers/virtio/virtio_scsi.cee)
 * against a simulated host with disks. QEMU has the device too
 * (tests/boot/cloud_test.py boots from one); here it can be busy, late, wrong,
 * and lose a disk at any moment.
 *
 * The whole driver is under test, from its generated C; the virtio core, the
 * block layer and the kernel's services are this file's. The device is written
 * from VirtIO 1.1 (5.6) and SBC-3 and is strict (`sim_bad`): a buffer that is
 * not mapped, a command in the wrong form, two requests with one id or more of
 * them for one disk than it allows is a failure. The driver's worker is a real
 * thread that runs only while the test waits for it (`passes`), so every test
 * is the same each time.
 */

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/object.h>
#include <kernel/thread.h>
#include <kernel/timer.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/pci.h>
#include <drivers/virtio.h>

#define sched_yield libc_sched_yield      /* the kernel's own has another type */
#include <pthread.h>
#undef sched_yield
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int virtio_scsi_module_init(void);
void virtio_scsi_module_shutdown(void);

static void step(void);
static bool g_all_at_once;
static void all_at_once(void);
static uint64_t g_now;

/* ---- memory ---- */

static long g_kmallocs;
static long g_allocs, g_alloc_fail_at;    /* the nth allocation of any kind fails (0: none) */

static bool fails(void) { return g_alloc_fail_at != 0 && ++g_allocs == g_alloc_fail_at; }

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (fails())
        return NULL;
    g_kmallocs++;
    return calloc(1, size);
}
void *kzalloc(size_t size) { return kmalloc(size, 0); }
void kfree(void *p)
{
    if (p != NULL)
        g_kmallocs--;
    free(p);
}

/* What the device may reach: dma_alloc's memory, and the bios' buffers while they are mapped. Bus addresses are
 * nothing like the pointers. */
#define DMA_MAX 4096
static struct { uint8_t *va; size_t size; uint64_t dma; int dir; } g_dma[DMA_MAX];
static uint64_t g_dma_next;
static unsigned g_dma_live;
static unsigned g_map_fail_at, g_maps;

static uint64_t dma_put(void *va, size_t size, int dir)
{
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == NULL) {
            g_dma[i].va = va;
            g_dma[i].size = size;
            g_dma[i].dma = g_dma_next;
            g_dma[i].dir = dir;
            g_dma_next += size + 65536;
            g_dma_live++;
            return g_dma[i].dma;
        }
    }
    abort();
}
static void dma_take(uint64_t dma, size_t size, int dir)
{
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va != NULL && g_dma[i].dma == dma) {
            EXPECT(g_dma[i].size == size && g_dma[i].dir == dir);
            g_dma[i].va = NULL;
            g_dma_live--;
            return;
        }
    }
    EXPECT(!"an unmap or free of what the device does not have");
}
void *dma_alloc(struct device *dev, size_t size, dma_addr_t *out, unsigned flags)
{
    (void)dev;
    EXPECT(flags == DMA_ZERO);
    if (fails())
        return NULL;
    void *va = calloc(1, size);
    *out = dma_put(va, size, -1);
    return va;
}
void dma_free(struct device *dev, size_t size, void *va, dma_addr_t dma)
{
    (void)dev;
    dma_take(dma, size, -1);
    free(va);
}
dma_addr_t dma_map(struct device *dev, const void *va, size_t len, enum dma_dir dir)
{
    (void)dev;
    if (g_map_fail_at != 0 && ++g_maps == g_map_fail_at)
        return 0;
    return dma_put((void *)(uintptr_t)va, len, (int)dir);
}
void dma_unmap(struct device *dev, dma_addr_t dma, size_t len, enum dma_dir dir)
{
    (void)dev;
    dma_take(dma, len, (int)dir);
    if (g_all_at_once)
        all_at_once();
}

const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }

/* ---- the host's disks ---- */

struct unit {
    bool there;
    unsigned target, lun;
    uint8_t type, qualifier;
    uint32_t bs;
    uint64_t blocks;
    uint64_t base;                        /* `data` begins at this block */
    uint8_t *data;
    size_t bytes;
    bool wp, no_medium, no_flush, no_mode;
    char serial[40];
    /* what it says instead, `times` times (-1: always) */
    int times;
    bool io_only;                         /* only to reads, writes and flushes */
    uint8_t response, status, sense[18];
    uint32_t residue;
    unsigned reads, writes, flushes, out, most_out;
};

#define UNITS 80
static struct unit g_unit[UNITS];

#define QUEUE_MAX 1024
struct chain { uint64_t addr[20]; uint32_t len[20]; unsigned out, in; void *cookie; uint32_t wrote; };

static struct sim {
    struct virtio_device vdev;
    struct virtio_driver *driver;
    struct virtqueue vq[3];
    virtq_callback_fn cb[3];
    bool made[3];
    unsigned size;                        /* descriptors in the request ring */
    unsigned free_desc;
    struct chain given[QUEUE_MAX], used[QUEUE_MAX], events[16];
    unsigned ngiven, nused, nevents, used_events;
    bool kicked, ready, hold, reverse, reads_stall, no_report, report_lost, silent;
    unsigned silent_target;               /* this one gives no useful answer (busy), +1 */
    unsigned missing_queue;               /* +1 */
    uint32_t seg_max, per_lun, max_target, max_lun;
    uint64_t features;
    unsigned resets, asked;
    bool ids[70000];
} S;

static void sim_bad(const char *what, uint64_t v)
{
    fprintf(stderr, "scsi sim: %s (0x%llx)\n", what, (unsigned long long)v);
    EXPECT(!"the device was misused");
}

static uint8_t *bus(uint64_t dma, size_t len, bool writes)
{
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size) {
            if (g_dma[i].dir != -1 && g_dma[i].dir != (writes ? DMA_FROM_DEVICE : DMA_TO_DEVICE))
                sim_bad("a buffer mapped the other way", dma);
            return g_dma[i].va + (dma - g_dma[i].dma);
        }
    }
    sim_bad("DMA outside what is mapped", dma);
    abort();
}

static struct unit *unit_at(unsigned target, unsigned lun)
{
    for (unsigned i = 0; i < UNITS; i++)
        if (g_unit[i].there && g_unit[i].target == target && g_unit[i].lun == lun)
            return &g_unit[i];
    return NULL;
}
static bool target_there(unsigned target)
{
    for (unsigned i = 0; i < UNITS; i++)
        if (g_unit[i].there && g_unit[i].target == target)
            return true;
    return false;
}
static struct unit *add_unit(unsigned target, unsigned lun, uint32_t bs, uint64_t blocks, const char *serial)
{
    for (unsigned i = 0; i < UNITS; i++) {
        struct unit *u = &g_unit[i];
        if (u->there)
            continue;
        free(u->data);
        memset(u, 0, sizeof(*u));
        u->there = true;
        u->target = target;
        u->lun = lun;
        u->bs = bs;
        u->blocks = blocks;
        u->bytes = 1 << 20;
        u->data = malloc(u->bytes);
        for (size_t k = 0; k < u->bytes; k++)
            u->data[k] = (uint8_t)(k * 31 + (k >> 9) + i);
        snprintf(u->serial, sizeof(u->serial), "%s", serial);
        return u;
    }
    abort();
}

static uint32_t get32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t get64be(const uint8_t *p) { return (uint64_t)get32be(p) << 32 | get32be(p + 4); }
static void put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void sense(uint8_t *a, uint8_t key, uint8_t asc, uint8_t ascq)
{
    a[0] = 18;
    a[10] = 2;
    a[12] = 0x70; a[12 + 2] = key; a[12 + 7] = 10; a[12 + 12] = asc; a[12 + 13] = ascq;
}

/* One request: the chain's first buffer is the command, then what the driver gives, the answer, what it takes. */
static void serve(struct chain *c)
{
    const uint8_t *q = bus(c->addr[0], 51, false);
    if (c->len[0] != 51 || c->len[c->out] != 108 || c->in == 0)
        sim_bad("a request's buffers", c->len[0]);
    uint8_t *a = bus(c->addr[c->out], 108, true);
    if (a[11] != 0xFF)
        sim_bad("an answer's place that was not cleared", a[11]);
    memset(a, 0, 108);
    if (q[0] != 1 || (q[2] & 0xC0) != 0x40 || q[4] != 0 || q[7] != 0 || q[16] != 0 || q[17] != 0 || q[18] != 0)
        sim_bad("a request's unit or attributes", q[2]);
    unsigned target = q[1], lun = (q[2] & 0x3Fu) << 8 | q[3], id = q[8] | q[9] << 8;
    if (!S.ids[id])
        sim_bad("an id that is not out", id);
    S.ids[id] = false;
    const uint8_t *cdb = q + 19;
    size_t gives = 0, takes = 0;
    for (unsigned i = 1; i < c->out; i++)
        gives += c->len[i];
    for (unsigned i = c->out + 1; i < c->out + c->in; i++)
        takes += c->len[i];
    if (gives != 0 && takes != 0)
        sim_bad("data both ways", gives);
    S.asked++;
    c->wrote = 108;
    if (S.silent_target != 0 && target == S.silent_target - 1) {
        a[11] = 5;
        return;
    }
    if (target > S.max_target || !target_there(target)) {
        a[11] = 3;
        return;
    }
    struct unit *u = unit_at(target, lun);
    uint8_t page[4096] = { 0 };
    size_t has = 0;
    bool io = cdb[0] == 0x28 || cdb[0] == 0x2A || cdb[0] == 0x88 || cdb[0] == 0x8A || cdb[0] == 0x35;
    if (u != NULL && io) {
        u->out--;
    }
    if (u != NULL && u->times != 0 && (io || !u->io_only)) {
        if (u->times > 0)
            u->times--;
        a[11] = u->response;
        a[10] = u->status;
        a[0] = 18;
        memcpy(a + 12, u->sense, 18);
        memcpy(a + 4, &u->residue, 4);
        if (u->status != 0 || u->response != 0)
            return;
    }
    if (u == NULL && cdb[0] != 0x12 && cdb[0] != 0xA0) {
        sense(a, 5, 0x25, 0);
        return;
    }
    switch (cdb[0]) {
    case 0x12:                            /* INQUIRY */
        if (cdb[1] == 0) {
            page[0] = u == NULL ? 0x7F : (uint8_t)(u->qualifier << 5 | u->type);
            memcpy(page + 8, "COSMO   SIMULATED DISK  1.0 ", 28);
            has = 36;
        } else if (cdb[2] == 0x80 && u != NULL && u->serial[0] != 0) {
            page[1] = 0x80;
            page[3] = (uint8_t)strlen(u->serial);
            memcpy(page + 4, u->serial, strlen(u->serial));
            has = 4 + strlen(u->serial);
        } else {
            sense(a, 5, 0x24, 0);
            return;
        }
        break;
    case 0xA0: {                          /* REPORT LUNS */
        if (S.no_report) {
            sense(a, 5, 0x20, 0);
            return;
        }
        if (S.report_lost) {
            a[11] = 9;                    /* the transport failed */
            return;
        }
        for (unsigned i = 0; i < UNITS; i++) {
            if (!g_unit[i].there || g_unit[i].target != target)
                continue;
            uint8_t *e = page + 8 + has;
            if (g_unit[i].lun < 256) {
                e[1] = (uint8_t)g_unit[i].lun;
            } else {
                e[0] = (uint8_t)(0x40 | g_unit[i].lun >> 8);
                e[1] = (uint8_t)g_unit[i].lun;
            }
            has += 8;
        }
        page[8 + has] = 0xC1;             /* a "well known" unit, which is not one of the disks */
        page[8 + has + 1] = 1;
        has += 8;
        put32be(page, (uint32_t)has);
        has += 8;
        break;
    }
    case 0x25:                            /* READ CAPACITY (10) */
        if (u->no_medium) {
            sense(a, 2, 0x3A, 0);
            return;
        }
        put32be(page, u->blocks - 1 > 0xFFFFFFFE ? 0xFFFFFFFF : (uint32_t)(u->blocks - 1));
        put32be(page + 4, u->bs);
        has = 8;
        break;
    case 0x9E:                            /* READ CAPACITY (16) */
        if (cdb[1] != 0x10 || get32be(cdb + 10) != 32)
            sim_bad("a service action in", cdb[1]);
        put32be(page, (uint32_t)((u->blocks - 1) >> 32));
        put32be(page + 4, (uint32_t)(u->blocks - 1));
        put32be(page + 8, u->bs);
        has = 32;
        break;
    case 0x1A:                            /* MODE SENSE (6) */
        if (u->no_mode) {
            sense(a, 5, 0x20, 0);
            return;
        }
        page[0] = 23;
        page[2] = u->wp ? 0x90 : 0x10;
        has = 24;
        break;
    case 0x35:                            /* SYNCHRONIZE CACHE (10) */
        if (u->no_flush) {
            sense(a, 5, 0x20, 0);
            return;
        }
        u->flushes++;
        return;
    case 0x28: case 0x2A: case 0x88: case 0x8A: {
        bool big = cdb[0] >= 0x80, writes = (cdb[0] & 0x7F) == 0x2A || cdb[0] == 0x8A;
        uint64_t at = big ? get64be(cdb + 2) : get32be(cdb + 2);
        uint32_t n = big ? get32be(cdb + 10) : (uint32_t)(cdb[7] << 8 | cdb[8]);
        size_t bytes = (size_t)n * u->bs, done = 0;
        if (bytes != (writes ? gives : takes) || at + n > u->blocks || n == 0)
            sim_bad("a transfer's length", bytes);
        if (at < u->base || (at - u->base) * u->bs + bytes > u->bytes) {
            sim_bad("a transfer outside what the test keeps", at);
            return;
        }
        if (writes && u->wp) {
            sense(a, 7, 0x27, 0);
            return;
        }
        for (unsigned i = writes ? 1 : c->out + 1; done < bytes; i++) {
            uint8_t *p = bus(c->addr[i], c->len[i], !writes), *d = u->data + (at - u->base) * u->bs + done;
            if (writes)
                memcpy(d, p, c->len[i]);
            else
                memcpy(p, d, c->len[i]);
            done += c->len[i];
        }
        if (writes)
            u->writes++;
        else
            u->reads++;
        c->wrote += (uint32_t)takes;
        return;
    }
    default:
        sim_bad("a command the host does not know", cdb[0]);
        return;
    }
    /* An answer to a question: as much of it as was asked for. */
    if (c->in != 2)
        sim_bad("a question without room for its answer", c->in);
    size_t room = c->len[c->out + 1], n = has < room ? has : room;
    memcpy(bus(c->addr[c->out + 1], room, true), page, n);
    uint32_t left = (uint32_t)(room - n);
    memcpy(a + 4, &left, 4);
    c->wrote += (uint32_t)n;
}

/* ---- the virtio core ---- */

int virtio_register_driver(struct virtio_driver *d) { S.driver = d; return 0; }
void virtio_unregister_driver(struct virtio_driver *d) { EXPECT(S.driver == d); S.driver = NULL; }
int virtio_device_init(struct virtio_device *vdev, uint64_t wanted)
{
    (void)vdev;
    S.features = wanted;
    return 0;
}
void virtio_device_ready(struct virtio_device *vdev)
{
    (void)vdev;
    EXPECT(S.made[0] && S.made[1] && S.made[2]);
    S.ready = true;
}
void virtio_device_reset(struct virtio_device *vdev)
{
    (void)vdev;
    S.ready = false;
    S.resets++;
}
uint32_t virtio_read_config32(struct virtio_device *vdev, unsigned off)
{
    (void)vdev;
    switch (off) {
    case 4: return S.seg_max;
    case 12: return S.per_lun;
    case 28: return S.max_target << 16;
    case 32: return S.max_lun;
    default: sim_bad("a configuration field", off); return 0;
    }
}
int virtq_alloc(struct virtio_device *vdev, unsigned index, unsigned max, virtq_callback_fn callback, struct virtqueue **out)
{
    EXPECT(index < 3 && !S.made[index] && max == 0 && !S.ready);
    if (S.missing_queue == index + 1)
        return -ENODEV;
    if (fails())
        return -ENOMEM;
    S.made[index] = true;
    S.cb[index] = callback;
    S.vq[index].vdev = vdev;
    S.vq[index].index = index;
    *out = &S.vq[index];
    return 0;
}
unsigned virtq_free_count(struct virtqueue *vq)
{
    EXPECT(vq->index == 2 && S.free_desc == S.size);
    return S.size;
}
void virtq_free(struct virtqueue *vq)
{
    EXPECT(S.made[vq->index] && !S.ready);
    S.made[vq->index] = false;
}
int virtq_add(struct virtqueue *vq, const struct virtq_sg *sg, unsigned out, unsigned in, void *cookie)
{
    EXPECT(S.made[vq->index] && cookie != NULL && out + in <= 20);
    if (vq->index == 1) {
        struct chain *e = &S.events[S.nevents++];
        EXPECT(out == 0 && in == 1 && sg[0].len == 16 && S.nevents <= 16);
        e->addr[0] = sg[0].addr;
        e->cookie = cookie;
        return 0;
    }
    EXPECT(vq->index == 2);
    if (S.free_desc < out + in)
        return -ENOSPC;
    S.free_desc -= out + in;
    struct chain *c = &S.given[S.ngiven++];
    c->out = out;
    c->in = in;
    c->cookie = cookie;
    for (unsigned i = 0; i < out + in; i++) {
        c->addr[i] = sg[i].addr;
        c->len[i] = sg[i].len;
    }
    const uint8_t *q = bus(sg[0].addr, 51, false);
    unsigned id = q[8] | q[9] << 8;
    if (S.ids[id])
        sim_bad("two requests with one id", id);
    S.ids[id] = true;
    struct unit *u = unit_at(q[1], (q[2] & 0x3Fu) << 8 | q[3]);
    uint8_t op = q[19];
    if (u != NULL && (op == 0x28 || op == 0x2A || op == 0x88 || op == 0x8A || op == 0x35) && ++u->out > u->most_out)
        u->most_out = u->out;
    return 0;
}
void virtq_kick(struct virtqueue *vq)
{
    if (vq->index == 2)
        S.kicked = true;
}
void *virtq_pop(struct virtqueue *vq, uint32_t *len)
{
    struct chain *l = vq->index == 1 ? S.events : S.used;
    unsigned *n = vq->index == 1 ? &S.used_events : &S.nused;
    if (*n == 0)
        return NULL;
    void *cookie = l[0].cookie;
    *len = l[0].wrote;
    (*n)--;
    if (vq->index == 1) {
        S.nevents--;
        memmove(l, l + 1, S.nevents * sizeof(*l));
    } else {
        S.free_desc += l[0].out + l[0].in;
        memmove(l, l + 1, *n * sizeof(*l));
    }
    return cookie;
}

/* The host tells of an event: kind, reason. */
static void event(uint32_t kind, uint32_t reason)
{
    EXPECT(S.nevents > S.used_events);
    uint8_t *e = bus(S.events[S.used_events].addr[0], 16, true);
    memcpy(e, &kind, 4);
    memcpy(e + 12, &reason, 4);
    S.events[S.used_events++].wrote = 16;
    (void)S.cb[1](&S.vq[1], 64);
}

/* ---- timers, threads and time ---- */

static struct { struct timer *t; timer_fn fn; void *arg; uint64_t due; bool on; } g_timer;

void timer_setup(struct timer *t, timer_fn fn, void *arg)
{
    g_timer.t = t; g_timer.fn = fn; g_timer.arg = arg; g_timer.on = false;
}
void timer_start(struct timer *t, uint64_t delay_ns)
{
    EXPECT(t == g_timer.t && !g_timer.on);
    g_timer.due = g_now + delay_ns;
    g_timer.on = true;
}
bool timer_cancel_sync(struct timer *t)
{
    EXPECT(t == g_timer.t);
    bool on = g_timer.on;
    g_timer.on = false;
    return on;
}
uint64_t clock_now_ns(void) { return g_now; }
uint64_t clock_since_ns(uint64_t stamp) { return g_now > stamp ? g_now - stamp : 0; }

static pthread_t g_worker;
static pthread_mutex_t g_baton = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_passed = PTHREAD_COND_INITIALIZER;
static bool g_has_worker, g_worker_turn, g_worker_over, g_no_threads;
static void (*g_entry)(void *);
static void *g_entry_arg;

static void hand_over(bool to_worker)     /* and wait until it comes back */
{
    g_worker_turn = to_worker;
    pthread_cond_broadcast(&g_passed);
    while (g_worker_turn == to_worker && !(to_worker == false && g_worker_over))
        pthread_cond_wait(&g_passed, &g_baton);
}
static bool in_worker(void) { return g_has_worker && pthread_equal(pthread_self(), g_worker); }
static void *worker_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_baton);
    while (!g_worker_turn)
        pthread_cond_wait(&g_passed, &g_baton);
    g_entry(g_entry_arg);
    return NULL;
}
struct thread *thread_create(void (*entry)(void *arg), void *arg, const char *name, int priority)
{
    EXPECT(strcmp(name, "virtio-scsi") == 0 && priority == SCHED_PRIO_DEFAULT);
    if (g_no_threads || fails())
        return NULL;
    g_entry = entry;
    g_entry_arg = arg;
    g_worker_over = g_worker_turn = false;
    pthread_create(&g_worker, NULL, worker_main, NULL);
    g_has_worker = true;
    return (struct thread *)&g_worker;
}
void thread_exit(int code)
{
    (void)code;
    g_worker_over = true;
    g_worker_turn = false;
    pthread_cond_broadcast(&g_passed);
    pthread_mutex_unlock(&g_baton);
    pthread_exit(NULL);
}
int thread_join(struct thread *t)
{
    EXPECT(t == (struct thread *)&g_worker && !in_worker());
    while (!g_worker_over)
        hand_over(true);
    pthread_mutex_unlock(&g_baton);
    pthread_join(g_worker, NULL);
    pthread_mutex_lock(&g_baton);
    g_has_worker = false;
    return 0;
}
void udelay(uint64_t us)
{
    g_now += us * 1000;
    step();
}
void thread_sleep_ns(uint64_t ns)
{
    g_now += ns;
    step();
    if (in_worker())
        hand_over(false);
}
/* The worker's turn, `n` times: each is as far as its next sleep. */
static void passes(unsigned n)
{
    while (n-- > 0 && !g_worker_over)
        hand_over(true);
}

/* The device answers what it was given, the timer runs when it is due. */
static void step(void)
{
    if (g_timer.on && g_timer.due <= g_now) {
        g_timer.on = false;
        g_timer.fn(g_timer.t, g_timer.arg);
    }
    if (S.kicked && !S.hold && !S.silent && S.ready) {
        S.kicked = false;
        while (S.ngiven > 0) {
            unsigned i = S.reverse ? S.ngiven - 1 : 0;
            if (S.reads_stall && *((uint8_t *)bus(S.given[i].addr[0], 51, false) + 19) == 0x28)
                return;
            S.used[S.nused] = S.given[i];
            memmove(&S.given[i], &S.given[i + 1], (S.ngiven - i - 1) * sizeof(S.given[0]));
            S.ngiven--;
            serve(&S.used[S.nused++]);
        }
        while (S.nused > 0)
            EXPECT(S.cb[2](&S.vq[2], 7) > 0);
    }
}

/* The device answers everything it has, just now. */
static void all_at_once(void)
{
    g_all_at_once = false;
    S.hold = false;
    S.kicked = true;
    step();
}

/* ---- the block layer ---- */

#define DISKS 80
static struct blkdev *g_disk[DISKS];      /* registered */
static unsigned g_registered, g_released, g_refuse_register;
static bool g_read_stalls;
static bool g_read_first;                 /* a disk's partition table is read as soon as it comes */
static unsigned g_scans;

void kobject_put(struct kobject *obj)
{
    struct blkdev *bd = container_of(obj, struct blkdev, obj);
    if (--bd->nr_queues == 0) {           /* this file's reference count */
        g_released++;
        bd->ops->release(bd);
    }
}
void bio_segment(const struct bio *bio, unsigned i, struct bio_vec *out)
{
    if (bio->nr_vecs != 0) {
        *out = bio->vecs[i];
    } else {
        out->buf = bio->buf;
        out->len = bio->nsectors * bio->dev->sector_size;
    }
}
void blk_serial_ascii(const uint8_t *chars, unsigned count, unsigned stride, uint8_t *out, unsigned out_len)
{
    unsigned o = 0;
    for (unsigned k = 0; k < count && o + 1 < out_len && chars[k * stride] >= 0x20 && chars[k * stride] < 0x7F; k++)
        out[o++] = chars[k * stride];
    out[o] = 0;
}
void bio_complete(struct bio *bio, int status)
{
    EXPECT(bio->status == -EINPROGRESS && bio->dev->name[0] != 0);
    bio->status = status;
    bio->scans++;                         /* times it was answered */
}

static struct bio *submit(struct blkdev *bd, enum bio_dir dir, uint64_t sector, uint32_t n, void *buf)
{
    struct bio *b = calloc(1, sizeof(*b));
    b->dev = bd;
    b->dir = dir;
    b->sector = sector;
    b->nsectors = n;
    b->buf = buf;
    b->status = -EINPROGRESS;
    int rc = bd->ops->submit(bd, b);
    if (rc != 0)
        b->status = rc;
    return b;
}
static int finish(struct bio *b)          /* its status, once it has one, within two minutes */
{
    for (unsigned i = 0; b->status == -EINPROGRESS && i < 12000; i++) {
        g_now += 10000000;
        step();
    }
    int rc = b->status;
    if (rc != -EINPROGRESS)
        free(b);
    return rc;
}

int blk_register(struct blkdev *bd, const char *prefix)
{
    EXPECT(strcmp(prefix, "sd") == 0 && bd->dev == &S.vdev.dev);
    if (g_refuse_register != 0 && --g_refuse_register == 0)
        return -ENOSPC;
    for (unsigned i = 0; i < DISKS; i++) {
        if (g_disk[i] == NULL) {
            g_disk[i] = bd;
            if (i < 26)
                snprintf(bd->name, sizeof(bd->name), "sd%c", 'a' + i);
            else
                snprintf(bd->name, sizeof(bd->name), "sd%c%c", 'a' + i / 26 - 1, 'a' + i % 26);
            bd->nr_queues = 2;            /* the creator's reference and the registry's */
            g_registered++;
            return 0;
        }
    }
    abort();
}
void blk_unregister(struct blkdev *bd)
{
    for (unsigned i = 0; i < DISKS; i++) {
        if (g_disk[i] == bd) {
            g_disk[i] = NULL;
            g_registered--;
            kobject_put(&bd->obj);
            return;
        }
    }
    EXPECT(!"blk_unregister of what was not registered");
}
static struct blkdev *disk(const char *name)
{
    for (unsigned i = 0; i < DISKS; i++)
        if (g_disk[i] != NULL && strcmp(g_disk[i]->name, name) == 0)
            return g_disk[i];
    return NULL;
}

void blk_part_scan_late(const char *name)
{
    struct blkdev *bd = disk(name);
    EXPECT(bd != NULL);
    g_scans++;
    if (g_read_stalls) {                  /* by a caller that only the answer sets free */
        uint8_t first[4096];
        struct bio *b = submit(bd, BIO_READ, 0, 1, first);
        for (unsigned i = 0; b->status == -EINPROGRESS && i < 20000; i++)
            thread_sleep_ns(1000000);
        EXPECT(b->status == -ENODEV);
        free(b);
    } else if (g_read_first) {
        uint8_t *first = malloc(bd->sector_size);
        EXPECT(finish(submit(bd, BIO_READ, 0, 1, first)) == 0);
        free(first);
    }
}

/* ---- the tests' frame ---- */

static char g_log[65536];
static void on_log(int level, const char *line)
{
    (void)level;
    size_t n = strlen(g_log);
    snprintf(g_log + n, sizeof(g_log) - n, "%s\n", line);
}
static bool logged(const char *what) { return strstr(g_log, what) != NULL; }

static void setup(void)
{
    for (unsigned i = 0; i < UNITS; i++)
        free(g_unit[i].data);
    memset(g_unit, 0, sizeof(g_unit));
    memset(&S, 0, sizeof(S));
    S.size = S.free_desc = 256;
    S.seg_max = 254;
    S.per_lun = 128;
    S.max_target = 255;
    S.max_lun = 16383;
    snprintf(S.vdev.dev.name, sizeof(S.vdev.dev.name), "virtio3");
    g_log[0] = 0;
    g_now = 1000000000;
    g_dma_next = 0x7700000000;
    g_allocs = g_alloc_fail_at = 0;
    g_maps = g_map_fail_at = 0;
    g_released = g_refuse_register = g_scans = 0;
    g_read_first = g_read_stalls = g_no_threads = false;
    EXPECT(g_kmallocs == 0 && g_dma_live == 0 && g_registered == 0);
    EXPECT(virtio_scsi_module_init() == 0);
}
static int probe(void) { return S.driver->probe(&S.vdev); }
/* The device goes, whatever is out; nothing is left behind. */
static void teardown(void)
{
    if (S.vdev.priv != NULL)
        S.driver->remove(&S.vdev);
    EXPECT(S.vdev.priv == NULL && !S.ready);
    virtio_scsi_module_shutdown();
    EXPECT(g_registered == 0 && g_dma_live == 0 && g_kmallocs == 0 && !g_has_worker);
    EXPECT(harness_locks_held() == 0);
    g_dma_live = 0;
    g_kmallocs = 0;
}

static void say(struct unit *u, int times, uint8_t response, uint8_t status, uint8_t key, uint8_t asc)
{
    u->times = times;
    u->io_only = true;
    u->response = response;
    u->status = status;
    memset(u->sense, 0, sizeof(u->sense));
    u->sense[0] = 0x70;
    u->sense[2] = key;
    u->sense[12] = asc;
    u->residue = 0;
}

static void check_works(struct blkdev *bd, struct unit *u)
{
    uint32_t bs = bd->sector_size;
    uint8_t *w = malloc(8 * bs), *r = malloc(8 * bs);
    for (uint32_t i = 0; i < 8 * bs; i++)
        w[i] = (uint8_t)(i * 7 + g_now / 1000);
    EXPECT(finish(submit(bd, BIO_WRITE, u->base + 3, 8, w)) == 0);
    EXPECT(finish(submit(bd, BIO_FLUSH, 0, 0, NULL)) == 0);
    EXPECT(memcmp(u->data + 3 * bs, w, 8 * bs) == 0);
    EXPECT(finish(submit(bd, BIO_READ, u->base + 3, 8, r)) == 0);
    EXPECT(memcmp(r, w, 8 * bs) == 0);
    free(w);
    free(r);
}

/* ---- the tests ---- */

/* What the driver makes of a host's units. */
static void test_scan(void)
{
    setup();
    add_unit(0, 0, 512, 4096, "  root-0001  ");
    add_unit(0, 1, 4096, 1000, "");
    add_unit(1, 300, 512, 2048, "a-serial-longer-than-twenty-characters")->wp = true;
    add_unit(3, 0, 512, 6000000000, "big")->base = 5999999000;
    struct unit *cd = add_unit(4, 0, 2048, 300, "cd");
    cd->type = 5;
    cd->no_mode = true;
    add_unit(5, 0, 2048, 300, "empty")->no_medium = true;
    add_unit(6, 0, 512, 300, "tape")->type = 1;
    add_unit(6, 7, 512, 300, "gone")->qualifier = 1;
    add_unit(7, 0, 520, 300, "odd");
    add_unit(255, 2, 512, 700, "last")->no_mode = true;
    EXPECT(probe() == 0);
    EXPECT(S.features == 6 && g_registered == 6);
    struct { const char *name, *serial; uint32_t bs; uint64_t blocks; bool ro; } want[] = {
        { "sda", "root-0001", 512, 4096, false }, { "sdb", "", 4096, 1000, false },
        { "sdc", "a-serial-longer-than", 512, 2048, true }, { "sdd", "big", 512, 6000000000, false },
        { "sde", "cd", 2048, 300, true }, { "sdf", "last", 512, 700, false },
    };
    for (unsigned i = 0; i < 6; i++) {
        struct blkdev *bd = disk(want[i].name);
        EXPECT(bd != NULL && strcmp(bd->serial, want[i].serial) == 0 && bd->sector_size == want[i].bs);
        EXPECT(bd->capacity == want[i].blocks && bd->read_only == want[i].ro);
        EXPECT(bd->max_sectors == 65536 / want[i].bs && bd->max_segments == 16);
    }
    EXPECT(logged("virtio3: target 3 unit 0 is sdd, a disk of 2929687 MiB, serial big"));
    EXPECT(logged("target 1 unit 300 is sdc, a disk of 1 MiB, read-only"));
    EXPECT(logged("target 4 unit 0 is sde, a CD-ROM"));
    EXPECT(logged("target 7 unit 0: blocks of 520 bytes; left out"));
    check_works(disk("sda"), unit_at(0, 0));
    check_works(disk("sdb"), unit_at(0, 1));
    check_works(disk("sdd"), unit_at(3, 0));   /* past 2^32 blocks */
    check_works(disk("sdf"), unit_at(255, 2));
    EXPECT(unit_at(0, 0)->flushes == 1);
    teardown();

    /* A host that knows no REPORT LUNS has a unit 0; one with a smaller limit is asked no further. */
    setup();
    S.no_report = true;
    S.max_target = 2;
    S.seg_max = 0;
    S.per_lun = 0;
    add_unit(2, 0, 512, 4096, "x");
    add_unit(2, 1, 512, 4096, "y");
    EXPECT(probe() == 0 && g_registered == 1 && S.asked < 20);
    EXPECT(disk("sda")->max_segments == 1);
    check_works(disk("sda"), unit_at(2, 0));
    teardown();

    /* No disk at all is no fault: one may come. */
    setup();
    EXPECT(probe() == 0 && g_registered == 0);
    teardown();

    /* More than the table holds. */
    setup();
    for (unsigned i = 0; i < 66; i++)
        add_unit(i / 40, i % 40, 512, 100, "many");
    EXPECT(probe() == 0 && g_registered == 64 && logged("more than 64 disks"));
    teardown();
}

/* A bio of 16 buffers, both ways, and one that cannot be mapped. */
static void test_segments(void)
{
    setup();
    struct unit *u = add_unit(0, 0, 512, 4096, "x");
    EXPECT(probe() == 0);
    struct blkdev *bd = disk("sda");
    uint8_t *mem = malloc(16 * 4096), *back = malloc(16 * 4096);
    struct bio_vec v[16], r[16];
    for (unsigned i = 0; i < 16; i++) {
        memset(mem + i * 4096, (int)i + 1, 4096);
        v[i] = (struct bio_vec){ mem + (15 - i) * 4096, 4096 };
        r[i] = (struct bio_vec){ back + (15 - i) * 4096, 4096 };
    }
    for (unsigned round = 0; round < 3; round++) {
        struct bio b = { .dev = bd, .dir = round == 0 ? BIO_WRITE : BIO_READ, .sector = 128, .nsectors = 128,
                         .vecs = round == 0 ? v : r, .nr_vecs = 16, .status = -EINPROGRESS };
        if (round == 2) {
            g_maps = 0;
            g_map_fail_at = 9;
        }
        unsigned live = g_dma_live;
        EXPECT(bd->ops->submit(bd, &b) == 0);
        step();
        EXPECT(b.status == (round == 2 ? -EIO : 0) && b.scans == 1 && g_dma_live == live);
    }
    EXPECT(memcmp(mem, back, 16 * 4096) == 0 && u->data[65536] == 16 && u->data[65536 + 15 * 4096] == 1);
    free(mem);
    free(back);
    teardown();
    /* No more of them than fit in the ring with the command and the answer. */
    setup();
    S.size = S.free_desc = 10;
    add_unit(0, 0, 512, 4096, "x");
    EXPECT(probe() == 0 && disk("sda")->max_segments == 8);
    teardown();
    setup();
    S.size = S.free_desc = 2;
    add_unit(0, 0, 512, 4096, "x");
    EXPECT(probe() == -ENODEV);
    teardown();
}

/* More than the slots, the ring and the disks' limits hold: everything is answered, once, and no limit is passed. */
static void test_full(void)
{
    /* The last requests come back between the full ring and the driver's putting back what did not fit. */
    setup();
    add_unit(0, 0, 512, 2048, "x");
    S.size = S.free_desc = 3;
    EXPECT(probe() == 0);
    static uint8_t two[2][512];
    S.hold = true;
    struct bio *held = submit(disk("sda"), BIO_READ, 0, 1, two[0]);
    g_all_at_once = true;
    struct bio *late = submit(disk("sda"), BIO_READ, 1, 1, two[1]);
    EXPECT(held->status == 0 && !g_all_at_once);
    EXPECT(finish(late) == 0);
    free(held);
    teardown();
    for (unsigned round = 0; round < 4; round++) {
        setup();
        S.per_lun = round == 0 ? 3 : 40;
        S.size = S.free_desc = round == 1 ? 20 : 256;
        S.reverse = round == 2;
        struct unit *u[3];
        for (unsigned i = 0; i < 3; i++)
            u[i] = add_unit(i, 0, 512, 2048, "x");
        EXPECT(probe() == 0);
        static uint8_t buf[600][1024];
        struct bio *b[600];
        S.hold = true;
        for (unsigned i = 0; i < 600; i++) {
            char name[4] = { 's', 'd', (char)('a' + (i < 200 ? 0 : i % 3)), 0 };
            b[i] = submit(disk(name), BIO_READ, i, 2, buf[i]);
            step();
        }
        EXPECT(S.ngiven == (round == 0 ? 9 : round == 1 ? 6 : 64));
        S.hold = false;
        S.kicked = true;
        for (unsigned i = 0; i < 300; i++)
            step();
        for (unsigned i = 0; i < 600; i++) {
            EXPECT(b[i]->status == 0 && b[i]->scans == 1);
            EXPECT(memcmp(buf[i], u[i < 200 ? 0 : i % 3]->data + i * 512, 1024) == 0);
            free(b[i]);
        }
        for (unsigned i = 0; i < 3; i++)
            EXPECT(u[i]->most_out <= S.per_lun && u[i]->most_out > 0);
        EXPECT(S.free_desc == S.size);
        teardown();
    }
}

/* What an answer comes to. */
static void test_answers(void)
{
    static const struct { uint8_t response, status, key, asc; int read, write, flush; const char *what; } t[] = {
        { 0, 0, 0, 0, 0, 0, 0, "good" },
        { 1, 0, 0, 0, -EIO, -EIO, -EIO, "an overrun" },
        { 3, 0, 0, 0, -ENODEV, -ENODEV, -ENODEV, "no such target" },
        { 6, 0, 0, 0, -EIO, -EIO, -EIO, "the transport failed" },
        { 9, 0, 0, 0, -EIO, -EIO, -EIO, "the host failed" },
        { 200, 0, 0, 0, -EIO, -EIO, -EIO, "a response nobody defined" },
        { 0, 0x18, 0, 0, -EIO, -EIO, -EIO, "a reservation of someone else's" },
        { 0, 2, 1, 0x18, 0, 0, 0, "recovered" },
        { 0, 2, 3, 0x11, -EIO, -EIO, -EIO, "unreadable" },
        { 0, 2, 2, 0x3A, -EIO, -EIO, -EIO, "no medium" },
        { 0, 2, 5, 0x20, -EIO, -EIO, 0, "no such command: no cache to empty" },
        { 0, 2, 5, 0x24, -EIO, -EIO, -EIO, "a field it refuses" },
        { 0, 2, 7, 0x27, -EROFS, -EROFS, -EROFS, "write-protected" },
        { 0, 2, 7, 0x20, -EIO, -EIO, -EIO, "protected otherwise" },
    };
    setup();
    struct unit *u = add_unit(0, 0, 512, 2048, "x");
    EXPECT(probe() == 0);
    struct blkdev *bd = disk("sda");
    uint8_t buf[1024];
    for (unsigned form = 0; form < 2; form++) {
        for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
            int got[3];
            for (unsigned op = 0; op < 3; op++) {
                say(u, 1, t[i].response, t[i].status, t[i].key, t[i].asc);
                if (form == 1) {          /* the same as descriptors */
                    memset(u->sense, 0, sizeof(u->sense));
                    u->sense[0] = 0x72;
                    u->sense[1] = t[i].key;
                    u->sense[2] = t[i].asc;
                }
                uint64_t before = g_now;
                got[op] = finish(submit(bd, op == 0 ? BIO_READ : op == 1 ? BIO_WRITE : BIO_FLUSH, 0, op == 2 ? 0 : 2, buf));
                EXPECT(g_now - before < 50000000);
            }
            if (got[0] != t[i].read || got[1] != t[i].write || got[2] != t[i].flush) {
                fprintf(stderr, "%s: %d %d %d\n", t[i].what, got[0], got[1], got[2]);
                EXPECT(!"an answer read wrong");
            }
        }
    }
    /* Sense data of no form, and a transfer that came short. */
    say(u, 1, 0, 2, 0, 0);
    u->sense[0] = 0;
    EXPECT(finish(submit(bd, BIO_READ, 0, 2, buf)) == -EIO);
    say(u, 1, 0, 0, 0, 0);
    u->residue = 512;
    EXPECT(finish(submit(bd, BIO_READ, 0, 2, buf)) == -EIO);
    say(u, 1, 0, 0, 0, 0);
    u->residue = 512;
    EXPECT(finish(submit(bd, BIO_WRITE, 0, 2, buf)) == -EIO);
    check_works(bd, u);
    teardown();
}

/* Not now: asked again, for a minute. */
static void test_again(void)
{
    static const struct { uint8_t response, status, key, asc; } t[] = {
        { 2, 0, 0, 0 }, { 4, 0, 0, 0 }, { 5, 0, 0, 0 }, { 0, 8, 0, 0 }, { 0, 0x28, 0, 0 }, { 0, 0x40, 0, 0 },
        { 0, 2, 6, 0x29 }, { 0, 2, 0xB, 0 }, { 0, 2, 2, 4 },
    };
    setup();
    struct unit *u = add_unit(0, 0, 512, 2048, "x"), *w = add_unit(1, 0, 512, 2048, "y");
    EXPECT(probe() == 0);
    uint8_t buf[1024], other[1024];
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        memset(buf, 0, sizeof(buf));
        say(u, 30, t[i].response, t[i].status, t[i].key, t[i].asc);
        uint64_t before = g_now;
        struct bio *b = submit(disk("sda"), BIO_READ, i, 2, buf);
        step();
        EXPECT(finish(submit(disk("sdb"), BIO_READ, i, 2, other)) == 0);   /* the other disk does not wait */
        EXPECT(finish(b) == 0 && memcmp(buf, u->data + i * 512, 1024) == 0);
        EXPECT(g_now - before >= 2900000000 && g_now - before < 4000000000);
        say(u, -1, t[i].response, t[i].status, t[i].key, t[i].asc);
        before = g_now;
        EXPECT(finish(submit(disk("sda"), BIO_READ, i, 2, buf)) == -EIO);
        EXPECT(g_now - before >= 60000000000 && g_now - before < 61000000000);
        u->times = 0;
    }
    EXPECT(w->reads == 9);
    /* The answer comes on a processor whose clock is a little behind. */
    say(u, 1, 0, 8, 0, 0);
    struct bio *early = submit(disk("sda"), BIO_READ, 0, 2, buf);
    g_now -= 1000;
    step();
    EXPECT(early->status == -EINPROGRESS && finish(early) == 0);
    check_works(disk("sda"), u);
    teardown();

    /* Every slot in that state, and more behind them; then the host has room again. */
    setup();
    S.size = S.free_desc = 48;
    u = add_unit(0, 0, 512, 2048, "x");
    EXPECT(probe() == 0);
    static uint8_t many[200][512];
    struct bio *b[200];
    say(u, 700, 0, 0x28, 0, 0);
    for (unsigned i = 0; i < 200; i++)
        b[i] = submit(disk("sda"), BIO_READ, i, 1, many[i]);
    for (unsigned i = 0; i < 200; i++)
        EXPECT(finish(b[i]) == 0 && memcmp(many[i], u->data + i * 512, 512) == 0);
    teardown();
}

/* A unit attention while the disk is looked at, and a partition table whose read must wait: the worker may not wait for
 * itself. */
static void test_shy_disk(void)
{
    setup();
    g_read_first = true;
    struct unit *u = add_unit(0, 0, 512, 2048, "x");
    say(u, 5, 0, 2, 6, 0x29);
    u->io_only = false;
    EXPECT(probe() == 0 && g_registered == 1 && u->times == 0);
    u = add_unit(1, 0, 512, 2048, "y");
    say(u, 12, 0, 8, 0, 0);
    event(1, 1);
    passes(3);
    EXPECT(g_registered == 2 && u->times == 0);
    check_works(disk("sdb"), u);
    teardown();
}

/* Disks that come and go while the machine runs. */
static void test_hotplug(void)
{
    setup();
    struct unit *a = add_unit(0, 0, 512, 2048, "a");
    EXPECT(probe() == 0 && g_registered == 1);
    passes(3);
    unsigned asked = S.asked;
    passes(5);
    EXPECT(S.asked == asked);             /* nothing is asked while nothing is told */

    struct unit *b = add_unit(0, 5, 512, 1024, "b");
    event(1, 1);                          /* transport reset: rescan */
    passes(2);
    EXPECT(g_registered == 2 && g_scans == 2 && disk("sdb") != NULL && logged("target 0 unit 5 is sdb"));
    check_works(disk("sdb"), b);
    EXPECT(S.nevents == 8);               /* the event's buffer is the device's again */

    /* Taken with requests at the device and more waiting. */
    S.per_lun = 128;
    static uint8_t buf[100][512];
    struct bio *io[100];
    struct blkdev *gone = disk("sdb");
    S.hold = true;
    for (unsigned i = 0; i < 100; i++)
        io[i] = submit(gone, BIO_READ, i, 1, buf[i]);
    /* The host answers the ones it has with "no such target", as QEMU does; the scan's own questions it answers too. */
    say(b, -1, 3, 0, 0, 0);
    S.hold = false;
    b->there = false;
    b->out = 0;
    struct unit ghost = *b;
    (void)ghost;
    event(1, 2);
    EXPECT(g_released == 0);
    S.kicked = true;
    passes(4);
    EXPECT(g_registered == 1 && g_released == 1 && logged("sdb (target 0 unit 5) is gone"));
    for (unsigned i = 0; i < 100; i++) {
        EXPECT(io[i]->status < 0 && io[i]->status != -EINPROGRESS && io[i]->scans == 1);
        free(io[i]);
    }
    check_works(disk("sda"), a);

    /* Another disk in the same place: the old one goes, the new one comes. */
    a->there = false;
    a = add_unit(0, 0, 4096, 100, "other");
    event(0x80000000, 0);                 /* events were missed */
    passes(6);
    EXPECT(g_registered == 1 && g_released == 2);
    EXPECT(disk("sda") != NULL && disk("sda")->sector_size == 4096 && strcmp(disk("sda")->serial, "other") == 0);
    check_works(disk("sda"), a);

    /* A target whose list of units gets lost keeps them too, all of them. */
    struct unit *seventh = add_unit(0, 7, 512, 100, "seventh");
    event(1, 1);
    passes(3);
    EXPECT(g_registered == 2);
    S.report_lost = true;
    event(1, 1);
    passes(3);
    EXPECT(g_registered == 2 && g_released == 2);
    S.report_lost = false;
    seventh->there = false;
    event(1, 1);
    passes(3);
    EXPECT(g_registered == 1 && g_released == 3);

    /* A target that only stalls keeps its disks. */
    S.silent_target = 1;
    event(1, 1);
    passes(300);
    EXPECT(g_registered == 1);
    S.silent_target = 0;
    passes(3);
    check_works(disk("sda"), a);

    /* A disk says that the units changed. */
    add_unit(9, 0, 512, 100, "c");
    say(a, 1, 0, 2, 6, 0x3F);
    uint8_t one[4096];
    EXPECT(finish(submit(disk("sda"), BIO_READ, 0, 1, one)) == 0);
    passes(2);
    EXPECT(g_registered == 2);
    teardown();
}

/* A disk is let go only when the device has answered all it had of it, however late. */
static void test_late_let_go(void)
{
    setup();
    add_unit(0, 0, 512, 2048, "a");
    struct unit *b = add_unit(0, 1, 512, 2048, "b");
    EXPECT(probe() == 0 && g_registered == 2);
    uint8_t buf[512];
    say(b, -1, 5, 0, 0, 0);               /* busy: the request stays with the driver */
    struct bio *io = submit(disk("sdb"), BIO_READ, 0, 1, buf);
    step();
    EXPECT(io->status == -EINPROGRESS);
    b->there = false;
    event(1, 2);
    EXPECT(g_released == 0);
    passes(6);
    EXPECT(io->status != -EINPROGRESS && io->scans == 1 && g_released == 1 && g_registered == 1);
    free(io);
    teardown();
}

/* The device is taken away with requests at it, waiting, and to be sent again. */
static void test_remove(void)
{
    for (unsigned round = 0; round < 3; round++) {
        setup();
        struct unit *u = add_unit(0, 0, 512, 2048, "a");
        S.per_lun = round == 1 ? 4 : 128;
        EXPECT(probe() == 0);
        static uint8_t buf[100][512];
        struct bio *io[100];
        if (round == 2)
            say(u, -1, 0, 8, 0, 0);
        else
            S.hold = true;
        for (unsigned i = 0; i < 100; i++) {
            io[i] = submit(disk("sda"), BIO_WRITE, i, 1, buf[i]);
            step();
        }
        teardown();
        for (unsigned i = 0; i < 100; i++) {
            EXPECT(io[i]->status == -ENODEV && io[i]->scans == 1);
            free(io[i]);
        }
        EXPECT(g_released == 1);
    }
    /* And while the worker is in the middle of a scan the device does not answer. */
    setup();
    add_unit(0, 0, 512, 2048, "a");
    EXPECT(probe() == 0);
    S.silent = true;
    event(1, 1);
    passes(20000);                        /* over ten seconds: a running host is waited for */
    EXPECT(g_registered == 1);
    teardown();
    /* And while it reads the partitions of a disk that has just come, which the device never answers. */
    setup();
    add_unit(0, 0, 512, 2048, "a");
    EXPECT(probe() == 0);
    add_unit(0, 1, 512, 2048, "b");
    g_read_stalls = S.reads_stall = true;
    event(1, 1);
    passes(50);
    EXPECT(g_registered == 2 && g_scans == 2);
    teardown();
}

/* Everything that can fail in probe: each allocation in turn, a queue that is not there, a device that says nothing. */
static void test_probe_failures(void)
{
    unsigned refused = 0;
    for (long k = 1; k < 40; k++) {
        setup();
        add_unit(0, 0, 512, 2048, "a");
        g_alloc_fail_at = k;
        int rc = probe();
        if (rc != 0) {
            refused++;
            EXPECT(rc == -ENOMEM && S.vdev.priv == NULL);
        } else if (g_registered == 0) {   /* a disk's own memory: the host is up without it */
            EXPECT(k > 8);
        }
        g_alloc_fail_at = 0;
        teardown();
        if (rc == 0 && g_allocs < k)
            break;
    }
    EXPECT(refused >= 11);
    for (unsigned q = 1; q <= 3; q++) {
        setup();
        S.missing_queue = q;
        EXPECT(probe() == -ENODEV);
        teardown();
    }
    setup();
    add_unit(0, 0, 512, 2048, "a");
    S.silent = true;
    uint64_t before = g_now;
    EXPECT(probe() == -ETIMEDOUT && g_now - before < 11000000000 && logged("no answer in 10 s"));
    teardown();
    setup();
    add_unit(0, 0, 512, 2048, "a");
    g_refuse_register = 1;
    EXPECT(probe() == 0 && g_registered == 0);
    teardown();
}

static uint64_t g_seed = 88172645463325252ull;
static uint32_t rnd(uint32_t below)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return (uint32_t)(g_seed >> 11) % below;
}

/* A host that answers anything at all: no request is lost or answered twice, nothing is left behind. */
static void test_wild_host(void)
{
    for (unsigned round = 0; round < 60; round++) {
        setup();
        S.size = S.free_desc = 24 + rnd(232);
        S.per_lun = 1 + rnd(70);
        S.reverse = rnd(2) != 0;
        for (unsigned i = 0; i < 4; i++)
            add_unit(i, rnd(3), 512, 2048, "wild");
        EXPECT(probe() == 0 && g_registered == 4);
        static uint8_t buf[300][512];
        struct bio *io[300];
        unsigned n = 0;
        for (unsigned i = 0; i < 600; i++) {
            struct blkdev *bd = g_disk[rnd(4)];
            if (bd != NULL && n < 300) {
                io[n] = submit(bd, (enum bio_dir)(rnd(3)), rnd(2000), 1, buf[n]);
                n++;
            }
            struct unit *u = &g_unit[rnd(4)];
            if (rnd(4) == 0) {
                static const uint8_t statuses[] = { 0, 0, 2, 2, 2, 8, 0x28, 0x40, 0x18, 0xFF };
                say(u, (int)(rnd(4)), rnd(3) == 0 ? (uint8_t)(rnd(12)) : 0, statuses[rnd(10)],
                    (uint8_t)(rnd(16)), (uint8_t)(rnd(0x40)));
                u->sense[0] = (uint8_t)(0x6E + rnd(7));
                u->sense[1] = (uint8_t)rnd(256);
                u->io_only = rnd(8) != 0;
            }
            if (rnd(60) == 0) {
                u->there = !u->there;
                u->out = 0;
                event(1, 1 + rnd(2));
            }
            S.hold = rnd(3) == 0;
            g_now += rnd(200000000);
            step();
            if (rnd(5) == 0) {
                S.hold = false;
                S.kicked = true;
                passes(1);
            }
        }
        for (unsigned i = 0; i < 4; i++)
            g_unit[i].times = 0;
        if (rnd(2) == 0) {
            S.hold = false;
            S.kicked = true;
            for (unsigned i = 0; i < 100; i++) {
                g_now += 100000000;
                step();
                passes(1);
            }
            for (unsigned i = 0; i < n; i++)
                EXPECT(io[i]->status != -EINPROGRESS);
        }
        teardown();
        for (unsigned i = 0; i < n; i++) {
            EXPECT(io[i]->status != -EINPROGRESS && io[i]->scans == 1);
            free(io[i]);
        }
    }
}

int main(void)
{
    static const struct host_test tests[] = {
        { "scan", test_scan },
        { "segments", test_segments },
        { "full", test_full },
        { "answers", test_answers },
        { "again", test_again },
        { "shy-disk", test_shy_disk },
        { "hotplug", test_hotplug },
        { "late-let-go", test_late_let_go },
        { "remove", test_remove },
        { "probe-failures", test_probe_failures },
        { "wild-host", test_wild_host },
    };
    harness_klog_min = 99;
    harness_klog_hook = on_log;
    pthread_mutex_lock(&g_baton);
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
