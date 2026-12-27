/*
 * test_usb_audio.c - The driver of USB speakers and headsets (drivers/usb/usb_audio.cee), and what the controller is
 * told of their pipes (drivers/usb/xhci_ep.cee), against a simulated device. QEMU's usb-audio is one, at full speed and
 * with a single format; here are the others: version 2.0 of the class with its clocks, high speed, wide samples and
 * other numbers of channels, a device with a clock of its own, one that is pulled out, a controller that keeps what it
 * was given, and descriptors that promise what is not there.
 *
 * The device is what lies under the USB core's functions. Its pipes take one packet each interval, in order; the
 * driver hears of the packets when one of them asks for an interrupt, as with a real controller. It is strict: a
 * packet submitted twice, on a pipe of a setting not chosen, before the rate is set, longer than the pipe's or not of
 * whole frames, and anything after remove, is a failure. dsp.cee's part is the test's.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/thread.h>
#include <kernel/timer.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/usb.h>
#include <kernel/dsp_types.h>
#include <kernel/xhci_ep.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int usb_audio_module_init(void);
void usb_audio_module_shutdown(void);

/* ---- what the driver holds ---- */

static long g_kmallocs, g_alloc_fail_at, g_allocs;   /* the nth kmalloc fails (0: none) */
static void *g_live[600];
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_alloc_fail_at != 0 && ++g_allocs == g_alloc_fail_at)
        return NULL;
    g_kmallocs++;
    void *p = malloc(size);
    memset(p, 0xa5, size);
    unsigned i = 0;
    while (g_live[i] != NULL)
        i++;
    return g_live[i] = p;
}
void kfree(void *p)
{
    for (unsigned i = 0; p != NULL && i < 600; i++) {
        if (g_live[i] == p) {
            g_live[i] = NULL;
            g_kmallocs--;
            free(p);
            return;
        }
    }
    EXPECT(p == NULL);
}
const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
bool cosmo_drv_selftest(void) { return false; }
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t v) { (void)level; (void)fmt; (void)s; (void)v; }

/* ---- the device ---- */

#define QUEUE 256
struct pipe { struct usb_request *q[QUEUE]; unsigned n, done; uint64_t due; };

static struct sim {
    struct pipe out, back;         /* done: the first so many have moved, and nobody was told yet */
    uint8_t setting;
    uint32_t rate;                 /* what it was told, or 0 */
    uint32_t clock_rate;           /* 2.0: the clock's */
    unsigned rate_sets, settings;  /* requests of each kind */
    uint8_t ranges[2 + 12 * 4];    /* 2.0: the answer to RANGE */
    unsigned ranges_len;
    uint8_t pin;                   /* a clock selector's */
    uint16_t up, down;             /* a clock multiplier's, or 0: it says nothing of them */
    bool muted, before;            /* by the unit with the volumes, and in 2.0 by the one before it */
    int16_t volume[3], low, high;
    bool refuses_rate, keeps, hostile;
    uint64_t now;                  /* in 125 us */
    uint64_t gone;                 /* packets that the controller had no time for */
    uint8_t answer[4];             /* on the feedback pipe */
    unsigned answer_len;
    int answer_status;
    unsigned asked, refuses;       /* so many packets are not taken */
    unsigned unasked;              /* and so many requests on the feedback pipe */
    size_t quarantined;
    /* What the device was given: bytes, and the frames of each packet. */
    uint8_t heard[4 << 20];
    size_t nheard;
    uint16_t frames[70000];
    uint64_t when[70000];
    unsigned npackets, dry;        /* intervals without a packet, since the first */
} S;

static struct usb_hcd g_hcd;
static struct usb_device g_udev;
static struct usb_driver *g_driver;
static bool g_v2;
static unsigned g_frame;           /* bytes */

static void sim_bad(const char *what, uint32_t v)
{
    static unsigned said;
    if (said++ < 20)
        fprintf(stderr, "usb sim: %s (0x%x)\n", what, v);
    EXPECT(said > 20 || !"the device was misused");
}

int usb_register_driver(struct usb_driver *d)
{
    EXPECT(d->ids != NULL && d->probe != NULL && d->remove != NULL && strcmp(d->drv.name, "usb-audio") == 0);
    g_driver = d;
    return 0;
}
void usb_unregister_driver(struct usb_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int usb_control_msg(struct usb_device *u, uint8_t type, uint8_t request, uint16_t value, uint16_t index, void *buf,
                    uint16_t len, uint64_t timeout)
{
    (void)timeout;
    uint8_t *b = buf;
    EXPECT(u == &g_udev && harness_locks_held() == 0);
    if (u->gone)
        return -ENODEV;
    if (type == 0x01 && request == USB_REQ_SET_INTERFACE && len == 0) {
        if (S.out.n != 0 || S.back.n != 0)
            sim_bad("a setting chosen with packets on the pipes", S.out.n);
        if (index != 1 && !S.hostile)
            sim_bad("a setting of another interface", index);
        S.setting = (uint8_t)value;
        S.settings++;
        return 0;
    }
    if (S.hostile) {
        for (unsigned i = 0; (type & 0x80) && i < len; i++)
            b[i] = (uint8_t)rand();
        return rand() % 4 == 0 ? -EPIPE : rand() % 3 == 0 ? rand() % (len + 1) : len;
    }
    if (!g_v2 && type == 0x22 && request == 0x01 && value == 0x0100 && len == 3) {
        EXPECT(index == 0x01 && S.setting != 0);      /* the pipe is there only in its setting */
        if (S.refuses_rate)
            return -EPIPE;
        S.rate = b[0] | b[1] << 8 | (uint32_t)b[2] << 16;
        S.rate_sets++;
        return 3;
    }
    if (g_v2 && index == 0x1100 && value == 0x0100) {  /* the clock source, unit 0x11 */
        if (type == 0xa1 && request == 0x02) {
            unsigned n = S.ranges_len < len ? S.ranges_len : len;
            memcpy(b, S.ranges, n);
            return S.ranges_len == 0 ? -EPIPE : (int)n;
        }
        if (type == 0xa1 && request == 0x01 && len == 4) {
            memcpy(b, &S.clock_rate, 4);
            return 4;
        }
        if (type == 0x21 && request == 0x01 && len == 4) {
            EXPECT(S.setting == 0);                    /* the clock stays while the pipe is there */
            if (S.refuses_rate)
                return -EPIPE;
            S.rate = S.clock_rate = le32(b);
            S.rate_sets++;
            return 4;
        }
    }
    if (g_v2 && index == 0x1200 && value == 0x0100 && type == 0xa1 && request == 0x01 && len == 1) {
        b[0] = S.pin;
        return 1;
    }
    if (g_v2 && index == 0x1300 && (value == 0x0100 || value == 0x0200) && type == 0xa1 && request == 0x01 && len == 2) {
        memcpy(b, value == 0x0100 ? &S.up : &S.down, 2);
        return S.up == 0 && S.down == 0 ? -EPIPE : 2;
    }
    unsigned ch = value & 0xff;
    if (index == 0x0a00 && value == 0x0100 && type == 0x21 && request == 0x01 && len == 1) {
        S.muted = b[0] != 0;
        return 1;
    }
    if (g_v2 && index == 0x0900 && value == 0x0100 && type == 0x21 && request == 0x01 && len == 1) {
        S.before = b[0] != 0;
        return 1;
    }
    if (index == 0x0a00 && value >> 8 == 2 && ch >= 1 && ch <= 2) {      /* its volume is by channel */
        if (type == 0x21 && request == 0x01 && len == 2) {
            memcpy(&S.volume[ch], b, 2);
            return 2;
        }
        if (type == 0xa1 && request == (g_v2 ? 0x01 : 0x81) && len == 2) {
            memcpy(b, &S.volume[ch], 2);
            return 2;
        }
        if (type == 0xa1 && !g_v2 && (request == 0x82 || request == 0x83) && len == 2) {
            memcpy(b, request == 0x82 ? &S.low : &S.high, 2);
            return 2;
        }
        if (type == 0xa1 && g_v2 && request == 0x02 && len == 8) {
            memcpy(b, (uint8_t[8]){ 1, 0 }, 8);
            memcpy(b + 2, &S.low, 2);
            memcpy(b + 4, &S.high, 2);
            return 8;
        }
    }
    fprintf(stderr, "type %02x request %02x value %04x index %04x len %u\n", type, request, value, index, len);
    sim_bad("a control request", (uint32_t)type << 8 | request);
    return -EPIPE;
}

/* The endpoint; where damage has made several of one address, the one with the largest packet. */
static const struct usb_endpoint_descriptor *endpoint(uint8_t addr)
{
    const struct usb_endpoint_descriptor *best = NULL;
    for (unsigned i = 0; i < g_udev.nr_intf; i++)
        for (unsigned k = 0; k < g_udev.intf[i].nr_ep; k++)
            if (g_udev.intf[i].ep[k].desc.bEndpointAddress == addr) {
                if (S.setting != g_udev.intf[i].desc.bAlternateSetting && !S.hostile)
                    sim_bad("a pipe of a setting not chosen", addr);
                if (best == NULL || (best->wMaxPacketSize & 0x7ffu) < (g_udev.intf[i].ep[k].desc.wMaxPacketSize & 0x7ffu))
                    best = &g_udev.intf[i].ep[k].desc;
            }
    if (best != NULL)
        return best;
    sim_bad("an endpoint the device does not have", addr);
    abort();
}
/* An interval in 125 us, as the controller is told it. */
static unsigned every(const struct usb_endpoint_descriptor *e)
{
    uint32_t dw[5];
    EXPECT(xhci_endpoint_context(g_udev.speed, e, dw) == (e->wMaxPacketSize & 0x7ffu));
    return 1u << (dw[0] >> 16 & 0xff);
}

int usb_submit(struct usb_request *r)
{
    if (r->udev != &g_udev || r->done == NULL || r->buf == NULL || r->len == 0 || r->nr_sgs != 0 || r->debug_dma != 0 ||
        r->debug_no_doorbell || r->arg == NULL)
        sim_bad("a request's fields", r->len);
    EXPECT(harness_locks_held() >= 1);
    if (g_udev.gone)
        return -ENODEV;
    const struct usb_endpoint_descriptor *e = endpoint(r->ep);
    struct pipe *p = r->ep & 0x80 ? &S.back : &S.out;
    for (unsigned i = 0; i < p->n; i++)
        if (p->q[i] == r)
            sim_bad("a request submitted while it is out", r->ep);
    if (r->len > (e->wMaxPacketSize & 0x7ffu))
        sim_bad("more than a packet", r->len);
    if (!(r->ep & 0x80) && r->len % g_frame != 0)
        sim_bad("not whole frames", r->len);
    if (!(r->ep & 0x80) && r->len < r->udev->speed)
        sim_bad("nothing in it", r->len);
    if (r->ep & 0x80)
        memset(r->buf, 0xee, r->len);
    if (!(r->ep & 0x80) && S.refuses != 0) {
        S.refuses--;
        return -ENOSPC;
    }
    if ((r->ep & 0x80) && S.unasked != 0) {
        S.unasked--;
        return -ENOSPC;
    }
    EXPECT(p->n < 254);                                /* the controller's ring */
    if (p->n == p->done)
        p->due = S.now + every(e);
    r->status = -EINPROGRESS;
    r->actual = 0;
    p->q[p->n++] = r;
    return 0;
}

static struct usb_request *take(struct pipe *p)
{
    struct usb_request *r = p->q[0];
    memmove(&p->q[0], &p->q[1], --p->n * sizeof(p->q[0]));
    p->done -= p->done != 0;
    return r;
}
static void tell(struct pipe *p)   /* the interrupt: every packet that is done comes back */
{
    for (unsigned left = p->done; left > 0; left--) {
        struct usb_request *r = take(p);
        r->done(r);
    }
}

int usb_cancel(struct usb_request *r, int status)
{
    EXPECT(harness_locks_held() == 0);
    struct pipe *p = r->ep & 0x80 ? &S.back : &S.out;
    for (unsigned i = 0; i < p->n; i++) {
        if (p->q[i] != r)
            continue;
        if (S.keeps)
            return -EIO;
        while (p->n != 0) {
            struct usb_request *q = take(p);
            q->status = q == r ? status : -ECANCELED;
            q->done(q);
        }
        return 0;
    }
    return -ENOENT;
}

void usb_note_quarantine(struct usb_device *u, const char *what, size_t bytes)
{
    EXPECT(u == &g_udev && strcmp(what, "usb_audio") == 0);
    S.quarantined += bytes;
}

/* One interval of 125 us: what is due on the pipes moves. */
static bool g_loses;               /* the controller finds no time for any packet */
static void tick(void)
{
    S.now++;
    bool interrupt = false;
    if (S.out.n > S.out.done && S.now >= S.out.due) {
        struct usb_request *r = S.out.q[S.out.done++];
        S.out.due += every(endpoint(r->ep));
        r->status = g_loses ? -EXDEV : 0;
        r->actual = g_loses ? 0 : r->len;
        S.gone += g_loses;
        if (!g_loses && S.nheard + r->len <= sizeof(S.heard)) {
            memcpy(&S.heard[S.nheard], r->buf, r->len);
            S.nheard += r->len;
        }
        if (!g_loses && S.npackets < 70000) {
            S.when[S.npackets] = S.now;
            S.frames[S.npackets++] = (uint16_t)(r->len / g_frame);
        }
        interrupt |= !r->quiet;
    }
    if (S.back.n > S.back.done && S.now >= S.back.due) {
        struct usb_request *r = S.back.q[S.back.done++];
        S.back.due += every(endpoint(r->ep));
        EXPECT(S.answer_len <= r->len);
        memcpy(r->buf, S.answer, S.answer_len);
        r->status = S.answer_status;
        r->actual = S.answer_len;
        S.asked++;
        interrupt |= !r->quiet;
    }
    if (interrupt) {
        tell(&S.back);
        tell(&S.out);
    }
}
static void timers(void);
static void ms(unsigned n) { for (unsigned i = 0; i < 8 * n; i++) tick(), timers(); }

/* The driver's only timer, in the same time. */
static struct { struct timer *t; timer_fn fn; void *arg; uint64_t due; bool on; unsigned fired; } g_timer;
void timer_setup(struct timer *t, timer_fn fn, void *arg)
{
    g_timer.t = t, g_timer.fn = fn, g_timer.arg = arg, g_timer.on = false, g_timer.fired = 0;
}
void timer_start(struct timer *t, uint64_t delay_ns)
{
    EXPECT(t == g_timer.t && !g_timer.on && delay_ns >= 1000000);
    g_timer.due = S.now + delay_ns / 125000;
    g_timer.on = true;
}
bool timer_cancel_sync(struct timer *t)
{
    EXPECT(t == g_timer.t && harness_locks_held() == 0);
    bool was = g_timer.on;
    g_timer.on = false;
    return was;
}
static void timers(void)
{
    if (g_timer.on && S.now >= g_timer.due) {
        g_timer.on = false;
        g_timer.fired++;
        g_timer.fn(g_timer.t, g_timer.arg);
    }
}

static uint64_t g_slept_ns;
static bool g_frozen;              /* no packet moves */
void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
    if (!g_frozen)
        ms((unsigned)(ns / 1000000));
}

/* ---- /dev/dsp ---- */

static struct card {
    void *arg;
    uint8_t *ring;
    uint32_t bytes, step, rates, lag;
    int32_t (*prepare)(void *, uint32_t);
    void (*run)(void *, bool);
    uint32_t (*place)(void *);
} C;
static unsigned g_moved;
static int32_t g_register_rc;

int32_t dsp_register(void *arg, uint8_t *ring, uint32_t bytes, uint32_t step, uint32_t rates, uint32_t lag, bool plugged,
                     int32_t (*prepare)(void *, uint32_t), void (*run)(void *, bool), uint32_t (*place)(void *))
{
    EXPECT(harness_locks_held() == 0 && plugged && C.arg == NULL && bytes % step == 0 && step % 4 == 0 && rates != 0);
    if (g_register_rc < 0)
        return g_register_rc;
    C = (struct card){ arg, ring, bytes, step, rates, lag, prepare, run, place };
    memset(ring, 0, bytes);
    run(arg, false);
    return g_register_rc;
}
void dsp_unregister(void *arg)
{
    EXPECT(arg == C.arg && harness_locks_held() == 0);
    C.run(arg, false);
    memset(&C, 0, sizeof(C));
}
void dsp_moved(void)
{
    EXPECT(harness_locks_held() == 0);
    g_moved++;
}

/* The sound: frame n is these two samples. */
static int16_t left_of(uint64_t n) { return (int16_t)(n * 7919 + 1); }
static int16_t right_of(uint64_t n) { return (int16_t)(n * 104729 + 12345); }

/* The program that writes: the ring is full of what comes next, up to a step. */
static uint64_t g_put, g_got;      /* frames put in, and gone from the ring */
static void put(uint32_t place)
{
    EXPECT(place < C.bytes && place % 4 == 0);
    g_got += (place / 4 + C.bytes / 4 - g_got % (C.bytes / 4)) % (C.bytes / 4);
    for (; g_put < g_got + (C.bytes - C.step) / 4; g_put++) {
        int16_t f[2] = { left_of(g_put), right_of(g_put) };
        memcpy(C.ring + g_put % (C.bytes / 4) * 4, f, 4);
    }
}
static void go(void)
{
    g_put = g_got = 0;
    put(0);
    C.run(C.arg, true);
}
static void play(unsigned n)
{
    for (; n > 0; n--) {
        ms(1);
        put(C.place(C.arg));
    }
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

/* ---- descriptors ---- */

#define CONFIG(interfaces) 9, USB_DT_CONFIG, 0, 0, interfaces, 1, 0, 0xc0, 0x32
#define INTERFACE(n, setting, eps, c, s, p) 9, USB_DT_INTERFACE, n, setting, eps, c, s, p, 0
#define ENDPOINT(addr, attr, mps, interval) 7, USB_DT_ENDPOINT, addr, attr, (mps) & 0xff, (mps) >> 8, interval
#define ENDPOINT9(addr, attr, mps, interval, sync) 9, USB_DT_ENDPOINT, addr, attr, (mps) & 0xff, (mps) >> 8, interval, 0, sync
#define R24(r) (r) & 0xff, (r) >> 8 & 0xff, (r) >> 16
#define HEADER1 9, 0x24, 1, 0, 1, 40, 0, 1, 1
/* Units of 1.0: the sound's way in (1), a feature unit (10: mute for all, volume by channel), a speaker. */
#define UNITS1 12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 3, 0, 0, 0, 10, 0x24, 6, 10, 1, 1, 1, 2, 2, 0, \
    9, 0x24, 3, 3, 0x01, 0x03, 0, 10, 0
#define GENERAL1(tag) 7, 0x24, 1, 1, 1, (tag) & 0xff, (tag) >> 8
#define SAMPLES(can) 7, 0x25, 1, can, 0, 0, 0

/* QEMU's usb-audio, as it describes itself. */
static const uint8_t qemu[] = {
    CONFIG(2), INTERFACE(0, 0, 0, 1, 1, 0), HEADER1, UNITS1,
    INTERFACE(1, 0, 0, 1, 2, 0), INTERFACE(1, 1, 1, 1, 2, 0), GENERAL1(1),
    11, 0x24, 2, 1, 2, 2, 16, 1, R24(48000), ENDPOINT9(0x01, 0x0d, 192, 1, 0), SAMPLES(0),
};
/* A headset: three rates, a second setting of 24 bits, and a microphone, whose interface comes first. */
static const uint8_t headset[] = {
    CONFIG(3), INTERFACE(0, 0, 0, 1, 1, 0), HEADER1, UNITS1,
    INTERFACE(2, 0, 0, 1, 2, 0), INTERFACE(2, 1, 1, 1, 2, 0), GENERAL1(1),
    11, 0x24, 2, 1, 1, 2, 16, 1, R24(16000), ENDPOINT9(0x82, 0x05, 32, 1, 0), SAMPLES(0),
    INTERFACE(1, 0, 0, 1, 2, 0), INTERFACE(1, 1, 1, 1, 2, 0), GENERAL1(1),
    17, 0x24, 2, 1, 2, 2, 16, 3, R24(8000), R24(44100), R24(48000), ENDPOINT9(0x01, 0x09, 200, 1, 0), SAMPLES(1),
    INTERFACE(1, 2, 1, 1, 2, 0), GENERAL1(1),
    11, 0x24, 2, 1, 2, 3, 24, 1, R24(48000), ENDPOINT9(0x01, 0x09, 294, 1, 0), SAMPLES(0),
};
/* One of 24 bits with a clock of its own, any rate from 40 to 96 kHz, whose first setting is the third. */
static const uint8_t wide[] = {
    CONFIG(2), INTERFACE(0, 0, 0, 1, 1, 0), HEADER1, UNITS1,
    INTERFACE(1, 0, 0, 1, 2, 0), INTERFACE(1, 3, 2, 1, 2, 0), GENERAL1(1),
    14, 0x24, 2, 1, 2, 3, 24, 0, R24(40000), R24(96000), ENDPOINT9(0x01, 0x05, 582, 1, 0x81), SAMPLES(1),
    ENDPOINT9(0x81, 0x01, 4, 1, 0),
};
/* One channel, and a microphone after it. */
static const uint8_t mono[] = {
    CONFIG(3), INTERFACE(0, 0, 0, 1, 1, 0), HEADER1, UNITS1,
    INTERFACE(1, 0, 0, 1, 2, 0), INTERFACE(1, 1, 1, 1, 2, 0), GENERAL1(1),
    14, 0x24, 2, 1, 1, 2, 16, 2, R24(22050), R24(44100), ENDPOINT9(0x01, 0x09, 90, 1, 0), SAMPLES(0),
    INTERFACE(2, 0, 0, 1, 2, 0), INTERFACE(2, 1, 1, 1, 2, 0), GENERAL1(1),
    11, 0x24, 2, 1, 2, 3, 24, 1, R24(16000), ENDPOINT9(0x82, 0x05, 96, 1, 0), SAMPLES(1),
};
#define HEADER2 9, 0x24, 1, 0, 2, 8, 0x40, 0, 0
/* Units of 2.0: a clock source (0x11), a selector (0x12) and a multiplier (0x13) of it, the way in from clock `c`, a
 * unit that mutes, one that has the volumes too, a speaker. */
#define UNITS2(c) 8, 0x24, 0x0a, 0x11, 3, 7, 0, 0, 9, 0x24, 0x0b, 0x12, 2, 0x77, 0x11, 0x11, 0, 7, 0x24, 0x0c, 0x13, 0x12, 0, 0, \
    17, 0x24, 2, 1, 0x01, 0x01, 0, c, 2, 3, 0, 0, 0, 0, 0, 0, 0, \
    10, 0x24, 6, 9, 1, 3, 0, 0, 0, 0, 18, 0x24, 6, 10, 9, 3, 0, 0, 0, 12, 0, 0, 0, 12, 0, 0, 0, 0, 12, 0x24, 3, 3, 0x01, 0x03, 0, 10, c, 0, 0, 0
#define GENERAL2(ch) 16, 0x24, 1, 1, 0, 1, 1, 0, 0, 0, ch, 3, 0, 0, 0, 0
#define FORMAT2(bytes) 6, 0x24, 2, 1, bytes, 24
#define SAMPLES2 8, 0x25, 1, 0, 0, 0, 0, 0
/* A converter of 2.0 at high speed: 32 bits, a packet each microframe, a clock of its own. */
static const uint8_t converter[] = {
    CONFIG(2), INTERFACE(0, 0, 0, 1, 1, 0x20), HEADER2, UNITS2(0x11),
    INTERFACE(1, 0, 0, 1, 2, 0x20), INTERFACE(1, 1, 2, 1, 2, 0x20), GENERAL2(2), FORMAT2(4),
    ENDPOINT(0x01, 0x05, 208, 1), SAMPLES2, ENDPOINT(0x81, 0x11, 4, 4),
};
/* Eight channels, a packet each millisecond, its clock behind the selector and the multiplier; the control interface
 * comes last. */
static const uint8_t eight[] = {
    CONFIG(2), INTERFACE(1, 0, 0, 1, 2, 0x20), INTERFACE(1, 1, 1, 1, 2, 0x20), GENERAL2(8), FORMAT2(2),
    ENDPOINT(0x01, 0x09, 784, 4), SAMPLES2, INTERFACE(0, 0, 0, 1, 1, 0x20), HEADER2, UNITS2(0x13),
};

/* ---- a test's device ---- */

static void set_up(const uint8_t *config, unsigned len, enum usb_speed speed)
{
    memset(&S, 0, sizeof(S));
    memset(&C, 0, sizeof(C));
    memset(&g_hcd, 0, sizeof(g_hcd));
    memset(&g_udev, 0, sizeof(g_udev));
    snprintf(g_udev.dev.name, sizeof(g_udev.dev.name), "usb0-4");
    g_udev.hcd = &g_hcd;
    g_udev.speed = speed;
    memcpy(g_udev.raw_config, config, len);
    g_udev.raw_config[2] = (uint8_t)len;
    g_udev.raw_config[3] = (uint8_t)(len >> 8);
    g_udev.raw_len = len;
    S.muted = S.before = true;
    S.low = -50 * 256, S.high = 0;
    S.volume[1] = S.low, S.volume[2] = -10 * 256;
    S.pin = 2;
    g_alloc_fail_at = g_allocs = 0;
    g_register_rc = 1;
    g_moved = 0;
    g_slept_ns = 0;
    g_loses = g_frozen = false;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    unsigned dropped = 0;
    EXPECT(usb_parse_config(&g_udev, &dropped) == 0 && dropped == 0);
    EXPECT(usb_audio_module_init() == 0);
}
#define SET_UP(c, speed) set_up(c, sizeof(c), speed)

static int probe(void)
{
    for (unsigned i = 0; i < g_udev.nr_intf; i++)
        for (const struct usb_id *id = g_driver->ids; id->flags != 0xffffffffu; id++)
            if (g_udev.intf[i].desc.bInterfaceClass == id->class && g_udev.intf[i].desc.bInterfaceSubClass == id->subclass &&
                g_udev.intf[i].desc.bInterfaceProtocol == id->protocol) {
                g_v2 = id->protocol == 0x20;
                return g_driver->probe(&g_udev, &g_udev.intf[i], id);
            }
    return -ENOENT;
}
static void nothing_held(void) { EXPECT(g_kmallocs == 0 && S.out.n == 0 && S.back.n == 0 && C.arg == NULL && !g_timer.on && harness_locks_held() == 0); }
static void finish(void)
{
    g_driver->remove(&g_udev);
    EXPECT(logged("usb_audio: usb0-4 removed") && (g_udev.gone || S.setting == 0) && g_udev.drvdata == NULL);
    nothing_held();
    usb_audio_module_shutdown();
}

/* What was heard from byte `at` on is the sound from frame `from` on, `n` frames of it. */
static unsigned g_channels, g_bytes;
static bool is_sound(size_t at, uint64_t from, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++) {
        int16_t l = left_of(from + i), r = right_of(from + i);
        if (g_channels == 1)
            l = (int16_t)((l + r) / 2);
        const uint8_t *f = &S.heard[at + i * g_frame];
        for (unsigned c = 0; c < g_channels; c++) {
            int16_t want = c == 0 ? l : c == 1 ? r : 0, got;
            memcpy(&got, &f[(c + 1) * g_bytes - 2], 2);
            for (unsigned b = 0; b + 2 < g_bytes; b++)
                if (f[c * g_bytes + b] != 0)
                    return false;
            if (got != want)
                return false;
        }
    }
    return true;
}
static bool is_silent(size_t at, uint64_t n)
{
    for (size_t i = 0; i < n * g_frame; i++)
        if (S.heard[at + i] != 0)
            return false;
    return true;
}
static uint64_t frames_in(unsigned from, unsigned n)
{
    uint64_t sum = 0;
    for (unsigned i = from; i < from + n; i++)
        sum += S.frames[i];
    return sum;
}

static const uint32_t rates[11] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000 };
static uint32_t bit(uint32_t rate)
{
    for (int i = 0; i < 11; i++)
        if (rates[i] == rate)
            return 1u << i;
    return 0;
}

/* A second of sound at the rate: the lead in silence, then every frame, in packets that are even and never late. */
static void a_second(uint32_t rate, unsigned channels, unsigned bytes, unsigned pace, bool set)
{
    g_channels = channels, g_bytes = bytes;
    S.npackets = 0, S.nheard = 0, g_moved = 0;
    unsigned sets = S.rate_sets;
    EXPECT(C.prepare(C.arg, rate) == 0 && S.rate_sets == sets + set && (!set || S.rate == rate) && S.setting != 0);
    EXPECT(S.npackets == 0 && C.lag <= 32 && C.lag >= 30);
    uint64_t began = S.now;
    go();
    unsigned lead = pace * C.lag / 1000;
    EXPECT(S.out.n == lead);
    play(1000);
    EXPECT(S.npackets == pace && S.when[pace - 1] == began + 8000);     /* one each interval, from the first on */
    uint64_t sum = frames_in(0, pace), silent = frames_in(0, lead);
    EXPECT(sum >= rate - 1 && sum <= rate + 1);
    for (unsigned i = 0; i < pace; i++)
        EXPECT(S.frames[i] == rate / pace || S.frames[i] == rate / pace + 1);
    EXPECT(is_silent(0, silent) && is_sound(silent * g_frame, 0, sum - silent));
    /* dsp.cee hears of each step, and its place is what has gone out: heard after the lead and no later. */
    EXPECT(g_moved == g_got * 4 / C.step);
    EXPECT(g_got >= sum - silent && g_got <= sum - silent + rate * C.lag / 1000 + rate / pace + 1);

    /* It stops: what has gone out is still heard, and no more goes. */
    uint64_t all = g_got;
    C.run(C.arg, false);
    unsigned n = S.npackets;
    ms(100);
    EXPECT(S.npackets <= n + lead && S.out.n == S.out.done);
    uint64_t after = frames_in(0, S.npackets) - silent;
    EXPECT(after == all && is_sound(silent * g_frame, 0, after));
}

static void as_qemu_has_it(void)
{
    SET_UP(qemu, USB_SPEED_FULL);
    g_frame = 4;
    EXPECT(probe() == 0 && C.rates == bit(48000) && C.bytes == 65536 && C.step == 4096);
    EXPECT(logged("usb_audio: usb0-4: 2 channel(s) of 16 bits, 1000 packets a second\n") && logged("/dev/dsp plays here"));
    EXPECT(!S.muted && S.volume[1] == -25 * 256 && S.volume[2] == -10 * 256);
    a_second(48000, 2, 2, 1000, false);
    finish();
}

static void the_rates_of_a_headset(void)
{
    SET_UP(headset, USB_SPEED_FULL);
    g_frame = 4;
    EXPECT(probe() == 0 && C.rates == (bit(8000) | bit(44100) | bit(48000)));
    a_second(44100, 2, 2, 1000, true);
    a_second(48000, 2, 2, 1000, true);
    a_second(8000, 2, 2, 1000, true);
    finish();

    /* One that refuses the rate says so, and one of its own that has a single rate need not take it. */
    SET_UP(headset, USB_SPEED_FULL);
    EXPECT(probe() == 0);
    S.refuses_rate = true;
    EXPECT(C.prepare(C.arg, 44100) == -EPIPE && logged("usb_audio: usb0-4: 44100 Hz: -32"));
    finish();

    /* Rates that it cannot be told: the first it names is the one it plays at. One channel, which has both sides. */
    SET_UP(mono, USB_SPEED_FULL);
    g_frame = 2;
    EXPECT(probe() == 0 && C.rates == bit(22050));
    a_second(22050, 1, 2, 1000, false);
    finish();
}

static void answer(uint32_t v, unsigned len)
{
    memcpy(S.answer, &v, 4);
    S.answer_len = len;
}

/* A device whose clock is its own: as many frames go as it asks for. */
static void a_clock_of_its_own(void)
{
    SET_UP(wide, USB_SPEED_FULL);
    g_frame = 6;
    answer(48u << 14, 3);
    EXPECT(probe() == 0 && C.rates == (bit(44100) | bit(48000) | bit(88200) | bit(96000)));
    EXPECT(logged("2 channel(s) of 24 bits, 1000 packets a second, at the device's own speed\n"));
    a_second(48000, 2, 3, 1000, true);
    EXPECT(S.asked >= 240 && S.asked <= 1100);

    static const struct { uint32_t v; unsigned len; int status; uint32_t rate; } t[] = {
        { 48u << 14 | 1638, 3, 0, 48100 },              /* 10.14 */
        { 47u << 14 | 14746, 3, 0, 47900 },
        { 48u << 16 | 6554, 4, 0, 48100 },              /* 16.16, which is another speed's */
        { 48u << 14 | 1638, 4, 0, 48100 },
        { 0, 3, 0, 48000 }, { 30u << 14, 3, 0, 48000 }, { 60u << 14, 3, 0, 48000 }, { 0xffffff, 3, 0, 48000 },
        { 48u << 14 | 1638, 2, 0, 48000 }, { 0, 0, 0, 48000 }, { 48u << 14 | 1638, 3, -EIO, 48000 },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        answer(t[i].v, t[i].len);
        S.answer_status = t[i].status;
        EXPECT(C.prepare(C.arg, 48000) == 0);
        S.npackets = 0, S.nheard = 0;
        go();
        play(1100);
        uint64_t sum = frames_in(100, 1000);
        EXPECT(sum >= t[i].rate - 1 && sum <= t[i].rate + 1);
        uint64_t silent = frames_in(0, 32);
        EXPECT(is_silent(0, silent) && is_sound(silent * 6, 0, frames_in(0, S.npackets) - silent));
        C.run(C.arg, false);
        go();                                           /* with its answer still on the way */
        play(5);
        C.run(C.arg, false);
    }
    finish();

    /* A question that the controller does not take is put again with the next packet. */
    SET_UP(wide, USB_SPEED_FULL);
    answer(97u << 14, 3);
    EXPECT(probe() == 0 && C.prepare(C.arg, 96000) == 0);
    S.unasked = 2;
    go();
    play(1100);
    EXPECT(S.unasked == 0 && S.asked >= 240 && frames_in(100, 1000) == 97000);
    finish();

    /* It gets no more than fits in a packet, though it asks. */
    SET_UP(wide, USB_SPEED_FULL);
    answer(100u << 14, 3);
    EXPECT(probe() == 0 && C.prepare(C.arg, 96000) == 0);
    go();
    play(1100);
    EXPECT(frames_in(100, 1000) == 97000);
    finish();
    /* The answer is for a microframe where a packet is for eight. */
    static uint8_t slow[sizeof(converter)];
    memcpy(slow, converter, sizeof(slow));
    uint8_t *e = &slow[sizeof(slow) - 7 - 8 - 7];
    EXPECT(e[2] == 0x01 && e[6] == 1);
    e[4] = 0x90, e[5] = 1, e[6] = 4;          /* 400 bytes each millisecond */
    SET_UP(slow, USB_SPEED_HIGH);
    g_frame = 8;
    S.clock_rate = 48000;
    answer(6u << 16 | 820, 4);                          /* 100 Hz more */
    EXPECT(probe() == 0 && C.rates == bit(48000) && C.prepare(C.arg, 48000) == 0);
    go();
    play(1100);
    uint64_t some = frames_in(100, 1000);
    EXPECT(some >= 48098 && some <= 48102);
    finish();

    /* At high speed its answer is by the microframe, and it has a second kind of clock. */
    SET_UP(converter, USB_SPEED_HIGH);
    g_frame = 8;
    static const uint8_t two[] = { 3, 0, 0x44, 0xac, 0, 0, 0x88, 0x58, 1, 0, 0x44, 0xac, 0, 0,        /* 44100, 88200 */
                                   0x80, 0xbb, 0, 0, 0, 0x77, 1, 0, 0x80, 0xbb, 0, 0,                  /* 48000, 96000 */
                                   0x40, 0x1f, 0, 0, 0x40, 0x1f, 0, 0, 0, 0, 0, 0 };                    /* 8000: one frame a packet */
    memcpy(S.ranges, two, S.ranges_len = sizeof(two));
    g_v2 = true;
    answer(12u << 16, 4);
    EXPECT(probe() == 0 && C.rates == (bit(44100) | bit(88200) | bit(48000) | bit(96000)) && S.volume[1] == -25 * 256);
    EXPECT(logged("2 channel(s) of 32 bits, 8000 packets a second, at the device's own speed\n") && !S.muted && !S.before);
    a_second(96000, 2, 4, 8000, true);
    answer(5u << 16 | 33587, 4);                        /* 44100 / 8000 */
    a_second(44100, 2, 4, 8000, true);
    answer(5u << 16 | 33587 + 82, 4);                   /* and 10 Hz more */
    EXPECT(C.prepare(C.arg, 44100) == 0);
    S.npackets = 0;
    go();
    play(1100);
    uint64_t sum = frames_in(800, 8000);
    EXPECT(sum >= 44109 && sum <= 44111);
    finish();
}

/* 2.0's clock: found behind a selector and a multiplier, with the rates it says, or the one that it has. */
static void the_clocks_of_the_second_version(void)
{
    static const uint8_t any[] = { 1, 0, 0x40, 0x1f, 0, 0, 0, 0xee, 2, 0, 0, 0, 0, 0 };                /* 8000 to 192000 */
    SET_UP(eight, USB_SPEED_HIGH);
    g_frame = 16;
    memcpy(S.ranges, any, S.ranges_len = sizeof(any));
    EXPECT(probe() == 0 && C.rates == (bit(48000) << 1) - 1);       /* what fits in 784 bytes */
    a_second(48000, 8, 2, 1000, true);
    a_second(11025, 8, 2, 1000, true);
    S.refuses_rate = true;
    EXPECT(C.prepare(C.arg, 48000) == -EPIPE);
    finish();

    SET_UP(eight, USB_SPEED_HIGH);
    S.clock_rate = 48000;
    EXPECT(probe() == 0 && C.rates == bit(48000));                  /* it has no RANGE */
    a_second(48000, 8, 2, 1000, false);
    finish();

    /* A multiplier: the clock is set to what it makes the rate of. One of no factor is no clock. */
    static const uint8_t half[] = { 2, 0, 0x22, 0x56, 0, 0, 0x22, 0x56, 0, 0, 0, 0, 0, 0,              /* 22050, 24000 */
                                    0xc0, 0x5d, 0, 0, 0xc0, 0x5d, 0, 0, 0, 0, 0, 0 };
    SET_UP(eight, USB_SPEED_HIGH);
    memcpy(S.ranges, half, S.ranges_len = sizeof(half));
    S.up = 4, S.down = 2;
    EXPECT(probe() == 0 && C.rates == (bit(44100) | bit(48000)));
    EXPECT(C.prepare(C.arg, 48000) == 0 && S.rate == 24000 && C.prepare(C.arg, 44100) == 0 && S.rate == 22050);
    finish();
    SET_UP(eight, USB_SPEED_HIGH);
    S.clock_rate = 12288000;
    S.up = 1, S.down = 256;
    EXPECT(probe() == 0 && C.rates == bit(48000));
    a_second(48000, 8, 2, 1000, false);
    finish();
    for (unsigned i = 0; i < 2; i++) {
        SET_UP(eight, USB_SPEED_HIGH);
        S.clock_rate = 48000;
        S.up = i, S.down = 1 - i;
        EXPECT(probe() == -ENODEV && logged("no rate that can be played"));
        nothing_held();
        usb_audio_module_shutdown();
    }

    /* Steps of 1000 leave 44100 out; a selector that points nowhere leaves no clock. */
    static const uint8_t steps[] = { 1, 0, 0x40, 0x9c, 0, 0, 0x80, 0xbb, 0, 0, 0xe8, 3, 0, 0 };        /* 40000 to 48000 */
    SET_UP(eight, USB_SPEED_HIGH);
    memcpy(S.ranges, steps, S.ranges_len = sizeof(steps));
    EXPECT(probe() == 0 && C.rates == bit(48000));
    finish();
    for (unsigned pin = 0; pin < 5; pin++) {
        if (pin == 2)
            continue;
        SET_UP(eight, USB_SPEED_HIGH);
        S.pin = (uint8_t)pin;
        S.clock_rate = 48000;
        EXPECT(probe() == -ENODEV && logged("no rate that can be played"));
        nothing_held();
        usb_audio_module_shutdown();
    }
}

/* Starts and stops at odd times, late interrupts and packets that the controller finds no time for. */
static void interruptions(void)
{
    SET_UP(qemu, USB_SPEED_FULL);
    g_frame = 4, g_channels = 2, g_bytes = 2;
    EXPECT(probe() == 0 && C.prepare(C.arg, 48000) == 0);
    /* A new sound while the end of the last is still out: that is heard whole, then what is left of the lead. */
    go();
    play(100);
    C.run(C.arg, false);
    uint64_t first = g_got;
    ms(7);
    S.dry = S.npackets;
    go();
    EXPECT(S.out.n == 32);
    unsigned kept = S.npackets;
    play(200);
    uint64_t silent = frames_in(0, 32);
    EXPECT(is_silent(0, silent) && is_sound(silent * 4, 0, first));
    size_t at = (silent + first) * 4;
    uint64_t gap = 0;
    while (is_silent(at + gap * 4, 1))
        gap++;
    EXPECT(gap <= 7 * 48 + 48 && is_sound(at + gap * 4, 0, frames_in(0, S.npackets) - silent - first - gap));
    EXPECT(S.when[S.npackets - 1] - S.when[0] == 8ull * (S.npackets - 1) && S.npackets == kept + 200);

    /* Packets whose time went by: their sound is lost, and the rest goes on. */
    uint64_t before = g_got;
    g_loses = true;
    play(50);
    EXPECT(S.gone == 50 && g_got > before);
    g_loses = false;
    S.nheard = 0, S.npackets = 0;
    play(100);
    EXPECT(S.npackets == 100);

    /* The rate is set only when nothing is out. */
    C.run(C.arg, false);
    g_slept_ns = 0;
    EXPECT(S.out.n != 0 && C.prepare(C.arg, 48000) == 0 && S.out.n == 0 && g_slept_ns == 32000000);
    EXPECT(C.prepare(C.arg, 48000) == 0 && g_slept_ns == 32000000);

    /* Packets that are not taken cost nothing: the next that comes back sends them. */
    S.nheard = 0, S.npackets = 0;
    go();
    S.refuses = 9;
    play(300);
    EXPECT(S.refuses == 0 && is_sound(4 * frames_in(0, 32), 0, frames_in(32, S.npackets - 32)) && S.npackets >= 280);

    /* Also when not even the first is, and none is out that could come back: a while later they go, and no sound is lost.
     * A stop in between ends that, and a start after it begins anew. */
    C.run(C.arg, false);
    ms(40);
    EXPECT(S.out.n == 0);
    S.nheard = 0, S.npackets = 0, g_timer.fired = 0;
    S.refuses = 3;
    go();
    EXPECT(S.out.n == 0 && g_timer.on && C.place(C.arg) == 0);
    play(300);
    EXPECT(S.refuses == 0 && g_timer.fired == 3 && S.npackets >= 280 && is_sound(0, 0, frames_in(0, S.npackets)));
    C.run(C.arg, false);
    ms(40);
    S.refuses = 1;
    go();
    C.run(C.arg, false);
    ms(40);
    EXPECT(S.out.n == 0 && !g_timer.on && S.refuses == 0);
    S.refuses = 1;
    go();
    C.run(C.arg, false);
    S.refuses = 1;
    go();                                               /* with the timer still running */
    EXPECT(g_timer.on && S.out.n == 0);
    play(100);
    EXPECT(S.out.n != 0);

    /* Packets that never go are taken back before the rate is set; and when they are not given back, it is not. */
    C.run(C.arg, false);
    g_frozen = true;
    EXPECT(S.out.n != 0 && C.prepare(C.arg, 48000) == 0 && S.out.n == 0);
    go();
    C.run(C.arg, false);
    S.keeps = true;
    EXPECT(C.prepare(C.arg, 48000) == -EIO && S.out.n == 32);
    S.keeps = false;
    finish();
}

static void pulled_out(void)
{
    for (int how = 0; how < 3; how++) {
        SET_UP(converter, USB_SPEED_HIGH);
        g_frame = 8;
        S.clock_rate = 48000;
        answer(6u << 16, 4);
        EXPECT(probe() == 0 && C.prepare(C.arg, 48000) == 0);
        go();
        play(20);
        if (how == 2)
            C.run(C.arg, false);
        g_udev.gone = how != 0;
        if (how == 1) {
            uint32_t place = C.place(C.arg);
            play(100);                                  /* what was out comes back; nothing more goes, and no place */
            EXPECT(S.out.n == S.out.done && C.place(C.arg) == place);
        }
        finish();
    }
    /* A controller that keeps the packets: they, their buffers and the state are never freed. */
    SET_UP(qemu, USB_SPEED_FULL);
    EXPECT(probe() == 0 && C.prepare(C.arg, 48000) == 0);
    go();
    S.keeps = true;
    g_driver->remove(&g_udev);
    EXPECT(S.quarantined == 32 * 192 && g_kmallocs == 2 + 2 * 32 + 2 && C.arg == NULL);
    for (unsigned i = 0; i < 600; i++)
        kfree(g_live[i]);
    usb_audio_module_shutdown();
    S.keeps = false;
    memset(&S, 0, sizeof(S));
}

static void what_cannot_be_driven(void)
{
    /* Every allocation that fails, and a list of cards that is full. */
    for (unsigned n = 1;; n++) {
        SET_UP(wide, USB_SPEED_FULL);
        answer(48u << 14, 3);
        g_alloc_fail_at = n;
        int rc = probe();
        g_alloc_fail_at = 0;
        if (rc == 0) {
            EXPECT(n == 2 + 1 + 1 + 2 * 33 + 1);
            finish();
            break;
        }
        EXPECT(rc == -ENOMEM);
        nothing_held();
        usb_audio_module_shutdown();
    }
    SET_UP(qemu, USB_SPEED_FULL);
    g_register_rc = -ENOSPC;
    EXPECT(probe() == -ENOSPC && !logged("plays here"));
    nothing_held();
    usb_audio_module_shutdown();

    /* A microphone alone; samples that are not plain; a rate that does not fit in a packet; one a packet each 8 ms. */
    static uint8_t c[sizeof(qemu)];
    static const struct { unsigned at; uint8_t is, was; const char *line; } t[] = {
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 11 + 2, 0x81, 0x01, "nothing that plays" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 5, 3, 1, "nothing that plays" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 5, 1, 2, "nothing that plays" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 5, 5, 2, "nothing that plays" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 4, 0, 2, "nothing that plays" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 11 + 4, 191, 192, "no rate that can be played" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 11 + 6, 4, 1, "no rate that can be played" },
        { 9 + 9 + 9 + 31 + 9 + 9 + 7 + 8, 0x81, 0x80, "no rate that can be played" },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        memcpy(c, qemu, sizeof(c));
        EXPECT(c[t[i].at] == t[i].was);
        c[t[i].at] = t[i].is;
        SET_UP(c, USB_SPEED_FULL);
        EXPECT(probe() == -ENODEV && logged(t[i].line));
        nothing_held();
        usb_audio_module_shutdown();
    }
}

/* A packet each 8 ms, with room for that much: too seldom to be on time. */
static void a_slow_pipe(void)
{
    static uint8_t c[sizeof(headset)];
    memcpy(c, headset, sizeof(c));
    unsigned at = sizeof(c) - 16 - 11 - 7 - 9 - 16;
    EXPECT(c[at + 1] == USB_DT_ENDPOINT && c[at + 4] == 200 && c[at + 6] == 1);
    c[at + 5] = 3;
    for (uint8_t interval = 3; interval <= 4; interval++) {
        c[at + 6] = interval;
        SET_UP(c, USB_SPEED_FULL);
        EXPECT(probe() == (interval == 3 ? 0 : -ENODEV));
        if (interval == 3) {
            g_frame = 4;
            EXPECT(C.rates == (bit(8000) | bit(44100) | bit(48000)));
            a_second(48000, 2, 2, 250, true);
            finish();
            continue;
        }
        EXPECT(logged("no rate that can be played"));
        nothing_held();
        usb_audio_module_shutdown();
    }
}

/* Damaged descriptors and a device that answers anything: what is played keeps to the pipe, and all is given back. */
static void damaged(void)
{
    static const struct { const uint8_t *c; unsigned len; enum usb_speed speed; } t[] = {
        { qemu, sizeof(qemu), USB_SPEED_FULL }, { headset, sizeof(headset), USB_SPEED_FULL },
        { wide, sizeof(wide), USB_SPEED_FULL }, { converter, sizeof(converter), USB_SPEED_HIGH },
        { eight, sizeof(eight), USB_SPEED_HIGH },
    };
    srand(5);
    unsigned played = 0;
    for (unsigned n = 0; n < 6000; n++) {
        static uint8_t c[512];
        unsigned k = (unsigned)rand() % 5, len = t[k].len;
        memcpy(c, t[k].c, len);
        for (int i = rand() % 6; i >= 0; i--)
            c[9 + (unsigned)rand() % (len - 9)] = (uint8_t)(rand() % 3 ? rand() % 24 : rand());
        c[2] = (uint8_t)len, c[3] = (uint8_t)(len >> 8);
        memset(&S.out, 0, sizeof(S.out)), memset(&S.back, 0, sizeof(S.back));
        memcpy(g_udev.raw_config, c, len);
        g_udev.raw_len = len;
        g_udev.speed = t[k].speed;
        g_udev.gone = false;
        g_udev.drvdata = NULL;
        memset(&C, 0, sizeof(C));
        S.hostile = true;
        S.npackets = 0, S.nheard = 0, S.setting = 0;
        S.answer_len = (unsigned)rand() % 4;
        g_register_rc = 1;
        g_log[0] = '\0';
        unsigned dropped;
        if (usb_parse_config(&g_udev, &dropped) != 0)
            continue;
        EXPECT(usb_audio_module_init() == 0);
        g_frame = 1;
        if (probe() == 0) {
            uint32_t rate = 0;
            while (!(C.rates & bit(rate = rates[rand() % 11])))
                ;
            if (C.prepare(C.arg, rate) == 0) {
                go();
                play(20);
                played++;
            }
            g_driver->remove(&g_udev);
        }
        nothing_held();
        usb_audio_module_shutdown();
    }
    S.hostile = false;
    printf("%u of them played ", played);
    EXPECT(played > 800);
}

/* What the controller is told of each kind of endpoint. */
static void what_the_controller_is_told(void)
{
    static const struct { enum usb_speed speed; uint8_t addr, attr; uint16_t mps; uint8_t interval; uint32_t dw[3]; } t[] = {
        { USB_SPEED_HIGH, 0x02, 2, 512, 0, { 0, 2u << 3 | 3u << 1 | 512u << 16, 3072 } },
        { USB_SPEED_SUPER, 0x81, 2, 1024, 0, { 0, 6u << 3 | 3u << 1 | 1024u << 16, 3072 } },
        { USB_SPEED_FULL, 0x81, 3, 8, 10, { 7u << 16, 7u << 3 | 3u << 1 | 8u << 16, 1024 | 8u << 16 } },
        { USB_SPEED_LOW, 0x81, 3, 8, 255, { 10u << 16, 7u << 3 | 3u << 1 | 8u << 16, 1024 | 8u << 16 } },
        { USB_SPEED_FULL, 0x01, 3, 64, 1, { 3u << 16, 3u << 3 | 3u << 1 | 64u << 16, 1024 | 64u << 16 } },
        { USB_SPEED_HIGH, 0x81, 3, 64, 4, { 3u << 16, 7u << 3 | 3u << 1 | 64u << 16, 1024 | 64u << 16 } },
        { USB_SPEED_HIGH, 0x81, 3, 64, 200, { 15u << 16, 7u << 3 | 3u << 1 | 64u << 16, 1024 | 64u << 16 } },
        { USB_SPEED_FULL, 0x01, 0x0d, 192, 1, { 3u << 16, 1u << 3 | 192u << 16, 192 | 192u << 16 } },
        { USB_SPEED_FULL, 0x01, 0x09, 192, 3, { 5u << 16, 1u << 3 | 192u << 16, 192 | 192u << 16 } },
        { USB_SPEED_FULL, 0x81, 0x11, 3, 4, { 6u << 16, 5u << 3 | 3u << 16, 3 | 3u << 16 } },
        { USB_SPEED_HIGH, 0x01, 0x05, 0x0800 | 1024, 1, { 0, 1u << 3 | 1024u << 16, 1024 | 1024u << 16 } },
        { USB_SPEED_HIGH, 0x81, 0x11, 4, 4, { 3u << 16, 5u << 3 | 4u << 16, 4 | 4u << 16 } },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        struct usb_endpoint_descriptor e = { 7, 5, t[i].addr, t[i].attr, t[i].mps, t[i].interval };
        uint32_t dw[5] = { 9, 9, 9, 9, 9 };
        EXPECT(xhci_endpoint_context(t[i].speed, &e, dw) == (t[i].mps & 0x7ffu));
        EXPECT(dw[0] == t[i].dw[0] && dw[1] == t[i].dw[1] && dw[4] == t[i].dw[2] && dw[2] == 9 && dw[3] == 9);
    }
    /* A camera's or a microphone's pipe, one without a packet, and a control endpoint: not driven. */
    static const struct { uint8_t addr, attr; uint16_t mps; } no[] = { { 0x82, 0x05, 32 }, { 0x81, 1, 5 }, { 0x01, 1, 0 }, { 0x01, 0, 64 } };
    for (unsigned i = 0; i < 4; i++) {
        struct usb_endpoint_descriptor e = { 7, 5, no[i].addr, no[i].attr, no[i].mps, 1 };
        uint32_t dw[5] = { 9, 9, 9, 9, 9 };
        EXPECT(xhci_endpoint_context(USB_SPEED_HIGH, &e, dw) == 0 && dw[0] == 9 && dw[1] == 9 && dw[4] == 9);
    }
}

/* Which completion codes (6.4.5) are about the packet that the event points at: not a ring's that ran dry or over, nor
 * those of a stop. */
static void what_the_controller_says(void)
{
    for (unsigned code = 0; code < 256; code++)
        EXPECT(xhci_event_of_transfer(code) == !(code == 14 || code == 15 || (code >= 26 && code <= 28)));
}

static const struct host_test tests[] = {
    { "usb audio as QEMU has it", as_qemu_has_it },
    { "usb audio the rates of a headset", the_rates_of_a_headset },
    { "usb audio a clock of its own", a_clock_of_its_own },
    { "usb audio the clocks of the second version", the_clocks_of_the_second_version },
    { "usb audio interruptions", interruptions },
    { "usb audio pulled out", pulled_out },
    { "usb audio what cannot be driven", what_cannot_be_driven },
    { "usb audio a slow pipe", a_slow_pipe },
    { "usb audio damaged", damaged },
    { "usb audio what the controller is told", what_the_controller_is_told },
    { "usb audio what the controller says", what_the_controller_says },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
