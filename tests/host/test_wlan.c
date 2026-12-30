/*
 * test_wlan.c - Wi-Fi's own half (kernel-services/network/wlan.cee and wlanparse.cee) on the host: an adapter's coming
 * and going, a scan from its command to its end, and the networks that beacons and probe responses announce, as
 * /dev/net/wlan tells them. The driver here is three functions that record what they are asked; the frames are built
 * the way access points send them, element by element (IEEE 802.11-2020, 9.3.3.2 and 9.4.2).
 *
 * Time passes only where the test says so (g_now), and a program that waits for a scan's end runs `g_while_waiting`
 * instead of sleeping: what the chip would do meanwhile.
 */

#include "harness.h"

#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/thread.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <kernel/wlan.h>
#include <kernel/net/wlanparse.h>

#include "wpa_vectors.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* ---- the kernel under it ---- */

static long g_live;
static bool g_no_memory;
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_no_memory)
        return NULL;
    g_live++;
    return calloc(1, size);
}
void kfree(void *p) { g_live -= p != NULL; free(p); }
void mutex_init(struct mutex *m, const char *name) { (void)name; m->owner = NULL; }
void mutex_lock(struct mutex *m) { EXPECT(m->owner == NULL); m->owner = (void *)1; }
void mutex_unlock(struct mutex *m) { EXPECT(m->owner != NULL); m->owner = NULL; }

static uint64_t g_now = 1000000000ull;
uint64_t clock_now_ns(void) { return g_now; }
#define SECOND 1000000000ull

static struct netif *g_nifs[4];
static unsigned g_registered, g_unregistered;
static int g_register_rc;
int netif_register(struct netif *nif)
{
    if (g_register_rc != 0)
        return g_register_rc;
    EXPECT(g_registered < 4);
    g_nifs[g_registered++] = nif;
    return 0;
}
/* The interface is set up once, when it is made, and by nothing else here. */
static unsigned g_set_up;
void netif_set_up(struct netif *nif, bool up)
{
    EXPECT(g_registered > 0 && nif == g_nifs[g_registered - 1] && up);
    g_set_up++;
}
void netif_unregister(struct netif *nif)
{
    bool known = false;
    for (unsigned i = 0; i < g_registered; i++)
        known |= g_nifs[i] == nif;
    EXPECT(known);
    g_unregistered++;
}
/* The creator's reference is the last one here: the interface's release runs. */
void kobject_put(struct kobject *obj)
{
    struct netif *nif = (struct netif *)obj;
    nif->ops->release(nif);
}
static unsigned g_freed;
void m_freem(struct mbuf *m) { (void)m; g_freed++; }
static unsigned g_held;
void kobject_get(struct kobject *obj) { (void)obj; g_held++; }

/* The station (wlansta.cee, which test_wlansta.c runs for real) is here what records what the layer asks of it. */
static struct wlan_bss g_join_bss;
static uint8_t g_join_mac[6], g_join_pmk[32];
static bool g_join_open;
static unsigned g_joins, g_leaves, g_gone, g_sta_inits, g_sta_frames;
static int g_join_rc, g_settled;
static const char *g_link = "";
int wlan_sta_init(void) { g_sta_inits++; return 0; }
int wlan_sta_join(uint32_t index, const struct wlan_bss *bss, const uint8_t *mac, const uint8_t *pmk)
{
    EXPECT(index == 0);
    g_join_bss = *bss;
    memcpy(g_join_mac, mac, 6);
    g_join_open = pmk == NULL;
    if (pmk != NULL)
        memcpy(g_join_pmk, pmk, 32);
    g_joins++;
    return g_join_rc;
}
void wlan_sta_leave(uint32_t index) { EXPECT(index == 0); g_leaves++; }
void wlan_sta_gone(uint32_t index) { (void)index; g_gone++; }
int wlan_sta_settled(uint32_t index) { (void)index; return g_settled; }
size_t wlan_sta_report(uint32_t index, uint8_t *buf, size_t max)
{
    size_t n = index == 0 ? strlen(g_link) : 0;
    EXPECT(max == 200);
    memcpy(buf, g_link, n);
    return n;
}
void wlan_sta_input(uint32_t index, const uint8_t *frame, uint32_t len, int32_t rssi)
{
    (void)index, (void)frame, (void)len, (void)rssi;
    g_sta_frames++;
}
int wlan_sta_output(uint32_t index, struct mbuf *m) { (void)index; m_freem(m); return -ENETUNREACH; }

/* Who calls: a thread that waits unless its file says otherwise. */
static struct thread g_me;
static struct percpu g_percpu = { .current = &g_me };
struct percpu *arch_percpu_get(void) { return &g_percpu; }
static bool g_nonblock;
bool file_nonblocking(const struct file *f) { (void)f; return g_nonblock; }
static const struct chrdev_ops *g_ops;
static int g_mkchr_rc;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(strcmp(path, "/dev/net/wlan") == 0 && mode == 0600 && priv == NULL);
    EXPECT(ops->open_priv == PRIV_NET && ops->rewinds);
    g_ops = ops;
    *out = NULL;
    return g_mkchr_rc;
}

static unsigned g_inits, g_wakes, g_waits;
static int g_wait_rc;
static void (*g_while_waiting)(void);
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; g_inits++; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { (void)wq; EXPECT(g_inits == 1); g_wakes++; return 0; }
int wait_floor_until_killable_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    (void)wq;
    EXPECT(ns == 20 * SECOND || ns == 12 * SECOND);   /* a scan's end, or a joining's */
    EXPECT(harness_locks_held() == 0);   /* nobody sleeps with the adapters' lock */
    g_waits++;
    if (cond(arg))
        return 0;
    if (g_while_waiting != NULL)
        g_while_waiting();
    if (cond(arg))
        return 0;
    if (g_wait_rc == -ETIMEDOUT)
        g_now += ns;
    return g_wait_rc;
}

/* ---- the driver ---- */

static struct wlan_scan g_asked;
static unsigned g_scans;
static void *g_scan_arg;
static int g_scan_rc;
static bool g_done_inside;   /* the chip was through before the driver's function returned */
static int g_dev = -1;
static int drv_scan(void *arg, const struct wlan_scan *req)
{
    g_scan_arg = arg;
    g_asked = *req;
    g_scans++;
    if (g_scan_rc == 0 && g_done_inside)
        wlan_scan_done((uint32_t)g_dev, req->id, 0);
    return g_scan_rc;
}
static int drv_join(void *arg, const struct wlan_join *req) { (void)arg, (void)req; return 0; }
static int drv_assoc(void *arg, const struct wlan_assoc *req) { (void)arg, (void)req; return 0; }
static void drv_leave(void *arg) { (void)arg; }
static int drv_tx(void *arg, const uint8_t *frame, uint32_t len) { (void)arg, (void)frame, (void)len; return 0; }
static const struct wlan_ops g_drv = { .scan = drv_scan, .join = drv_join, .assoc = drv_assoc, .leave = drv_leave, .tx = drv_tx };
static const uint8_t g_mac[6] = { 0x3c, 0xa9, 0xf4, 0x00, 0x11, 0x22 };
static int g_cookie;

/* ---- frames ---- */

static uint8_t g_frame[600];
static size_t g_len;

static void put(const void *bytes, size_t n)
{
    memcpy(g_frame + g_len, bytes, n);
    g_len += n;
}
static void ie(uint8_t id, const void *body, size_t n)
{
    uint8_t head[2] = { id, (uint8_t)n };
    put(head, 2);
    put(body, n);
}
/* A beacon (or, with `probe`, a probe response) of the access point whose address ends in `ap`: the header, the
 * timestamp, an interval of 100 and `capability`. The elements follow. */
static void frame_begin(bool probe, uint8_t ap, uint16_t capability)
{
    static const uint8_t all[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t bssid[6] = { 0x00, 0x1d, 0x7e, 0xaa, 0xbb, ap };
    uint8_t fixed[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 100, 0, (uint8_t)capability, (uint8_t)(capability >> 8) };
    uint8_t fc[4] = { probe ? 0x50 : 0x80, 0, 0, 0 };
    uint8_t seq[2] = { 0x10, 0x00 };
    g_len = 0;
    put(fc, 4);
    put(probe ? g_mac : all, 6);
    put(bssid, 6);
    put(bssid, 6);
    put(seq, 2);
    put(fixed, 12);
}
static void ie_ssid(const char *name) { ie(0, name, strlen(name)); }
static void ie_rates(void)
{
    static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const uint8_t more[4] = { 0x30, 0x48, 0x60, 0x6c };
    ie(1, rates, 8);
    ie(50, more, 4);
}
static void ie_channel(uint8_t channel) { ie(3, &channel, 1); }

#define CCMP 4
#define TKIP 2
#define AKM_8021X 1
#define AKM_PSK 2
#define AKM_PSK256 6
#define AKM_SAE 8
/* An RSN element: one group cipher, the pairwise ciphers and the key managements as lists of suite numbers that end
 * with 0, and the capabilities. */
static size_t rsn_body(uint8_t *b, uint8_t group, const uint8_t *pairwise, const uint8_t *akm, uint16_t caps)
{
    size_t n = 0, count;
    b[n++] = 1, b[n++] = 0;
    b[n++] = 0x00, b[n++] = 0x0f, b[n++] = 0xac, b[n++] = group;
    for (count = 0; pairwise[count] != 0; count++)
        ;
    b[n++] = (uint8_t)count, b[n++] = 0;
    for (size_t i = 0; i < count; i++)
        b[n++] = 0x00, b[n++] = 0x0f, b[n++] = 0xac, b[n++] = pairwise[i];
    for (count = 0; akm[count] != 0; count++)
        ;
    b[n++] = (uint8_t)count, b[n++] = 0;
    for (size_t i = 0; i < count; i++)
        b[n++] = 0x00, b[n++] = 0x0f, b[n++] = 0xac, b[n++] = akm[i];
    b[n++] = (uint8_t)caps, b[n++] = (uint8_t)(caps >> 8);
    return n;
}
static void ie_rsn(uint8_t group, const uint8_t *pairwise, const uint8_t *akm, uint16_t caps)
{
    uint8_t b[96];
    ie(48, b, rsn_body(b, group, pairwise, akm, caps));
}
static void ie_wpa1(void)
{
    static const uint8_t wpa[] = { 0x00, 0x50, 0xf2, 0x01, 0x01, 0x00, 0x00, 0x50, 0xf2, 0x02, 0x01, 0x00,
                                   0x00, 0x50, 0xf2, 0x02, 0x01, 0x00, 0x00, 0x50, 0xf2, 0x02 };
    ie(221, wpa, sizeof(wpa));
}
#define CAP_ESS 0x0001
#define CAP_IBSS 0x0002
#define CAP_PRIVACY 0x0010

static void hear_on(int dev, uint8_t channel, int rssi) { wlan_rx((uint32_t)dev, g_frame, (uint32_t)g_len, channel, rssi); }
static void hear(uint8_t channel, int rssi) { hear_on(g_dev, channel, rssi); }

/* A home network as most are: WPA2 with a passphrase, CCMP, on `channel`. */
static void home(uint8_t ap, const char *name, uint8_t channel)
{
    static const uint8_t ccmp[] = { CCMP, 0 }, psk[] = { AKM_PSK, 0 };
    frame_begin(false, ap, CAP_ESS | CAP_PRIVACY);
    ie_ssid(name);
    ie_rates();
    ie_channel(channel);
    ie_rsn(CCMP, ccmp, psk, 0);
}

/* ---- /dev/net/wlan ---- */

static struct file g_file;
static char g_text[8192];
static const char *state(void)
{
    ssize_t n = g_ops->read_file(NULL, &g_file, 0, g_text, sizeof(g_text) - 1);
    EXPECT(n >= 0);
    g_text[n < 0 ? 0 : n] = '\0';
    /* After the state, its end: the next read gives nothing, and the one after that the state again. */
    EXPECT(g_ops->read_file(NULL, &g_file, 0, g_text + sizeof(g_text) - 1, 1) == 0);
    return g_text;
}
static ssize_t say(const char *line) { return g_ops->write_file(NULL, &g_file, 0, line, strlen(line)); }
/* The line of the state that begins with `start`, without its end of line, or "" when there is none. */
static const char *line_of(const char *start)
{
    static char line[256];
    const char *at = state();
    size_t n = strlen(start);
    line[0] = '\0';
    while (*at != '\0') {
        const char *end = strchr(at, '\n');
        EXPECT(end != NULL);
        if (end == NULL)
            break;
        if (strncmp(at, start, n) == 0) {
            snprintf(line, sizeof(line), "%.*s", (int)(end - at), at);
            break;
        }
        at = end + 1;
    }
    return line;
}
static unsigned lines(void)
{
    unsigned n = 0;
    for (const char *at = state(); *at != '\0'; at++)
        n += *at == '\n';
    return n;
}
#define AP "bss 00:1d:7e:aa:bb:"

static bool g_begun;
static void begin(void)
{
    if (!g_begun) {
        EXPECT(wlan_dev_init() == 0 && g_ops != NULL);
        g_begun = true;
    }
    g_nonblock = true;
    g_scan_rc = 0;
    g_done_inside = false;
    g_while_waiting = NULL;
    g_wait_rc = 0;
    g_register_rc = 0;
    g_registered = g_unregistered = g_set_up = 0;
    g_dev = wlan_register(&g_cookie, &g_drv, g_mac);
    EXPECT(g_dev == 0);
}
static void end(void)
{
    long live = g_live;
    wlan_unregister((uint32_t)g_dev);
    EXPECT(g_unregistered == g_registered && g_live == live - 1);
    EXPECT(strcmp(state(), "") == 0);
    EXPECT(harness_locks_held() == 0);
    g_dev = -1;
    g_now += 1000 * SECOND;   /* the next test's networks are not this one's */
}

/* ---- the tests ---- */

static void test_none(void)
{
    EXPECT(wlan_dev_init() == 0 && g_ops != NULL);
    g_begun = true;
    g_nonblock = true;
    EXPECT(strcmp(state(), "") == 0);
    EXPECT(say("scan") == -ENODEV && say("scan wlan0\n") == -ENODEV && say("scan wlan1") == -ENODEV);
    EXPECT(g_scans == 0);
    /* What the driver of an adapter that is gone still says is dropped. */
    home(1, "Home", 6);
    hear_on(0, 6, -50);
    hear_on(1, 6, -50);
    hear_on(7, 6, -50);
    wlan_scan_done(0, 1, 0);
    wlan_scan_done(9, 1, 0);
    wlan_unregister(0);
    wlan_unregister(9);
    EXPECT(strcmp(state(), "") == 0 && g_live == 0);
    g_mkchr_rc = -ENOMEM;
    EXPECT(wlan_dev_init() == -ENOMEM);
    g_mkchr_rc = 0;
}

static void test_adapter(void)
{
    begin();
    struct netif *nif = g_nifs[0];
    EXPECT(g_registered == 1 && strcmp(nif->name, "wlan0") == 0 && memcmp(nif->mac, g_mac, 6) == 0);
    /* Set up when it is made, as a cable's driver sets its own: the link a join brings then finds it dormant, and
     * its address is asked for. Left down, a joined network had no address until an ifconfig and another join. */
    EXPECT(g_set_up == 1);
    EXPECT(nif->mtu == 1500 && nif->flags == (NETIF_AUTOCONF | NETIF_NOCARRIER));
    EXPECT(strcmp(state(), "wlan0 3c:a9:f4:00:11:22 idle scans=0 error=0\n") == 0);
    /* Nothing is joined: there is nowhere to send, and the packet is not kept. */
    struct mbuf m = { 0 };
    EXPECT(nif->ops->transmit(nif, &m) == -ENETUNREACH && g_freed == 1);

    /* A second adapter is wlan1; a third has no place. */
    static const uint8_t other[6] = { 0x02, 0, 0, 0, 0, 9 };
    int second = wlan_register(&g_cookie, &g_drv, other);
    EXPECT(second == 1 && strcmp(g_nifs[1]->name, "wlan1") == 0 && lines() == 2);
    EXPECT(strcmp(line_of("wlan1"), "wlan1 02:00:00:00:00:09 idle scans=0 error=0") == 0);
    long live = g_live;
    EXPECT(wlan_register(&g_cookie, &g_drv, other) == -ENOSPC && g_live == live && g_registered == 2);
    /* Each scans by its name, the first without one. */
    EXPECT(say("scan wlan1") == 10 && g_scans == 1);
    EXPECT(strstr(line_of("wlan1"), " scanning ") != NULL && strstr(line_of("wlan0"), " idle ") != NULL);
    wlan_scan_done(1, g_asked.id, 0);
    EXPECT(say("scan") == 4 && g_scans == 2 && strstr(line_of("wlan0"), " scanning ") != NULL);
    wlan_scan_done(0, g_asked.id, 0);
    /* The first goes; the second keeps its name and its place, and the first's place is free again. */
    wlan_unregister(0);
    EXPECT(lines() == 1 && strstr(state(), "wlan1 02:") == state() && g_live == live - 1);
    EXPECT(say("scan") == 4 && g_scans == 3);   /* without a name: the first there is */
    wlan_scan_done(1, g_asked.id, 0);
    EXPECT(say("scan wlan0") == -ENODEV);
    EXPECT(wlan_register(&g_cookie, &g_drv, g_mac) == 0 && lines() == 2);
    wlan_unregister(1);

    /* An interface that the stack refuses, and no memory for one: the errno, and nothing is left. */
    wlan_unregister(0);
    live = g_live;
    g_register_rc = -EEXIST;
    EXPECT(wlan_register(&g_cookie, &g_drv, g_mac) == -EEXIST && g_live == live);
    g_register_rc = 0;
    g_no_memory = true;
    EXPECT(wlan_register(&g_cookie, &g_drv, g_mac) == -ENOMEM && g_live == live);
    g_no_memory = false;
    EXPECT(strcmp(state(), "") == 0 && harness_locks_held() == 0);
    g_now += 1000 * SECOND;
}

/* A chip that tells its address only once its firmware runs: the adapter first, its interface with the address. */
static void test_late_address(void)
{
    static const uint8_t none[6] = { 0 };
    long live = g_live;
    if (!g_begun) {
        EXPECT(wlan_dev_init() == 0 && g_ops != NULL);
        g_begun = true;
    }
    g_nonblock = true;
    g_scan_rc = 0;
    g_done_inside = false;
    g_while_waiting = NULL;
    g_register_rc = 0;
    g_registered = g_unregistered = g_set_up = 0;
    EXPECT(wlan_address(0, g_mac) == -ENODEV);
    EXPECT(wlan_register(&g_cookie, &g_drv, none) == 0 && g_registered == 0 && g_live == live);
    EXPECT(strcmp(state(), "wlan0 - idle scans=0 error=0\n") == 0);
    EXPECT(wlan_address(0, none) == -EINVAL && wlan_address(1, g_mac) == -ENODEV && wlan_address(7, g_mac) == -ENODEV);
    /* It scans before it has an interface: that is when its driver starts the chip and learns the address. */
    unsigned scans = g_scans;
    EXPECT(say("scan") == 4 && g_scans == scans + 1);
    home(1, "Home", 6);
    hear(6, -50);
    wlan_scan_done(0, g_asked.id, 0);
    EXPECT(lines() == 2 && strcmp(line_of("wlan0"), "wlan0 - idle scans=1 error=0") == 0);
    /* An interface the stack refuses, or no memory: the errno, the adapter stays as it was, and it may ask again. */
    g_register_rc = -EEXIST;
    EXPECT(wlan_address(0, g_mac) == -EEXIST && g_live == live);
    g_register_rc = 0;
    g_no_memory = true;
    EXPECT(wlan_address(0, g_mac) == -ENOMEM && g_live == live && g_registered == 0);
    g_no_memory = false;
    EXPECT(g_set_up == 0);
    EXPECT(wlan_address(0, g_mac) == 0 && g_registered == 1 && g_live == live + 1);
    EXPECT(g_set_up == 1); /* made late, and set up then */
    struct netif *nif = g_nifs[0];
    EXPECT(strcmp(nif->name, "wlan0") == 0 && memcmp(nif->mac, g_mac, 6) == 0);
    EXPECT(nif->mtu == 1500 && nif->flags == (NETIF_AUTOCONF | NETIF_NOCARRIER));
    EXPECT(strcmp(line_of("wlan0"), "wlan0 3c:a9:f4:00:11:22 idle scans=1 error=0") == 0 && lines() == 2);
    /* Once is all. */
    EXPECT(wlan_address(0, g_mac) == -EEXIST && g_registered == 1);
    wlan_unregister(0);
    EXPECT(g_unregistered == 1 && g_live == live && strcmp(state(), "") == 0);
    /* One that goes before it had an address had no interface to take away. */
    EXPECT(wlan_register(&g_cookie, &g_drv, none) == 0);
    wlan_unregister(0);
    EXPECT(g_unregistered == 1 && g_registered == 1 && g_live == live && harness_locks_held() == 0);
    g_now += 1000 * SECOND;
}

/* What a chip that asks by itself is given to send after the frame's header and the network's name. */
static void test_probe(void)
{
    static const uint8_t low[16] = { 1, 8, 2, 4, 11, 22, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
    static const uint8_t high[10] = { 1, 8, 12, 18, 24, 36, 48, 72, 96, 108 };
    begin();
    memset(&g_asked, 0xee, sizeof(g_asked));
    EXPECT(say("scan") == 4);
    EXPECT(g_asked.ssid_len == 0 && g_asked.low_len == 16 && memcmp(g_asked.low, low, 16) == 0);
    EXPECT(g_asked.high_len == 10 && memcmp(g_asked.high, high, 10) == 0);
    for (unsigned i = 16; i < sizeof(g_asked.low); i++)
        EXPECT(g_asked.low[i] == 0);
    for (unsigned i = 10; i < sizeof(g_asked.high); i++)
        EXPECT(g_asked.high[i] == 0);
    wlan_scan_done(0, g_asked.id, 0);
    end();
}

static void test_commands(void)
{
    begin();
    EXPECT(say("") == -EINVAL && say("\n") == -EINVAL && say("scam") == -EINVAL && say("scanner") == -EINVAL);
    EXPECT(say("scan wlan2") == -EINVAL && say("scan wlan") == -EINVAL && say("scan wlan00") == -EINVAL);
    EXPECT(say("scan eth0") == -EINVAL && say("scan wlan0 now") == -EINVAL && say("join wlan0") == -EINVAL);
    EXPECT(say("leave wlan2") == -EINVAL && say("leave now") == -EINVAL && say("leave wlan0 now") == -EINVAL);
    char many[300];
    memset(many, ' ', sizeof(many));
    memcpy(many, "scan", 4);
    many[257] = '\0';
    EXPECT(say(many) == -EINVAL);
    unsigned before = g_scans;
    many[256] = '\0';
    EXPECT(say(many) == 256 && g_scans == before + 1);   /* spaces and an end of line are no words */
    wlan_scan_done(0, g_asked.id, 0);
    EXPECT(say("  scan\twlan0\r\n") == 14 && g_scans == before + 2);
    wlan_scan_done(0, g_asked.id, 0);
    end();
}

static unsigned g_heard_while;
static void chip_scans(void)
{
    home(1, "Home", 6);
    hear(6, -48);
    home(2, "Cafe", 11);
    hear(11, -80);
    g_heard_while++;
    wlan_scan_done((uint32_t)g_dev, g_asked.id, 0);
}
static void chip_fails(void) { wlan_scan_done((uint32_t)g_dev, g_asked.id, -EIO); }
/* The scan fails in the chip, and before the program that waits for it runs again, another program begins the
 * next scan. */
static void chip_fails_and_another_scans(void)
{
    chip_fails();
    g_nonblock = true;
    EXPECT(say("scan") == 4);
    g_nonblock = false;
}
/* A frame is heard, and a scan begun, at a later time than the reader of the state holds: the clock of another
 * CPU, or a `now` read before the adapters' lock was had. */
static void clock_back(void) { g_now -= 3 * SECOND; }
static void adapter_pulled(void)
{
    long live = g_live;
    wlan_unregister((uint32_t)g_dev);
    EXPECT(g_live == live - 1);
}

static void test_scan(void)
{
    begin();
    unsigned scans = g_scans, wakes = g_wakes;
    /* A program that does not wait: the driver is asked, for any network, and the scan runs. */
    EXPECT(say("scan") == 4 && g_scans == scans + 1 && g_scan_arg == &g_cookie);
    EXPECT(g_asked.id != 0 && g_asked.ssid_len == 0);
    uint32_t first = g_asked.id;
    EXPECT(strcmp(state(), "wlan0 3c:a9:f4:00:11:22 scanning scans=0 error=0\n") == 0);
    EXPECT(say("scan") == -EBUSY && g_scans == scans + 1);
    home(1, "Home", 6);
    hear(6, -48);
    EXPECT(lines() == 2);
    /* A reader whose clock is behind the frame's and the scan's: no time has passed, and nothing worse. */
    clock_back();
    EXPECT(lines() == 2 && strstr(state(), " join 0 ") != NULL && say("scan") == -EBUSY);
    g_now += 3 * SECOND;
    /* The end of another scan than this one is nobody's. */
    wlan_scan_done(0, first + 1, 0);
    wlan_scan_done(0, first - 1, -EIO);
    EXPECT(strstr(state(), " scanning scans=0 error=0\n") != NULL && g_wakes == wakes);
    wlan_scan_done(0, first, 0);
    EXPECT(strstr(state(), " idle scans=1 error=0\n") != NULL && g_wakes == wakes + 1);
    wlan_scan_done(0, first, -EIO);   /* and it ends once */
    EXPECT(strstr(state(), " idle scans=1 error=0\n") != NULL && g_wakes == wakes + 1);

    /* The next one has another id. A driver that cannot scan says why, and no scan runs. */
    g_scan_rc = -ENOENT;   /* the firmware's file is not there */
    EXPECT(say("scan") == -ENOENT && g_asked.id != first);
    EXPECT(strstr(state(), " idle scans=2 error=-2\n") != NULL);
    g_scan_rc = 0;
    /* A chip that is through before its driver's function returns. */
    g_done_inside = true;
    EXPECT(say("scan") == 4 && strstr(state(), " idle scans=3 error=0\n") != NULL);
    g_done_inside = false;

    /* A program that waits: it returns when the chip is through, and has what was heard meanwhile. */
    g_nonblock = false;
    unsigned waits = g_waits;
    g_while_waiting = chip_scans;
    EXPECT(say("scan\n") == 5 && g_waits == waits + 1 && g_heard_while == 1);
    EXPECT(strstr(state(), " idle scans=4 error=0\n") != NULL && lines() == 3);
    /* A scan that failed in the chip: the program is told. */
    g_while_waiting = chip_fails;
    EXPECT(say("scan") == -EIO && strstr(state(), " idle scans=5 error=-5\n") != NULL);
    /* And is told of its own scan though another program has begun the next one by the time it runs again. */
    g_while_waiting = chip_fails_and_another_scans;
    EXPECT(say("scan") == -EIO && strstr(state(), " scanning scans=6 error=-5\n") != NULL);
    wlan_scan_done(0, g_asked.id, 0);
    EXPECT(strstr(state(), " idle scans=7 error=0\n") != NULL);
    /* A chip that never says it is through: after twenty seconds the scan is over. */
    g_while_waiting = NULL;
    g_wait_rc = -ETIMEDOUT;
    EXPECT(say("scan") == -ETIMEDOUT && strstr(state(), " idle scans=8 error=-110\n") != NULL);
    uint32_t late = g_asked.id;
    EXPECT(say("scan") == -ETIMEDOUT && strstr(state(), " idle scans=9 error=-110\n") != NULL);
    wlan_scan_done(0, late, 0);   /* what it says now is too late */
    EXPECT(strstr(state(), " idle scans=9 error=-110\n") != NULL);
    /* A signal ends the wait and not the scan. */
    g_wait_rc = -EINTR;
    EXPECT(say("scan") == -EINTR && strstr(state(), " scanning scans=9 error=-110\n") != NULL);
    wlan_scan_done(0, g_asked.id, 0);
    EXPECT(strstr(state(), " idle scans=10 error=0\n") != NULL);

    /* A program that did not wait, and a chip that never ends: the state says so after twenty seconds, and the next
     * scan begins. */
    g_nonblock = true;
    EXPECT(say("scan") == 4);
    g_now += 19 * SECOND;
    EXPECT(strstr(state(), " scanning scans=10 ") != NULL && say("scan") == -EBUSY);
    g_now += 2 * SECOND;
    EXPECT(strstr(state(), " idle scans=11 error=-110\n") != NULL);
    EXPECT(say("scan") == 4);
    g_now += 21 * SECOND;
    scans = g_scans;
    EXPECT(say("scan") == 4 && g_scans == scans + 1);   /* without a look at the state between */
    wlan_scan_done(0, g_asked.id, 0);
    EXPECT(strstr(state(), " idle scans=13 error=0\n") != NULL);

    /* The adapter is taken away while a program waits: the program is told, and nothing of the adapter is left. */
    g_nonblock = false;
    g_wait_rc = 0;
    g_while_waiting = adapter_pulled;
    EXPECT(say("scan") == -ENODEV && strcmp(state(), "") == 0);
    g_while_waiting = NULL;
    EXPECT(g_unregistered == 1 && harness_locks_held() == 0);
    g_dev = -1;
    g_now += 1000 * SECOND;
}

/* One network of each kind, and what a person is told of it. */
static void test_security(void)
{
    static const uint8_t ccmp[] = { CCMP, 0 }, tkip[] = { TKIP, 0 }, both[] = { CCMP, TKIP, 0 };
    static const uint8_t psk[] = { AKM_PSK, 0 }, sae[] = { AKM_SAE, 0 }, either[] = { AKM_PSK, AKM_SAE, 0 };
    static const uint8_t eap[] = { AKM_8021X, 0 }, psk256[] = { AKM_PSK256, 0 }, odd[] = { 18, 0 };
    begin();
    frame_begin(false, 0x01, CAP_ESS);
    ie_ssid("Open"), ie_rates(), ie_channel(1);
    hear(1, -40);
    EXPECT(strcmp(line_of(AP "01"), AP "01 1 -40 open join 0 4f70656e") == 0);

    frame_begin(false, 0x02, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Old"), ie_rates(), ie_channel(2);
    hear(2, -41);
    EXPECT(strcmp(line_of(AP "02"), AP "02 2 -41 wep nojoin 0 4f6c64") == 0);

    frame_begin(false, 0x03, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Tkip"), ie_rates(), ie_channel(3), ie_wpa1();
    hear(3, -42);
    EXPECT(strcmp(line_of(AP "03"), AP "03 3 -42 wpa nojoin 0 546b6970") == 0);

    home(0x04, "Home", 36);
    hear(36, -43);
    EXPECT(strcmp(line_of(AP "04"), AP "04 36 -43 wpa2 join 0 486f6d65") == 0);

    /* WPA and WPA2 at once, everybody's frames with TKIP: WPA2 by name, and not joined without TKIP. */
    frame_begin(false, 0x05, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Mixed"), ie_rates(), ie_channel(5), ie_wpa1(), ie_rsn(TKIP, both, psk, 0);
    hear(5, -44);
    EXPECT(strcmp(line_of(AP "05"), AP "05 5 -44 wpa2 nojoin 0 4d69786564") == 0);
    /* The pair's own cipher TKIP alone. */
    frame_begin(false, 0x06, CAP_ESS | CAP_PRIVACY);
    ie_ssid("T"), ie_channel(6), ie_rsn(TKIP, tkip, psk, 0);
    hear(6, -45);
    EXPECT(strcmp(line_of(AP "06"), AP "06 6 -45 wpa2 nojoin 0 54") == 0);

    /* WPA2 or WPA3: joined as WPA2, protected management frames offered (bit 7) and not required. */
    frame_begin(false, 0x07, CAP_ESS | CAP_PRIVACY);
    ie_ssid("New"), ie_channel(7), ie_rsn(CCMP, ccmp, either, 0x0080);
    hear(7, -46);
    EXPECT(strcmp(line_of(AP "07"), AP "07 7 -46 wpa2/wpa3 join 0 4e6577") == 0);
    /* Required (bit 6): not this version. */
    frame_begin(false, 0x08, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Pmf"), ie_channel(8), ie_rsn(CCMP, ccmp, psk, 0x00c0);
    hear(8, -47);
    EXPECT(strcmp(line_of(AP "08"), AP "08 8 -47 wpa2 nojoin 0 506d66") == 0);

    frame_begin(false, 0x09, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Sae"), ie_channel(9), ie_rsn(CCMP, ccmp, sae, 0x00c0);
    hear(9, -48);
    EXPECT(strcmp(line_of(AP "09"), AP "09 9 -48 wpa3 nojoin 0 536165") == 0);

    frame_begin(false, 0x0a, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Work"), ie_channel(10), ie_rsn(CCMP, ccmp, eap, 0);
    hear(10, -49);
    EXPECT(strcmp(line_of(AP "0a"), AP "0a 10 -49 enterprise nojoin 0 576f726b") == 0);

    frame_begin(false, 0x0b, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Sha"), ie_channel(11), ie_rsn(CCMP, ccmp, psk256, 0);
    hear(11, -50);
    EXPECT(strcmp(line_of(AP "0b"), AP "0b 11 -50 wpa2 nojoin 0 536861") == 0);

    frame_begin(false, 0x0c, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Odd"), ie_channel(12), ie_rsn(CCMP, ccmp, odd, 0);
    hear(12, -51);
    EXPECT(strcmp(line_of(AP "0c"), AP "0c 12 -51 other nojoin 0 4f6464") == 0);

    /* An RSN element of a version that does not exist, and one whose list is longer than itself: listed, as something
     * else. */
    uint8_t b[64];
    size_t n = rsn_body(b, CCMP, ccmp, psk, 0);
    b[0] = 2;
    frame_begin(false, 0x0d, CAP_ESS | CAP_PRIVACY);
    ie_ssid("V2"), ie_channel(13), ie(48, b, n);
    hear(13, -52);
    EXPECT(strcmp(line_of(AP "0d"), AP "0d 13 -52 other nojoin 0 5632") == 0);
    b[0] = 1;
    b[6] = 4;   /* four pairwise ciphers, where the element has room for three */
    frame_begin(false, 0x0e, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Cut"), ie_channel(14), ie(48, b, n);
    hear(14, -53);
    EXPECT(strcmp(line_of(AP "0e"), AP "0e 14 -53 other nojoin 0 437574") == 0);

    /* An RSN element that ends after its version, or after its group cipher, means the standard's defaults: CCMP and
     * 802.1X. One that ends inside a field is malformed. */
    n = rsn_body(b, CCMP, ccmp, psk, 0);
    frame_begin(false, 0x0f, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Short"), ie_channel(1), ie(48, b, 2);
    hear(1, -54);
    EXPECT(strcmp(line_of(AP "0f"), AP "0f 1 -54 enterprise nojoin 0 53686f7274") == 0);
    frame_begin(false, 0x10, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Group"), ie_channel(1), ie(48, b, 6);
    hear(1, -55);
    EXPECT(strstr(line_of(AP "10"), " enterprise nojoin ") != NULL);
    frame_begin(false, 0x11, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Half"), ie_channel(1), ie(48, b, 4);
    hear(1, -56);
    EXPECT(strstr(line_of(AP "11"), " other nojoin ") != NULL);
    /* Without its capabilities: they are zero, and it is joined. */
    frame_begin(false, 0x12, CAP_ESS | CAP_PRIVACY);
    ie_ssid("NoCaps"), ie_channel(1), ie(48, b, n - 2);
    hear(1, -57);
    EXPECT(strstr(line_of(AP "12"), " wpa2 join ") != NULL);
    /* With what follows them, which a station with a passphrase does not read. */
    memset(b + n, 0, 6);
    frame_begin(false, 0x13, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Pmkids"), ie_channel(1), ie(48, b, n + 6);
    hear(1, -58);
    EXPECT(strstr(line_of(AP "13"), " wpa2 join ") != NULL);
    /* Of two RSN elements the first counts. */
    frame_begin(false, 0x14, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Twice"), ie_channel(1), ie_rsn(CCMP, ccmp, eap, 0), ie_rsn(CCMP, ccmp, psk, 0);
    hear(1, -59);
    EXPECT(strstr(line_of(AP "14"), " enterprise nojoin ") != NULL);
    /* Stations among themselves are listed and not joined. */
    frame_begin(false, 0x15, CAP_IBSS);
    ie_ssid("Adhoc"), ie_channel(1);
    hear(1, -60);
    EXPECT(strstr(line_of(AP "15"), " open nojoin ") != NULL);
    EXPECT(lines() == 22);
    end();
}

/* The struct itself, for the fields the state does not print. */
static void test_fields(void)
{
    struct wlan_bss b;
    struct wlan_header h;
    home(0x21, "Home", 44);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 0, &b));
    EXPECT(b.channel == 44 && b.band == 1 && b.interval == 100 && b.capability == (CAP_ESS | CAP_PRIVACY));
    EXPECT(b.ssid_len == 4 && memcmp(b.ssid, "Home", 4) == 0 && b.bssid[5] == 0x21 && b.flags == 1 && b.security == 3);
    EXPECT(b.group == 4 && b.pairwise == 4 && b.akm == 2 && b.rsn_caps == 0 && b.rssi == 0 && b.seen_ns == 0);
    EXPECT(b.nrates == 12 && b.rates[0] == 0x82 && b.rates[7] == 0x24 && b.rates[8] == 0x30 && b.rates[11] == 0x6c);
    /* The RSN element whole, as the handshake will compare it. */
    EXPECT(b.rsn_len == 22 && b.rsn[0] == 48 && b.rsn[1] == 20 && b.rsn[2] == 1 && b.rsn[21] == 0);
    EXPECT(memcmp(b.rsn, g_frame + g_len - 22, 22) == 0);
    EXPECT(wlan_parse_header(g_frame, (uint32_t)g_len, &h));
    EXPECT(h.kind == 0 && h.subtype == 8 && h.hlen == 24 && h.seq == 1 && h.fragment == 0 && !h.protected && !h.qos);
    EXPECT(h.addr1[0] == 0xff && h.addr2[5] == 0x21 && h.addr3[5] == 0x21 && !h.to_ds && !h.from_ds && !h.retry);

    /* An RSN element too long to keep (many ciphers): the network is listed, and not joined, since the handshake could
     * not compare it. */
    static const uint8_t psk[] = { AKM_PSK, 0 };
    uint8_t many[14];
    memset(many, CCMP, 13);
    many[13] = 0;
    frame_begin(false, 0x22, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Long"), ie_channel(1), ie_rsn(CCMP, many, psk, 0);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 0, &b));
    EXPECT(b.security == 3 && b.rsn_len == 0 && b.flags == 0 && b.pairwise == 4);

    /* More rates than there is room for: the first sixteen. A membership selector (0xff: "HT only") is no rate. */
    uint8_t rates[20];
    for (unsigned i = 0; i < 20; i++)
        rates[i] = (uint8_t)(2 + i);
    rates[1] = 0xff;
    frame_begin(false, 0x23, CAP_ESS);
    ie_ssid("Rates"), ie(1, rates, 8), ie(50, rates + 8, 12), ie_channel(1);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 0, &b) && b.nrates == 16 && b.rates[0] == 2 && b.rates[1] == 4);

    /* A data frame's header: to the access point, QoS, protected, a retry; four addresses; the HT control field. */
    uint8_t d[40] = { 0x88, 0x49, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 0x34, 0x12, 0x05, 0x00 };
    EXPECT(wlan_parse_header(d, 26, &h) && h.kind == 2 && h.subtype == 8 && h.qos && h.tid == 5 && h.hlen == 26);
    EXPECT(h.to_ds && !h.from_ds && h.protected && h.retry && h.seq == 0x123 && h.fragment == 4 && !h.more_fragments);
    EXPECT(!wlan_parse_header(d, 25, &h));   /* the QoS field is cut */
    d[1] = 0x03;
    EXPECT(wlan_parse_header(d, 32, &h) && h.hlen == 32 && !wlan_parse_header(d, 31, &h));
    d[1] = 0x83;
    EXPECT(wlan_parse_header(d, 36, &h) && h.hlen == 36 && !wlan_parse_header(d, 35, &h));
    d[0] = 0x08, d[1] = 0x06;
    EXPECT(wlan_parse_header(d, 24, &h) && h.hlen == 24 && !h.qos && h.from_ds && h.more_fragments);
    EXPECT(!wlan_parse_header(d, 23, &h) && !wlan_parse_header(d, 0, &h));
    d[0] = 0x09;   /* a protocol version that does not exist */
    EXPECT(!wlan_parse_header(d, 24, &h));
    d[0] = 0xb4;   /* a control frame (RTS) */
    EXPECT(!wlan_parse_header(d, 24, &h));
    d[0] = 0x0c;   /* a frame type that does not exist */
    EXPECT(!wlan_parse_header(d, 24, &h));
}

/* What is no network: counted nowhere a person looks, and never listed. */
static void test_refused(void)
{
    begin();
    home(1, "Home", 6);
    size_t whole = g_len;
    /* Cut anywhere before its end: inside the header, the fixed fields, or an element. Whole, it is a network. */
    for (size_t n = 0; n < whole; n++) {
        struct wlan_bss b;
        bool ok = wlan_parse_beacon(g_frame, (uint32_t)n, 6, &b);
        /* It parses when it ends exactly after an element (the elements are 6, 10, 6 and 3 bytes before the RSN). */
        bool at_end = n == 36 || n == 42 || n == 52 || n == 58 || n == 61;
        EXPECT(ok == at_end);
        wlan_rx(0, g_frame, (uint32_t)n, 6, -50);
    }
    EXPECT(lines() == 2);   /* the adapter, and the one network that every whole prefix was */
    g_now += 200 * SECOND;
    EXPECT(lines() == 1);

    struct wlan_bss b;
    home(1, "Home", 6);
    g_frame[0] = 0x40;   /* a probe request */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    g_frame[0] = 0x88;   /* data */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    g_frame[0] = 0x80;
    g_frame[1] = 0x40;   /* "protected": nothing here can read it */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    g_frame[1] = 0;
    g_frame[16] = 0x01;   /* a network whose address is a group's */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    home(1, "Home", 6);
    g_frame[34] = 0x03;   /* an access point's and stations' among themselves at once */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    g_frame[34] = 0x10;   /* and neither */
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    /* A name of 33 bytes. */
    frame_begin(false, 1, CAP_ESS);
    ie_ssid("123456789012345678901234567890123"), ie_channel(6);
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    frame_begin(false, 1, CAP_ESS);
    ie_ssid("12345678901234567890123456789012"), ie_channel(6);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b) && b.ssid_len == 32);
    /* A channel that does not exist, named or heard on. */
    frame_begin(false, 1, CAP_ESS);
    ie_ssid("X"), ie_channel(15);
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 6, &b));
    frame_begin(false, 1, CAP_ESS);
    ie_ssid("X");
    EXPECT(!wlan_parse_beacon(g_frame, (uint32_t)g_len, 0, &b) && !wlan_parse_beacon(g_frame, (uint32_t)g_len, 200, &b));
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 149, &b) && b.channel == 149 && b.band == 1);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 14, &b) && b.channel == 14 && b.band == 0);
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 177, &b) && !wlan_parse_beacon(g_frame, (uint32_t)g_len, 178, &b));
    EXPECT(wlan_parse_beacon(g_frame, (uint32_t)g_len, 36, &b) && !wlan_parse_beacon(g_frame, (uint32_t)g_len, 35, &b));
    /* None of these was heard as a network. */
    for (int i = 0; i < 3; i++)
        hear(0, -50);
    EXPECT(lines() == 1);
    end();
}

static void test_networks(void)
{
    begin();
    /* Where a network says it is, not where it was heard: channel 6 is heard on 4 to 8. */
    home(1, "Home", 6);
    hear(4, -70);
    EXPECT(strcmp(line_of(AP "01"), AP "01 6 -70 wpa2 join 0 486f6d65") == 0);
    /* The same access point again: its line, with the new strength, and its age from now. */
    g_now += 5 * SECOND;
    EXPECT(strcmp(line_of(AP "01"), AP "01 6 -70 wpa2 join 5 486f6d65") == 0);
    hear(6, -52);
    EXPECT(strcmp(line_of(AP "01"), AP "01 6 -52 wpa2 join 0 486f6d65") == 0 && lines() == 2);
    /* The channel of 5 GHz's networks is in the HT operation element; the first of the two elements counts. */
    static const uint8_t ht[22] = { 100 };
    frame_begin(false, 2, CAP_ESS);
    ie_ssid("Five"), ie(61, ht, 22);
    hear(36, -60);
    EXPECT(strcmp(line_of(AP "02"), AP "02 100 -60 open join 0 46697665") == 0);
    frame_begin(false, 2, CAP_ESS);
    ie_ssid("Five"), ie_channel(104), ie(61, ht, 22);
    hear(36, -60);
    EXPECT(strstr(line_of(AP "02"), " 104 ") != NULL);
    /* Without either: where it was heard. */
    frame_begin(false, 3, CAP_ESS);
    ie_ssid("Plain");
    hear(11, -61);
    EXPECT(strcmp(line_of(AP "03"), AP "03 11 -61 open join 0 506c61696e") == 0);

    /* A network that keeps its name to itself: no bytes, or zeros. Its probe response has the name, and the beacons
     * after it do not take it away. */
    static const uint8_t ccmp[] = { CCMP, 0 }, psk[] = { AKM_PSK, 0 };
    frame_begin(false, 4, CAP_ESS | CAP_PRIVACY);
    ie_ssid(""), ie_channel(1), ie_rsn(CCMP, ccmp, psk, 0);
    hear(1, -62);
    EXPECT(strcmp(line_of(AP "04"), AP "04 1 -62 wpa2 join 0 -") == 0);
    frame_begin(false, 5, CAP_ESS);
    ie(0, "\0\0\0\0", 4), ie_channel(1);
    hear(1, -63);
    EXPECT(strcmp(line_of(AP "05"), AP "05 1 -63 open join 0 -") == 0);
    frame_begin(true, 4, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Secret"), ie_channel(1), ie_rsn(CCMP, ccmp, psk, 0);
    hear(1, -64);
    EXPECT(strcmp(line_of(AP "04"), AP "04 1 -64 wpa2 join 0 536563726574") == 0);
    frame_begin(false, 4, CAP_ESS | CAP_PRIVACY);
    ie_ssid(""), ie_channel(1), ie_rsn(CCMP, ccmp, psk, 0);
    g_now += SECOND;
    hear(1, -65);
    EXPECT(strcmp(line_of(AP "04"), AP "04 1 -65 wpa2 join 0 536563726574") == 0);
    /* A name of bytes that are no text is told as it is. */
    frame_begin(false, 6, CAP_ESS);
    ie(0, "\xff\n \x00z", 5), ie_channel(1);
    hear(1, -66);
    EXPECT(strcmp(line_of(AP "06"), AP "06 1 -66 open join 0 ff0a20007a") == 0);
    EXPECT(lines() == 7);

    /* Not heard for two minutes: forgotten, each from when it was last heard. */
    g_now += 118 * SECOND;
    home(1, "Home", 6);
    hear(6, -52);
    EXPECT(lines() == 7);
    g_now += 2 * SECOND;
    /* 04 and 06 were heard a second later than 02, 03 and 05. */
    EXPECT(lines() == 4 && line_of(AP "04")[0] != '\0' && line_of(AP "06")[0] != '\0' && line_of(AP "05")[0] == '\0');
    g_now += SECOND;
    EXPECT(lines() == 2 && line_of(AP "01")[0] != '\0');
    g_now += 200 * SECOND;
    EXPECT(lines() == 1);

    /* More networks than there is room for (32): the one heard longest ago gives its place. */
    for (unsigned i = 0; i < 32; i++) {
        home((uint8_t)(0x40 + i), "Many", 6);
        g_now += SECOND / 10;
        hear(6, -50);
    }
    EXPECT(lines() == 33 && line_of(AP "40")[0] != '\0');
    home(0x40, "Many", 6);
    g_now += SECOND / 10;
    hear(6, -50);   /* the first is heard again: the second is the oldest now */
    home(0x70, "New", 6);
    hear(6, -50);
    EXPECT(lines() == 33 && line_of(AP "70")[0] != '\0' && line_of(AP "40")[0] != '\0' && line_of(AP "41")[0] == '\0');
    home(0x71, "Newer", 6);
    hear(6, -50);
    EXPECT(lines() == 33 && line_of(AP "71")[0] != '\0' && line_of(AP "42")[0] == '\0' && line_of(AP "43")[0] != '\0');

    /* The state is read whole or not at all: a device has no position to go on from. */
    char whole[8192], again[8192];
    strcpy(whole, state());
    size_t all = strlen(whole);
    EXPECT(all > 1500);
    EXPECT(g_ops->read_file(NULL, &g_file, 0, again, all - 1) == -ERANGE);
    EXPECT(g_ops->read_file(NULL, &g_file, 0, again, 0) == -ERANGE);
    EXPECT(g_ops->read_file(NULL, &g_file, 77, again, all) == (ssize_t)all && memcmp(whole, again, all) == 0);
    EXPECT(g_ops->read_file(NULL, &g_file, 0, again, all) == 0);
    /* A file is opened with no mark of an earlier one's. */
    g_file.priv = (void *)1;
    EXPECT(g_ops->open(NULL, &g_file) == 0 && g_file.priv == NULL);
    /* A buffer that holds less than all of it gets whole lines. */
    char small[200];
    memset(small, '#', sizeof(small));
    size_t n = wlan_report((uint8_t *)small, 150);
    EXPECT(n > 60 && n < 150 && small[n - 1] == '\n' && strncmp(small, whole, n) == 0);
    EXPECT(wlan_report((uint8_t *)small, 0) == 0 && wlan_report((uint8_t *)small, 10) == 0);
    end();
}

/* `join` and `leave`, up to the station: which network is chosen, what key is made of the passphrase, what is waited
 * for. (The station itself is test_wlansta.c's.) */
static void scan_finds_cosmonet(void)
{
    home(0x0c, "CosmoNet", 6);
    hear(6, -50);
    wlan_scan_done((uint32_t)g_dev, g_asked.id, 0);
}
static void scan_finds_nothing(void) { wlan_scan_done((uint32_t)g_dev, g_asked.id, 0); }
static void station_joins(void) { g_settled = 1; }
static void test_join(void)
{
    static const uint8_t tkip[] = { TKIP, 0 }, psk[] = { AKM_PSK, 0 };
    /* "CosmoNet" and "correct horse battery", as wpa_vectors.py has them. */
#define NAME "436f736d6f4e6574"
#define PASS "636f727265637420686f7273652062617474657279"
    uint8_t pmk[32];
    for (unsigned i = 0; i < 32; i++)
        EXPECT(sscanf(V_PMK + 2 * i, "%2hhx", &pmk[i]) == 1);
    begin();
    EXPECT(g_sta_inits >= 1);   /* the station's worker is started with the device */
    unsigned joins = g_joins, leaves = g_leaves, scans = g_scans, gone = g_gone;
    g_settled = 0;
    g_join_rc = 0;

    /* Nothing heard: a program that does not wait is told so; nothing is asked of the chip or the station. */
    EXPECT(say("join " NAME " " PASS) == -ENOENT && g_scans == scans && g_joins == joins);
    /* What is no name and no passphrase. */
    EXPECT(say("join") == -EINVAL && say("join wlan0") == -EINVAL && say("join 436") == -EINVAL);
    EXPECT(say("join 43zz") == -EINVAL && say("join " NAME " " PASS " more") == -EINVAL);
    EXPECT(say("join " NAME NAME NAME NAME "00") == -EINVAL);                       /* 33 bytes of name */
    EXPECT(say("join " NAME " 31323334353637") == -EINVAL);                       /* seven of passphrase */
    EXPECT(say("join " NAME " " PASS PASS PASS "00") == -EINVAL);                   /* sixty-four */
    EXPECT(say("join wlan1 " NAME " " PASS) == -ENODEV && say("leave wlan1") == -ENODEV);
    EXPECT(g_joins == joins && g_leaves == leaves);

    /* The networks around: the one wanted twice, weak and strong, and by an access point that cannot be joined. */
    home(0x0a, "CosmoNet", 1);
    hear(1, -80);
    home(0x0b, "CosmoNet", 36);
    hear(36, -55);
    frame_begin(false, 0x0d, CAP_ESS | CAP_PRIVACY);
    ie_ssid("CosmoNet"), ie_rates(), ie_channel(11), ie_rsn(TKIP, tkip, psk, 0);
    hear(11, -30);
    frame_begin(false, 0x0e, CAP_ESS);
    ie_ssid("Cafe"), ie_rates(), ie_channel(6);
    hear(6, -60);
    frame_begin(false, 0x0f, CAP_ESS | CAP_PRIVACY);
    ie_ssid("Old"), ie_rates(), ie_channel(3), ie_rsn(TKIP, tkip, psk, 0);
    hear(3, -40);

    /* A network with a passphrase wants one; one that only speaks TKIP is not joined with any. */
    EXPECT(say("join " NAME) == -ENOKEY && say("join 4f6c64 " PASS) == -ENOTSUP && g_joins == joins);
    /* The strongest that can be joined, with the key that the passphrase and the name make (IEEE 802.11-2020 J.4,
     * here Python's PBKDF2), and the adapter's address. */
    EXPECT(say("join " NAME " " PASS) == (ssize_t)strlen("join " NAME " " PASS) && g_joins == joins + 1);
    EXPECT(g_join_bss.bssid[5] == 0x0b && g_join_bss.channel == 36 && g_join_bss.rssi == -55 && !g_join_open);
    EXPECT(memcmp(g_join_pmk, pmk, 32) == 0 && memcmp(g_join_mac, g_mac, 6) == 0);
    EXPECT(g_join_bss.ssid_len == 8 && memcmp(g_join_bss.ssid, "CosmoNet", 8) == 0 && g_join_bss.rsn_len != 0);
    /* Capitals in the hexadecimal, the adapter by name. */
    EXPECT(say("join wlan0 436F736D6F4E6574 " PASS "\n") > 0 && g_joins == joins + 2 && memcmp(g_join_pmk, pmk, 32) == 0);
    /* An open network has no key, with or without a passphrase said. */
    EXPECT(say("join 43616665") == 13 && g_joins == joins + 3 && g_join_open && g_join_bss.bssid[5] == 0x0e);
    EXPECT(say("join 43616665 " PASS) > 0 && g_joins == joins + 4 && g_join_open);
    /* What the station says of the request is the command's answer. */
    g_join_rc = -EIO;
    EXPECT(say("join 43616665") == -EIO && g_joins == joins + 5);
    g_join_rc = 0;

    /* A program that waits: until the station has joined, */
    g_nonblock = false;
    unsigned waits = g_waits;
    g_while_waiting = station_joins;
    EXPECT(say("join " NAME " " PASS) > 0 && g_waits == waits + 1 && g_joins == joins + 6);
    /* or gave up, with its reason, */
    g_while_waiting = NULL;
    g_settled = -EKEYREJECTED;
    EXPECT(say("join " NAME " " PASS) == -EKEYREJECTED);
    /* or as long as a joining takes at most; the station goes on trying, */
    g_settled = 0;
    g_wait_rc = -ETIMEDOUT;
    uint64_t before = g_now;
    EXPECT(say("join " NAME " " PASS) == -ETIMEDOUT && g_now == before + 12 * SECOND);
    /* or until a signal. */
    g_wait_rc = -EINTR;
    EXPECT(say("join " NAME " " PASS) == -EINTR);
    g_wait_rc = 0;
    EXPECT(g_joins == joins + 9 && g_scans == scans);

    /* A network that is not among those heard: one that waits scans first, and joins what the scan found, */
    g_now += 200 * SECOND;   /* what was heard is forgotten */
    g_while_waiting = scan_finds_nothing;
    EXPECT(say("join " NAME " " PASS) == -ENOENT && g_scans == scans + 1 && g_joins == joins + 9);
    g_while_waiting = scan_finds_cosmonet;
    g_settled = 1;
    EXPECT(say("join " NAME " " PASS) > 0 && g_scans == scans + 2 && g_joins == joins + 10);
    EXPECT(g_join_bss.bssid[5] == 0x0c && g_join_bss.channel == 6);
    /* and a scan that fails is the answer. */
    g_now += 200 * SECOND;
    g_scan_rc = -ENOENT;
    EXPECT(say("join " NAME " " PASS) == -ENOENT && g_joins == joins + 10);
    g_scan_rc = 0;
    g_while_waiting = NULL;
    g_nonblock = true;

    /* The station's line follows the adapter's networks, as it wrote it. */
    g_link = "link wlan0 joined 00:1d:7e:aa:bb:0c 6 -50 error=0 rx=0 tx=0 dropped=0 436f736d6f4e6574\n";
    const char *text = state();
    size_t n = strlen(text), l = strlen(g_link);
    EXPECT(n > l && strcmp(text + n - l, g_link) == 0 && strncmp(text, "wlan0 ", 6) == 0);
    g_link = "";

    /* Every frame the adapter receives is the station's to look at, whatever it is. */
    unsigned frames = g_sta_frames;
    home(0x0c, "CosmoNet", 6);
    hear(6, -50);
    g_frame[0] = 0x08;
    hear(6, -50);
    EXPECT(g_sta_frames == frames + 2);

    EXPECT(say("leave") == 5 && say("leave wlan0\n") == 12 && g_leaves == leaves + 2);
    /* An adapter that goes takes its station with it. */
    end();
    EXPECT(g_gone == gone + 1);
#undef NAME
#undef PASS
}

static const struct host_test tests[] = {
    { "wlan: no adapter", test_none },
    { "wlan: an adapter comes and goes", test_adapter },
    { "wlan: an adapter whose address comes later", test_late_address },
    { "wlan: a probe request's pieces", test_probe },
    { "wlan: commands", test_commands },
    { "wlan: join and leave, up to the station", test_join },
    { "wlan: a scan", test_scan },
    { "wlan: each kind of security", test_security },
    { "wlan: a network's fields, a frame's header", test_fields },
    { "wlan: what is no network", test_refused },
    { "wlan: the networks kept", test_networks },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
