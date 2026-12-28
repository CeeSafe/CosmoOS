/*
 * test_netport.c - /dev/net/port (kernel-services/network/netport.cee) on the host: the line that puts a guest on a
 * network, the frames after it, and what each refusal leaves. The tap and the bridge under it are stand-ins; they have
 * tests of their own (test_tap.c, test_netdev.c).
 */

#include "harness.h"

#include <kernel/cred.h>
#include <kernel/errno.h>
#include <uapi/cosmo/syscall.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/net/tap.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/thread.h>
#include <kernel/vfs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

static long g_live;
static bool g_no_memory;
void *kmalloc(size_t size, unsigned flags) { if (g_no_memory) return NULL; g_live++; return flags & KMEM_ZERO ? calloc(1, size) : malloc(size); }
void kfree(void *p) { g_live -= p != NULL; free(p); }
void mutex_init(struct mutex *m, const char *name) { (void)name; m->owner = NULL; }
void mutex_lock(struct mutex *m) { EXPECT(m->owner == NULL); m->owner = (void *)1; }
void mutex_unlock(struct mutex *m) { EXPECT(m->owner != NULL); m->owner = NULL; }
void random_get_bytes(void *buf, size_t len) { memset(buf, 0xff, len); }

/* ---- the tap: one interface, its queue one frame ---- */
struct tap { struct netif nif; int queued; };
static struct tap g_tap;
static bool g_made, g_tap_fails, g_taken;   /* port0 is somebody else's */
static char g_name[16], g_in[1600], g_on[32];
static uint32_t g_in_len;
static uint8_t g_mac[6];
static int g_attach_rc, g_waits;
static struct netif g_other;
static uint8_t g_bytes[60] = "a frame for the guest";
static struct mbuf g_frame = { .data = g_bytes, .len = 60 };

struct netif *netif_find(const char *name) { return g_taken && strcmp(name, "port0") == 0 ? &g_other : NULL; }
static int g_puts;
void kobject_put(struct kobject *obj) { EXPECT(obj == &g_other.obj); g_puts++; }
struct tap *tap_create(const char *name, uint32_t ip, uint32_t mask, const uint8_t *mac)
{
    EXPECT(ip == 0 && mask == 0 && (mac[0] & 3) == 2 && !g_made);
    if (g_tap_fails)
        return NULL;
    g_made = true;
    strcpy(g_name, name);
    return &g_tap;
}
void tap_destroy(struct tap *t) { EXPECT(t == NULL || (g_made && t->nif.port == 0)); g_made = false; }
struct netif *tap_netif(struct tap *t) { return &t->nif; }
int tap_inject(struct tap *t, const void *frame, uint32_t len) { EXPECT(t == &g_tap); memcpy(g_in, frame, len < 1600 ? len : 1600); g_in_len = len; return len > 1514 ? -EMSGSIZE : 0; }
int tap_recv_wait(struct tap *t, bool nonblock, struct mbuf **out)
{
    if (t->queued == 0 && !nonblock) {
        g_waits++;
        return -EINTR;
    }
    *out = t->queued ? &g_frame : NULL;
    t->queued = 0;
    return 0;
}
unsigned tap_ready(struct tap *t) { return COSMO_IO_WRITABLE | (t->queued ? COSMO_IO_READABLE : 0); }
static struct waitqueue g_wq;
struct waitqueue *tap_poll_wq(struct tap *t) { (void)t; return &g_wq; }
void m_freem(struct mbuf *m) { EXPECT(m == &g_frame); }
uint32_t m_length(const struct mbuf *m) { return m->len; }
bool m_copydata(const struct mbuf *m, uint32_t off, uint32_t len, void *dst) { memcpy(dst, m->data + off, len); return true; }

int bridge_attach(const char *name, struct netif *tap, const uint8_t *mac);
int bridge_attach(const char *name, struct netif *tap, const uint8_t *mac)
{
    EXPECT(tap == &g_tap.nif);
    memcpy(g_mac, mac, 6);
    strcpy(g_on, name);
    tap->port = g_attach_rc == 0;
    return g_attach_rc;
}
void bridge_detach(struct netif *tap);
void bridge_detach(struct netif *tap) { tap->port = 0; g_on[0] = '\0'; }

/* ---- who calls ---- */
static struct thread g_me;
static struct percpu g_percpu = { .current = &g_me };
struct percpu *arch_percpu_get(void) { return &g_percpu; }
static uint32_t g_net;
uint32_t netns_here(void);
uint32_t netns_here(void) { return g_net; }
static uint32_t g_privs;
const struct credentials *cred_current(void) { return NULL; }
bool cred_has(const struct credentials *c, uint32_t p) { (void)c; return (g_privs & p) == p; }
bool cred_use(uint32_t p, const char *what, const char *on) { (void)what, (void)on; return (g_privs & p) == p; }
static bool g_nonblock;
bool file_nonblocking(const struct file *f) { (void)f; return g_nonblock; }
int file_set_nonblock(struct file *f, int on) { (void)f; g_nonblock = on; return 0; }
static const struct chrdev_ops *g_ops;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(strcmp(path, "/dev/net/port") == 0 && mode == 0600 && priv == NULL);
    g_ops = ops;
    *out = NULL;
    return 0;
}
int netport_init(void);

static struct file g_file;
static ssize_t w(const void *b, size_t n) { return g_ops->write_file(NULL, &g_file, 0, b, n); }
static ssize_t say(const char *line) { return w(line, strlen(line)); }
static void begin(void)
{
    g_privs = PRIV_NET | PRIV_DEVICE;
    g_net = 0;
    g_attach_rc = g_puts = g_waits = 0;
    g_no_memory = g_tap_fails = g_taken = g_nonblock = false;
    memset(&g_tap, 0, sizeof(g_tap));
    memset(&g_file, 0, sizeof(g_file));
    if (g_ops == NULL)
        EXPECT(netport_init() == 0);
    EXPECT(g_ops->open_priv == PRIV_DEVICE && g_ops->rewinds);
}

static void test_line(void)
{
    static const char *const bad[] = {
        "", "\n", "eth0", "eth0 ", " 52:54:00:12:34:56", "eth0 52:54:00:12:34", "eth0 52:54:00:12:34:5g", "eth0 52-54-00-12-34-56",
        "eth0 53:54:00:12:34:56", "eth0 ff:ff:ff:ff:ff:ff", "eth0 00:00:00:00:00:00", "eth0 52:54:00:12:34:56:78", "eth0  52:54:00:12:34:56",
        "e h0 52:54:00:12:34:56", "eth0 52:54:00:12:34:56 ", "eth0 52:54:00:12:34:56\n\n", "abcdefghijklmnop 52:54:00:12:34:56",
        "a-name-that-is-much-longer-than-any 52:54:00:12:34:56",
    };
    begin();
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        if (say(bad[i]) != -EINVAL || g_made)
            EXPECT(!"a line that says nothing was taken");
    EXPECT(say("eth0 52:54:00:aB:34:56\n") == 23 && g_made && strcmp(g_on, "eth0") == 0 && strcmp(g_name, "port0") == 0);
    EXPECT(memcmp(g_mac, "\x52\x54\0\xab\x34\x56", 6) == 0);
    g_ops->release(NULL, &g_file);
    EXPECT(!g_made && g_on[0] == '\0' && g_live == 0);
    begin();
    g_taken = true;
    EXPECT(g_ops->open(NULL, &g_file) == 0 && say("abcdefghijklmno 02:00:00:00:00:01") == 33);
    EXPECT(strcmp(g_on, "abcdefghijklmno") == 0 && strcmp(g_name, "port1") == 0 && g_puts == 1);
    g_ops->release(NULL, &g_file);
    EXPECT(g_live == 0);
}

static void test_frames(void)
{
    uint8_t f[1600] = { 1, 2, 3, 4, 5, 6, 0x52, 0x54, 0, 0x12, 0x34, 0x56, 8, 0 };
    char got[100];
    begin();
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    /* Before it has a place there is nothing to read, or to wait for. */
    EXPECT(g_ops->read_file(NULL, &g_file, 0, got, sizeof(got)) == -ENOTCONN && g_ops->ready(NULL, &g_file) == COSMO_IO_WRITABLE);
    EXPECT(g_ops->poll_wq(NULL, &g_file, COSMO_IO_READABLE) == NULL && w(f, 60) == -EINVAL);
    EXPECT(say("br0 52:54:00:12:34:56") == 21 && strcmp(g_on, "br0") == 0);
    EXPECT(w(f, 60) == 60 && g_in_len == 60 && memcmp(g_in, f, 60) == 0);
    EXPECT(w(f, 13) == -EMSGSIZE && w(f, 1515) == -EMSGSIZE && w(f, 1514) == 1514 && w(f, 70000) == -EMSGSIZE);
    /* From an address that is not the guest's: gone, and nobody hears it. The line, again, is no frame of its either. */
    g_in_len = 0;
    f[11]++;
    EXPECT(w(f, 60) == 60 && g_in_len == 0);
    f[11]--;
    EXPECT(say("br1 52:54:00:12:34:56") == 21 && g_in_len == 0 && strcmp(g_on, "br0") == 0);
    /* The other way. */
    EXPECT(g_ops->read_file(NULL, &g_file, 0, got, sizeof(got)) == -EINTR && g_waits == 1);
    EXPECT(g_ops->set_nonblock(NULL, &g_file, 1) == 0 && g_ops->read_file(NULL, &g_file, 0, got, sizeof(got)) == 0);
    g_tap.queued = 1;
    EXPECT(g_ops->ready(NULL, &g_file) == (COSMO_IO_READABLE | COSMO_IO_WRITABLE) && g_ops->poll_wq(NULL, &g_file, COSMO_IO_READABLE) == &g_wq);
    EXPECT(g_ops->read_file(NULL, &g_file, 0, got, sizeof(got)) == 60 && memcmp(got, g_bytes, 60) == 0);
    g_tap.queued = 1;
    EXPECT(g_ops->read_file(NULL, &g_file, 0, got, 59) == -EMSGSIZE);
    /* A handle outlives neither the privilege nor the bridge. */
    g_privs = PRIV_NET;
    EXPECT(w(f, 60) == -EPERM && g_ops->read_file(NULL, &g_file, 0, got, sizeof(got)) == -EPERM);
    g_privs = PRIV_NET | PRIV_DEVICE;
    g_tap.nif.port = 0;
    g_in_len = 0;
    EXPECT(w(f, 60) == -ENETUNREACH && g_in_len == 0);
    g_ops->release(NULL, &g_file);
    EXPECT(g_live == 0 && !g_made);
}

static void test_refusals(void)
{
    static const char line[] = "eth0 52:54:00:12:34:56";
    begin();
    g_net = 3;
    EXPECT(g_ops->open(NULL, &g_file) == -EPERM);
    g_net = 0;
    g_no_memory = true;
    EXPECT(g_ops->open(NULL, &g_file) == -ENOMEM);
    g_ops->release(NULL, &g_file);
    g_no_memory = false;
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    g_net = 3;   /* handed to somebody of another network */
    EXPECT(say(line) == -EPERM && !g_made);
    g_net = 0;
    g_privs = PRIV_DEVICE;
    EXPECT(say(line) == -EPERM && !g_made);
    g_privs |= PRIV_NET;
    g_tap_fails = true;
    EXPECT(say(line) == -ENOMEM);
    g_tap_fails = false;
    g_attach_rc = -EOPNOTSUPP;
    EXPECT(say(line) == -EOPNOTSUPP && !g_made);
    g_attach_rc = 0;
    EXPECT(say(line) == (ssize_t)strlen(line) && g_made);   /* it may be asked for again */
    g_ops->release(NULL, &g_file);
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    g_ops->release(NULL, &g_file);   /* one that was never used */
    EXPECT(g_live == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "the line", test_line },
        { "frames", test_frames },
        { "refusals", test_refusals },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
