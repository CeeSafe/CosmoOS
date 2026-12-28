/*
 * test_usb_hid.c - The USB keyboard and mouse driver (drivers/usb/usb_hid.cee)
 * against a simulated device: what a wireless receiver, a mouse with its own
 * reports and one with only the boot protocol say, what goes to the console and
 * what to /dev/input, and what QEMU's devices never do: an endpoint that halts
 * once or for ever, a device pulled out with its requests on the ring, a
 * controller that keeps them, descriptors that lie, and no memory.
 *
 * The device is what lies under the USB core's functions: a transfer waits here
 * until the test completes it, as an interrupt would. It is strict, as
 * test_usb_ether.c's is: a transfer submitted twice, on a halted endpoint or
 * after remove, is a failure. The worker thread runs when the test says so, and
 * stops where it would sleep for good.
 */

#include "harness.h"

#include <kernel/completion.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/thread.h>
#include <kernel/timer.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/usb.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int usb_hid_module_init(void);
void usb_hid_module_shutdown(void);

/* ---- what the driver holds ---- */

static void *g_held[16];
static long g_live, g_alloc_fail_at, g_allocs;   /* the nth kmalloc fails (0: none) */

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_alloc_fail_at != 0 && ++g_allocs == g_alloc_fail_at)
        return NULL;
    void *p = malloc(size);
    memset(p, 0xa5, size);
    EXPECT(g_live < 16);
    return g_held[g_live++] = p;
}
void kfree(void *p)
{
    for (long i = 0; p != NULL && i < g_live; i++) {
        if (g_held[i] == p) {
            g_held[i] = g_held[--g_live];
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

static struct sim {
    const uint8_t *config;
    const uint8_t *report[4];         /* interface i's report descriptor */
    unsigned report_len[4];
    int protocol[4];                  /* as SET_PROTOCOL left it: -1 as it began */
    int idle[4];
    bool refuses_protocol;
    struct usb_request *out[16];      /* by endpoint number */
    bool halted[16];
    unsigned submits, clears, clear_fails, refuse_submits;
    bool late;                        /* one more report comes while remove runs */
    bool closing;                     /* the driver has been told to stop: it may submit nothing */
    bool fails_meanwhile;             /* endpoint 1 halts while endpoint 2 is cleared */
    bool keeps;
    size_t quarantined;
} S;

static struct usb_device g_udev;
static struct usb_driver *g_driver;

int usb_register_driver(struct usb_driver *d)
{
    EXPECT(d->ids != NULL && d->probe != NULL && d->remove != NULL && strcmp(d->drv.name, "usb-hid") == 0);
    g_driver = d;
    return 0;
}
void usb_unregister_driver(struct usb_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }

int usb_control_msg(struct usb_device *u, uint8_t type, uint8_t request, uint16_t value, uint16_t index, void *buf,
                    uint16_t len, uint64_t timeout)
{
    (void)timeout;
    EXPECT(u == &g_udev && harness_locks_held() == 0 && index < 4);
    if (u->gone)
        return -ENODEV;
    if (type == 0x81 && request == USB_REQ_GET_DESCRIPTOR && value == 0x2200) {
        if (S.report[index] == NULL)
            return -EPIPE;
        unsigned n = S.report_len[index] < len ? S.report_len[index] : len;
        memcpy(buf, S.report[index], n);
        return (int)n;
    }
    EXPECT(type == 0x21 && len == 0);
    if (request == 0x0b) {
        EXPECT(value <= 1 && g_udev.intf[index].desc.bInterfaceSubClass == 1);
        if (S.refuses_protocol)
            return -EPIPE;
        S.protocol[index] = value;
        return 0;
    }
    EXPECT(request == 0x0a && value == 0);
    S.idle[index] = 0;
    return 0;
}

int usb_submit(struct usb_request *r)
{
    unsigned n = r->ep & 0x0f;
    EXPECT(r->udev == &g_udev && r->done != NULL && r->buf != NULL && r->len != 0 && r->nr_sgs == 0 && (r->ep & 0x80));
    EXPECT(!S.halted[n] && S.out[n] == NULL && !S.closing);
    if (g_udev.gone)
        return -ENODEV;
    if (S.refuse_submits != 0) {
        S.refuse_submits--;
        return -ENOSPC;
    }
    S.submits++;
    memset(r->buf, 0xee, r->len);
    r->status = -EINPROGRESS;
    S.out[n] = r;
    return 0;
}

static void finish(unsigned n, int status, uint32_t actual)
{
    struct usb_request *r = S.out[n];
    EXPECT(r != NULL);
    S.out[n] = NULL;
    S.halted[n] = status != 0 && status != -ECANCELED && status != -ENODEV;
    r->status = status;
    r->actual = actual;
    r->done(r);
}

int usb_cancel(struct usb_request *r, int status)
{
    EXPECT(harness_locks_held() == 0);
    unsigned n = r->ep & 0x0f;
    if (S.out[n] != r)
        return -ENOENT;
    if (S.keeps)
        return -EIO;
    finish(n, status, 0);
    return 0;
}

int usb_clear_halt(struct usb_device *u, uint8_t ep)
{
    EXPECT(u == &g_udev && harness_locks_held() == 0 && S.out[ep & 0x0f] == NULL);
    S.clears++;
    if (u->gone)
        return -ENODEV;
    if (S.clear_fails != 0) {
        S.clear_fails--;
        return -EIO;
    }
    S.halted[ep & 0x0f] = false;
    if (S.fails_meanwhile && (ep & 0x0f) == 2) {
        S.fails_meanwhile = false;
        finish(1, -EPIPE, 0);
    }
    return 0;
}

void usb_note_quarantine(struct usb_device *u, const char *what, size_t bytes)
{
    EXPECT(u == &g_udev && strcmp(what, "the report requests") == 0);
    S.quarantined += bytes;
}

/* A report on endpoint `ep`, which the driver must be waiting for. */
static void report(unsigned ep, const void *bytes, unsigned n)
{
    EXPECT(S.out[ep] != NULL && n <= S.out[ep]->len);
    memcpy(S.out[ep]->buf, bytes, n);
    finish(ep, 0, n);
}
#define REPORT(ep, ...) do { const uint8_t r_[] = { __VA_ARGS__ }; report(ep, r_, sizeof(r_)); } while (0)

/* ---- who listens ---- */

static char g_console[256];
static unsigned g_nconsole;
struct tty;                           /* tty.h's pid_t is not the host's */
struct tty *tty_console(void);
void tty_input(struct tty *t, const uint8_t *buf, size_t len);
struct tty *tty_console(void) { return (struct tty *)&g_console; }
void tty_input(struct tty *t, const uint8_t *buf, size_t len)
{
    EXPECT(t == tty_console() && len > 0 && g_nconsole + len < sizeof(g_console));
    memcpy(g_console + g_nconsole, buf, len);
    g_nconsole += (unsigned)len;
    g_console[g_nconsole] = '\0';
}
/* The console's keys (contty.cee) are the kernel's own here; test_conterm.c has their repeat, whose timer never comes due. */
void console_write(const char *text, size_t n) { (void)text; (void)n; EXPECT(false); }
uint64_t clock_now_ns(void) { return 1; }
static bool g_repeating;
void timer_setup(struct timer *t, timer_fn fn, void *arg) { t->fn = fn; t->arg = arg; }
void timer_start(struct timer *t, uint64_t delay_ns) { EXPECT(!g_repeating && t->fn != NULL && delay_ns > 0); g_repeating = true; }
bool timer_cancel(struct timer *t) { (void)t; bool was = g_repeating; g_repeating = false; return was; }
static bool typed(const char *s)
{
    bool same = strcmp(g_console, s) == 0;
    if (!same)
        fprintf(stderr, "the console has \"%s\" and not \"%s\"\n", g_console, s);
    g_nconsole = 0;
    g_console[0] = '\0';
    return same;
}

static bool g_open;                   /* a program holds /dev/input */
static unsigned g_key_reports;
static uint8_t g_now[8], g_was[8];
bool input_taken(void);
bool input_taken(void) { return false; }
bool input_hid_report(const uint8_t *now, const uint8_t *was);
bool input_hid_report(const uint8_t *now, const uint8_t *was)
{
    if (!g_open)
        return false;
    g_key_reports++;
    memcpy(g_now, now, 8);
    memcpy(g_was, was, 8);
    return true;
}
static struct moved { unsigned n; int buttons, dx, dy, wheel; } M;
bool input_pointer(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel);
bool input_pointer(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel)
{
    M = (struct moved){ M.n + 1, buttons, dx, dy, wheel };
    return g_open;
}
static struct { unsigned n; int buttons, x, y, wheel; } P;   /* the places told */
bool input_pointer_at(uint8_t buttons, uint16_t x, uint16_t y, int8_t wheel);
bool input_pointer_at(uint8_t buttons, uint16_t x, uint16_t y, int8_t wheel)
{
    P.n++;
    P.buttons = buttons, P.x = x, P.y = y, P.wheel = wheel;
    return g_open;
}
static bool at_place(unsigned n, int buttons, int x, int y, int wheel)
{
    bool same = P.n == n && P.buttons == buttons && P.x == x && P.y == y && P.wheel == wheel;
    if (!same)
        fprintf(stderr, "place %u: %d %d,%d %d\n", P.n, P.buttons, P.x, P.y, P.wheel);
    return same;
}
static bool moved(unsigned n, int buttons, int dx, int dy, int wheel)
{
    bool same = M.n == n && M.buttons == buttons && M.dx == dx && M.dy == dy && M.wheel == wheel;
    if (!same)
        fprintf(stderr, "event %u: %d %d,%d %d\n", M.n, M.buttons, M.dx, M.dy, M.wheel);
    return same;
}

/* ---- the worker ---- */

static void (*g_worker)(void *);
static void *g_worker_arg;
static jmp_buf g_worker_out;
static bool g_no_threads;
static uint64_t g_slept_ns;

void completion_init(struct completion *c, const char *name) { (void)name; memset(c, 0, sizeof(*c)); }
void complete(struct completion *c) { EXPECT(c->done == 0); c->done = 1; }
void wait_for_completion(struct completion *c)
{
    EXPECT(harness_locks_held() == 0);
    if (c->done == 0)
        longjmp(g_worker_out, 1);   /* asleep until something wakes it */
}
void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
}
struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int priority)
{
    (void)name; (void)priority;
    if (g_no_threads)
        return NULL;
    g_worker = entry;
    g_worker_arg = arg;
    return (struct thread *)&g_worker;
}
void thread_exit(int code) { (void)code; longjmp(g_worker_out, 2); }

/* Runs the worker until it sleeps for good (false) or ends (true). It keeps nothing of its own over a sleep. */
static bool run_worker(void)
{
    int how = setjmp(g_worker_out);
    if (how == 0)
        g_worker(g_worker_arg);
    return how == 2;
}
int thread_join(struct thread *t)
{
    EXPECT(t == (struct thread *)&g_worker && run_worker());
    S.closing = true;
    if (S.late) {                                  /* a last report, before the request is taken back */
        memset(S.out[1]->buf, 0, 8 < S.out[1]->len ? 8 : S.out[1]->len);
        finish(1, 0, 1);
    }
    return 0;
}

static char g_log[8192];
static void log_hook(int level, const char *line)
{
    (void)level;
    size_t n = strlen(g_log);
    snprintf(g_log + n, sizeof(g_log) - n, "%s\n", line);
}
static bool logged(const char *text)
{
    bool found = strstr(g_log, text) != NULL;
    if (!found)
        fprintf(stderr, "no \"%s\" in:\n%s", text, g_log);
    return found;
}

/* ---- descriptors ---- */

#define CONFIG(total, interfaces) 9, USB_DT_CONFIG, (total) & 0xff, (total) >> 8, interfaces, 1, 0, 0xa0, 0x32
#define HID(n, sub, protocol, length, ep, mps, interval) \
    9, USB_DT_INTERFACE, n, 0, 1, 3, sub, protocol, 0, \
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, (length) & 0xff, (length) >> 8, \
    7, USB_DT_ENDPOINT, 0x80 | (ep), 3, mps, 0, interval

/* A plain wheel mouse, as QEMU's says it: three buttons, five bits of nothing, three signed bytes. */
static const uint8_t wheel_mouse[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xc0, 0xc0,
};
/* The shape of a wireless receiver's second interface: numbered reports, sixteen buttons, twelve bits of motion packed
 * together, a wheel and a sideways one; then media keys and a maker's own long report. */
static const uint8_t receiver_mouse[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x10, 0x15, 0x00, 0x25, 0x01, 0x95, 0x10, 0x75, 0x01, 0x81, 0x02,
    0x05, 0x01, 0x16, 0x01, 0xf8, 0x26, 0xff, 0x07, 0x75, 0x0c, 0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x06,
    0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06,
    0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x03, 0x75, 0x10, 0x95, 0x02, 0x15, 0x01, 0x26, 0xff, 0x02,
    0x19, 0x01, 0x2a, 0xff, 0x02, 0x81, 0x00, 0xc0,
    0x06, 0x00, 0xff, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x11, 0x75, 0x08, 0x95, 0x13, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x09, 0x02, 0x81, 0x00, 0x09, 0x02, 0x91, 0x00, 0xc0,
};
/* QEMU's tablet: a place, in fifteen bits each way, and a wheel. */
static const uint8_t tablet[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
    0xc0, 0xc0,
};
/* A pointer in sixteen bits without a sign, whose most is written in two bytes, where it reads as -1; and one that goes
 * from -100 to 100. */
static const uint8_t wide_tablet[] = {
    0x05, 0x01, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x26, 0xff, 0xff, 0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x15, 0x9c, 0x25, 0x64, 0x09, 0x31, 0x75, 0x08, 0x81, 0x02, 0xc0,
};
/* One that says nothing of how far it goes. */
static const uint8_t endless_tablet[] = {
    0x05, 0x01, 0x09, 0x01, 0xa1, 0x01, 0x09, 0x30, 0x09, 0x31, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0,
};
/* A mouse whose two reports are described in turns: the first's buttons, a maker's own byte of the second, and the
 * first's motion. */
static const uint8_t taking_turns[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x85, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x15, 0x00, 0x25, 0x01, 0x95, 0x08, 0x75, 0x01, 0x81, 0x02,
    0x85, 0x02, 0x06, 0x00, 0xff, 0x09, 0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x85, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
    0xc0, 0xc0,
};
static const uint8_t volume_knob[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x09, 0xe9, 0x09, 0xea, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
};

static const uint8_t cfg_keyboard[] = { CONFIG(34, 1), HID(0, 1, 1, 63, 1, 8, 7) };
static const uint8_t cfg_mouse[] = { CONFIG(34, 1), HID(0, 1, 2, sizeof(wheel_mouse), 1, 4, 7) };
static const uint8_t cfg_receiver[] = {
    CONFIG(59, 2), HID(0, 1, 1, 63, 1, 8, 8), HID(1, 1, 2, sizeof(receiver_mouse), 2, 20, 2),
};
static const uint8_t cfg_tablet[] = { CONFIG(34, 1), HID(0, 0, 0, sizeof(tablet), 1, 8, 4) };
static const uint8_t cfg_knob[] = { CONFIG(34, 1), HID(0, 0, 0, sizeof(volume_knob), 1, 8, 4) };

/* ---- a test's device ---- */

static void setup(const uint8_t *config, unsigned len)
{
    memset(&S, 0, sizeof(S));
    memset(&g_udev, 0, sizeof(g_udev));
    snprintf(g_udev.dev.name, sizeof(g_udev.dev.name), "usb0-3");
    for (unsigned i = 0; i < 4; i++)
        S.protocol[i] = S.idle[i] = -1;
    memcpy(g_udev.raw_config, config, len);
    g_udev.raw_len = len;
    unsigned dropped = 0;
    EXPECT(usb_parse_config(&g_udev, &dropped) == 0 && dropped == 0);
    g_alloc_fail_at = g_allocs = 0;
    g_no_threads = g_open = false;
    g_slept_ns = 0;
    g_nconsole = g_key_reports = 0;
    g_console[0] = g_log[0] = '\0';
    g_worker = NULL;
    M = (struct moved){ 0 };
    harness_klog_hook = log_hook;
    EXPECT(usb_hid_module_init() == 0);
}
#define SETUP(c) setup(c, sizeof(c))

static bool matched(void)
{
    for (const struct usb_id *id = g_driver->ids; id->flags != 0xffffffffu; id++) {
        EXPECT(id->flags == USB_ID_CLASS);
        for (unsigned i = 0; i < g_udev.nr_intf; i++) {
            const struct usb_interface_descriptor *d = &g_udev.intf[i].desc;
            if (d->bInterfaceClass == id->class && d->bInterfaceSubClass == id->subclass &&
                d->bInterfaceProtocol == id->protocol)
                return true;
        }
    }
    return false;
}
static int probe(void)
{
    EXPECT(matched());
    return g_driver->probe(&g_udev, &g_udev.intf[0], g_driver->ids);
}
static void unplug(void)
{
    g_driver->remove(&g_udev);
    EXPECT(g_udev.drvdata == NULL && harness_locks_held() == 0);
    for (unsigned i = 0; i < 16; i++)
        EXPECT(S.out[i] == NULL);
    usb_hid_module_shutdown();
    EXPECT(g_live == 0);
}

/* ---- the tests ---- */

static void test_keyboard(void)
{
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0 && S.protocol[0] == 0 && S.idle[0] == 0);
    EXPECT(logged("usb-hid: usb0-3 is a boot keyboard on endpoint 0x81, interval 7\n"));
    REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);          /* a */
    REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);          /* held: nothing */
    REPORT(1, 0, 0, 0x04, 0x05, 0, 0, 0, 0);       /* b with it */
    REPORT(1, 0, 0, 0x05, 0, 0, 0, 0, 0);          /* a up; b moves to the first place */
    REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);
    EXPECT(typed("ab"));
    REPORT(1, 0x02, 0, 0x04, 0x1e, 0, 0, 0, 0);    /* A! */
    REPORT(1, 0x20, 0, 0, 0, 0, 0, 0, 0);
    REPORT(1, 0x20, 0, 0x38, 0, 0, 0, 0, 0);       /* ? with the right shift */
    REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);
    EXPECT(typed("A!?"));
    REPORT(1, 0x01, 0, 0x07, 0, 0, 0, 0, 0);       /* ^D */
    REPORT(1, 0x11, 0, 0x06, 0, 0, 0, 0, 0);       /* ^C with both */
    REPORT(1, 0x01, 0, 0x1e, 0, 0, 0, 0, 0);       /* ^1 is nothing */
    REPORT(1, 0x03, 0, 0x18, 0, 0, 0, 0, 0);       /* ^U, shift or not */
    REPORT(1, 0, 0, 0x29, 0x28, 0x2a, 0x2b, 0x2c, 0x3a);   /* Escape, Enter, Backspace, Tab, space, and F1 */
    EXPECT(typed("\x04\x03\x15\x1b\r\x7f\t \x1b[[A"));
    REPORT(1, 0, 0, 1, 1, 1, 1, 1, 1);             /* more keys than a report holds: none is new */
    REPORT(1, 0, 0, 0xff, 0x46, 0x48, 0x65, 0, 0); /* a usage past the table, and three keys the console has no use for */
    EXPECT(typed(""));
    REPORT(1, 0, 0, 0x04);                         /* short: says nothing, and the next is asked for */
    EXPECT(typed("") && S.out[1] != NULL);

    /* A program has the keys: every report goes to it, with the one before, and the console gets nothing. */
    REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);
    g_open = true;
    REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);
    REPORT(1, 0, 0, 0x04, 0x05, 0, 0, 0, 0);
    EXPECT(typed("") && g_key_reports == 2 && g_now[3] == 5 && g_was[2] == 4 && g_was[3] == 0);
    EXPECT(S.clears == 0 && !run_worker() && g_slept_ns == 0);   /* nothing to put right: it never woke */
    /* Pulled out with two keys down: they are let go. */
    unplug();
    static const uint8_t none[8];
    EXPECT(g_key_reports == 3 && memcmp(g_now, none, 8) == 0 && g_was[2] == 4 && g_was[3] == 5);
    EXPECT(logged("usb-hid: usb0-3 removed (19 reports, 14 keys, 5 dropped, 1 errors)\n"));

    /* One that refuses the boot protocol is not driven, and is still let go. */
    SETUP(cfg_keyboard);
    S.refuses_protocol = true;
    EXPECT(probe() == 0 && S.submits == 0 && logged("SET_PROTOCOL(boot) failed") && logged("no keyboard and no mouse"));
    unplug();
}

static void test_mouse(void)
{
    SETUP(cfg_mouse);
    S.report[0] = wheel_mouse;
    S.report_len[0] = sizeof(wheel_mouse);
    EXPECT(probe() == 0 && S.protocol[0] == 1 && S.idle[0] == -1);
    EXPECT(logged("usb-hid: usb0-3 is a mouse on endpoint 0x81, interval 7, 8-bit motion, a wheel\n"));
    REPORT(1, 0, 5, 0xfb, 0);
    EXPECT(moved(1, 0, 5, -5, 0));                 /* whether or not a program listens */
    REPORT(1, 0, 0, 0, 0);
    EXPECT(moved(1, 0, 5, -5, 0));                 /* nothing changed: nothing said */
    REPORT(1, 5, 0, 0, 0);
    EXPECT(moved(2, 5, 0, 0, 0));
    REPORT(1, 5, 0x7f, 0x80, 0xff);
    EXPECT(moved(3, 5, 127, -128, -1));
    REPORT(1, 0xfd, 0, 0, 0);                      /* the bits past the three are no buttons */
    EXPECT(moved(3, 5, 127, -128, -1));
    REPORT(1, 4, 1);                               /* cut short: what is there counts */
    EXPECT(moved(4, 4, 1, 0, 0));
    g_open = true;
    unplug();                                      /* with a button down: it is let go */
    EXPECT(moved(5, 0, 0, 0, 0) && typed(""));

    /* Its descriptor cannot be read, or says nothing of use: the boot protocol, three bytes and no wheel. */
    for (unsigned how = 0; how < 4; how++) {
        SETUP(cfg_mouse);
        static const uint8_t cut[] = { 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x26, 0xff };
        S.report[0] = how == 1 ? volume_knob : how == 2 ? cut : wheel_mouse;
        S.report_len[0] = how == 1 ? sizeof(volume_knob) : how == 2 ? sizeof(cut) : how == 3 ? 20 : 0;
        if (how == 0)
            S.report[0] = NULL;
        if (how == 1)
            g_udev.raw_config[9 + 9 + 7] = sizeof(volume_knob);
        if (how == 2)
            g_udev.raw_config[9 + 9 + 7] = sizeof(cut);
        EXPECT(probe() == 0 && S.protocol[0] == 0 && logged("8-bit motion, no wheel\n"));
        REPORT(1, 2, 0xff, 1, 9);                  /* the fourth byte is the maker's own */
        EXPECT(moved(1, 2, -1, 1, 0));
        unplug();
    }
    /* And one that takes neither protocol's name is not driven. */
    SETUP(cfg_mouse);
    S.report[0] = wheel_mouse;
    S.report_len[0] = sizeof(wheel_mouse);
    S.refuses_protocol = true;
    EXPECT(probe() == 0 && S.submits == 0);
    unplug();
}

static void test_receiver(void)
{
    SETUP(cfg_receiver);
    S.report[1] = receiver_mouse;
    S.report_len[1] = sizeof(receiver_mouse);
    EXPECT(probe() == 0 && S.protocol[0] == 0 && S.protocol[1] == 1 && S.submits == 2);
    EXPECT(logged("is a boot keyboard on endpoint 0x81, interval 8\n"));
    EXPECT(logged("is a mouse on endpoint 0x82, interval 2, 12-bit motion, a wheel\n"));
    EXPECT(S.out[2]->len == 20);                   /* the longest of its reports, not the mouse's */
    REPORT(1, 0, 0, 0x0b, 0, 0, 0, 0, 0);
    REPORT(2, 2, 0x01, 0, 0x34, 0xf2, 0xff, 0xfe, 0);   /* x 0x234, y 0xfff, wheel -2 */
    EXPECT(moved(1, 1, 0x234, -1, -2));
    REPORT(2, 3, 0xe9, 0, 0, 0);                   /* volume up: another report, and no button lets go */
    EXPECT(M.n == 1);
    REPORT(2, 0x11, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19);
    EXPECT(M.n == 1);
    REPORT(2, 2, 0x80, 0xff, 0x00, 0x08, 0x80, 0, 0);   /* the eighth button and those after it; -2048 both ways */
    EXPECT(moved(2, 0x80, -2048, -2048, 0));
    REPORT(1, 0, 0, 0x0c, 0, 0, 0, 0, 0);
    EXPECT(typed("hi"));
    unplug();
    EXPECT(logged("removed (6 reports, 2 keys, 0 dropped, 0 errors)\n"));

    /* A mouse that is no boot device has only its own protocol, and is never asked for another. */
    SETUP(cfg_tablet);
    S.report[0] = wheel_mouse;
    S.report_len[0] = sizeof(wheel_mouse);
    g_udev.raw_config[9 + 9 + 7] = sizeof(wheel_mouse);
    EXPECT(probe() == 0 && S.protocol[0] == -1 && S.submits == 1);
    REPORT(1, 0, 1, 1, 1);
    EXPECT(moved(1, 0, 1, 1, 1));
    unplug();

    SETUP(cfg_tablet);
    S.report[0] = taking_turns;
    S.report_len[0] = sizeof(taking_turns);
    g_udev.raw_config[9 + 9 + 7] = sizeof(taking_turns);
    EXPECT(probe() == 0 && S.submits == 1);
    REPORT(1, 1, 0x82, 5, 0xff);
    EXPECT(moved(1, 0x82, 5, -1, 0));
    REPORT(1, 2, 0x01, 0, 0);
    EXPECT(M.n == 1);
    unplug();
}

static void test_tablet(void)
{
    SETUP(cfg_tablet);
    memset(&P, 0, sizeof(P));
    S.report[0] = tablet;
    S.report_len[0] = sizeof(tablet);
    EXPECT(probe() == 0 && S.submits == 1 && S.protocol[0] == -1);
    REPORT(1, 0, 0xff, 0x7f, 0, 0, 0);
    EXPECT(at_place(1, 0, 65535, 0, 0) && M.n == 0);
    REPORT(1, 0, 0xff, 0x7f, 0, 0, 0);     /* the same again: nothing has changed */
    EXPECT(P.n == 1);
    REPORT(1, 5, 0xff, 0x7f, 0, 0, 0);
    EXPECT(at_place(2, 5, 65535, 0, 0));
    REPORT(1, 5, 0x00, 0x40, 0xff, 0x3f, 0xff);
    EXPECT(at_place(3, 5, 0x4000 * 65535 / 0x7fff, 0x3fff * 65535 / 0x7fff, -1));
    REPORT(1, 5, 0x00, 0x40, 0xff, 0x3f, 0xff);   /* the wheel is a distance */
    EXPECT(P.n == 4);
    REPORT(1, 0, 0x00, 0x80, 0x01, 0x80, 0);      /* past the end it named */
    EXPECT(at_place(5, 0, 65535, 65535, 0));
    unplug();
    SETUP(cfg_tablet);
    memset(&P, 0, sizeof(P));
    S.report[0] = wide_tablet;
    S.report_len[0] = sizeof(wide_tablet);
    g_udev.raw_config[9 + 9 + 7] = sizeof(wide_tablet);
    EXPECT(probe() == 0 && S.submits == 1);
    REPORT(1, 0xff, 0xff, 0x64);
    EXPECT(at_place(1, 0, 65535, 65535, 0));
    REPORT(1, 0x00, 0x80, 0x00);
    EXPECT(at_place(2, 0, 0x8000, 32767, 0));
    REPORT(1, 0x01, 0x00, 0x9c);
    EXPECT(at_place(3, 0, 1, 0, 0));
    REPORT(1, 0x00, 0x00, 0x80);
    EXPECT(at_place(4, 0, 0, 0, 0));
    unplug();
}

static void test_neither(void)
{
    SETUP(cfg_tablet);
    S.report[0] = endless_tablet;
    S.report_len[0] = sizeof(endless_tablet);
    g_udev.raw_config[9 + 9 + 7] = sizeof(endless_tablet);
    EXPECT(probe() == 0 && S.submits == 0 && logged("usb-hid: usb0-3: a pointer that does not say how far it goes; not driven\n"));
    unplug();
    SETUP(cfg_knob);
    S.report[0] = volume_knob;
    S.report_len[0] = sizeof(volume_knob);
    EXPECT(probe() == 0 && S.submits == 0 && logged("usb-hid: usb0-3: no keyboard and no mouse in it\n"));
    EXPECT(g_worker == NULL);
    unplug();
}

static void test_errors(void)
{
    static const int kinds[] = { -EPIPE, -EIO, -EOVERFLOW };
    for (unsigned k = 0; k < 3; k++) {
        SETUP(cfg_receiver);
        S.report[1] = receiver_mouse;
        S.report_len[1] = sizeof(receiver_mouse);
        EXPECT(probe() == 0);
        finish(1, kinds[k], 0);
        EXPECT(S.out[1] == NULL && S.clears == 0);     /* nothing is cleared where it cannot be: in the interrupt */
        REPORT(2, 2, 0, 0, 1, 0, 0, 0, 0);             /* the other port goes on */
        EXPECT(M.n == 1);
        finish(2, kinds[k], 0);                        /* and fails too, with the worker already called */
        S.clear_fails = 3;
        EXPECT(!run_worker() && S.out[1] != NULL && S.out[2] != NULL && S.clears == 5);
        EXPECT(g_slept_ns == 3 * 100000000ull);        /* two of them failed in the first pass, one in the second */
        REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);
        EXPECT(typed("a"));
        finish(1, kinds[k], 0);                        /* the worker answers a second call as it did the first */
        EXPECT(!run_worker() && S.out[1] != NULL);
        unplug();
        EXPECT(logged("0 dropped, 3 errors)"));
    }

    /* Halted again each time it is cleared: ten times, and then it is given up, and told once. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    unsigned halts = 0;
    for (; S.out[1] != NULL; halts++) {
        finish(1, -EPIPE, 0);
        EXPECT(!run_worker());
    }
    EXPECT(halts == 11 && S.clears == 10 && !run_worker() && S.clears == 10);
    EXPECT(logged("usb-hid: usb0-3: endpoint 0x81 fails again and again; given up\n"));
    unplug();
    /* Never cleared at all: the same, and the worker goes back to sleep. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    S.clear_fails = 1000;
    finish(1, -EPIPE, 0);
    EXPECT(!run_worker() && S.clears == 10 && S.out[1] == NULL && logged("given up"));
    unplug();
    /* Given up is given up: the other port's errors do not bring it back. */
    SETUP(cfg_receiver);
    S.report[1] = receiver_mouse;
    S.report_len[1] = sizeof(receiver_mouse);
    EXPECT(probe() == 0);
    while (S.out[1] != NULL) {
        finish(1, -EPIPE, 0);
        EXPECT(!run_worker());
    }
    finish(2, -EPIPE, 0);
    EXPECT(!run_worker() && S.clears == 11 && S.out[1] == NULL && S.out[2] != NULL);
    EXPECT(logged("given up") && strstr(strstr(g_log, "given up") + 1, "given up") == NULL);   /* told once */
    unplug();
    /* Ten times and then a report: the count begins again. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    for (unsigned k = 0; k < 40; k++) {
        finish(1, -EPIPE, 0);
        EXPECT(!run_worker() && S.out[1] != NULL);
        if (k % 10 == 9)
            REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);
    }
    unplug();
    /* A port that fails while the worker is at another, which it had looked at already: it is not forgotten. */
    SETUP(cfg_receiver);
    S.report[1] = receiver_mouse;
    S.report_len[1] = sizeof(receiver_mouse);
    EXPECT(probe() == 0);
    S.fails_meanwhile = true;
    finish(2, -EPIPE, 0);
    EXPECT(!run_worker() && S.clears == 2 && S.out[1] != NULL && S.out[2] != NULL && !S.fails_meanwhile);
    unplug();

    /* A request that is not taken, at the start and later. */
    SETUP(cfg_keyboard);
    S.refuse_submits = 2;
    EXPECT(probe() == 0 && S.out[1] == NULL);
    EXPECT(!run_worker() && S.out[1] != NULL);
    S.refuse_submits = 1;
    REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);
    EXPECT(S.out[1] == NULL && !run_worker() && S.out[1] != NULL && typed("a"));
    unplug();

    /* Out with the worker called and not yet run. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    finish(1, -EPIPE, 0);
    unplug();
    EXPECT(S.clears == 0);

    /* No worker: an error stops it, and it goes as any other. */
    SETUP(cfg_keyboard);
    g_no_threads = true;
    EXPECT(probe() == 0 && logged("no worker thread"));
    REPORT(1, 0, 0, 0x04, 0, 0, 0, 0, 0);
    EXPECT(typed("a"));
    finish(1, -EPIPE, 0);
    unplug();
}

static void test_gone(void)
{
    /* The device is out before remove runs: its requests end with -ENODEV and none is asked for again. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    g_udev.gone = true;
    finish(1, -ENODEV, 0);
    EXPECT(!run_worker() && S.clears == 0 && S.submits == 1);
    unplug();

    /* A report that comes when the driver has been told to stop is the last. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    S.late = true;
    unplug();
    EXPECT(S.submits == 1 && logged("1 errors"));

    /* A controller that acknowledges no stop keeps the request, its buffer and what its completion would use. */
    SETUP(cfg_keyboard);
    EXPECT(probe() == 0);
    S.keeps = true;
    g_driver->remove(&g_udev);
    EXPECT(S.quarantined == 8 && g_live == 4 && g_udev.drvdata == NULL);
    finish(1, -ENODEV, 0);                         /* were it to come after all, it finds its memory */
    usb_hid_module_shutdown();
    while (g_live != 0)
        kfree(g_held[0]);
}

static void test_no_memory(void)
{
    unsigned whole = 0;
    for (long at = 1; whole == 0; at++) {
        SETUP(cfg_receiver);
        S.report[1] = receiver_mouse;
        S.report_len[1] = sizeof(receiver_mouse);
        g_alloc_fail_at = at;
        int rc = probe();
        EXPECT(rc == 0 || rc == -ENOMEM);
        if (g_allocs < at)
            whole = (unsigned)at;
        if (rc == 0) {
            unplug();
        } else {
            EXPECT(g_live == 0 && g_udev.drvdata == NULL);
            usb_hid_module_shutdown();
        }
    }
    EXPECT(whole > 6);
}

/* ---- descriptors made at random ---- */

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(uint32_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)((g_rng >> 16) % n);
}

static uint8_t g_desc[512];
static unsigned g_ndesc;
static void item(uint8_t tag, uint32_t v)
{
    unsigned n = v == 0 && rnd(2) ? 0 : v < 0x80 ? 1 + rnd(2) : v < 0x8000 ? 2 : 4;   /* any width that holds it */
    g_desc[g_ndesc++] = tag | (n == 4 ? 3 : n);
    for (unsigned i = 0; i < n; i++)
        g_desc[g_ndesc++] = (uint8_t)(v >> (8 * i));
}
static void put_bits(uint8_t *r, unsigned at, unsigned n, uint32_t v)
{
    for (unsigned i = 0; i < n; i++) {
        r[(at + i) / 8] &= (uint8_t)~(1u << ((at + i) % 8));
        r[(at + i) / 8] |= (uint8_t)((v >> i & 1) << ((at + i) % 8));
    }
}

/* A mouse whose fields come in any order, of any width, between padding, fields of no interest and reports of no
 * interest, said in the several ways a descriptor can: then what it reports must come out as it went in. */
/* A logical extent, which has a sign, in as many bytes as it needs, or more. */
static void extent(uint8_t tag, int64_t v)
{
    unsigned n = v >= -128 && v < 128 && rnd(2) ? 1 : v >= -32768 && v < 32768 && rnd(2) ? 2 : 4;
    g_desc[g_ndesc++] = (uint8_t)(tag | (n == 4 ? 3 : n));
    for (unsigned i = 0; i < n; i++)
        g_desc[g_ndesc++] = (uint8_t)(v >> (8 * i));
}

static void test_any_layout(void)
{
    for (unsigned round = 0; round < 3000; round++) {
        g_ndesc = 0;
        unsigned id = rnd(2) ? 1 + rnd(250) : 0, bits = id ? 8 : 0;
        unsigned nbuttons = 1 + rnd(8), xy = 2 + rnd(23), wheel = rnd(3) ? 2 + rnd(15) : 0;
        unsigned at_x = 0, at_y = 0, at_w = 0, at_b = 0;
        if (id && rnd(2)) {              /* a keyboard's report before it, of another number */
            item(0x04, 1); item(0x08, 6); item(0xa0, 1); item(0x84, id == 1 ? 2 : 1); item(0x74, 8); item(0x94, 8);
            item(0x04, 7); item(0x18, 0); item(0x28, 0xff); item(0x80, 0); item(0xc0, 0);
        }
        item(0x04, 1); item(0x08, 2); item(0xa0, 1);
        if (id) item(0x84, id);
        bool nested = rnd(2);
        if (nested) { item(0x08, 1); item(0xa0, 0); }
        bool place = rnd(3) == 0, sign = rnd(2);   /* a place and not a distance; from less than nothing */
        int64_t low = !place ? 0 : sign ? -(int64_t)rnd(1u << (xy - 1)) - 1 : (int64_t)rnd(1u << (xy - 1));
        int64_t high = !place ? 0 : low + 1 + rnd((uint32_t)((sign ? 1ll << (xy - 1) : 1ll << xy) - low - 1));
        unsigned kind = place ? 2 : 6;
        unsigned todo = 7;               /* buttons, motion, wheel */
        unsigned page = 1;               /* in force: said again only when it must be, or by chance */
        while (todo != 0) {
            unsigned what = rnd(5);
            if (what == 0) {             /* padding */
                unsigned n = 1 + rnd(9);
                item(0x74, n); item(0x94, 1); item(0x80, 1);
                bits += n;
            } else if (what == 1) {      /* something of the maker's, between a push and a pop */
                unsigned n = 1 + rnd(16);
                item(0xa4, 0); item(0x04, 0xff00); item(0x08, 0x30); item(0x74, n); item(0x94, 2); item(0x80, 2 | rnd(2) << 2);
                item(0xb4, 0);
                bits += 2 * n;
            } else if (what == 2 && (todo & 1)) {
                todo &= ~1u;
                if (page != 9 || rnd(2)) item(0x04, page = 9);
                item(0x74, 1); item(0x94, nbuttons);
                if (rnd(2)) {
                    item(0x18, 1); item(0x28, nbuttons);
                } else {
                    for (unsigned i = 1; i <= nbuttons; i++)
                        item(0x08, rnd(4) ? i : 0x90000 | i);
                }
                item(0x80, 2);
                at_b = bits;
                bits += nbuttons;
            } else if (what == 3 && (todo & 2)) {
                todo &= ~2u;
                bool swapped = rnd(2), whole = rnd(2);   /* a usage may name its page, whichever is in force */
                if (whole || page != 1) item(0x04, page = whole ? 0x0c : 1);
                item(0x74, xy);
                if (place) {
                    extent(0x14, low); extent(0x24, high);
                }
                item(0x08, (whole ? 0x10000 : 0) | (swapped ? 0x31 : 0x30));
                if (rnd(2)) {
                    item(0x08, swapped ? 0x10030 : 0x10031); item(0x94, 2); item(0x80, kind);
                } else {
                    item(0x94, 1); item(0x80, kind);
                    item(0x08, (whole ? 0x10000 : 0) | (swapped ? 0x30 : 0x31)); item(0x80, kind);
                }
                at_x = bits + (swapped ? xy : 0);
                at_y = bits + (swapped ? 0 : xy);
                bits += 2 * xy;
            } else if (what == 4 && (todo & 4)) {
                todo &= ~4u;
                if (wheel) {
                    if (page != 1) item(0x04, page = 1);
                    item(0x08, 0x38); item(0x74, wheel); item(0x94, 1); item(0x80, 6);
                    at_w = bits;
                    bits += wheel;
                }
            }
        }
        if (nested) item(0xc0, 0);
        item(0xc0, 0);
        SETUP(cfg_mouse);
        S.report[0] = g_desc;
        S.report_len[0] = g_ndesc;
        g_udev.raw_config[9 + 9 + 7] = (uint8_t)g_ndesc;
        g_udev.raw_config[9 + 9 + 8] = (uint8_t)(g_ndesc >> 8);
        g_udev.intf[0].ep[0].desc.wMaxPacketSize = (uint16_t)(1 + rnd(64));
        EXPECT(probe() == 0 && S.protocol[0] == 1 && S.out[1] != NULL && S.out[1]->len >= (bits + 7) / 8);
        unsigned events = 0, held = 0;
        int64_t was_x = 0, was_y = 0;
        memset(&P, 0, sizeof(P));
        for (unsigned k = 0; k < 8; k++) {
            uint8_t r[128];
            for (unsigned i = 0; i < sizeof(r); i++)
                r[i] = (uint8_t)rnd(256);
            unsigned b = rnd(1u << nbuttons);
            int x = (int)rnd(1u << xy) - (1 << (xy - 1)), y = (int)rnd(1u << xy) - (1 << (xy - 1));
            int w = wheel ? (int)rnd(1u << wheel) - (1 << (wheel - 1)) : 0;
            if (rnd(4) == 0)
                x = y = w = 0;
            put_bits(r, at_b, nbuttons, b);
            put_bits(r, at_x, xy, (uint32_t)x);
            put_bits(r, at_y, xy, (uint32_t)y);
            if (wheel)
                put_bits(r, at_w, wheel, (uint32_t)w);
            r[0] = id ? (uint8_t)id : r[0];
            report(1, r, (bits + 7) / 8);
#define LIMIT(v, m) ((v) > (m) ? (m) : (v) < -(m) ? -(m) : (v))
            if (place) {
                int64_t px = sign ? x : x & ((1 << xy) - 1), py = sign ? y : y & ((1 << xy) - 1);
                px = ((px < low ? low : px > high ? high : px) - low) * 65535 / (high - low);
                py = ((py < low ? low : py > high ? high : py) - low) * 65535 / (high - low);
                if (b != held || px != was_x || py != was_y || w != 0)
                    EXPECT(at_place(++events, (int)b, (int)px, (int)py, LIMIT(w, 127)));
                was_x = px, was_y = py;
            } else if (b != held || x != 0 || y != 0 || w != 0) {
                EXPECT(moved(++events, (int)b, LIMIT(x, 32767), LIMIT(y, 32767), LIMIT(w, 127)));
            }
            EXPECT((place ? P.n : M.n) == events && (place ? M.n : P.n) == 0);
            held = b;
        }
        unplug();
    }
}

/* Descriptors and reports that are noise, whole or in one place: nothing is read or written that is not there (the
 * sanitizers), nothing is left, and every one ends. */
static void test_noise(void)
{
    static const struct { const uint8_t *d; unsigned n; } good[] = {
        { wheel_mouse, sizeof(wheel_mouse) }, { receiver_mouse, sizeof(receiver_mouse) }, { tablet, sizeof(tablet) },
    };
    unsigned driven = 0;
    for (unsigned round = 0; round < 40000; round++) {
        unsigned which = rnd(4);
        g_ndesc = which < 3 ? good[which].n : 1 + rnd(200);
        for (unsigned i = 0; i < g_ndesc; i++)
            g_desc[i] = which < 3 ? good[which].d[i] : (uint8_t)rnd(256);
        for (unsigned k = rnd(5); k != 0; k--)
            g_desc[rnd(g_ndesc)] = (uint8_t)rnd(256);
        SETUP(cfg_tablet);
        S.report[0] = g_desc;
        S.report_len[0] = g_ndesc;
        g_udev.raw_config[9 + 9 + 7] = (uint8_t)g_ndesc;
        g_udev.intf[0].ep[0].desc.wMaxPacketSize = (uint16_t)rnd(0x10000);
        EXPECT(probe() == 0);
        if (S.out[1] != NULL) {
            driven++;
            for (unsigned k = 0; k < 4; k++) {
                uint8_t r[2304];
                unsigned n = rnd(S.out[1]->len + 1);
                EXPECT(S.out[1]->len <= sizeof(r));
                for (unsigned i = 0; i < n; i++)
                    r[i] = (uint8_t)rnd(256);
                if (rnd(2))
                    r[0] = 2;
                report(1, r, n);
            }
        }
        unplug();
    }
    EXPECT(driven > 5000);
    /* The configuration's own bytes: the length of the report descriptor and where it is said. */
    for (unsigned round = 0; round < 20000; round++) {
        SETUP(cfg_receiver);
        S.report[0] = S.report[1] = receiver_mouse;
        S.report_len[0] = S.report_len[1] = sizeof(receiver_mouse);
        for (unsigned k = 1 + rnd(3); k != 0; k--)
            g_udev.raw_config[9 + rnd(sizeof(cfg_receiver) - 9)] = (uint8_t)rnd(256);
        EXPECT(probe() == 0);
        unplug();
    }
}

int main(void)
{
    static const struct host_test tests[] = {
        { "keyboard", test_keyboard },
        { "mouse", test_mouse },
        { "receiver", test_receiver },
        { "tablet", test_tablet }, { "neither", test_neither },
        { "errors", test_errors },
        { "gone", test_gone },
        { "no-memory", test_no_memory },
        { "any-layout", test_any_layout },
        { "noise", test_noise },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
