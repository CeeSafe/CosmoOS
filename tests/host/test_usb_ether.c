/*
 * test_usb_ether.c - The USB network adapter driver (drivers/usb/usb_ether.cee)
 * and the core's choice of a configuration (drivers/usb/usb_config.cee) against
 * a simulated device. QEMU's usb-net is one such adapter and the driver boots
 * on it; here is what that one does not do: a link that comes and goes,
 * endpoints that halt, a device that stops taking frames, one pulled out with
 * transfers on every pipe, a controller that keeps what it was given, and
 * descriptors that promise what is not there.
 *
 * The device is what lies under the USB core's functions: the driver's
 * transfers wait here until pump() completes them, as an interrupt would. It is
 * strict: a transfer submitted twice, to an endpoint the chosen setting does
 * not have, on a halted endpoint or from a freed buffer, a frame that no short
 * packet ends, or anything after remove, is a failure (`sim_bad`).
 *
 * Kernel services are stubs that count what the driver holds, so every test
 * ends by checking that nothing is left.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mbuf.h>
#include <kernel/netif.h>
#include <kernel/object.h>
#include <kernel/thread.h>
#include <kernel/timer.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/usb.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int usb_ether_module_init(void);
void usb_ether_module_shutdown(void);

/* ---- what the driver holds ---- */

static long g_kmallocs, g_mbufs;
static long g_alloc_fail_at, g_allocs;   /* the nth kmalloc fails (0: none) */

static void *g_live[256];

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_alloc_fail_at != 0 && ++g_allocs == g_alloc_fail_at)
        return NULL;
    g_kmallocs++;
    void *p = malloc(size);
    memset(p, 0xa5, size);
    for (unsigned i = 0; i < 256; i++) {
        if (g_live[i] == NULL) {
            g_live[i] = p;
            return p;
        }
    }
    abort();
}
void kfree(void *p)
{
    if (p == NULL)
        return;
    for (unsigned i = 0; i < 256; i++) {
        if (g_live[i] == p) {
            g_live[i] = NULL;
            g_kmallocs--;
            free(p);
            return;
        }
    }
    EXPECT(!"kfree of what was not allocated");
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

const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
bool cosmo_drv_selftest(void) { return false; }
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t v) { (void)level; (void)fmt; (void)s; (void)v; }

/* ---- the device ---- */

#define QUEUE 64
struct pipe {
    struct usb_request *q[QUEUE];
    unsigned n;
    bool halted;
};

static struct sim {
    const uint8_t *configs[4];
    unsigned config_len[4], nconfigs;
    unsigned config_reads;
    const uint8_t *strings[4];     /* string descriptors 1..3; [0] is the languages' */
    uint8_t setting;               /* the data interface's */
    uint8_t data_interface;
    uint16_t filter;
    bool refuses_filter, refuses_setting;
    bool hostile;                  /* the descriptors are damaged: requests may name any interface */
    struct pipe in, out, notify;
    unsigned packet;               /* the bulk endpoints' packet size */
    bool stuck;                    /* takes no more frames */
    bool keeps;                    /* the controller acknowledges no stop: usb_cancel is -EIO */
    unsigned clears, clear_fails;
    unsigned halts_after;          /* a cleared receive endpoint halts again at once, this many times */
    unsigned refuse_submits;
    uint8_t sent[256][2048];
    uint32_t sent_len[256];
    unsigned nsent;
    uint8_t rx[128][2048];         /* frames on their way in */
    uint32_t rx_len[128];
    unsigned rx_put, rx_got;
    uint8_t note[8][16];
    uint32_t note_len[8];
    unsigned note_put, note_got;
    size_t quarantined;
} S;

static struct usb_hcd g_hcd;
static struct usb_device g_udev;
static struct usb_driver *g_driver;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "usb sim: %s (0x%x)\n", what, v);
    EXPECT(!"the device was misused");
}

int usb_register_driver(struct usb_driver *d)
{
    EXPECT(d->ids != NULL && d->probe != NULL && d->remove != NULL && strcmp(d->drv.name, "usb-ether") == 0);
    g_driver = d;
    return 0;
}
void usb_unregister_driver(struct usb_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }

int usb_control_msg(struct usb_device *u, uint8_t type, uint8_t request, uint16_t value, uint16_t index, void *buf,
                    uint16_t len, uint64_t timeout)
{
    (void)timeout;
    EXPECT(u == &g_udev && harness_locks_held() == 0);
    if (u->gone)
        return -ENODEV;
    if (type == 0x80 && request == USB_REQ_GET_DESCRIPTOR && index != 0x0407 && value >> 8 == USB_DT_CONFIG) {
        unsigned i = value & 0xff;
        S.config_reads++;
        if (i >= S.nconfigs || S.configs[i] == NULL)
            return -EPIPE;
        unsigned n = S.config_len[i] < len ? S.config_len[i] : len;
        memcpy(buf, S.configs[i], n);
        return (int)n;
    }
    if (type == 0x80 && request == USB_REQ_GET_DESCRIPTOR && value >> 8 == USB_DT_STRING) {
        unsigned i = value & 0xff;
        if (i >= 4 || S.strings[i] == NULL)
            return -EPIPE;
        if (i != 0)
            EXPECT(index == 0x0407);   /* the language the device said it has */
        unsigned n = S.strings[i][0] < len ? S.strings[i][0] : len;
        memcpy(buf, S.strings[i], n);
        return (int)n;
    }
    if (type == 0x01 && request == USB_REQ_SET_INTERFACE && len == 0) {
        EXPECT(index == S.data_interface || S.hostile);
        if (S.refuses_setting)
            return -EPIPE;
        if (value == 0 && (S.in.n != 0 || S.out.n != 0))
            sim_bad("the pipes closed with transfers on them", S.in.n);
        S.setting = (uint8_t)value;
        return 0;
    }
    if (type == 0x21 && request == 0x43 && len == 0) {
        EXPECT(index == 0 || S.hostile);
        if (S.refuses_filter)
            return -EPIPE;
        S.filter = value;
        return 0;
    }
    sim_bad("a control request", (uint32_t)type << 8 | request);
    return -EPIPE;
}

static struct pipe *pipe_of(uint8_t ep)
{
    for (unsigned i = 0; i < g_udev.nr_intf; i++) {
        for (unsigned k = 0; k < g_udev.intf[i].nr_ep; k++) {
            const struct usb_endpoint_descriptor *e = &g_udev.intf[i].ep[k].desc;
            if (e->bEndpointAddress != ep)
                continue;
            if (USB_EP_XFER(e->bmAttributes) == USB_EP_INTERRUPT)
                return &S.notify;
            if (S.setting != g_udev.intf[i].desc.bAlternateSetting)
                sim_bad("a pipe of a setting not selected", ep);
            return ep & 0x80 ? &S.in : &S.out;
        }
    }
    sim_bad("an endpoint the device does not have", ep);
    return &S.in;
}

int usb_submit(struct usb_request *r)
{
    if (r->udev != &g_udev || r->done == NULL || r->buf == NULL || r->len == 0 || r->nr_sgs != 0 || r->debug_dma != 0 ||
        r->debug_no_doorbell)
        sim_bad("a request's fields", r->len);
    if (g_udev.gone)
        return -ENODEV;
    struct pipe *p = pipe_of(r->ep);
    if (p->halted)
        sim_bad("a transfer on a halted endpoint", r->ep);
    for (unsigned i = 0; i < p->n; i++)
        if (p->q[i] == r)
            sim_bad("a request submitted while it is out", r->ep);
    if (S.refuse_submits != 0) {
        S.refuse_submits--;
        return -ENOSPC;
    }
    EXPECT(p->n < QUEUE);
    /* All of an IN buffer is the device's to write, and an OUT one's to read: the sanitizer checks both. */
    if (r->ep & 0x80)
        memset(r->buf, 0xee, r->len);
    r->status = -EINPROGRESS;
    r->actual = 0;
    p->q[p->n++] = r;
    return 0;
}

static struct usb_request *take(struct pipe *p, unsigned i)
{
    struct usb_request *r = p->q[i];
    memmove(&p->q[i], &p->q[i + 1], (p->n - i - 1) * sizeof(p->q[0]));
    p->n--;
    return r;
}

static void finish(struct usb_request *r, int status, uint32_t actual)
{
    r->status = status;
    r->actual = actual;
    r->done(r);
}

int usb_cancel(struct usb_request *r, int status)
{
    EXPECT(harness_locks_held() == 0);
    struct pipe *p = r->ep & 0x80 ? (r->len <= 64 ? &S.notify : &S.in) : &S.out;
    for (unsigned i = 0; i < p->n; i++) {
        if (p->q[i] != r)
            continue;
        if (S.keeps)
            return -EIO;
        /* The endpoint is stopped and its ring emptied: every request on it completes. */
        while (p->n != 0) {
            struct usb_request *q = take(p, 0);
            finish(q, q == r ? status : -ECANCELED, 0);
        }
        return 0;
    }
    return -ENOENT;
}

int usb_clear_halt(struct usb_device *u, uint8_t ep)
{
    EXPECT(u == &g_udev && harness_locks_held() == 0);
    struct pipe *p = pipe_of(ep);
    S.clears++;
    if (u->gone)
        return -ENODEV;
    if (S.clear_fails != 0) {
        S.clear_fails--;
        return -EIO;
    }
    p->halted = false;
    while (p->n != 0)
        finish(take(p, 0), -ECANCELED, 0);
    return 0;
}

void usb_note_quarantine(struct usb_device *u, const char *what, size_t bytes)
{
    EXPECT(u == &g_udev && strcmp(what, "network transfers") == 0);
    S.quarantined += bytes;
}

/* The endpoint halts under the transfer it is doing, which completes with `status`. */
static void halt(struct pipe *p, int status)
{
    EXPECT(p->n != 0);
    p->halted = true;
    finish(take(p, 0), status, 0);
}

/* What the controller and the device do by themselves: frames out, frames in, notifications. */
static void pump(void)
{
    while (!S.out.halted && !S.stuck && S.out.n != 0) {
        struct usb_request *r = take(&S.out, 0);
        if (r->len % S.packet == 0)
            sim_bad("a frame that no short packet ends", r->len);
        memcpy(S.sent[S.nsent % 256], r->buf, r->len);
        S.sent_len[S.nsent++ % 256] = r->len;
        finish(r, 0, r->len);
    }
    while (!S.in.halted && S.in.n != 0 && S.rx_got != S.rx_put) {
        unsigned i = S.rx_got++ % 128;
        struct usb_request *r = take(&S.in, 0);
        if (S.rx_len[i] > r->len) {
            S.in.halted = true;
            finish(r, -EOVERFLOW, r->len);   /* babble */
            continue;
        }
        memcpy(r->buf, S.rx[i], S.rx_len[i]);
        finish(r, 0, S.rx_len[i]);
    }
    while (!S.notify.halted && S.notify.n != 0 && S.note_got != S.note_put) {
        unsigned i = S.note_got++ % 8;
        struct usb_request *r = take(&S.notify, 0);
        EXPECT(S.note_len[i] <= r->len);
        memcpy(r->buf, S.note[i], S.note_len[i]);
        finish(r, 0, S.note_len[i]);
    }
}

static void note(const void *bytes, uint32_t len)
{
    memcpy(S.note[S.note_put % 8], bytes, len);
    S.note_len[S.note_put++ % 8] = len;
}
static void note_link(bool up)
{
    const uint8_t n[8] = { 0xA1, 0x00, up, 0, 0, 0, 0, 0 };
    note(n, 8);
}

/* ---- the interface and the threads ---- */

static struct netif *g_nif;
static int g_register_rc;
static struct netif g_eth0;       /* taken: the driver is eth1 */
static unsigned g_received;
static uint8_t g_last[2048];
static uint32_t g_last_len;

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
static void (*g_on_sleep)(void);   /* what the device does while probe waits */

void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
    if (g_in_worker && g_worker_left-- == 0)
        longjmp(g_worker_out, 1);
    if (g_on_sleep != NULL)
        g_on_sleep();
    pump();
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

/* ---- descriptors ---- */

#define CONFIG(total, interfaces, value) 9, USB_DT_CONFIG, (total) & 0xff, (total) >> 8, interfaces, value, 0, 0xc0, 0x32
#define INTERFACE(n, setting, eps, c, s, p) 9, USB_DT_INTERFACE, n, setting, eps, c, s, p, 0
#define ENDPOINT(addr, attr, mps, interval) 7, USB_DT_ENDPOINT, addr, attr, (mps) & 0xff, (mps) >> 8, interval
/* The functional descriptors: header, union, Ethernet (address in string 1). */
#define FUNCTIONS(comm, data, segment) \
    5, 0x24, 0x00, 0x10, 0x01, 5, 0x24, 0x06, comm, data, \
    13, 0x24, 0x0f, 1, 0, 0, 0, 0, (segment) & 0xff, (segment) >> 8, 0, 0, 0

/* QEMU's usb-net, its second configuration: full speed, 16-byte notifications. */
static const uint8_t ecm_full[] = {
    CONFIG(9 + 9 + 23 + 7 + 9 + 9 + 14, 2, 1),
    INTERFACE(0, 0, 1, 0x02, 0x06, 0x00), FUNCTIONS(0, 1, 1514), ENDPOINT(0x81, 3, 16, 32),
    INTERFACE(1, 0, 0, 0x0a, 0, 0),
    INTERFACE(1, 1, 2, 0x0a, 0, 0), ENDPOINT(0x82, 2, 64, 0), ENDPOINT(0x02, 2, 64, 0),
};
/* The shape of a gigabit adapter's: super speed with companions, 1024-byte packets. */
static const uint8_t ecm_super[] = {
    CONFIG(9 + 9 + 23 + 13 + 9 + 9 + 26, 2, 2),
    INTERFACE(0, 0, 1, 0x02, 0x06, 0x00), FUNCTIONS(0, 1, 1514), ENDPOINT(0x83, 3, 16, 8), 6, 0x30, 0, 0, 8, 0,
    INTERFACE(1, 0, 0, 0x0a, 0, 0),
    INTERFACE(1, 1, 2, 0x0a, 0, 0), ENDPOINT(0x81, 2, 1024, 0), 6, 0x30, 3, 0, 0, 0,
    ENDPOINT(0x02, 2, 1024, 0), 6, 0x30, 3, 0, 0, 0,
};
/* A gadget with 8-byte notifications, which cuts a speed notification in two. */
static const uint8_t ecm_small[] = {
    CONFIG(9 + 9 + 23 + 7 + 9 + 9 + 14, 2, 1),
    INTERFACE(0, 0, 1, 0x02, 0x06, 0x00), FUNCTIONS(0, 1, 1000), ENDPOINT(0x81, 3, 8, 32),
    INTERFACE(1, 0, 0, 0x0a, 0, 0),
    INTERFACE(1, 1, 2, 0x0a, 0, 0), ENDPOINT(0x82, 2, 512, 0), ENDPOINT(0x02, 2, 512, 0),
};
static const uint8_t rndis[] = {
    CONFIG(9 + 9 + 7 + 9 + 14, 2, 2),
    INTERFACE(0, 0, 1, 0x02, 0x02, 0xff), ENDPOINT(0x81, 3, 16, 32),
    INTERFACE(1, 0, 2, 0x0a, 0, 0), ENDPOINT(0x82, 2, 64, 0), ENDPOINT(0x02, 2, 64, 0),
};
static const uint8_t vendor[] = {
    CONFIG(9 + 9 + 14, 1, 1),
    INTERFACE(0, 0, 2, 0xff, 0xff, 0x00), ENDPOINT(0x81, 2, 512, 0), ENDPOINT(0x02, 2, 512, 0),
};
static const uint8_t storage[] = {
    CONFIG(9 + 9 + 14, 1, 1),
    INTERFACE(0, 0, 2, 0x08, 0x06, 0x50), ENDPOINT(0x81, 2, 512, 0), ENDPOINT(0x02, 2, 512, 0),
};
static const uint8_t languages[] = { 4, 3, 0x07, 0x04 };
static const uint8_t mac_string[] = {
    26, 3, '4', 0, '0', 0, '5', 0, '4', 0, '0', 0, '0', 0, 'c', 0, '0', 0, '5', 0, 'F', 0, '0', 0, '9', 0,
};

/* ---- a test's device ---- */

static void set_config(unsigned i, const uint8_t *c, unsigned len)
{
    S.configs[i] = c;
    S.config_len[i] = len;
    if (i + 1 > S.nconfigs)
        S.nconfigs = i + 1;
    g_udev.desc.bNumConfigurations = (uint8_t)S.nconfigs;
}

static void setup(const uint8_t *config, unsigned len, unsigned packet)
{
    memset(&S, 0, sizeof(S));
    S.packet = packet;
    S.data_interface = 1;
    S.strings[0] = languages;
    S.strings[1] = mac_string;
    memset(&g_hcd, 0, sizeof(g_hcd));
    memset(&g_udev, 0, sizeof(g_udev));
    snprintf(g_udev.dev.name, sizeof(g_udev.dev.name), "usb0-4");
    g_udev.hcd = &g_hcd;
    memset(&g_eth0, 0, sizeof(g_eth0));
    g_eth0.obj.refcount = 1;
    g_alloc_fail_at = g_allocs = 0;
    g_no_threads = false;
    g_on_sleep = NULL;
    g_register_rc = 0;
    g_received = 0;
    g_slept_ns = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    set_config(0, config, len);
    EXPECT(usb_ether_module_init() == 0);
}

static struct usb_interface *matched(void)
{
    for (unsigned i = 0; i < g_udev.nr_intf; i++)
        if (g_udev.intf[i].desc.bInterfaceClass == g_driver->ids[0].class &&
            g_udev.intf[i].desc.bInterfaceSubClass == g_driver->ids[0].subclass &&
            g_udev.intf[i].desc.bInterfaceProtocol == g_driver->ids[0].protocol)
            return &g_udev.intf[i];
    return NULL;
}

static int probe(void)
{
    EXPECT(usb_read_config(&g_udev) == 0);
    struct usb_interface *intf = matched();
    EXPECT(intf != NULL);
    return intf != NULL ? g_driver->probe(&g_udev, intf, &g_driver->ids[0]) : -ENODEV;
}

static void check_nothing_held(void)
{
    EXPECT(g_kmallocs == 0);
    EXPECT(g_mbufs == 0);
    EXPECT(S.in.n == 0 && S.out.n == 0 && S.notify.n == 0);
    EXPECT(g_eth0.obj.refcount == 1);
    EXPECT(harness_locks_held() == 0);
}

static void teardown(void)
{
    g_driver->remove(&g_udev);
    EXPECT(g_nif == NULL && g_udev.drvdata == NULL);
    EXPECT(g_udev.gone || S.setting == 0);
    EXPECT(S.quarantined == 0);
    check_nothing_held();
    usb_ether_module_shutdown();
}

static uint8_t pattern(uint32_t seed, uint32_t i) { return (uint8_t)(seed * 131 + i * 7 + (i >> 8) + 1); }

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

static int transmit(uint32_t seed, uint32_t len, unsigned parts)
{
    return g_nif->ops->transmit(g_nif, packet(seed, len, parts));
}

/* Transfer `index` carried the frame, with a zero byte after one of whole packets. */
static bool sent_is(unsigned index, uint32_t seed, uint32_t len)
{
    const uint8_t *f = S.sent[index % 256];
    uint32_t want = len % S.packet == 0 ? len + 1 : len;
    if (S.sent_len[index % 256] != want || (want != len && f[len] != 0))
        return false;
    for (uint32_t i = 0; i < len; i++)
        if (f[i] != pattern(seed, i))
            return false;
    return true;
}

/* A frame from the wire; one of whole packets is followed by an empty one, a transfer of its own if the buffer was
 * exactly filled, and part of the same otherwise. */
static void receive(uint32_t seed, uint32_t len)
{
    unsigned i = S.rx_put++ % 128;
    for (uint32_t k = 0; k < len && k < 2048; k++)
        S.rx[i][k] = pattern(seed, k);
    S.rx_len[i] = len;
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
static uint64_t rx_errors(void) { return __atomic_load_n(&g_nif->stats.rx_errors, __ATOMIC_RELAXED); }
static uint64_t tx_errors(void) { return __atomic_load_n(&g_nif->stats.tx_errors, __ATOMIC_RELAXED); }

/* ---- the tests ---- */

/* Which configuration is chosen, and how many reads it takes: one that a class driver could speak needs no second look. */
static void test_configuration(void)
{
    struct { const uint8_t *c[3]; unsigned len[3]; unsigned reads; uint8_t value, class; const char *line; } t[] = {
        { { storage }, { sizeof(storage) }, 2, 1, 0x08, "" },
        { { storage, vendor }, { sizeof(storage), sizeof(vendor) }, 2, 1, 0x08, "" },
        { { vendor }, { sizeof(vendor) }, 2, 1, 0xff, "" },
        { { vendor, ecm_super }, { sizeof(vendor), sizeof(ecm_super) }, 4, 2, 0x02,
          "configuration 2 of 2, the first of a standard class" },
        { { rndis, ecm_full }, { sizeof(rndis), sizeof(ecm_full) }, 4, 1, 0x02, "configuration 2 of 2" },
        { { vendor, rndis, ecm_full }, { sizeof(vendor), sizeof(rndis), sizeof(ecm_full) }, 6, 1, 0x02,
          "configuration 3 of 3" },
        { { vendor, rndis }, { sizeof(vendor), sizeof(rndis) }, 6, 1, 0xff, "" },   /* back to the first */
        { { vendor, NULL, ecm_full }, { sizeof(vendor), 0, sizeof(ecm_full) }, 5, 1, 0x02, "configuration 3 of 3" },
        { { vendor, ecm_full }, { sizeof(vendor), sizeof(ecm_full) - 1 }, 6, 1, 0xff, "" },   /* cut short */
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        setup(t[i].c[0], t[i].len[0], 64);
        for (unsigned k = 1; k < 3; k++)
            if (t[i].c[k] != NULL || t[i].len[k] != 0 || (k == 1 && t[i].c[2] != NULL))
                set_config(k, t[i].c[k], t[i].len[k]);
        EXPECT(usb_read_config(&g_udev) == 0);
        EXPECT(S.config_reads == t[i].reads);
        EXPECT(g_udev.config.bConfigurationValue == t[i].value);
        EXPECT(g_udev.nr_intf != 0 && g_udev.intf[0].desc.bInterfaceClass == t[i].class);
        EXPECT(logged(t[i].line) && (t[i].line[0] != '\0' || !logged("the first of a standard class")));
        check_nothing_held();
        usb_ether_module_shutdown();
    }
    /* A device whose first cannot be read or does not hold together is refused, as it was. */
    setup(storage, sizeof(storage) - 1, 64);
    EXPECT(usb_read_config(&g_udev) == -EIO);
    S.configs[0] = NULL;
    EXPECT(usb_read_config(&g_udev) == -EPIPE);
    static const uint8_t huge[] = { 9, USB_DT_CONFIG, 1, 8, 1, 1, 0, 0xc0, 0x32 };
    set_config(0, huge, sizeof(huge));
    EXPECT(usb_read_config(&g_udev) == -EINVAL && logged("configuration of 2049 bytes refused"));
    static const uint8_t bad[] = { 9, USB_DT_CONFIG, 11, 0, 1, 1, 0, 0xc0, 0x32, 9, 4 };
    set_config(0, bad, sizeof(bad));
    EXPECT(usb_read_config(&g_udev) == -EINVAL && logged("malformed configuration descriptor"));
    g_alloc_fail_at = 1;
    EXPECT(usb_read_config(&g_udev) == -ENOMEM);
    check_nothing_held();
    usb_ether_module_shutdown();
}

/* Brought up on each kind, a frame each way, and what the device was told. */
static void test_up(void)
{
    struct { const uint8_t *c; unsigned len, packet, mtu; } kind[] = {
        { ecm_full, sizeof(ecm_full), 64, 1500 },
        { ecm_super, sizeof(ecm_super), 1024, 1500 },
        { ecm_small, sizeof(ecm_small), 512, 986 },
    };
    for (unsigned i = 0; i < 3; i++) {
        setup(vendor, sizeof(vendor), kind[i].packet);
        set_config(1, kind[i].c, kind[i].len);
        EXPECT(probe() == 0);
        EXPECT(logged("usb0-4 is eth1, MAC 40:54:00:c0:5f:09"));
        EXPECT(logged("usb_ether: eth1: link up"));
        EXPECT(S.setting == 1 && S.filter == 0x0e);
        EXPECT(S.in.n == 32 && S.notify.n == 1);
        EXPECT(g_nif->mtu == kind[i].mtu && g_nif->caps == 0);
        EXPECT(g_slept_ns == 300000000);   /* it never spoke of its link, so it has one */
        EXPECT(transmit(i, 1514, 3) == 0);
        pump();
        EXPECT(S.nsent == 1 && sent_is(0, i, 1514));
        receive(i + 50, 1514);
        pump();
        EXPECT(g_received == 1 && last_is(i + 50, 1514));
        EXPECT(S.in.n == 32);
        teardown();
    }
}

/* Every request around many times, with frames of every size, whole numbers of packets among them. */
static void test_traffic(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    unsigned got = 0;
    for (uint32_t n = 0; n < 3000; n++) {
        uint32_t len = 14 + n % 1505;
        EXPECT(transmit(n, len, 1 + n % 4) == 0);
        uint32_t rlen = 14 + (n * 53) % 1505;
        receive(n, rlen);
        got++;
        if (rlen % 64 == 0)
            receive(0, 0);   /* the empty packet */
        if (n % 7 == 0) {
            pump();
            EXPECT(S.nsent == n + 1 && sent_is(n, n, len) && last_is(n, rlen) && g_received == got);
        }
    }
    pump();
    EXPECT(S.nsent == 3000 && g_received == 3000 && dropped() == 0);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 0 && capacity == 32);
    teardown();
}

/* A frame that is no frame, and one longer than an Ethernet frame may be. */
static void test_odd_frames(void)
{
    setup(ecm_super, sizeof(ecm_super), 1024);
    EXPECT(probe() == 0);
    receive(1, 13);
    receive(2, 1519);
    receive(3, 2048);
    pump();
    EXPECT(g_received == 0 && dropped() == 3);
    receive(4, 1518);
    receive(5, 14);
    pump();
    EXPECT(g_received == 2 && last_is(5, 14));
    EXPECT(transmit(1, 1519, 1) == -EMSGSIZE);
    EXPECT(transmit(1, 0, 1) == -EINVAL);
    EXPECT(g_mbufs == 0 && S.out.n == 0);
    teardown();
}

/* The transmit queue full, and what a completion frees. */
static void test_tx_full(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    S.stuck = true;
    for (unsigned i = 0; i < 32; i++)
        EXPECT(transmit(i, 100, 1) == 0);
    EXPECT(transmit(99, 100, 1) == -ENOBUFS);
    unsigned capacity = 0;
    EXPECT(g_nif->ops->tx_pending(g_nif, &capacity) == 32);
    S.stuck = false;
    pump();
    EXPECT(S.nsent == 32 && transmit(99, 100, 1) == 0);
    pump();
    EXPECT(sent_is(32, 99, 100));
    S.refuse_submits = 1;   /* the ring is full: nothing is lost but the frame */
    EXPECT(transmit(1, 100, 1) == -ENOBUFS && transmit(2, 100, 1) == 0);
    teardown();
}

/* The link: said before probe is done, taken away, brought back, with a speed whole and in two packets. */
static void no_link(void) { if (S.note_put == 0) note_link(false); }
static void late_link(void)
{
    if (S.note_put == 0)
        note_link(false);
    else if (g_slept_ns >= 500000000 && S.note_put == 1)
        note_link(true);
}
static void test_link(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    g_on_sleep = no_link;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns == 1000000000 && logged("eth1: link down"));
    EXPECT(!g_carrier);
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH && g_mbufs == 0);
    static const uint8_t fast[16] = { 0xA1, 0x2A, 0, 0, 0, 0, 8, 0, 0x00, 0xca, 0x9a, 0x3b, 0x00, 0xca, 0x9a, 0x3b };
    note(fast, 16);
    note_link(true);
    pump();
    EXPECT(transmit(1, 100, 1) == 0);
    EXPECT(!run_worker(1) && logged("eth1: link up, 1000 Mb/s"));
    EXPECT(g_carrier);
    g_log[0] = '\0';
    note_link(true);   /* some say it again and again */
    note_link(true);
    pump();
    EXPECT(!run_worker(2) && g_log[0] == '\0');
    note_link(false);
    pump();
    EXPECT(!run_worker(1) && logged("eth1: link down"));
    EXPECT(!g_carrier);
    teardown();

    setup(ecm_full, sizeof(ecm_full), 64);
    g_on_sleep = late_link;
    EXPECT(probe() == 0);
    EXPECT(g_slept_ns >= 500000000 && g_slept_ns < 800000000 && logged("eth1: link up"));
    EXPECT(g_carrier);
    teardown();

    setup(ecm_small, sizeof(ecm_small), 512);
    EXPECT(probe() == 0);
    note(fast, 8);
    note(fast + 8, 8);   /* the speed's data: not a notification, whatever it looks like */
    note_link(false);
    pump();
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    static const uint8_t junk[][8] = { { 0x21, 0 }, { 0xA1, 0x01, 1 }, { 0xA1 } };
    note(junk[0], 8);
    note(junk[1], 8);
    note(junk[2], 3);
    pump();
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH && S.notify.n == 1);
    teardown();

    /* No notification endpoint at all: nothing to wait for. */
    static uint8_t mute[sizeof(ecm_full)];
    memcpy(mute, ecm_full, sizeof(mute));
    mute[9 + 9 + 23 + 3] = 2;   /* a bulk endpoint in its place */
    setup(mute, sizeof(mute), 64);
    EXPECT(probe() == 0 && S.notify.n == 0 && g_slept_ns == 0);
    teardown();
}

/* Each endpoint halted and cleared; what was on it goes again, but for the frames on their way out. */
static void test_halts(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    halt(&S.in, -EPIPE);
    EXPECT(rx_errors() == 1 && S.in.n == 31);
    EXPECT(!run_worker(1) && S.clears == 1 && S.in.n == 32 && !S.in.halted);
    receive(7, 700);
    pump();
    EXPECT(last_is(7, 700));

    receive(8, 1500);
    S.rx_len[(S.rx_put - 1) % 128] = 3000;   /* babble */
    pump();
    EXPECT(S.in.halted && rx_errors() == 2);
    S.clear_fails = 2;
    EXPECT(!run_worker(3) && S.clears == 4 && S.in.n == 32);

    S.stuck = true;
    EXPECT(transmit(1, 100, 1) == 0 && transmit(2, 100, 1) == 0);
    halt(&S.out, -EIO);
    S.stuck = false;
    EXPECT(tx_errors() == 1 && transmit(3, 100, 1) == -ENOBUFS);
    EXPECT(!run_worker(1) && transmit(4, 100, 1) == 0);
    pump();
    EXPECT(S.nsent == 1 && sent_is(0, 4, 100));

    halt(&S.notify, -EPIPE);
    EXPECT(!run_worker(1) && S.notify.n == 1);
    note_link(false);
    pump();
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    teardown();

    /* One that halts again after every clear is given up, and says so once. */
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    for (unsigned i = 0; i < 20; i++) {
        if (!S.in.halted)
            halt(&S.in, -EIO);
        EXPECT(!run_worker(1));
    }
    EXPECT(S.clears == 10 && logged("endpoint 0x82 halts again and again; given up"));
    EXPECT(transmit(1, 100, 1) == -ENETUNREACH);
    teardown();
}

/* A device that takes no more frames: they are taken back after five seconds, and it may go on. */
static void test_hung(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    S.stuck = true;
    for (unsigned i = 0; i < 32; i++)
        EXPECT(transmit(i, 100, 1) == 0);
    EXPECT(!run_worker(49) && S.out.n == 32);
    EXPECT(!run_worker(1) && S.out.n == 0 && logged("the device stopped taking frames; taken back"));
    S.stuck = false;
    EXPECT(transmit(77, 100, 1) == 0);
    pump();
    EXPECT(S.nsent == 1 && sent_is(0, 77, 100));
    /* With no link they may wait. */
    S.stuck = true;
    EXPECT(transmit(1, 100, 1) == 0);
    note_link(false);
    pump();
    EXPECT(!run_worker(100) && S.out.n == 1);
    /* And a controller that gives nothing back ends it. */
    note_link(true);
    pump();
    S.keeps = true;
    EXPECT(!run_worker(50) && transmit(2, 100, 1) == -ENETUNREACH);
    S.keeps = false;
    teardown();
}

/* A receive request the controller would not take is given again by the worker. */
static void test_resubmit(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    S.refuse_submits = 5;
    for (unsigned i = 0; i < 5; i++)
        receive(i, 100);
    pump();
    EXPECT(g_received == 5 && S.in.n == 27);
    EXPECT(!run_worker(1) && S.in.n == 32);
    teardown();
}

/* Pulled out with transfers on every pipe, and with them all halted by the pull. */
static void test_unplug(void)
{
    for (unsigned how = 0; how < 3; how++) {
        setup(ecm_full, sizeof(ecm_full), 64);
        EXPECT(probe() == 0);
        S.stuck = true;
        EXPECT(transmit(1, 100, 1) == 0 && transmit(2, 1514, 2) == 0);
        if (how == 1) {
            halt(&S.in, -EIO);
            halt(&S.out, -EIO);
            halt(&S.notify, -EIO);
        }
        g_udev.gone = true;
        if (how == 2)
            EXPECT(transmit(3, 100, 1) == -ENOBUFS && !run_worker(3));
        teardown();
    }
}

/* A controller that acknowledges no stop keeps the transfers, their buffers and the state behind them. */
static void test_quarantine(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    EXPECT(probe() == 0);
    S.stuck = true;
    EXPECT(transmit(1, 100, 1) == 0);
    S.keeps = true;
    g_driver->remove(&g_udev);
    EXPECT(g_nif == NULL && S.quarantined == 34 * 2048);
    EXPECT(S.setting == 1);
    /* 34 requests with a buffer each, the state and its lock: the rest was freed. And a late completion finds it. */
    EXPECT(g_kmallocs == 34 * 2 + 2);
    while (S.in.n != 0)
        finish(take(&S.in, 0), -ENODEV, 0);
    while (S.out.n != 0)
        finish(take(&S.out, 0), 0, 100);
    while (S.notify.n != 0)
        finish(take(&S.notify, 0), 0, 8);
    EXPECT(S.in.n == 0 && S.notify.n == 0);   /* nothing went again */
    for (unsigned i = 0; i < 256; i++)
        kfree(g_live[i]);
    usb_ether_module_shutdown();
}

/* Everything probe can meet, with nothing left behind. */
static void refused(const char *line, int rc)
{
    int got = probe();
    if (got != rc || !logged(line))
        fprintf(stderr, "probe gave %d and logged:\n%s", got, g_log);
    EXPECT(got == rc && logged(line));
    EXPECT(g_nif == NULL);
    check_nothing_held();
    usb_ether_module_shutdown();
}
static void test_refused(void)
{
    static uint8_t c[sizeof(ecm_full)];
#define EDITED(at, v) (memcpy(c, ecm_full, sizeof(c)), c[at] = (v), setup(c, sizeof(c), 64))
    enum { UNION_DATA = 9 + 9 + 5 + 4, MAC = 9 + 9 + 10 + 3, SETTING1 = 9 + 9 + 23 + 7 + 9, OUT = SETTING1 + 9 + 7 };
    EDITED(UNION_DATA, 7);
    refused("no data interface with a pipe each way", -ENODEV);
    EDITED(OUT + 2, 0x83);
    refused("no data interface with a pipe each way", -ENODEV);
    EDITED(SETTING1 + 4, 0);   /* a setting that says it has no endpoints is not looked at */
    refused("no data interface with a pipe each way", -ENODEV);
    EDITED(OUT + 4, 0);
    refused("no data interface with a pipe each way", -ENODEV);
    EDITED(MAC, 0);
    refused("no station address", -ENODEV);
    EDITED(MAC, 2);
    refused("no station address", -ENODEV);
    static uint8_t m[26];
    static const struct { uint8_t at, v; } wrong[] = { { 0, 24 }, { 1, 4 }, { 2, 'g' }, { 3, 1 }, { 4, '1' } };
    for (unsigned i = 0; i < 5; i++) {   /* short, not a string, not a digit, not ASCII, a group's address */
        setup(ecm_full, sizeof(ecm_full), 64);
        memcpy(m, mac_string, 26);
        m[wrong[i].at] = wrong[i].v;
        S.strings[1] = m;
        refused("no station address", -ENODEV);
    }
    setup(ecm_full, sizeof(ecm_full), 64);
    memcpy(m, mac_string, 26);
    for (unsigned i = 2; i < 26; i += 2)
        m[i] = '0';
    S.strings[1] = m;
    refused("no station address", -ENODEV);
    setup(ecm_full, sizeof(ecm_full), 64);
    S.refuses_setting = true;
    refused("SET_INTERFACE 1: -32", -EIO);
    setup(ecm_full, sizeof(ecm_full), 64);
    S.refuse_submits = 40;
    refused("the controller took no transfer", -EIO);
    setup(ecm_full, sizeof(ecm_full), 64);
    g_register_rc = -EEXIST;
    refused("netif_register", -EEXIST);
    /* The 1st is usb_read_config's; then the state and its lock, and 65 requests with a buffer each. */
    for (long n = 2; n <= 133; n += n < 8 || n > 126 ? 1 : 7) {
        setup(ecm_full, sizeof(ecm_full), 64);
        g_alloc_fail_at = n;
        refused("", -ENOMEM);
    }
}

/* What a device may leave out, and still work. */
static void test_lenient(void)
{
    setup(ecm_full, sizeof(ecm_full), 64);
    S.refuses_filter = true;   /* QEMU's does */
    g_no_threads = true;
    EXPECT(probe() == 0 && logged("no worker thread"));
    receive(3, 60);
    pump();
    EXPECT(last_is(3, 60));
    teardown();
    /* No union descriptor: the first data interface. */
    static uint8_t c[sizeof(ecm_full)];
    memcpy(c, ecm_full, sizeof(c));
    c[9 + 9 + 5 + 2] = 0x7f;
    setup(c, sizeof(c), 64);
    EXPECT(probe() == 0);
    teardown();
}

/* Descriptors and the address's string damaged at random: refused or not, and nothing read past an end. The controller
 * takes no transfer, so probe ends once it has read them all. */
static void test_hostile(void)
{
    static uint8_t c[sizeof(ecm_full)], m[255];   /* as long as it may claim to be */
    uint32_t x = 0x2A6D365B;
    unsigned refused_early = 0, all_read = 0;
    for (unsigned n = 0; n < 4000; n++) {
        memcpy(c, ecm_full, sizeof(c));
        memcpy(m, mac_string, 26);
        setup(c, sizeof(c), 64);
        S.strings[1] = m;
        S.hostile = true;
        S.refuse_submits = 1000;
        for (unsigned k = 0; k < 1 + n % 4; k++) {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            if (x >> 28 == 0)
                m[(x >> 8) % 26] = (uint8_t)x;
            else
                c[9 + (x >> 8) % (sizeof(c) - 9)] = (uint8_t)x;   /* the head says how long the whole is */
        }
        struct usb_interface *intf = usb_read_config(&g_udev) == 0 ? matched() : NULL;
        int rc = intf != NULL ? g_driver->probe(&g_udev, intf, &g_driver->ids[0]) : -ENODEV;
        EXPECT(rc == -EIO || rc == -ENODEV);
        refused_early += rc == -ENODEV;
        all_read += rc == -EIO;
        check_nothing_held();
        usb_ether_module_shutdown();
    }
    EXPECT(refused_early > 500 && all_read > 500);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "configuration", test_configuration },
        { "up", test_up },
        { "traffic", test_traffic },
        { "odd-frames", test_odd_frames },
        { "tx-full", test_tx_full },
        { "link", test_link },
        { "halts", test_halts },
        { "hung", test_hung },
        { "resubmit", test_resubmit },
        { "unplug", test_unplug },
        { "quarantine", test_quarantine },
        { "refused", test_refused },
        { "lenient", test_lenient },
        { "hostile", test_hostile },
    };
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
