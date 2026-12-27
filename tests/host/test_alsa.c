/*
 * test_alsa.c - ALSA's interface (kernel-services/audio/alsa.cee) over dsp.cee, with a card that is the test's: a ring
 * that is played when the test, or a program's wait, lets time pass, and what was played is kept.
 *
 * alsa_narrow is asked about random tables, and its answer compared with a list of every setting the card has, made
 * here a second time; then a program's way through the interface is gone, as alsa-lib goes it, and off it.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mutex.h>
#include <kernel/percpu.h>
#include <kernel/sched.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#include <kernel/dsp_types.h>
#include <uapi/cosmo/syscall.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int alsa_narrow(uint32_t *table, uint32_t rates, uint32_t ring, uint32_t step, bool choose);
void alsa_dev_init(void);

/* ---- the card ---- */

enum { RING = 65536, STEP = 4096, R44100 = 1 << 5, R48000 = 1 << 6, R96000 = 1 << 8 };
static _Alignas(8) uint8_t g_ring[RING];
static uint32_t g_length = RING;
static uint32_t g_place, g_rate, g_starts;
static bool g_on, g_there;
static int g_refuses;             /* what the card says to a rate */
static int16_t g_heard[2 * 400000];
static size_t g_frames;

static void others_turn(void);
static int card_prepare(void *arg, uint32_t rate)
{
    EXPECT(arg == g_ring && !g_on && harness_locks_held() == 0);
    others_turn();
    if (g_refuses != 0)
        return g_refuses;
    g_rate = rate;
    return 0;
}
static void card_run(void *arg, bool on)
{
    EXPECT(arg == g_ring && harness_locks_held() >= 1);
    g_starts += on && !g_on;
    g_on = on;
    g_place = 0;
}
static uint32_t card_place(void *arg)
{
    EXPECT(arg == g_ring);
    return g_place;
}

/* So many frames of time: the card plays, and says so at each step. */
static void pass(uint32_t frames)
{
    for (uint32_t i = 0; i < frames && g_on; i++) {
        if (g_frames < sizeof(g_heard) / 4)
            memcpy(&g_heard[2 * g_frames++], g_ring + g_place, 4);
        g_place = (g_place + 4) % g_length;
        if (g_place % STEP == 0)
            dsp_moved();
    }
}

static void plug(uint32_t rates)
{
    EXPECT(dsp_register(g_ring, g_ring, g_length, STEP, rates, 0, false, card_prepare, card_run, card_place) == 1);
    g_there = true;
}
static void unplug(void)
{
    dsp_unregister(g_ring);
    g_there = false;
}

/* Another card, which is heard 30 ms after it has played. */
static struct card { _Alignas(8) uint8_t ring[RING]; uint32_t place, rate, starts; bool on; int16_t heard[2 * 20000]; size_t frames; } H[4];
static int h_prepare(void *arg, uint32_t rate)
{
    EXPECT(!((struct card *)arg)->on && harness_locks_held() == 0);
    ((struct card *)arg)->rate = rate;
    return 0;
}
static void h_run(void *arg, bool on)
{
    struct card *h = arg;
    h->starts += on && !h->on;
    h->on = on;
    h->place = 0;
}
static uint32_t h_place(void *arg) { return ((struct card *)arg)->place; }
static void h_pass(struct card *h, uint32_t frames)
{
    for (uint32_t i = 0; i < frames && h->on; i++) {
        if (h->frames < sizeof(h->heard) / 4)
            memcpy(&h->heard[2 * h->frames++], h->ring + h->place, 4);
        h->place = (h->place + 4) % RING;
        if (h->place % STEP == 0)
            dsp_moved();
    }
}
static int h_plug(struct card *h, bool plugged)
{
    memset(h, 0, sizeof(*h));
    return dsp_register(h, h->ring, RING, STEP, R48000, 30, plugged, h_prepare, h_run, h_place);
}

/* ---- the kernel ---- */

static const struct chrdev_ops *g_dsp, *g_pcm, *g_ctl;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(mode == 0666 && priv == NULL);
    *(strcmp(path, "/dev/dsp") == 0 ? &g_dsp : strcmp(path, "/dev/snd/pcmC0D0p") == 0 ? &g_pcm : &g_ctl) = ops;
    *out = NULL;
    return 0;
}
int vfs_mkdir(struct vnode *cwd, const char *path, uint32_t mode)
{
    EXPECT(cwd == NULL && strcmp(path, "/dev/snd") == 0 && mode == 0755);
    return 0;
}

/* The files without a name that hold a program's frames. */
struct file_of_frames { struct vnode vn; uint64_t size; uint8_t *data; int refs; };
static unsigned g_files;
static void (*g_reading)(void);   /* what happens while the frames are read, once */
static bool g_bad_read;
int ramfs_anon_reg(uint32_t mode, struct vnode **out)
{
    EXPECT(mode == 0600 && harness_locks_held() == 0);
    struct file_of_frames *f = calloc(1, sizeof(*f));
    f->refs = 1;
    g_files++;
    *out = &f->vn;
    return 0;
}
static bool g_no_room;
int vfs_ftruncate(struct vnode *vn, uint64_t size)
{
    struct file_of_frames *f = (void *)vn;
    EXPECT(harness_locks_held() == 0 && f->data == NULL && size % 4096 == 0);
    if (g_no_room)
        return -ENOSPC;
    f->data = calloc(1, size);
    f->size = size;
    return 0;
}
void kobject_get(struct kobject *obj) { EXPECT(((struct file_of_frames *)container_of(obj, struct vnode, obj))->refs++ > 0); }
void vnode_put(struct vnode *vn)
{
    struct file_of_frames *f = (void *)vn;
    EXPECT(harness_locks_held() == 0 && f->refs > 0);
    if (--f->refs == 0) {
        free(f->data);
        free(f);
        g_files--;
    }
}
int64_t pagecache_read(struct vnode *vn, uint64_t off, void *buf, size_t len)
{
    struct file_of_frames *f = (void *)vn;
    EXPECT(harness_locks_held() == 0 && f->refs > 1 && off + len <= f->size);
    if (g_bad_read)
        return -EIO;
    memcpy(buf, f->data + off, len);
    if (g_reading != NULL) {
        void (*fn)(void) = g_reading;
        g_reading = NULL;
        fn();
    }
    return (int64_t)len;
}
static int g_blocks;
void *kmalloc(size_t size, unsigned flags) { EXPECT(size == g_length && flags == 0 && harness_locks_held() == 0); g_blocks++; return calloc(1, size); }
void kfree(void *p) { EXPECT(harness_locks_held() == 0); g_blocks -= p != NULL; free(p); }
static bool g_nonblock;
bool file_nonblocking(const struct file *f) { (void)f; return g_nonblock; }
int file_set_nonblock(struct file *f, int on) { (void)f; bool was = g_nonblock; if (on >= 0) g_nonblock = on != 0; return was; }
static struct thread g_thread;
static struct percpu g_cpu = { .current = &g_thread };
struct percpu *arch_percpu_get(void) { return &g_cpu; }
/* What another thread does while the card is prepared, once; it comes back here when it would wait for a mutex. */
static void (*g_preparing)(void);
static bool g_waited;
static jmp_buf g_other;
static struct mutex *g_held[2];
void mutex_lock(struct mutex *m)
{
    EXPECT(harness_locks_held() == 0);
    if (m == g_held[0] || m == g_held[1])
        longjmp(g_other, 1);
    EXPECT(g_held[1] == NULL);
    g_held[g_held[0] != NULL] = m;
}
void mutex_unlock(struct mutex *m)
{
    EXPECT(m == g_held[0] || m == g_held[1]);
    g_held[m == g_held[1]] = NULL;
}
static void others_turn(void)
{
    void (*fn)(void) = g_preparing;
    g_preparing = NULL;
    if (fn == NULL)
        return;
    g_waited = true;
    if (setjmp(g_other) == 0) {
        fn();
        g_waited = false;
    }
}
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq; (void)name; }
static unsigned g_wakes;
unsigned waitqueue_wake_all(struct waitqueue *wq) { (void)wq; EXPECT(harness_locks_held() == 0); return ++g_wakes; }
static uint64_t g_now = 5000000000ull;
uint64_t clock_now_ns(void) { return g_now; }
uint64_t clock_realtime_ns(void) { return g_now + 1700000000000000000ull; }
static void (*g_waiting)(void);   /* what happens while the program waits, once */
static unsigned g_waits;
int wait_floor_until_killable(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    (void)wq;
    EXPECT(harness_locks_held() == 0);
    for (unsigned i = 0; !cond(arg); i++, g_waits++) {
        if (g_waiting != NULL) {
            void (*fn)(void) = g_waiting;
            g_waiting = NULL;
            fn();
            continue;
        }
        if (i > 100 || !g_on)
            return -EINTR;      /* a wait that nothing ends */
        pass(STEP / 4);
    }
    return 0;
}
int copy_from_user(void *dst, uint64_t src, size_t len)
{
    if (src < 4096)
        return -EFAULT;
    memcpy(dst, (const void *)(uintptr_t)src, len);
    return 0;
}
static unsigned g_given;
int copy_to_user(uint64_t dst, const void *src, size_t len)
{
    g_given++;
    if (dst < 4096)
        return -EFAULT;
    memcpy((void *)(uintptr_t)dst, src, len);
    return 0;
}

/* ---- the table ---- */

enum { ACCESS = 0, FORMAT = 1, SUBFORMAT = 2, SAMPLE_BITS = 8, FRAME_BITS, CHANNELS, RATE, PERIOD_TIME, PERIOD_SIZE,
       PERIOD_BYTES, PERIODS, BUFFER_TIME, BUFFER_SIZE, BUFFER_BYTES, TICK_TIME };
enum { OPEN_MIN = 1, OPEN_MAX = 2, INTEGER = 4, EMPTY = 8 };
struct table { uint32_t w[152]; };

static uint32_t *range(struct table *t, int p) { return &t->w[65 + 3 * (p - 8)]; }

static struct table any(void)
{
    struct table t;
    memset(&t, 0, sizeof(t));
    memset(&t.w[1], 0xff, 3 * 32);
    for (int p = SAMPLE_BITS; p <= TICK_TIME; p++)
        range(&t, p)[1] = UINT32_MAX;
    t.w[128] = ~0u;
    return t;
}
static void set_mask(struct table *t, int p, uint32_t bits)
{
    memset(&t->w[1 + 8 * p], 0, 32);
    t->w[1 + 8 * p] = bits;
}
static void set(struct table *t, int p, uint32_t min, uint32_t max)
{
    range(t, p)[0] = min, range(t, p)[1] = max, range(t, p)[2] = 0;
}

struct value { __int128 num, den; };
static const uint32_t rates[11] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000 };

/* The values of a setting, from what they mean. */
static struct value value(int p, uint32_t bits, uint32_t ch, uint32_t rate, uint32_t period, uint32_t periods)
{
    __int128 buffer = (__int128)period * periods;
    switch (p) {
    case SAMPLE_BITS: return (struct value){ bits, 1 };
    case FRAME_BITS: return (struct value){ bits * ch, 1 };
    case CHANNELS: return (struct value){ ch, 1 };
    case RATE: return (struct value){ rate, 1 };
    case PERIOD_TIME: return (struct value){ (__int128)period * 1000000, rate };
    case PERIOD_SIZE: return (struct value){ period, 1 };
    case PERIOD_BYTES: return (struct value){ period * (bits / 8) * ch, 1 };
    case PERIODS: return (struct value){ periods, 1 };
    case BUFFER_TIME: return (struct value){ buffer * 1000000, rate };
    case BUFFER_SIZE: return (struct value){ buffer, 1 };
    default: return (struct value){ buffer * (bits / 8) * ch, 1 };
    }
}

static bool in(const uint32_t *r, struct value v)
{
    __int128 low = (__int128)r[0] * v.den, high = (__int128)r[1] * v.den;
    return !(r[2] & EMPTY) && (r[2] & OPEN_MIN ? v.num > low : v.num >= low) && (r[2] & OPEN_MAX ? v.num < high : v.num <= high) &&
           (!(r[2] & INTEGER) || v.num % v.den == 0);
}

/* Whether the table allows the setting. */
static bool allows(struct table *t, uint32_t bits, uint32_t ch, uint32_t rate, uint32_t period, uint32_t periods)
{
    if (!(t->w[1] & 9) || !(t->w[9] & (bits == 16 ? 4 : 2)) || !(t->w[17] & 1))
        return false;
    for (int p = SAMPLE_BITS; p <= BUFFER_BYTES; p++)
        if (!in(range(t, p), value(p, bits, ch, rate, period, periods)))
            return false;
    return true;
}

/* Every setting the table allows, given to `f`; how many. */
static unsigned each(struct table *t, uint32_t have, uint32_t ring, uint32_t step,
                     bool (*f)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), void *arg)
{
    unsigned n = 0;
    for (uint32_t bits = 8; bits <= 16; bits += 8)
        for (uint32_t ch = 1; ch <= 2; ch++)
            for (int r = 0; r < 11; r++)
                for (uint32_t period = step; period <= ring; period += step)
                    for (uint32_t periods = 2; period * periods <= ring - step; periods++)
                        if ((have >> r & 1) && allows(t, bits, ch, rates[r], period, periods)) {
                            n++;
                            EXPECT(f == NULL || f(arg, bits, ch, rates[r], period, periods));
                        }
    return n;
}

static bool still(void *t, uint32_t bits, uint32_t ch, uint32_t rate, uint32_t period, uint32_t periods)
{
    return allows(t, bits, ch, rate, period, periods);
}

struct ends { bool low[24], high[24]; struct table *t; };
static bool touch(void *arg, uint32_t bits, uint32_t ch, uint32_t rate, uint32_t period, uint32_t periods)
{
    struct ends *e = arg;
    for (int p = SAMPLE_BITS; p <= BUFFER_BYTES; p++) {
        struct value v = value(p, bits, ch, rate, period, periods);
        const uint32_t *r = range(e->t, p);
        e->low[p] |= r[2] & OPEN_MIN ? v.num / v.den == r[0] : v.num == (__int128)r[0] * v.den;
        e->high[p] |= r[2] & OPEN_MAX ? v.num / v.den + 1 == r[1] : v.num == (__int128)r[1] * v.den;
    }
    return true;
}

static uint64_t g_random = 0x9E3779B97F4A7C15ull;
static uint32_t draw(uint32_t below)
{
    g_random ^= g_random << 13, g_random ^= g_random >> 7, g_random ^= g_random << 17;
    return (uint32_t)((g_random >> 11) % below);
}

/* What comes back is within what was given, loses no setting, ends at settings, and does not change when asked again;
 * the one chosen is one of them. */
static void the_table_is_narrowed_to_what_the_card_has(void)
{
    unsigned none = 0, few = 0;
    for (unsigned n = 0; n < 3000; n++) {
        uint32_t have = draw(2) ? R48000 : (draw(2047) + 1), step = 256u << draw(3), ring = step * (3 + draw(14));
        struct table was = any();
        if (draw(3) == 0)
            set_mask(&was, FORMAT, draw(2) ? 4 : draw(8));
        if (draw(2) == 0)
            set_mask(&was, ACCESS, draw(32));
        for (int p = SAMPLE_BITS; p <= BUFFER_BYTES; p++) {
            if (draw(4) != 0)
                continue;
            /* around what some setting has, so that it is often allowed */
            struct value v = value(p, 8 << draw(2), 1 + draw(2), rates[draw(11)], step * (1 + draw(4)), 2 + draw(8));
            uint32_t at = (uint32_t)(v.num / v.den), width = draw(3) ? at / 2 : draw(3);
            range(&was, p)[0] = at - (at < width ? at : draw(width + 1));
            range(&was, p)[1] = draw(3) ? at + 1 + draw(width + 1) : UINT32_MAX;
            range(&was, p)[2] = draw(8);
        }
        struct table now = was;
        unsigned settings = each(&was, have, ring, step, NULL, NULL);
        int rc = alsa_narrow(now.w, have, ring, step, false);
        EXPECT(rc == (settings ? 0 : -EINVAL));
        if (rc != 0) {
            none++;
            continue;
        }
        few += settings < 20;
        EXPECT(now.w[1] == (was.w[1] & 9) && now.w[17] == 1 && (now.w[9] & ~(was.w[9] & 6u)) == 0 && now.w[9] != 0);
        EXPECT(each(&was, have, ring, step, still, &now) == settings);
        struct ends e = { .t = &now };
        EXPECT(each(&now, have, ring, step, touch, &e) >= settings);
        for (int p = SAMPLE_BITS; p <= BUFFER_BYTES; p++) {
            const uint32_t *r = range(&now, p), *w = range(&was, p);
            EXPECT(e.low[p] && e.high[p] && r[0] >= w[0] && r[1] <= w[1]);
            bool changed = memcmp(r, w, 12) != 0;
            EXPECT(!!(now.w[129] >> p & 1) == changed);
        }
        EXPECT((now.w[129] & 1) == (memcmp(&now.w[1], &was.w[1], 32) != 0) && (now.w[132] != 0) == (range(&now, RATE)[0] == range(&now, RATE)[1]));

        struct table again = now, one = was;
        EXPECT(alsa_narrow(again.w, have, ring, step, false) == 0 && again.w[129] == 0);
        EXPECT(memcmp(again.w, now.w, 128 * 4) == 0);
        EXPECT(alsa_narrow(one.w, have, ring, step, true) == 0 && each(&one, have, ring, step, NULL, NULL) == 1);
        EXPECT(each(&one, have, ring, step, still, &was) == 1);
        EXPECT(one.w[1] == (was.w[1] & 1 ? 1 : 8));
        EXPECT(range(&one, RATE)[0] == range(&one, RATE)[1] && range(&one, BUFFER_SIZE)[0] == range(&one, BUFFER_SIZE)[1]);
    }
    EXPECT(none > 300 && none < 2700 && few > 100);
}

/* ---- a program ---- */

static struct file g_file;
#define ARG(p) ((uint64_t)(uintptr_t)(p))
enum { PVERSION = (int)0x80044100, INFO = (int)0x81204101, TTSTAMP = 0x40044103, HW_REFINE = (int)0xc2604110,
       HW_PARAMS = (int)0xc2604111, HW_FREE = 0x4112, SW_PARAMS = (int)0xc0884113, STATUS = (int)0x80984120,
       DELAY = (int)0x80084121, HWSYNC = 0x4122, SYNC_PTR = (int)0xc0884123, CHANNEL_INFO = (int)0x80184132, PREPARE = 0x4140,
       RESET = 0x4141, START = 0x4142, DROP = 0x4143, DRAIN = 0x4144, PAUSE = 0x40044145, REWIND = 0x40084146,
       XRUN_NOW = 0x4148, WRITEI = 0x40184150 };
enum { S_OPEN = 0, S_SETUP, S_PREPARED, S_RUNNING, S_XRUN, S_DRAINING, S_DISCONNECTED = 8, BADFD = 77 };

static int64_t ask(int req, void *arg)
{
    int64_t rc = g_pcm->ioctl(NULL, &g_file, (uint32_t)req, ARG(arg));
    EXPECT(harness_locks_held() == 0);
    return rc;
}

struct ts { int64_t s, ns; };
struct status {
    int32_t state, pad;
    struct ts trigger, now;
    uint64_t appl, hw;
    int64_t delay;
    uint64_t avail, avail_max, overrange;
    int32_t suspended;
    uint32_t audio;
    struct ts a, d;
    uint8_t rest[24];
};
_Static_assert(sizeof(struct status) == 152, "struct snd_pcm_status");

static struct status status(void)
{
    struct status s;
    memset(&s, 0xA5, sizeof(s));
    EXPECT(ask(STATUS, &s) == 0);
    return s;
}

/* 0 or an error; *took is what the request says it took. */
static int64_t put(const void *samples, uint64_t frames, int64_t *took)
{
    struct { int64_t result; const void *buf; uint64_t frames; } x = { -1, samples, frames };
    int64_t rc = ask(WRITEI, &x);
    *took = x.result;
    return rc;
}

static uint32_t g_access = 8;     /* by writes; 1: in memory */

/* 16 bits or 8, `ch` channels, at the rate, with the longest buffer of these periods. */
static void set_up(uint32_t bits, uint32_t ch, uint32_t rate, uint32_t period, uint32_t periods)
{
    struct table t = any();
    set_mask(&t, ACCESS, g_access);
    set_mask(&t, FORMAT, bits == 16 ? 4 : 2);
    set(&t, CHANNELS, ch, ch);
    set(&t, RATE, rate, rate);
    set(&t, PERIOD_SIZE, period, period);
    set(&t, PERIODS, periods, periods);
    EXPECT(ask(HW_REFINE, &t) == 0 && range(&t, BUFFER_SIZE)[0] == period * periods);
    EXPECT(ask(HW_PARAMS, &t) == 0 && status().state == S_SETUP);
    EXPECT(ask(PREPARE, NULL) == 0 && status().state == S_PREPARED && g_rate == rate);
}

struct sw { int32_t mode; uint32_t step, sleep, pad; uint64_t avail_min, align, start, stop, silence, size, boundary;
            uint32_t proto, type; uint8_t rest[56]; };
_Static_assert(sizeof(struct sw) == 136, "struct snd_pcm_sw_params");

static void soft(uint64_t avail_min, uint64_t start, uint64_t stop)
{
    struct sw s = { .step = 1, .avail_min = avail_min, .align = 1, .start = start, .stop = stop, .proto = 0x2000f, .type = 1 };
    EXPECT(ask(SW_PARAMS, &s) == 0 && s.boundary >= 1ull << 61 && s.boundary <= INT64_MAX);
}

static int16_t g_samples[2 * 40000];

static void begin(void)
{
    static bool ready;
    if (!ready) {
        dsp_dev_init();
        alsa_dev_init();
        for (size_t i = 0; i < sizeof(g_samples) / 2; i++)
            g_samples[i] = (int16_t)(i * 7919 + 1);
        ready = true;
    }
    g_frames = g_starts = g_waits = 0;
    g_nonblock = false;
    if (!g_there)
        plug(R44100 | R48000);
    EXPECT(g_pcm->open(NULL, &g_file) == 0);
}
static void end(void) { g_pcm->release(NULL, &g_file); }

static void a_program_plays_to_the_end(void)
{
    int64_t took;
    begin();
    uint32_t v = 0;
    EXPECT(ask(PVERSION, &v) == 0 && v == 0x2000f && status().state == S_OPEN);
    EXPECT(ask(PREPARE, NULL) == -BADFD && put(g_samples, 1, &took) == -BADFD && ask(DRAIN, NULL) == -BADFD);
    EXPECT(ask(DELAY, &v) == -BADFD && ask(START, NULL) == -BADFD && ask(DROP, NULL) == -BADFD);
    set_up(16, 2, 44100, 1024, 4);
    soft(1024, 4096, 4096);
    EXPECT(ask(START, NULL) == -EPIPE);                                 /* nothing to play */
    EXPECT(g_pcm->ready(NULL, &g_file) == COSMO_IO_WRITABLE);
    EXPECT(put(g_samples, 3000, &took) == 0 && took == 3000 && g_starts == 0 && status().state == S_PREPARED);
    struct status s = status();
    EXPECT(s.appl == 3000 && s.hw == 0 && s.delay == 3000 && s.avail == 1096 && s.now.s == 5 && s.suspended == S_PREPARED);
    g_now += 1000000000;
    EXPECT(put(&g_samples[2 * 3000], 2000, &took) == 0 && took == 2000);   /* starts when 4096 wait, then waits for room */
    EXPECT(g_starts == 1 && g_waits == 1 && status().state == S_RUNNING && status().trigger.s == 6);
    s = status();
    EXPECT(s.appl == 5000 && s.hw == 1024 && s.avail == 120 && g_pcm->ready(NULL, &g_file) == 0);
    pass(1000);
    int64_t delay = 0;
    EXPECT(ask(DELAY, &delay) == 0 && delay == 5000 - 2024 && g_pcm->ready(NULL, &g_file) == COSMO_IO_WRITABLE);
    s = status();
    EXPECT(s.avail == 1120 && s.avail_max == 1120);
    EXPECT(ask(HWSYNC, NULL) == 0 && ask(PREPARE, NULL) == -EBUSY);
    EXPECT(ask(DRAIN, NULL) == 0 && status().state == S_SETUP && !g_on);
    EXPECT(g_frames >= 5000 && memcmp(g_heard, g_samples, 5000 * 4) == 0);
    for (size_t i = 2 * 5000; i < 2 * g_frames; i++)
        EXPECT(g_heard[i] == 0);
    EXPECT(status().appl == 5000 && status().hw == 5000 && ask(DRAIN, NULL) == 0);
    /* and again, from nought */
    EXPECT(ask(PREPARE, NULL) == 0 && status().appl == 0 && status().hw == 0);
    EXPECT(put(g_samples, 500, &took) == 0 && ask(START, NULL) == 0 && g_starts == 2);
    pass(100);
    EXPECT(status().hw == 100 && ask(DRAIN, NULL) == 0);
    end();
    EXPECT(g_dsp->open(NULL, &g_file) == 0);
    g_dsp->release(NULL, &g_file);
}

static void a_program_that_is_late_is_told(void)
{
    int64_t took;
    begin();
    set_up(16, 2, 48000, 1024, 2);
    soft(1, 1, 2048);
    EXPECT(put(g_samples, 1500, &took) == 0 && status().state == S_RUNNING);
    pass(1499);
    EXPECT(status().state == S_RUNNING);
    pass(3000);
    struct status s = status();
    EXPECT(s.state == S_XRUN && s.appl == 1500 && s.hw == 1500 && !g_on);
    EXPECT(g_pcm->ready(NULL, &g_file) == (COSMO_IO_WRITABLE | COSMO_IO_ERROR));
    int64_t delay;
    EXPECT(put(g_samples, 10, &took) == -EPIPE && took == -EPIPE && ask(DELAY, &delay) == -EPIPE && ask(HWSYNC, NULL) == -EPIPE);
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 10, &took) == 0 && took == 10 && status().state == S_RUNNING);
    EXPECT(ask(XRUN_NOW, NULL) == 0 && status().state == S_XRUN && ask(DRAIN, NULL) == 0 && status().state == S_SETUP);

    /* One that does not want to hear of it: the card waits in silence, and goes on with the next samples. */
    EXPECT(ask(PREPARE, NULL) == 0);
    soft(1, 1, 1ull << 62);
    size_t from = g_frames;
    EXPECT(put(g_samples, 700, &took) == 0);
    pass(5000);
    EXPECT(status().state == S_RUNNING && status().avail == 2048 && !g_on);
    EXPECT(put(&g_samples[1400], 600, &took) == 0 && took == 600 && g_on);
    pass(600);
    EXPECT(status().hw == 1300 && memcmp(&g_heard[2 * from], g_samples, 700 * 4) == 0);
    EXPECT(memcmp(&g_heard[2 * (g_frames - 600)], &g_samples[1400], 600 * 4) == 0);
    end();
}

static void writes_that_do_not_wait(void)
{
    int64_t took;
    begin();
    set_up(16, 2, 48000, 2048, 3);
    soft(2048, 1ull << 62, 6144);
    EXPECT(g_pcm->set_nonblock(NULL, &g_file, 1) == 0);
    EXPECT(put(g_samples, 9000, &took) == 0 && took == 6144 && status().state == S_PREPARED);    /* never starts by itself */
    EXPECT(put(g_samples, 1, &took) == -EAGAIN && took == -EAGAIN && g_pcm->ready(NULL, &g_file) == 0);
    EXPECT(ask(START, NULL) == 0);
    pass(2047);
    EXPECT(g_pcm->ready(NULL, &g_file) == 0 && put(g_samples, 9000, &took) == 0 && took == 2047);
    pass(2048);
    EXPECT(g_pcm->ready(NULL, &g_file) == COSMO_IO_WRITABLE);
    EXPECT(ask(DRAIN, NULL) == -EAGAIN && status().state == S_DRAINING && g_pcm->ready(NULL, &g_file) == 0);
    EXPECT(put(g_samples, 1, &took) == -BADFD);
    pass(20000);
    EXPECT(status().state == S_SETUP && g_frames >= 8191);
    /* A drop leaves nothing to hear. */
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 4000, &took) == 0 && ask(START, NULL) == 0);
    size_t was = g_frames;
    EXPECT(ask(DROP, NULL) == 0 && status().state == S_SETUP && !g_on);
    pass(9000);
    EXPECT(g_frames == was);
    /* Bad addresses, and a request that the memory ends in. */
    EXPECT(ask(PREPARE, NULL) == 0 && put((void *)8, 10, &took) == -EFAULT && status().appl == 0);
    EXPECT(ask(WRITEI, NULL) == -EFAULT && ask(HW_PARAMS, NULL) == -EFAULT && ask(STATUS, NULL) == -EFAULT);
    EXPECT(put(g_samples, 0, &took) == 0 && took == 0);
    uint32_t on = 1;
    uint64_t back = 100;
    EXPECT(ask(PAUSE, &on) == -ENOSYS && ask(REWIND, &back) == 0 && back == 0 && ask(0x4199, &on) == -ENOTTY);
    end();
}

/* Closed in the middle: silence at once, and the next program begins anew. */
static void what_is_left_at_the_close_is_dropped(void)
{
    int64_t took;
    begin();
    set_up(8, 1, 48000, 1024, 15);
    static uint8_t low[20000];
    for (size_t i = 0; i < sizeof(low); i++)
        low[i] = (uint8_t)(i * 31);
    EXPECT(put(low, 20000, &took) == 0 && took == 20000);       /* more than the buffer: it waits */
    struct status s = status();
    EXPECT(s.appl == 20000 && s.hw >= 20000 - 15360 && s.avail == 15360 - (20000 - s.hw));
    for (size_t i = 0; i < g_frames; i++)
        EXPECT(g_heard[2 * i] == (low[i] - 128) * 256 && g_heard[2 * i + 1] == g_heard[2 * i]);
    end();
    EXPECT(!g_on);
    begin();
    EXPECT(status().state == S_OPEN && status().appl == 0);
    end();
}

static void gone(void) { unplug(); }

static void the_card_is_pulled_out(void)
{
    int64_t took;
    begin();
    set_up(16, 2, 48000, 1024, 4);
    g_waiting = gone;
    EXPECT(put(g_samples, 9000, &took) == 0 && took == 4096);   /* what was taken before counts */
    EXPECT(put(g_samples, 10, &took) == -ENODEV && status().state == S_DISCONNECTED);
    EXPECT(g_pcm->ready(NULL, &g_file) == (COSMO_IO_WRITABLE | COSMO_IO_ERROR));
    EXPECT(ask(PREPARE, NULL) == -ENODEV && ask(DRAIN, NULL) == -ENODEV && ask(DROP, NULL) == -ENODEV && ask(HW_FREE, NULL) == 0);
    struct table t = any();
    EXPECT(ask(HW_REFINE, &t) == -ENODEV && ask(HW_PARAMS, &t) == -ENODEV);
    end();
    begin();
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(put(g_samples, 4000, &took) == 0);
    g_waiting = gone;                                       /* and what waited is not heard */
    EXPECT(ask(DRAIN, NULL) == -ENODEV && status().state == S_DISCONNECTED);
    end();
    EXPECT(g_pcm->open(NULL, &g_file) == -ENODEV && g_ctl->open(NULL, &g_file) == -ENODEV);
}

/* Two threads with the same device: while one prepares it, the other's request waits, or is told that nothing is
 * prepared, and the card never plays samples of one form as those of another. */
static void sets(uint32_t rate)
{
    struct table t = any();
    set_mask(&t, ACCESS, 8);
    set_mask(&t, FORMAT, 2);
    set(&t, CHANNELS, 1, 1);
    set(&t, RATE, rate, rate);
    EXPECT(ask(HW_PARAMS, &t) == 0);
}
static void sets_up(void) { sets(48000); }
static void writes(void)
{
    int64_t took;
    EXPECT(put(g_samples, 100, &took) == -BADFD && ask(START, NULL) == -BADFD);
}
static void two_threads_at_the_same_device(void)
{
    int64_t took;
    begin();
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(put(g_samples, 10, &took) == 0 && ask(DROP, NULL) == 0);
    sets(44100);                                            /* the card is prepared when the rate is another */
    g_preparing = sets_up;
    EXPECT(ask(PREPARE, NULL) == 0 && g_waited && status().state == S_PREPARED);
    sets_up();
    g_preparing = writes;
    EXPECT(ask(PREPARE, NULL) == 0 && !g_waited && status().state == S_PREPARED && status().appl == 0);
    static uint8_t bytes[1024];
    g_frames = 0;
    memset(bytes, 0x90, sizeof(bytes));
    EXPECT(put(bytes, 1024, &took) == 0 && took == 1024 && ask(DRAIN, NULL) == 0);
    EXPECT(g_frames >= 1024 && g_heard[0] == 0x1000 && g_heard[1] == 0x1000 && g_heard[2 * 1023] == 0x1000);
    end();
}

static void headset(void) { EXPECT(h_plug(&H[0], true) == 1); }

/* A card that is plugged in is used at once, and the one before again when it goes. */
static void another_card_takes_over(void)
{
    int64_t took;
    struct file old, alsa;
    begin();
    set_up(16, 2, 48000, 1024, 4);
    soft(1024, 4096, 4096);
    alsa = g_file;
    EXPECT(g_dsp->open(NULL, &old) == 0);
    /* One that was only there later waits its turn; and there is an end to them. */
    EXPECT(h_plug(&H[1], false) == 0 && !H[1].on);

    /* A program in the old way is in the middle of a write: it goes on with the new card, and never hears of it. */
    static int16_t samples[2 * 40000];
    for (int i = 0; i < 2 * 40000; i++)
        samples[i] = (int16_t)(i / 2 + 1);
    g_waiting = headset;
    EXPECT(put(g_samples, 2000, &took) == 0 && took == 2000 && status().state == S_PREPARED);
    EXPECT(g_dsp->write_file(NULL, &old, 0, samples, 4 * 16000) == 4 * 16000);
    EXPECT(!g_on && H[0].on && H[0].rate == 48000 && H[0].starts == 1 && !H[1].on);
    int delay = 0;
    EXPECT(g_dsp->ioctl(NULL, &old, 0x80045017, ARG(&delay)) == 0 && delay == 4 * (640 + 48 * 30));
    h_pass(&H[0], RING);
    EXPECT(!H[0].on && H[0].frames >= 640 && g_dsp->ioctl(NULL, &old, 0x80045017, ARG(&delay)) == 0 && delay == 0);
    for (size_t i = 0; i < 640; i++)       /* a ring but a step went to the first card, and is lost */
        EXPECT(H[0].heard[2 * i] == (int16_t)(15361 + i));

    /* One in ALSA's has lost what waited, as if it were late, and begins again. */
    g_file = alsa;
    EXPECT(status().state == S_XRUN && put(g_samples, 10, &took) == -EPIPE);
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 4000, &took) == 0 && ask(START, NULL) == 0 && H[0].on);
    int64_t waits = 0;
    EXPECT(ask(DELAY, &waits) == 0 && waits == 4000 + 1440 && status().delay == waits);
    h_pass(&H[0], 1000);
    EXPECT(status().hw == 1000 && status().state == S_RUNNING);

    /* It goes in the middle of that, and the first card plays again. */
    dsp_unregister(&H[0]);
    EXPECT(!H[0].on && status().state == S_XRUN && ask(DELAY, &waits) == -EPIPE);
    size_t from = g_frames;
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 3000, &took) == 0 && ask(START, NULL) == 0 && g_on && g_rate == 48000);
    EXPECT(ask(DELAY, &waits) == 0 && waits == 3000);
    pass(3000);
    EXPECT(g_frames - from >= 3000 && memcmp(&g_heard[2 * from], g_samples, 3000 * 4) == 0);
    EXPECT(ask(DROP, NULL) == 0);

    /* The order that they go in is the order that they came in, the other way round, whichever goes first. */
    unsigned wakes = g_wakes;       /* whoever waits for room has to look again */
    EXPECT(h_plug(&H[2], true) == 1 && h_plug(&H[3], true) == 1 && g_wakes >= wakes + 2 && h_plug(&H[0], true) == -ENOSPC);
    dsp_unregister(&H[0]);
    EXPECT(g_dsp->write_file(NULL, &old, 0, samples, 400) == 400 && H[3].on);
    dsp_unregister(&H[2]);
    EXPECT(H[3].on && H[3].starts == 1);
    dsp_unregister(&H[3]);
    EXPECT(!H[3].on && g_dsp->write_file(NULL, &old, 0, samples, 400) == 400 && g_on && !H[1].on);
    unplug();
    EXPECT(!g_on && g_dsp->write_file(NULL, &old, 0, samples, 400) == 400 && H[1].on);
    dsp_unregister(&H[1]);
    EXPECT(!H[1].on && g_dsp->write_file(NULL, &old, 0, samples, 400) == -ENODEV && status().state == S_DISCONNECTED);
    g_dsp->release(NULL, &old);
    end();
    EXPECT(g_blocks == 0);
}

struct sync {
    uint32_t flags, pad;
    union { struct { int32_t state, pad; uint64_t hw; struct ts now; int32_t suspended, pad2; struct ts audio; } s; uint8_t r[64]; } s;
    union { struct { uint64_t appl, avail_min; } c; uint8_t r[64]; } c;
};
_Static_assert(sizeof(struct sync) == 136, "struct snd_pcm_sync_ptr");

/* The way of alsa-lib's snd_pcm_sync_ptr, for a program that has no mapping. */
static void the_pointers_by_request(void)
{
    int64_t took;
    struct sync p;
    begin();
    memset(&p, 0, sizeof(p));
    p.flags = 7;
    EXPECT(ask(SYNC_PTR, &p) == -BADFD);
    p.flags = 0;            /* alsa-lib's first request of all */
    EXPECT(ask(SYNC_PTR, &p) == 0 && p.s.s.state == S_OPEN && p.s.s.hw == 0 && p.c.c.appl == 0);
    p.flags = 7;
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(put(g_samples, 3000, &took) == 0);
    pass(500);
    EXPECT(ask(SYNC_PTR, &p) == 0 && p.s.s.state == S_RUNNING && p.s.s.hw == 500 && p.c.c.appl == 3000 && p.c.c.avail_min == 1024);
    p.flags = 0;            /* its own ideas: the least is taken, the count is not */
    p.c.c.appl = 77, p.c.c.avail_min = 1500;
    EXPECT(ask(SYNC_PTR, &p) == 0 && p.c.c.appl == 3000 && p.c.c.avail_min == 1500);
    EXPECT(g_pcm->ready(NULL, &g_file) == COSMO_IO_WRITABLE);           /* 1596 are free */
    p.c.c.avail_min = 1600;
    EXPECT(ask(SYNC_PTR, &p) == 0 && g_pcm->ready(NULL, &g_file) == 0);
    pass(5000);
    p.flags = 7;
    EXPECT(ask(SYNC_PTR, &p) == -EPIPE);
    p.flags = 6;
    EXPECT(ask(SYNC_PTR, &p) == 0 && p.s.s.state == S_XRUN);
    uint32_t ch[6] = { 1 };
    EXPECT(ask(CHANNEL_INFO, ch) == 0 && ch[0] == 1 && ch[4] == 16 && ch[5] == 32);
    ch[0] = 2;
    EXPECT(ask(CHANNEL_INFO, ch) == -EINVAL);
    end();
}

/* The program says that it wrote up to there; what the count is then. */
static uint64_t wrote(uint64_t appl)
{
    struct sync p = { .flags = 0, .c.c = { appl, 1024 } };
    EXPECT(ask(SYNC_PTR, &p) == 0);
    return p.c.c.appl;
}

static int map(uint64_t off, uint64_t len, struct vnode **out)
{
    int rc = g_pcm->memory(NULL, &g_file, off, len, out);
    EXPECT(harness_locks_held() == 0);
    return rc;
}

static void sooner(void) { EXPECT(wrote(1000) == 1000); }
/* Three programs, one of them the old way: each has its own counts and its own end, and what is heard is the sum. */
static void ask_as(struct file *f, int req, void *arg) { EXPECT(g_pcm->ioctl(NULL, f, (uint32_t)req, ARG(arg)) == 0); }
static void programs_beside_each_other(void)
{
    struct file one = g_file, two;
    int64_t took;
    begin();
    set_up(16, 2, 44100, 1024, 4);
    soft(1024, 4096, 4096);
    EXPECT(put(g_samples, 4096, &took) == 0 && took == 4096 && status().state == S_RUNNING);
    pass(1000);
    one = g_file;

    /* The second is offered the first one's rate alone. It is late, and the first goes on. */
    EXPECT(g_pcm->open(NULL, &g_file) == 0);
    struct table t = any();
    EXPECT(ask(HW_REFINE, &t) == 0 && range(&t, RATE)[0] == 44100 && range(&t, RATE)[1] == 44100);
    set_up(16, 2, 44100, 1024, 2);
    soft(1024, 2048, 2048);
    static int16_t loud[2 * 2048];
    for (size_t i = 0; i < 4096; i++)
        loud[i] = 20000;
    EXPECT(put(loud, 2048, &took) == 0 && took == 2048 && status().state == S_RUNNING && status().hw == 0);
    two = g_file;
    pass(256);
    EXPECT(status().hw == 0);           /* a quarter of a step lies between */
    pass(1000);
    EXPECT(status().hw == 1000 && status().appl == 2048);
    g_file = one;
    EXPECT(status().hw == 2256 && status().state == S_RUNNING);
    pass(1048);
    EXPECT(status().hw == 3304 && status().state == S_RUNNING);
    g_file = two;
    EXPECT(status().state == S_XRUN);
    for (size_t i = 0; i < 3304; i++) {
        int v = g_samples[2 * i] + (i >= 1256 && i < 1256 + 2048 ? 20000 : 0);
        EXPECT(g_heard[2 * i] == (v > 32767 ? 32767 : v));
    }

    /* Another rate has to wait for the first to be gone. */
    t = any();
    set(&t, RATE, 48000, 48000);
    EXPECT(ask(HW_REFINE, &t) == -EINVAL && ask(DROP, NULL) == 0);
    g_file = one;
    EXPECT(status().state == S_RUNNING && ask(DROP, NULL) == 0 && !g_on);
    end();
    g_file = two;
    EXPECT(ask(HW_REFINE, &t) == 0 && ask(HW_FREE, NULL) == 0);
    set_up(16, 2, 48000, 1024, 2);
    struct file old;
    EXPECT(g_dsp->open(NULL, &old) == 0 && g_dsp->write_file(NULL, &old, 0, loud, 4000) == 4000 && g_on);
    pass(600);
    EXPECT(status().state == S_PREPARED && status().hw == 0);
    g_dsp->release(NULL, &old);
    ask_as(&two, DROP, NULL);
    pass(RING);
    EXPECT(!g_on);
    end();

    /* Another card, whose ring is shorter, for a program that has not closed the first one. */
    begin();
    unplug();
    EXPECT(g_blocks == 1);
    g_length = RING / 2;
    plug(R48000);
    EXPECT(g_blocks == 0 && status().state == S_DISCONNECTED);
    end();
    begin();
    set_up(16, 2, 48000, 1024, 7);
    EXPECT(put(g_samples, 7168, &took) == 0 && ask(DRAIN, NULL) == 0 && memcmp(g_heard, g_samples, 7168 * 4) == 0);
    end();
    unplug();
    g_length = RING;
    plug(R44100 | R48000);

    int opened = 0;
    struct file many[9];
    while (opened < 9 && g_pcm->open(NULL, &many[opened]) == 0)
        opened++;
    EXPECT(opened == 8 && g_pcm->open(NULL, &g_file) == -EBUSY && g_dsp->open(NULL, &g_file) == -EBUSY);
    while (opened > 0)
        g_pcm->release(NULL, &many[--opened]);
    EXPECT(g_blocks == 0);
}

static void drop(void) { EXPECT(ask(DROP, NULL) == 0); }

/* As alsa-lib's conversions play: they write their frames into the device's memory, and then say how many. */
static void frames_in_memory(void)
{
    struct vnode *vn = NULL, *old;
    begin();
    EXPECT(map(0, 4096, &vn) == -BADFD && map(0x80000000ull, 4096, &vn) == -ENXIO && map(0x81000000ull, 4096, &vn) == -ENXIO);
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(map(0, 4096, &vn) == -EINVAL && g_files == 0);       /* it said that it writes */
    g_access = 1;
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(map(0, 16384, &vn) == 0 && ((struct file_of_frames *)vn)->size == 16384);
    old = vn;
    EXPECT(map(0, 20480, &vn) == -EINVAL && map(20480, 0, &vn) == -EINVAL && map(4096, 16384, &vn) == -EINVAL);
    EXPECT(map(0x80000000ull, 4096, &vn) == -ENXIO && map(16384, ~0ull & ~4095ull, &vn) == -EINVAL);
    vnode_put(old);
    int16_t *ring = (int16_t *)((struct file_of_frames *)old)->data;
    soft(1024, 1ull << 61, 4096);

    /* Round the memory, 1000 frames and then as many as fit, eleven times over. */
    uint64_t at = 0;
    while (at < 40000) {
        uint64_t some = at == 0 ? 1000 : 4096 - (at - status().hw);
        some = at + some > 40000 ? 40000 - at : some;
        for (uint64_t i = at; i < at + some; i++)
            memcpy(&ring[2 * (i % 4096)], &g_samples[2 * i], 4);
        EXPECT(wrote(at + some) == at + some);
        for (uint64_t i = at; i < at + some; i++)
            memset(&ring[2 * (i % 4096)], 0x55, 4);     /* they are taken: nobody looks there again */
        if (at == 0)
            EXPECT(status().state == S_PREPARED && ask(START, NULL) == 0);
        at += some;
        pass(700 + (uint32_t)(at % 300));
    }
    EXPECT(ask(DRAIN, NULL) == 0 && status().state == S_SETUP && g_starts == 1);
    EXPECT(g_frames >= 40000 && memcmp(g_heard, g_samples, 40000 * 4) == 0);

    /* More than there is room for: what fits. Back: nothing is taken back. By writes, which may be mixed with it. */
    EXPECT(ask(PREPARE, NULL) == 0);
    EXPECT(wrote(5000) == 4096 && wrote(4000) == 4096 && wrote(4096) == 4096 && status().appl == 4096);
    EXPECT(ask(DROP, NULL) == 0 && ask(PREPARE, NULL) == 0 && wrote(0) == 0);
    int64_t took;
    EXPECT(put(g_samples, 100, &took) == 0 && took == 100 && status().appl == 100 && wrote(300) == 300);

    /* Another thread says so of the same frames meanwhile: each is played once. And a program that only asks. */
    EXPECT(ask(DROP, NULL) == 0 && ask(PREPARE, NULL) == 0);
    memcpy(ring, g_samples, 16384);
    g_reading = sooner;
    g_frames = 0;
    EXPECT(wrote(2000) == 2000);
    struct sync asks = { .flags = 6, .c.c = { 3000, 1 } };
    EXPECT(ask(SYNC_PTR, &asks) == 0 && asks.c.c.appl == 2000);
    EXPECT(ask(DRAIN, NULL) == 0 && g_frames >= 2000 && memcmp(g_heard, g_samples, 2000 * 4) == 0);

    /* Dropped by another thread while the frames are read: none of them is played after it. */
    EXPECT(ask(DROP, NULL) == 0 && ask(PREPARE, NULL) == 0);
    g_reading = drop;
    EXPECT(wrote(2000) == 0 && status().state == S_SETUP && !g_on);
    EXPECT(ask(PREPARE, NULL) == 0 && wrote(1) == 1 && wrote(1) == 1);
    EXPECT(ask(START, NULL) == 0);
    pass(3000);
    EXPECT(wrote(3000) == 1 && status().state == S_XRUN);

    /* Set up again: new memory, while the old one lives as long as its mapping. */
    EXPECT(map(0, 4096, &old) == 0 && g_files == 1);
    EXPECT(ask(DROP, NULL) == 0);
    set_up(8, 1, 48000, 1024, 3);
    EXPECT(g_files == 2 && map(0, 4096, &vn) == 0 && vn != old && ((struct file_of_frames *)vn)->size == 4096);
    vnode_put(old);
    memset(((struct file_of_frames *)vn)->data, 0x90, 3072);
    size_t before = g_frames;
    EXPECT(wrote(3072) == 3072 && ask(DRAIN, NULL) == 0);
    for (size_t i = before; i < before + 3072; i++)
        EXPECT(g_heard[2 * i] == 0x1000 && g_heard[2 * i + 1] == 0x1000);

    struct table t = any();
    set_mask(&t, ACCESS, 1);
    g_no_room = true;
    EXPECT(ask(HW_PARAMS, &t) == -ENOSPC && g_files == 1);
    g_no_room = false;
    end();
    EXPECT(g_files == 1 && ((struct file_of_frames *)vn)->refs == 1);
    vnode_put(vn);
    g_access = 8;
}

/* ---- the control ---- */

struct id { uint32_t numid, iface, device, subdevice; char name[44]; uint32_t index; };
struct list { uint32_t offset, space, used, count; struct id *pids; uint8_t rest[56]; };
struct info { struct id id; int32_t type; uint32_t access, count; int32_t owner; int64_t min, max, step; uint8_t rest[168]; };
struct val { struct id id; uint32_t indirect, pad; int64_t v[128]; uint8_t rest[128]; };
_Static_assert(sizeof(struct list) == 80 && sizeof(struct info) == 272 && sizeof(struct val) == 1224, "asound.h");
enum { CARD_INFO = (int)0x81785501, ELEM_LIST = (int)0xc0505510, ELEM_INFO = (int)0xc1105511, ELEM_READ = (int)0xc4c85512,
       ELEM_WRITE = (int)0xc4c85513, PCM_NEXT = (int)0x80045530, PCM_INFO = (int)0xc1205531, RAWMIDI_NEXT = (int)0xc0045540 };

static int64_t control(int req, void *arg)
{
    int64_t rc = g_ctl->ioctl(NULL, &g_file, (uint32_t)req, ARG(arg));
    EXPECT(harness_locks_held() == 0);
    return rc;
}

static void the_card_says_what_it_is(void)
{
    begin();
    EXPECT(g_ctl->open(NULL, &g_file) == 0);
    char card[376];
    EXPECT(control(CARD_INFO, card) == 0 && strcmp(card + 8, "Cosmo") == 0 && strcmp(card + 40, "CosmoOS sound") == 0);
    int32_t dev = -1;
    EXPECT(control(PCM_NEXT, &dev) == 0 && dev == 0 && control(PCM_NEXT, &dev) == 0 && dev == -1);
    EXPECT(control(RAWMIDI_NEXT, &dev) == 0 && dev == -1);
    uint32_t info[72] = { 0 };
    EXPECT(control(PCM_INFO, info) == 0 && info[50] == 8 && info[51] == 7 && strcmp((char *)&info[4], "cosmo") == 0);
    EXPECT(info[1] == 0 && strcmp((char *)&info[40], "subdevice #0") == 0);
    info[1] = 7;
    EXPECT(control(PCM_INFO, info) == 0 && info[1] == 7 && strcmp((char *)&info[40], "subdevice #7") == 0);
    info[1] = 8;
    EXPECT(control(PCM_INFO, info) == -ENXIO);
    info[1] = 0;
    info[2] = 1;            /* to record */
    EXPECT(control(PCM_INFO, info) == -ENXIO);

    struct id ids[3];
    memset(ids, 0xEE, sizeof(ids));
    struct list l = { .space = 0 };
    EXPECT(control(ELEM_LIST, &l) == 0 && l.count == 2 && l.used == 0);
    l.space = 3, l.pids = ids;
    EXPECT(control(ELEM_LIST, &l) == 0 && l.used == 2 && ids[0].numid == 1 && ids[1].numid == 2 && ids[2].numid == 0xEEEEEEEE);
    EXPECT(strcmp(ids[0].name, "Master Playback Volume") == 0 && strcmp(ids[1].name, "Master Playback Switch") == 0);
    l.offset = 1, l.space = 1;
    EXPECT(control(ELEM_LIST, &l) == 0 && l.used == 1 && ids[0].numid == 2);

    struct info i = { .id = { .iface = 2, .name = "Master Playback Volume" } };
    EXPECT(control(ELEM_INFO, &i) == 0 && i.id.numid == 1 && i.type == 2 && i.access == 3 && i.count == 1 && i.min == 0 && i.max == 100);
    i.id = (struct id){ .numid = 2 };
    EXPECT(control(ELEM_INFO, &i) == 0 && i.type == 1 && i.max == 1 && strcmp(i.id.name, "Master Playback Switch") == 0);
    i.id = (struct id){ .numid = 3 };
    EXPECT(control(ELEM_INFO, &i) == -ENOENT);
    i.id = (struct id){ .iface = 2, .name = "Master Playback Volumes" };
    EXPECT(control(ELEM_INFO, &i) == -ENOENT);
    g_ctl->release(NULL, &g_file);
    end();
}

static void a_volume_is_heard(void)
{
    int64_t took;
    struct val v = { .id = { .numid = 1 } };
    begin();
    EXPECT(control(ELEM_READ, &v) == 0 && v.v[0] == 100 && strcmp(v.id.name, "Master Playback Volume") == 0);
    v.v[0] = 50;
    EXPECT(control(ELEM_WRITE, &v) == 1 && control(ELEM_WRITE, &v) == 0);
    set_up(16, 2, 48000, 1024, 4);
    EXPECT(put(g_samples, 1000, &took) == 0 && ask(DRAIN, NULL) == 0);
    for (size_t i = 0; i < 2000; i++)
        EXPECT(abs(g_heard[i] - g_samples[i] / 8) <= 1);
    v.v[0] = 101;
    EXPECT(control(ELEM_WRITE, &v) == -EINVAL);
    v.v[0] = -1;
    EXPECT(control(ELEM_WRITE, &v) == -EINVAL);
    v.v[0] = 1ll << 32;
    EXPECT(control(ELEM_WRITE, &v) == -EINVAL);
    struct val mute = { .id = { .iface = 2, .name = "Master Playback Switch" } };
    EXPECT(control(ELEM_READ, &mute) == 0 && mute.v[0] == 1);
    mute.v[0] = 0;
    EXPECT(control(ELEM_WRITE, &mute) == 1);
    size_t from = g_frames;
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 1000, &took) == 0 && ask(DRAIN, NULL) == 0 && g_frames >= from + 1000);
    for (size_t i = 2 * from; i < 2 * g_frames; i++)
        EXPECT(g_heard[i] == 0);
    v.v[0] = 100, mute.v[0] = 1;
    EXPECT(control(ELEM_WRITE, &v) == 1 && control(ELEM_WRITE, &mute) == 1);
    from = g_frames;
    EXPECT(ask(PREPARE, NULL) == 0 && put(g_samples, 1000, &took) == 0 && ask(DRAIN, NULL) == 0);
    EXPECT(memcmp(&g_heard[2 * from], g_samples, 4000) == 0);
    end();
}

/* A request that can't be read changes nothing and answers nothing. */
static void requests_that_cannot_be_read(void)
{
    static const int asks[] = { HW_REFINE, HW_PARAMS, SW_PARAMS, SYNC_PTR, CHANNEL_INFO, TTSTAMP, WRITEI };
    static const int controls[] = { ELEM_LIST, ELEM_INFO, ELEM_READ, ELEM_WRITE, PCM_NEXT, PCM_INFO, RAWMIDI_NEXT };
    begin();
    set_up(16, 2, 48000, 1024, 4);
    g_given = 0;
    for (unsigned i = 0; i < sizeof(asks) / sizeof(asks[0]); i++)
        EXPECT(ask(asks[i], NULL) == -EFAULT);
    for (unsigned i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
        EXPECT(control(controls[i], NULL) == -EFAULT);
    EXPECT(g_given == 0 && status().state == S_PREPARED);
    struct list l = { .space = 2, .pids = NULL };
    EXPECT(control(ELEM_LIST, &l) == -EFAULT && l.used == 0);
    struct info i = { .id = { .iface = 3, .name = "Master Playback Volume" } };
    EXPECT(control(ELEM_INFO, &i) == -ENOENT);
    i.id.iface = 2, i.id.index = 1;
    EXPECT(control(ELEM_INFO, &i) == -ENOENT);
    end();
}

/* What a program may not ask, or not now, is refused, and the stream is as it was. */
static void requests_that_are_refused(void)
{
    int64_t took;
    uint32_t kind = 3;
    struct sw s = { .step = 1, .avail_min = 1, .start = 1, .stop = 4096, .proto = 0x2000f };
    begin();
    EXPECT(ask(TTSTAMP, &kind) == -EINVAL && ask(SW_PARAMS, &s) == -BADFD);
    struct table t = any();
    set(&t, RATE, 1, 7);
    EXPECT(ask(HW_PARAMS, &t) == -EINVAL && status().state == S_OPEN);
    set_up(16, 2, 48000, 1024, 4);
    s.avail_min = 0;
    EXPECT(ask(SW_PARAMS, &s) == -EINVAL);
    s.avail_min = 1, s.mode = 2;
    EXPECT(ask(SW_PARAMS, &s) == -EINVAL);
    s.mode = 0, s.type = 3;
    EXPECT(ask(SW_PARAMS, &s) == -EINVAL);
    EXPECT(ask(XRUN_NOW, NULL) == -BADFD && status().state == S_PREPARED);
    EXPECT(ask(DRAIN, NULL) == 0 && status().state == S_SETUP && g_starts == 0);     /* nothing to play */
    t = any();
    set(&t, RATE, 44100, 44100);
    EXPECT(ask(HW_PARAMS, &t) == 0);
    g_refuses = -EIO;
    EXPECT(ask(PREPARE, NULL) == -EIO && status().state == S_SETUP);
    g_refuses = 0;
    set_up(16, 2, 48000, 1024, 4);
    /* The start may be reached by asking for less. */
    soft(1, 0, 4096);
    EXPECT(status().state == S_PREPARED);
    soft(1, 1000, 4096);
    EXPECT(put(g_samples, 500, &took) == 0 && status().state == S_PREPARED);
    soft(1, 501, 4096);
    EXPECT(status().state == S_PREPARED);
    soft(1, 500, 4096);
    EXPECT(status().state == S_RUNNING && g_starts == 1);
    t = any();
    EXPECT(ask(HW_FREE, NULL) == -BADFD && ask(HW_PARAMS, &t) == -BADFD && status().state == S_RUNNING && g_on);
    EXPECT(ask(DROP, NULL) == 0);
    end();
}

/* A writer that waits: for no more than there can be, for something, and until it is killed. */
static void a_writer_that_waits(void)
{
    int64_t took;
    begin();
    set_up(16, 2, 48000, 1024, 4);
    soft(1ull << 40, 1, 1ull << 62);
    EXPECT(put(g_samples, 12000, &took) == 0 && took == 12000);
    struct sync p = { .flags = 2, .c.c = { 0, 0 } };        /* no frames at all */
    EXPECT(ask(SYNC_PTR, &p) == 0 && p.c.c.avail_min == 0);
    EXPECT(put(g_samples, 6000, &took) == 0 && took == 6000);
    int64_t delay;
    pass(2000);
    EXPECT(ask(DELAY, &delay) == 0 && put(g_samples, 1500, &took) == 0);
    struct status s = status();                             /* the most that was free since the last time */
    EXPECT(s.avail_max >= 1500 + s.avail && status().avail_max == s.avail);
    EXPECT(ask(DROP, NULL) == 0 && ask(PREPARE, NULL) == 0);
    soft(1, 1ull << 62, 4096);
    EXPECT(put(g_samples, 9000, &took) == 0 && took == 4096);
    EXPECT(put(g_samples, 1, &took) == -EINTR && took == -EINTR);
    end();
}

/* A card that ran dry goes on with the next frames, however few, also where they come from the memory. */
static void a_card_that_ran_dry_goes_on(void)
{
    int64_t took;
    begin();
    for (g_access = 1; g_access != 0; g_access = g_access == 1 ? 8 : 0) {
        set_up(16, 2, 48000, 1024, 4);
        soft(1, 1ull << 62, 1ull << 62);
        bool maps = g_access == 1;
        EXPECT((maps ? wrote(100) == 100 : put(g_samples, 100, &took) == 0) && ask(START, NULL) == 0);
        pass(5000);
        EXPECT(status().state == S_RUNNING && !g_on);
        EXPECT((maps ? wrote(110) == 110 : put(g_samples, 10, &took) == 0) && g_on);
        if (maps) {
            struct sync p = { .c.c = { 200, 1 } };
            g_bad_read = true;
            EXPECT(ask(SYNC_PTR, &p) == -EIO && status().appl == 110);
            g_bad_read = false;
        }
        EXPECT(ask(DROP, NULL) == 0);
    }
    g_access = 8;
    end();
}

static const struct host_test tests[] = {
    { "alsa requests that cannot be read", requests_that_cannot_be_read },
    { "alsa requests that are refused", requests_that_are_refused },
    { "alsa a writer that waits", a_writer_that_waits },
    { "alsa a card that ran dry goes on", a_card_that_ran_dry_goes_on },
    { "alsa the table is narrowed to what the card has", the_table_is_narrowed_to_what_the_card_has },
    { "alsa a program plays to the end", a_program_plays_to_the_end },
    { "alsa a program that is late is told", a_program_that_is_late_is_told },
    { "alsa writes that do not wait", writes_that_do_not_wait },
    { "alsa what is left at the close is dropped", what_is_left_at_the_close_is_dropped },
    { "alsa the pointers by request", the_pointers_by_request },
    { "alsa frames in memory", frames_in_memory },
    { "alsa programs beside each other", programs_beside_each_other },
    { "alsa the card is pulled out", the_card_is_pulled_out },
    { "alsa two threads at the same device", two_threads_at_the_same_device },
    { "alsa another card takes over", another_card_takes_over },
    { "alsa the card says what it is", the_card_says_what_it_is },
    { "alsa a volume is heard", a_volume_is_heard },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
