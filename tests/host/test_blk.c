/*
 * test_blk.c - The block layer (kernel/block/blk.cee, kernel/include/kernel/blk.h) on the host: roadmap 2.0 SA7. A
 * digest (BLK_DIGEST says of what) over seeded rounds against drivers the test owns: registrations of every outcome (bad
 * geometry, a prefix that does not fit, names taken, out of letters), bios checked (direction, range, read-only, the
 * single buffer and the segment rules, DMA-able memory) and handed to a driver that accepts, refuses for a moment
 * (-EAGAIN: the pending queue, its resubmission and the redrain when nothing is in flight), fails or completes at
 * once; flush-before and force-unit-access writes as their sequence of flushes; completions local and remote,
 * injected faults; the timeout scan by the clock and by its own count, with skewed stamps, recovery deferring new
 * bios; resets; unregistration with its pause, its drain and the bios it fails; the synchronous helpers; the
 * lookups and the dump; and the test hooks (the parked submitter, the resubmission from a completion, the driver
 * hooks). Every return, every bio the driver sees, every completion with its status, every logged line and the
 * dump are in the digest. The threads, the clock, the allocator, the partitions and the completions are the
 * test's: the timeout thread runs one scan at a time, its sleep returning to the test.
 */

#define sched_yield libc_sched_yield   /* the kernel's returns nothing */
#include <pthread.h>
#undef sched_yield

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/completion.h>
#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/faultinject.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mutex.h>
#include <kernel/object.h>
#include <kernel/page.h>
#include <kernel/part.h>
#include <kernel/percpu.h>
#include <kernel/sched.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/wait.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The values blk.cee writes as its own constants. */
_Static_assert(EINVAL == 22 && ENOSPC == 28 && EEXIST == 17 && ENODEV == 19 && EROFS == 30 && EIO == 5 &&
                   ENOMEM == 12 && EAGAIN == 11 && BIO_READ == 0 && BIO_WRITE == 1 && BIO_FLUSH == 2 &&
                   BIO_PREFLUSH == 1 && BIO_FUA == 2 && BLK_TIMEOUT_NS == 30000000000ull &&
                   BLKDEV_NAME_MAX == 16 && PAGE_SIZE == 4096 &&
                   SCHED_PRIO_DEFAULT == 32 && FI_BLK_SUBMIT == 1 && FI_BLK_COMPLETE == 2 && KMEM_ZERO == 1,
               "blk.cee's errno.h, blk.h, page.h, thread.h, faultinject.h and kmalloc.h values");

/* Recorded on 2026-12-28, when the drain of the pending queue stopped nesting in itself. Until then it was the C's
 * (blk.c, 2026-11-05: 0xf136565ff61bcea3). The driver sees the waiting bios in another order where one is completed or
 * failed inside its submit, and nowhere else: with neither, the layer before and after give one digest
 * (docs/audit/2026-12-28-unbounded-recursion-report.md). */
#define BLK_DIGEST 0x5211c638d5c4c515ull
#define ROUNDS 20000u
#define SEED 0xC05F5FA2026B0013ull

static uint64_t g_rng, g_digest;

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static unsigned pick(unsigned n) { return (unsigned)(next() % n); }

static void mix(const void *bytes, size_t n)
{
    const uint8_t *b = bytes;
    for (size_t i = 0; i < n; i++) {
        g_digest ^= b[i];
        g_digest *= 0x100000001b3ull;
    }
}

static void note(uint32_t which, uint64_t value)
{
    mix(&which, sizeof(which));
    mix(&value, sizeof(value));
}

static void on_klog(int level, const char *line)
{
    note(1, (uint64_t)level);
    mix(line, strlen(line));
}

size_t (strlcpy)(char *dst, const char *src, size_t size)   /* parenthesised: a fortified libc makes strlcpy a macro */
{
    size_t n = strlen(src);
    if (size > 0) {
        size_t k = n < size - 1 ? n : size - 1;
        memcpy(dst, src, k);
        dst[k] = '\0';
    }
    return n;
}

/* ---- the allocator: malloc, counted; kmalloc fails when g_fail_in counts down to it ---- */

static int g_fail_in = -1;
static long g_live;

void *kmalloc(size_t size, unsigned flags)
{
    if (g_fail_in >= 0 && g_fail_in-- == 0) {
        note(2, 0);
        return NULL;
    }
    void *p = (flags & KMEM_ZERO) ? calloc(1, size) : malloc(size);
    if (p != NULL)
        g_live++;
    return p;
}

void *kzalloc(size_t size) { return kmalloc(size, KMEM_ZERO); }

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- the memory the devices reach: the direct map (harness.c's) starts at 64 KiB, so 0x200 is outside it ---- */

#define BAD_BUF ((void *)(uintptr_t)0x200)

bool dma_mappable(struct device *dev, const void *va, size_t len)
{
    note(3, (uintptr_t)dev);
    note(4, len);
    return (uintptr_t)va >= 0x10000 && pick(25) != 0;
}

/* ---- the CPU, the clock, the faults ---- */

static struct percpu g_cpu;
struct percpu *arch_percpu_get(void) { return &g_cpu; }

static uint64_t g_now = 1000000000ull;
uint64_t clock_now_ns(void) { return g_now; }

static unsigned g_fi_pct[2];   /* FI_BLK_SUBMIT, FI_BLK_COMPLETE */

bool faultinject_should_fail(enum fi_kind kind)
{
    EXPECT(kind == FI_BLK_SUBMIT || kind == FI_BLK_COMPLETE);
    bool fail = pick(100) < g_fi_pct[kind - FI_BLK_SUBMIT];
    note(5, (uint64_t)kind * 2 + fail);
    return fail;
}

/* ---- the one mutex, the partitions, the kobjects, the serial ---- */

static struct mutex *g_mutex;
static bool g_mutex_held;

void mutex_init(struct mutex *m, const char *name)
{
    g_mutex = m;
    mix(name, strlen(name));
}

void mutex_lock(struct mutex *m)
{
    EXPECT(m == g_mutex && !g_mutex_held);
    g_mutex_held = true;
}

void mutex_unlock(struct mutex *m)
{
    EXPECT(m == g_mutex && g_mutex_held);
    g_mutex_held = false;
}

void blk_part_init(void) { note(6, 0); }

void blk_part_remove(struct blkdev *disk)
{
    EXPECT(!g_mutex_held);
    note(7, 0);
    mix(disk->name, strlen(disk->name));
}

void kobject_init(struct kobject *obj, const struct kobject_type *type)
{
    memset(obj, 0, sizeof(*obj));
    obj->type = type;
    obj->refcount = 1;
    mix(type->name, strlen(type->name));
}

void kobject_track_code(struct kobject *obj, uintptr_t code)
{
    (void)obj;
    note(8, code != 0);
}

void kobject_get(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    obj->refcount++;
}

void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    if (--obj->refcount == 0)
        obj->type->release(obj);
}

void blk_serial_ascii(uint8_t const *in, uint32_t n, uint32_t swap, uint8_t *out, uint32_t cap)
{
    (void)in, (void)n, (void)swap, (void)out, (void)cap;
}

/* ---- the timeout thread: one scan per tick, its sleep returning to the test ---- */

static void (*g_thread_entry)(void *);
static void *g_thread_arg;
static char g_thread_storage[64];
static jmp_buf g_tick_jmp;
static bool g_scan_armed;

struct thread *thread_create(void (*entry)(void *arg), void *arg, const char *name, int priority)
{
    EXPECT(g_thread_entry == NULL);
    note(9, (uint64_t)priority);
    mix(name, strlen(name));
    g_thread_entry = entry;
    g_thread_arg = arg;
    return (struct thread *)g_thread_storage;
}

void thread_sleep_ns(uint64_t ns)
{
    EXPECT(!g_mutex_held);
    note(10, ns);
    if (g_scan_armed) {
        g_scan_armed = false;
        return;
    }
    longjmp(g_tick_jmp, 1);
}

static void scan(void)
{
    if (g_thread_entry == NULL)
        return;
    g_scan_armed = true;
    if (setjmp(g_tick_jmp) == 0)
        g_thread_entry(g_thread_arg);
}

/* sched_yield: time passes, and another CPU's submitter leaves the device the test named. */
static struct blkdev *g_yield_bd;
static void (*g_yield_hook)(void);

void sched_yield(void)
{
    if (g_yield_hook != NULL) {
        g_yield_hook();
        return;
    }
    note(11, 0);
    g_now += 1000000;
    if (g_yield_bd != NULL && g_yield_bd->submitting > 0)
        g_yield_bd->submitting--;
}

/* ---- the driver: bios held in one queue for every device, accepted, refused or completed at once ---- */

#define NDEV 8
#define QMAX 64

struct tdev {
    struct blkdev bd;
    unsigned slot;
    unsigned limit;      /* in flight before -EAGAIN; 0: no limit */
    unsigned held;       /* in flight now */
    unsigned now_pct;    /* completed inside submit */
    unsigned refuse_pct; /* refused (mostly -EAGAIN, now and then -EIO) */
    unsigned timeout_mode;
    bool registered;
};

static struct tdev *g_dev[NDEV];
static struct bio *g_q[QMAX];
static unsigned g_queued;
static unsigned g_live_devs;

static unsigned slot_of(const struct blkdev *bd) { return ((const struct tdev *)bd)->slot; }

static int draw_status(void) { return pick(6) == 0 ? -EIO : 0; }

/* Take the i'th held bio off the queue, before anything completes it. */
static struct bio *take(unsigned i)
{
    struct bio *b = g_q[i];
    memmove(&g_q[i], &g_q[i + 1], (g_queued - i - 1) * sizeof(g_q[0]));
    g_queued--;
    ((struct tdev *)b->dev)->held--;
    return b;
}

static void complete_at(unsigned i, int status)
{
    g_cpu.cpu_id = pick(3) == 0 ? 1 : 0;
    note(12, i);
    struct bio *b = take(i);
    bio_complete(b, status);
}

/* What a driver's teardown does: complete everything it holds for `bd`, with `status`, or (DRAWN) as the device
 * left each: a recovery finds some requests already done. */
#define DRAWN 1
static void fail_held(struct blkdev *bd, int status)
{
    for (unsigned i = 0; i < g_queued;) {
        if (g_q[i]->dev == bd)
            complete_at(i, status == DRAWN ? draw_status() : status);
        else
            i++;
    }
}

static int tdev_submit(struct blkdev *bd, struct bio *bio)
{
    struct tdev *d = (struct tdev *)bd;
    note(13, d->slot);
    note(14, bio->dir);
    note(15, bio->sector);
    note(16, bio->nsectors);
    note(17, bio->flags);
    note(18, (uint64_t)(int64_t)bio->status);
    note(19, bio->nr_vecs);
    if (bio->dir != BIO_FLUSH)   /* a driver walks the segments */
        for (unsigned i = 0; i < bio_segments(bio); i++) {
            struct bio_vec v;
            bio_segment(bio, i, &v);
            note(53, (uintptr_t)v.buf & 4095);
            note(54, v.len);
        }
    if (pick(100) < d->refuse_pct) {
        int rc = pick(5) == 0 ? -EIO : -EAGAIN;
        note(20, (uint64_t)(int64_t)rc);
        return rc;
    }
    if ((d->limit != 0 && d->held >= d->limit) || g_queued == QMAX) {
        note(21, d->held);
        return -EAGAIN;
    }
    if (pick(100) < d->now_pct) {
        g_cpu.cpu_id = 0;
        bio_complete(bio, draw_status());
        return 0;
    }
    g_q[g_queued++] = bio;
    d->held++;
    return 0;
}

static void submit_one(struct tdev *d);

static void tdev_timeout(struct blkdev *bd, struct bio *bio)
{
    struct tdev *d = (struct tdev *)bd;
    note(22, d->slot);
    note(23, d->timeout_mode);
    EXPECT(g_mutex_held && bd->recovering);
    if (pick(4) == 0)   /* another CPU's submitter, arriving during the recovery */
        submit_one(d);
    if (d->timeout_mode == 1) {   /* the reset kind: everything it holds completes, most of it failed */
        fail_held(bd, pick(2) ? DRAWN : -EIO);
        return;
    }
    for (unsigned i = 0; i < g_queued; i++)
        if (g_q[i] == bio) {
            note(24, i);
            if (d->timeout_mode == 0)
                complete_at(i, -ETIMEDOUT);
            return;   /* mode 2: found, and left to the device */
        }
    note(25, 0);   /* already completed */
}

static unsigned g_released;

static void tdev_release(struct blkdev *bd)
{
    struct tdev *d = (struct tdev *)bd;
    note(26, d->slot);
    mix(bd->name, strlen(bd->name));
    EXPECT(!d->registered && d->held == 0);
    g_dev[d->slot] = NULL;
    g_live_devs--;
    g_released++;
    free(d);
}

static const struct blkdev_ops ops_timeout = { .submit = tdev_submit, .release = tdev_release, .timeout = tdev_timeout };
static const struct blkdev_ops ops_plain = { .submit = tdev_submit, .release = tdev_release };
static const struct blkdev_ops ops_no_release = { .submit = tdev_submit };
static const struct blkdev_ops ops_no_submit = { .release = tdev_release };

/* ---- the bios: a pool, each with its own buffer of five pages ---- */

#define NBIO 48
#define BUF_BYTES (5 * 4096)

struct tbio {
    struct bio bio;
    struct bio_vec vecs[6];
    uint8_t *buf;
    unsigned id;
    bool busy;
    bool resubmit;   /* its done puts it back in the pending queue once */
};

static struct tbio g_bios[NBIO];

static void tbio_done(struct bio *bio)
{
    struct tbio *t = (struct tbio *)bio;
    note(27, t->id);
    note(28, (uint64_t)(int64_t)bio->status);
    note(29, bio->arg == t);
    EXPECT(t->busy);
    struct tdev *d = (struct tdev *)bio->dev;
    if (t->resubmit && d->registered && pick(2)) {
        t->resubmit = false;
        note(30, t->id);
        blk_test_resubmit_from_done(bio);
        return;
    }
    t->busy = false;
}

static struct tbio *free_bio(void)
{
    unsigned start = pick(NBIO);
    for (unsigned k = 0; k < NBIO; k++) {
        struct tbio *t = &g_bios[(start + k) % NBIO];
        if (!t->busy)
            return t;
    }
    return NULL;
}

/* The segments of `total` bytes from `start`, cut at page boundaries, then perhaps broken one way. */
static unsigned build_vecs(struct tbio *t, uint8_t *start, size_t total)
{
    unsigned n = 0;
    uint8_t *p = start;
    size_t left = total;
    while (left > 0 && n < 6) {
        size_t room = 4096 - ((uintptr_t)p & 4095);
        size_t len = room < left ? room : left;
        t->vecs[n].buf = p;
        t->vecs[n].len = (uint32_t)len;
        n++;
        p += len;
        left -= len;
    }
    unsigned which = pick(n);
    switch (pick(9)) {
    case 0: t->vecs[which].len = 0; break;
    case 1: t->vecs[which].buf = (uint8_t *)t->vecs[which].buf + 512; break;
    case 2: t->vecs[which].len += 512; break;
    case 3: t->vecs[which].buf = NULL; break;
    case 4: t->vecs[which].buf = BAD_BUF; break;
    default: break;
    }
    return n;
}

static struct tdev *live_dev(void)
{
    if (g_live_devs == 0)
        return NULL;
    unsigned start = pick(NDEV);
    for (unsigned k = 0; k < NDEV; k++) {
        struct tdev *d = g_dev[(start + k) % NDEV];
        if (d != NULL && d->registered)
            return d;
    }
    return NULL;
}

static void submit_one(struct tdev *d)
{
    struct tbio *t = free_bio();
    if (t == NULL)
        return;
    struct blkdev *bd = &d->bd;
    memset(&t->bio, 0, sizeof(t->bio));
    t->bio.dev = bd;
    unsigned dir = pick(12);
    t->bio.dir = dir < 5 ? BIO_READ : dir < 10 ? BIO_WRITE : dir == 10 ? BIO_FLUSH : (enum bio_dir)3;
    unsigned f = pick(10);
    t->bio.flags = f == 0 ? BIO_PREFLUSH : f == 1 ? BIO_FUA : f == 2 ? (BIO_PREFLUSH | BIO_FUA) : 0;
    if (t->bio.dir == BIO_FLUSH) {
        if (pick(8) == 0)
            t->bio.sector = 1;
        if (pick(8) == 0)
            t->bio.nsectors = 1;
    } else {
        unsigned ns = pick(12) == 0 ? 0 : 1 + pick(bd->max_sectors + (pick(8) == 0));
        t->bio.nsectors = ns;
        unsigned where = pick(10);
        t->bio.sector = where == 0 ? bd->capacity : where == 1 ? bd->capacity - pick(4) : pick((unsigned)bd->capacity);
        size_t total = (size_t)ns * bd->sector_size;
        size_t off = (size_t)pick(8) * 512;
        if (off + total > BUF_BYTES)
            off = 0;
        if (total > BUF_BYTES)
            total = BUF_BYTES;
        unsigned shape = pick(10);
        if (shape < 5) {
            t->bio.buf = t->buf + off;
        } else if (shape == 5) {
            t->bio.buf = pick(2) ? NULL : BAD_BUF;
        } else if (total > 0) {
            t->bio.nr_vecs = build_vecs(t, t->buf + off, total);
            t->bio.vecs = pick(15) == 0 ? NULL : t->vecs;
        } else {
            t->bio.buf = t->buf;
        }
    }
    unsigned bad = pick(40);
    t->bio.done = bad == 0 ? NULL : tbio_done;
    if (bad == 1)
        t->bio.dev = NULL;
    t->bio.arg = t;
    t->resubmit = pick(10) == 0;
    list_init(&t->bio.link);
    t->busy = true;
    int rc = blk_submit(&t->bio);
    note(31, (uint64_t)(int64_t)rc);
    if (rc != 0)
        t->busy = false;
}

/* ---- the completions the synchronous helpers wait on: the driver completes held bios until it is done ---- */

void completion_init(struct completion *c, const char *name)
{
    mix(name, strlen(name));
    c->done = 0;
}

void complete(struct completion *c)
{
    note(32, 0);
    c->done = 1;
}

void wait_for_completion(struct completion *c)
{
    while (!c->done) {
        if (g_queued == 0) {
            EXPECT(!"a synchronous wait with nothing in flight");
            return;
        }
        unsigned i = pick(g_queued);   /* each draw in a statement of its own: C leaves the order of arguments open */
        complete_at(i, draw_status());
    }
}

static uint8_t *g_sync_buf;

static void sync_one(struct tdev *d)
{
    struct blkdev *bd = &d->bd;
    unsigned what = pick(5);
    uint32_t n = pick(10) == 0 ? 0 : 1 + pick(3 * bd->max_sectors);
    if ((size_t)n * bd->sector_size > 16 * 4096)
        n = (uint32_t)(16 * 4096 / bd->sector_size);
    uint64_t sector = pick(10) == 0 ? bd->capacity : pick((unsigned)bd->capacity);
    void *buf = pick(15) == 0 ? NULL : g_sync_buf;
    int rc;
    switch (what) {
    case 0: rc = blk_read(bd, sector, n, buf); break;
    case 1: rc = blk_write(bd, sector, n, buf); break;
    case 2: rc = blk_write_flags(bd, sector, n, buf, pick(4)); break;
    default: rc = blk_flush(bd); break;
    }
    note(33, what);
    note(34, (uint64_t)(int64_t)rc);
}

/* ---- registration and removal ---- */

static const char *const g_names[] = { "nv0", "nv1", "nv2", "", "0123456789abcdef" };

static struct tdev *new_dev(unsigned slot)
{
    struct tdev *d = calloc(1, sizeof(*d));
    d->slot = slot;
    struct blkdev *bd = &d->bd;
    unsigned o = pick(20);
    bd->ops = o == 0 ? NULL : o == 1 ? &ops_no_release : o == 2 ? &ops_no_submit : pick(3) ? &ops_timeout : &ops_plain;
    unsigned ss = pick(16);
    bd->sector_size = ss == 0 ? 256 : ss == 1 ? 1000 : ss < 6 ? 4096 : 512;
    bd->capacity = pick(25) == 0 ? 0 : 64 + pick(4000);
    unsigned ms = bd->sector_size == 4096 ? 4 : 32;
    bd->max_sectors = pick(25) == 0 ? 0 : 1 + pick(ms);
    bd->read_only = pick(6) == 0;
    bd->dev = pick(3) == 0 ? (struct device *)(uintptr_t)0x5000 : NULL;
    bd->max_segments = pick(5);
    bd->nr_queues = pick(2) * 2;
    unsigned t = pick(4);
    bd->timeout_ns = t == 0 ? 0 : t == 1 ? UINT64_MAX : t == 2 ? 300000000ull : 2000000000ull;
    d->limit = pick(3) == 0 ? 0 : 1 + pick(4);
    d->now_pct = pick(3) * 25;
    d->refuse_pct = pick(3) == 0 ? 20 : 0;
    d->timeout_mode = pick(3);
    return d;
}

static void register_one(void)
{
    unsigned slot = NDEV;
    for (unsigned i = 0; i < NDEV; i++)
        if (g_dev[i] == NULL) {
            slot = i;
            break;
        }
    if (slot == NDEV)
        return;
    struct tdev *d = new_dev(slot);
    int rc;
    unsigned how = pick(10);
    if (how < 6) {
        static const char *const prefixes[] = { "vd", "sd", "abcdefghijklmno", "abcdefghijklmn" };
        rc = blk_register(&d->bd, prefixes[pick(4)]);
    } else {
        rc = blk_register_named(&d->bd, how == 9 ? NULL : g_names[pick(5)]);
    }
    note(35, (uint64_t)(int64_t)rc);
    if (rc != 0) {
        free(d);
        return;
    }
    mix(d->bd.name, strlen(d->bd.name));
    note(36, d->bd.max_segments);
    note(37, d->bd.timeout_ns);
    note(38, d->bd.nr_queues);
    d->registered = true;
    g_dev[slot] = d;
    g_live_devs++;
}

/* The parked submitter: the hold armed and already released (one CPU: nothing else would let it out). */
static void park_one(struct tdev *d)
{
    blk_test_hold_in_driver(true);
    blk_test_release_in_driver();
    submit_one(d);
    note(39, blk_test_submitter_parked());
}

static void unregister_one(struct tdev *d)
{
    struct blkdev *bd = &d->bd;
    if (pick(4) == 0)
        park_one(d);
    blk_test_unregister_pause(pick(4) == 0 ? 1 + pick(3) : 0);
    if (pick(3) == 0) {
        bd->submitting = 1 + pick(3);   /* submitters inside the driver, on other CPUs */
        g_yield_bd = bd;
    }
    blk_unregister(bd);
    g_yield_bd = NULL;
    blk_test_unregister_pause(0);
    d->registered = false;
    note(40, blk_test_unregister_spins());
    note(41, blk_test_drain_ordered());
    blk_test_hold_in_driver(false);
    if (pick(2)) {   /* a submitter that comes late */
        struct tbio *t = free_bio();
        if (t != NULL) {
            memset(&t->bio, 0, sizeof(t->bio));
            t->bio.dev = bd;
            t->bio.done = tbio_done;
            note(42, (uint64_t)(int64_t)blk_submit(&t->bio));
        }
    }
    fail_held(bd, -EIO);
    blkdev_put(bd);   /* the creator's */
}

static int g_reinit_rc;

static int reinit(struct blkdev *bd)
{
    note(43, slot_of(bd));
    EXPECT(g_mutex_held && bd->recovering && bd->submitting == 0);
    fail_held(bd, pick(2) ? DRAWN : -EIO);
    return g_reinit_rc;
}

static void reset_one(struct tdev *d)
{
    struct blkdev *bd = &d->bd;
    g_reinit_rc = pick(4) == 0 ? -EIO : 0;
    if (pick(3) == 0) {
        bd->submitting = 1 + pick(2);
        g_yield_bd = bd;
    }
    note(44, (uint64_t)(int64_t)blk_reset(bd, reinit));
    g_yield_bd = NULL;
}

/* ---- the lookups and the dump ---- */

static void dump(void)
{
    fflush(stdout);
    FILE *f = tmpfile();
    EXPECT(f != NULL);
    int saved = dup(1);
    dup2(fileno(f), 1);
    blk_dump();
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    rewind(f);
    char text[4096];
    size_t n = fread(text, 1, sizeof(text), f);
    mix(text, n);
    note(45, n);
    fclose(f);
}

static void lookups(void)
{
    struct tdev *d = live_dev();
    const char *name = d != NULL && pick(4) ? d->bd.name : g_names[pick(5)];
    struct blkdev *b = blk_find(name);
    note(46, b != NULL ? slot_of(b) + 1 : 0);
    if (b != NULL)
        blkdev_put(b);
    unsigned count = blk_count();
    note(47, count);
    unsigned at = pick(count + 2);
    b = blk_nth(at);
    note(48, b != NULL ? slot_of(b) + 1 : 0);
    /* The same one by name, with nobody's hold on it but the look's before. */
    char there[16] = "";
    uint64_t bytes = 0;
    unsigned refs = b != NULL ? b->obj.refcount : 0;
    EXPECT(blk_nth_name(at, there, &bytes) == (b != NULL));
    if (b != NULL) {
        EXPECT(memcmp(there, b->name, 16) == 0 && bytes == b->capacity * b->sector_size);
        EXPECT(b->obj.refcount == refs);
        blkdev_put(b);
    }
}

static unsigned g_hook_releases;
static unsigned hook_releases(void) { return ++g_hook_releases; }
static const struct blk_test_driver_hooks g_hooks = { .driver = "tdev", .releases = hook_releases };

static void hooks(void)
{
    blk_test_driver_hooks_set(pick(2) ? &g_hooks : NULL);
    const struct blk_test_driver_hooks *h = blk_test_driver_hooks(pick(2) ? "tdev" : "other");
    note(49, h != NULL ? h->releases() : 0);
    note(50, blk_test_tick());
}

/* ---- the run ---- */

static void out_of_letters(void)
{
    struct tdev *all[27];
    for (unsigned i = 0; i < 27; i++) {
        all[i] = calloc(1, sizeof(*all[i]));
        all[i]->slot = i;
        all[i]->bd.ops = &ops_plain;
        all[i]->bd.sector_size = 512;
        all[i]->bd.capacity = 8;
        all[i]->bd.max_sectors = 8;
        int rc = blk_register(&all[i]->bd, "z");
        note(51, (uint64_t)(int64_t)rc);
        if (rc != 0) {
            free(all[i]);
            all[i] = NULL;
        }
    }
    EXPECT(all[26] == NULL);
    note(52, blk_count());
    for (unsigned i = 0; i < 26; i++) {
        g_dev[0] = all[i];   /* tdev_release clears the slot it names */
        all[i]->slot = 0;
        g_live_devs++;
        blk_unregister(&all[i]->bd);
        blkdev_put(&all[i]->bd);
    }
}

/* Ten requests a stalled device holds: one scan reports the eight it has room for, the next the other two. */
static void stalled(void)
{
    struct tdev *d = calloc(1, sizeof(*d));
    d->bd.ops = &ops_timeout;
    d->bd.sector_size = 512;
    d->bd.capacity = 1024;
    d->bd.max_sectors = 8;
    d->bd.timeout_ns = 300000000ull;
    d->timeout_mode = 2;
    note(55, (uint64_t)(int64_t)blk_register_named(&d->bd, "stall0"));
    d->registered = true;
    g_dev[0] = d;
    g_live_devs++;
    for (unsigned i = 0; i < 10; i++) {
        struct tbio *t = &g_bios[i];
        memset(&t->bio, 0, sizeof(t->bio));
        t->bio.dev = &d->bd;
        t->bio.dir = BIO_READ;
        t->bio.sector = i;
        t->bio.nsectors = 1;
        t->bio.buf = t->buf;
        t->bio.done = tbio_done;
        t->bio.arg = t;
        t->busy = true;
        note(56, (uint64_t)(int64_t)blk_submit(&t->bio));
    }
    for (unsigned i = 0; i < 4; i++) {
        g_now += 500000000ull;
        scan();
    }
    note(57, d->bd.timeouts);
    unregister_one(d);
}

static void test_digest(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    harness_klog_hook = on_klog;
    harness_klog_min = KLOG_ERROR + 1;   /* the timeouts' warnings are expected, by the thousand */
    pmm_hhdm_base = 0x10000;
    pmm_hhdm_limit = 1ull << 62;
    for (unsigned i = 0; i < NBIO; i++) {
        g_bios[i].id = i;
        g_bios[i].buf = aligned_alloc(4096, BUF_BYTES);
    }
    g_sync_buf = aligned_alloc(4096, 16 * 4096);

    blk_init();
    out_of_letters();
    stalled();
    for (unsigned round = 0; round < ROUNDS; round++) {
        if (round % 2000 == 0) {
            g_fi_pct[0] = round / 2000 % 3 == 1 ? 5 : 0;
            g_fi_pct[1] = round / 2000 % 3 == 2 ? 5 : 0;
            blk_test_set_issue_skew_ns(pick(3) == 0 ? 3600000000000ull : 0);
        }
        struct tdev *d = live_dev();
        unsigned what = pick(100);
        if (d == NULL || what < 4) {
            register_one();
        } else if (what < 6) {
            unregister_one(d);
        } else if (what < 46) {
            submit_one(d);
        } else if (what < 66) {
            unsigned k = 1 + pick(4);
            while (k-- > 0 && g_queued > 0) {
                unsigned i = pick(g_queued);
                complete_at(i, draw_status());
            }
        } else if (what < 76) {
            unsigned step = pick(4);
            g_now += step == 0 ? 0 : step == 1 ? 100000000ull : step == 2 ? 500000000ull : 31000000000ull;
            scan();
        } else if (what < 80) {
            reset_one(d);
        } else if (what < 88) {
            sync_one(d);
        } else if (what < 94) {
            lookups();
        } else if (what < 96) {
            g_fail_in = pick(2);   /* the next sequence's allocation fails, or the one after */
            submit_one(d);
            g_fail_in = -1;
        } else if (what < 98) {
            hooks();
        } else {
            dump();
        }
    }
    /* Everything is completed, removed and released. */
    for (unsigned i = 0; i < NDEV; i++)
        if (g_dev[i] != NULL && g_dev[i]->registered)
            unregister_one(g_dev[i]);
    EXPECT(g_queued == 0 && g_live_devs == 0);
    for (unsigned i = 0; i < NBIO; i++) {
        EXPECT(!g_bios[i].busy);
        free(g_bios[i].buf);
    }
    free(g_sync_buf);
    EXPECT(g_live == 0);
    harness_klog_hook = NULL;
    harness_klog_min = KLOG_WARN;
    g_fi_pct[0] = g_fi_pct[1] = 0;
    blk_test_set_issue_skew_ns(0);
    printf("  blk digest 0x%016llx over %u rounds, %u devices released\n", (unsigned long long)g_digest, ROUNDS,
           g_released);
    EXPECT(g_digest == BLK_DIGEST);
}

/*
 * ---- a completion that resubmits while a thread removes or resets the device ----
 *
 * The other CPU is a pthread, and the two run one at a time: the remover starts where the test puts it, inside the
 * driver's submit called by a completion's drain, and gives the turn back when it has to wait (sched_yield) or is done.
 */
static pthread_mutex_t g_turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_turn_cond = PTHREAD_COND_INITIALIZER;
static bool g_turn_remover, g_remover_done;
static pthread_t g_remover;

static void turn_to(bool remover)
{
    pthread_mutex_lock(&g_turn_lock);
    g_turn_remover = remover;
    pthread_cond_broadcast(&g_turn_cond);
    while (g_turn_remover == remover && !(remover && g_remover_done))
        pthread_cond_wait(&g_turn_cond, &g_turn_lock);
    pthread_mutex_unlock(&g_turn_lock);
}

static void remover_waits(void) { turn_to(false); }

struct rdev {
    struct blkdev bd;
    struct bio *held[4];
    unsigned nheld, limit;
    bool inside;                 /* a submitter is in the driver */
    bool queue_gone;             /* the driver freed its queue: a submit now is the kernel's page fault */
    unsigned after_gone;         /* submits that came then */
    void *(*race)(void *);       /* started from the next submit, which is then refused */
};

struct rbio {
    struct bio bio;
    int status;
    unsigned done;
};

static void rbio_done(struct bio *b)
{
    struct rbio *r = (struct rbio *)b;
    r->status = b->status;
    r->done++;
}

static int rdev_submit(struct blkdev *bd, struct bio *b)
{
    struct rdev *d = (struct rdev *)bd;
    if (d->queue_gone) {
        d->after_gone++;
        return -EIO;
    }
    if (d->race != NULL) {
        void *(*race)(void *) = d->race;
        d->race = NULL;
        d->inside = true;
        g_yield_hook = remover_waits;
        g_remover_done = false;
        g_turn_remover = true;
        pthread_create(&g_remover, NULL, race, d);
        turn_to(true);           /* until it waits for this submitter, or got past it */
        d->inside = false;
        return -EAGAIN;          /* the ring is full again: another CPU's submitter had the slot */
    }
    if (d->nheld >= d->limit)
        return -EAGAIN;
    d->held[d->nheld++] = b;
    return 0;
}

static void rdev_release(struct blkdev *bd) { (void)bd; }
static const struct blkdev_ops ops_race = { .submit = rdev_submit, .release = rdev_release };

static void rdev_complete(struct rdev *d, unsigned i, int status)
{
    struct bio *b = d->held[i];
    memmove(&d->held[i], &d->held[i + 1], (d->nheld - i - 1) * sizeof(d->held[0]));
    d->nheld--;
    bio_complete(b, status);
}

static void remover_end(void)
{
    pthread_mutex_lock(&g_turn_lock);
    g_turn_remover = false;
    g_remover_done = true;
    pthread_cond_broadcast(&g_turn_cond);
    pthread_mutex_unlock(&g_turn_lock);
}

/* A driver's remove: the unregister, the queue freed, then what was left in the slots (virtio_blk.c, vblk_remove). */
static void *remover(void *arg)
{
    struct rdev *d = arg;
    blk_unregister(&d->bd);
    EXPECT(!d->inside);          /* the driver may free its queue now */
    d->queue_gone = true;
    while (d->nheld > 0)
        rdev_complete(d, 0, -EIO);
    remover_end();
    return NULL;
}

static unsigned g_reinits;

static int race_reinit(struct blkdev *bd)
{
    struct rdev *d = (struct rdev *)bd;
    EXPECT(!d->inside);
    g_reinits++;
    while (d->nheld > 0)
        rdev_complete(d, 0, -EIO);
    return 0;
}

static void *resetter(void *arg)
{
    struct rdev *d = arg;
    EXPECT(blk_reset(&d->bd, race_reinit) == 0);
    remover_end();
    return NULL;
}

static void remover_join(void)
{
    while (!g_remover_done)
        turn_to(true);
    pthread_join(g_remover, NULL);
    g_yield_hook = NULL;
}

static void rdev_open(struct rdev *d, unsigned limit)
{
    memset(d, 0, sizeof(*d));
    d->bd.ops = &ops_race;
    d->bd.sector_size = 512;
    d->bd.capacity = 64;
    d->bd.max_sectors = 8;
    d->limit = limit;
    EXPECT(blk_register_named(&d->bd, "race0") == 0);
}

static uint8_t g_race_buf[4096] __attribute__((aligned(4096)));

static void rbio_submit(struct rdev *d, struct rbio *r, unsigned flags)
{
    memset(r, 0, sizeof(*r));
    r->bio = (struct bio){ .dev = &d->bd, .dir = flags != 0 ? BIO_WRITE : BIO_READ, .nsectors = 1, .flags = flags,
                           .buf = g_race_buf, .done = rbio_done };
    EXPECT(blk_submit(&r->bio) == 0);
}

/* The bio a completion took off the queue is refused while the device is removed: it goes back on the queue before
 * the unregister empties it, and not after, when only the driver's last completions would find it. */
static void test_drain_unregister(void)
{
    static struct rdev d;
    struct rbio r[3];
    harness_klog_min = KLOG_ERROR + 1;
    rdev_open(&d, 2);
    for (unsigned i = 0; i < 3; i++)
        rbio_submit(&d, &r[i], 0);
    d.race = remover;
    rdev_complete(&d, 0, 0);     /* its slot is free: the third goes in, and meets the removal there */
    remover_join();
    EXPECT(d.after_gone == 0);
    EXPECT(r[0].done == 1 && r[0].status == 0);
    EXPECT(r[1].done == 1 && r[1].status == -EIO);
    EXPECT(r[2].done == 1 && r[2].status == -ENODEV);
    blkdev_put(&d.bd);
    harness_klog_min = KLOG_WARN;
}

/* The same against a reset: the queue is not rebuilt under the submitter, and the bio goes in when it is. */
static void test_drain_reset(void)
{
    static struct rdev d;
    struct rbio r[3];
    harness_klog_min = KLOG_ERROR + 1;
    rdev_open(&d, 2);
    for (unsigned i = 0; i < 3; i++)
        rbio_submit(&d, &r[i], 0);
    g_reinits = 0;
    d.race = resetter;
    rdev_complete(&d, 0, 0);
    remover_join();
    EXPECT(g_reinits == 1 && r[1].done == 1 && r[1].status == -EIO);
    EXPECT(r[2].done == 0 && d.nheld == 1);
    rdev_complete(&d, 0, 0);
    EXPECT(r[2].done == 1 && r[2].status == 0);
    blk_unregister(&d.bd);
    blkdev_put(&d.bd);
    harness_klog_min = KLOG_WARN;
}

/* A flagged write's flush is still at the device when it is removed: its write is refused, not sent after it. */
static void test_sequence_unregister(void)
{
    static struct rdev d;
    struct rbio before, after;
    harness_klog_min = KLOG_ERROR + 1;
    rdev_open(&d, 2);
    rbio_submit(&d, &before, BIO_PREFLUSH);
    rbio_submit(&d, &after, BIO_FUA);
    blk_unregister(&d.bd);
    d.queue_gone = true;
    while (d.nheld > 0)
        rdev_complete(&d, 0, 0);   /* done at the device before it went */
    EXPECT(d.after_gone == 0);
    EXPECT(before.done == 1 && before.status == -ENODEV);
    EXPECT(after.done == 1 && after.status == -ENODEV);
    blkdev_put(&d.bd);
    harness_klog_min = KLOG_WARN;
}

/*
 * ---- how deep a drain goes: the stack is the same for one waiting bio and for many ----
 *
 * The driver holds the first bio, so the rest wait. When it is completed, every one that waited is finished inside the
 * driver's submit, as a flush is by a disk with no write cache (virtio_blk.c, ahci.c), or refused there with -EIO.
 * A drain that goes round has the frame of each one's done at the same place; one that nests has each further down.
 */
#define NESTBIOS 200

struct nestdev {
    struct blkdev bd;
    struct bio *first;
    bool refuse;             /* refuse the ones that waited, or complete them at once */
    bool busy_once;          /* once: another request completes inside the submit, which then says -EAGAIN */
    struct bio *second;
    unsigned order;
};

static struct nestdev g_nest;

struct nbio {
    struct bio bio;
    unsigned done, at;
    int status;
    uintptr_t frame;
};

static void nbio_done(struct bio *b)
{
    struct nbio *n = (struct nbio *)b;
    n->frame = (uintptr_t)__builtin_frame_address(0);
    n->status = b->status;
    n->at = g_nest.order++;
    n->done++;
}

static int nest_submit(struct blkdev *bd, struct bio *b)
{
    (void)bd;
    if (g_nest.first == NULL) {
        g_nest.first = b;
        return 0;
    }
    if (g_nest.busy_once) {
        if (g_nest.second == NULL) {
            g_nest.second = b;
            return 0;
        }
        g_nest.busy_once = false;
        bio_complete(g_nest.first, 0);
        return -EAGAIN;
    }
    if (g_nest.refuse)
        return -EIO;
    bio_complete(b, 0);
    return 0;
}

static void nest_release(struct blkdev *bd) { (void)bd; }
static const struct blkdev_ops ops_nest = { .submit = nest_submit, .release = nest_release };

static struct nbio g_nbios[NESTBIOS];

static void nest_open(void)
{
    memset(&g_nest, 0, sizeof(g_nest));
    memset(g_nbios, 0, sizeof(g_nbios));
    g_nest.bd.ops = &ops_nest;
    g_nest.bd.sector_size = 512;
    g_nest.bd.capacity = 64;
    g_nest.bd.max_sectors = 8;
    EXPECT(blk_register_named(&g_nest.bd, "nest0") == 0);
}

static void nest_flush(unsigned i)
{
    g_nbios[i].bio = (struct bio){ .dev = &g_nest.bd, .dir = BIO_FLUSH, .done = nbio_done };
    EXPECT(blk_submit(&g_nbios[i].bio) == 0);
}

/* The first bio at the driver, the others parked while the device recovers, then its completion. */
static void nest_run(bool refuse)
{
    nest_open();
    g_nest.refuse = refuse;
    nest_flush(0);
    g_nest.bd.recovering = 1;
    for (unsigned i = 1; i < NESTBIOS; i++)
        nest_flush(i);
    EXPECT(g_nest.order == 0 && g_nest.bd.requeued == NESTBIOS - 1);
    g_nest.bd.recovering = 0;
    bio_complete(g_nest.first, 0);
    for (unsigned i = 0; i < NESTBIOS; i++)
        EXPECT(g_nbios[i].done == 1 && g_nbios[i].at == i && g_nbios[i].status == (refuse && i > 0 ? -EIO : 0));
    printf("  %u waiting bios %s: %zu bytes of stack from the first to the last\n", NESTBIOS - 1,
           refuse ? "refused" : "completed at once", (size_t)(g_nbios[1].frame - g_nbios[NESTBIOS - 1].frame));
    EXPECT(g_nbios[1].frame == g_nbios[NESTBIOS - 1].frame);
    blk_unregister(&g_nest.bd);
    blkdev_put(&g_nest.bd);
}

static void test_drain_depth_complete(void) { nest_run(false); }
static void test_drain_depth_refuse(void) { nest_run(true); }

/* A completion inside the drain's own submit leaves the drain to go on: a refusal in that same submit is tried again,
 * although the driver still holds a bio whose completion would have come. */
static void test_drain_again(void)
{
    nest_open();
    g_nest.bd.recovering = 1;
    for (unsigned i = 0; i < 4; i++)
        nest_flush(i);
    g_nest.bd.recovering = 0;
    g_nest.busy_once = true;
    nest_flush(4);   /* drains: 0 and 1 are held, 2 is refused while 0 completes, then 2, 3 and 4 complete at once */
    EXPECT(g_nbios[0].done == 1 && g_nbios[1].done == 0);
    for (unsigned i = 2; i < 5; i++)
        EXPECT(g_nbios[i].done == 1 && g_nbios[i].status == 0 && g_nbios[i].at == i - 1);
    bio_complete(g_nest.second, 0);
    EXPECT(g_nbios[1].done == 1);
    blk_unregister(&g_nest.bd);
    blkdev_put(&g_nest.bd);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "blk_digest", test_digest },
        { "blk_drain_unregister", test_drain_unregister },
        { "blk_drain_reset", test_drain_reset },
        { "blk_sequence_unregister", test_sequence_unregister },
        { "blk_drain_depth_complete", test_drain_depth_complete },
        { "blk_drain_depth_refuse", test_drain_depth_refuse },
        { "blk_drain_again", test_drain_again },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
