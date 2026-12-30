/*
 * test_wlansta.c - a Wi-Fi station (kernel-services/network/wlansta.cee) on the host, under the layer it lives in
 * (wlan.cee) and over wpa.cee: joining an open network and one with a passphrase, the data both ways, and every way
 * a joining or a joined network ends. The access point is this file: it answers with the frames access points send
 * (IEEE 802.11-2020, 9.3.3 and 12.7), and the driver is five functions that record what they are asked.
 *
 * One test plays a whole life frame by frame against tests/host/wpa_vectors.py's model, which is Python's hashing
 * and OpenSSL's AES and none of this tree's code: what the station sends is compared byte for byte, and what it
 * takes is the model's. The other tests make their handshakes here, from the kernel's SHA-1 and AES (which
 * test_wpa_crypto.c holds to the standards' vectors) and not from wpa.cee.
 *
 * Time passes only where a test says so (g_now), and the station's worker is run by the test (wlan_sta_work), which
 * is the worker's whole body.
 */

#include "harness.h"
#include "wpa_vectors.h"

#include <kernel/aes.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mbuf.h>
#include <kernel/mutex.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/sha1.h>
#include <kernel/thread.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <kernel/wlan.h>
#include <kernel/net/wlansta.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* ---- the kernel under it ---- */

static long g_live;    /* kmalloc's */
static long g_bufs;    /* mbuf.c's caches' */
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    g_live++;
    return calloc(1, size);
}
void kfree(void *p) { g_live -= p != NULL; free(p); }
static int g_no_buffer = -1;   /* the allocation that fails, counted down */
struct kmem_cache *kmem_cache_create(const char *name, size_t size, size_t align)
{
    (void)align;
    struct kmem_cache *c = calloc(1, sizeof(*c));
    c->name = name;
    c->object_size = size;
    return c;
}
void *kmem_cache_alloc(struct kmem_cache *c, unsigned flags)
{
    (void)flags;
    if (g_no_buffer >= 0 && g_no_buffer-- == 0)
        return NULL;
    g_bufs++;
    return malloc(c->object_size);
}
void kmem_cache_free(struct kmem_cache *c, void *p)
{
    (void)c;
    g_bufs -= p != NULL;
    free(p);
}
/* How many mutexes are held: the layer's, over each call of the driver, and under it the station's turn, over a
 * command's join or leave and over the worker's handling of a frame or of the timers. */
static unsigned g_mutexes;
void mutex_init(struct mutex *m, const char *name) { (void)name; m->owner = NULL; }
void mutex_lock(struct mutex *m) { EXPECT(m->owner == NULL); m->owner = (void *)1; g_mutexes++; }
void mutex_unlock(struct mutex *m) { EXPECT(m->owner != NULL); m->owner = NULL; g_mutexes--; }

static uint64_t g_now = 1000000000ull;
uint64_t clock_now_ns(void) { return g_now; }
#define MS 1000000ull
#define SECOND 1000000000ull
#define IDLE (3600 * SECOND)   /* the worker's sleep when no network is joined or wanted: until it is woken */

/* The interface: its references are counted, since the station holds one while it hands a frame up. */
static struct netif *g_nif;
static unsigned g_refs, g_registered, g_unregistered;
int netif_register(struct netif *nif)
{
    g_nif = nif;
    g_refs = 1;
    g_registered++;
    return 0;
}
void netif_unregister(struct netif *nif) { EXPECT(nif == g_nif); g_unregistered++; }
void netif_set_up(struct netif *nif, bool up) { EXPECT(nif == g_nif && up); }
void kobject_get(struct kobject *obj) { EXPECT((struct netif *)obj == g_nif && g_refs > 0); g_refs++; }
void kobject_put(struct kobject *obj)
{
    struct netif *nif = (struct netif *)obj;
    EXPECT(nif == g_nif && g_refs > 0);
    if (--g_refs == 0) {
        nif->ops->release(nif);
        g_nif = NULL;
    }
}
static bool g_carrier;
static unsigned g_carrier_changes;
void netif_set_carrier(struct netif *nif, bool on)
{
    EXPECT(nif == g_nif && harness_locks_held() == 0);
    g_carrier_changes += g_carrier != on;
    g_carrier = on;
}
/* What the stack is handed: the last frame, and how many. */
static uint8_t g_up[2048];
static uint32_t g_up_len;
static unsigned g_ups;
void netif_rx(struct netif *nif, struct mbuf *m)
{
    EXPECT(nif == g_nif && m->next == NULL && m->len == m->pkt.len && m->len <= sizeof(g_up));
    EXPECT(harness_locks_held() == 0);
    memcpy(g_up, m->data, m->len);
    g_up_len = m->len;
    g_ups++;
    m_freem(m);
}

/* The station's own number in a handshake: what the test says, so that the model's frames come out. */
static uint8_t g_random[32];
void random_get_bytes(void *buf, size_t n)
{
    EXPECT(n == 32);
    memcpy(buf, g_random, n);
}
static unsigned g_threads;
struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int priority)
{
    (void)arg;
    /* The default priority (thread.h's SCHED_PRIO_DEFAULT), and no place before anyone else's thread: at the
     * highest, 0, the worker's wake-ups preempted whatever ran, the stall detector's test among them. */
    EXPECT(entry != NULL && strcmp(name, "wlan") == 0 && priority == 32);
    g_threads++;
    return (struct thread *)&g_threads;   /* never run: the tests call the worker's body */
}

static struct thread g_me;
static struct percpu g_percpu = { .current = &g_me };
struct percpu *arch_percpu_get(void) { return &g_percpu; }
static bool g_nonblock = true;
bool file_nonblocking(const struct file *f) { (void)f; return g_nonblock; }
static const struct chrdev_ops *g_ops;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    (void)path, (void)mode, (void)priv;
    g_ops = ops;
    *out = NULL;
    return 0;
}

static unsigned g_wakes;
static void (*g_while_waiting)(void);
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { (void)wq; g_wakes++; return 0; }
int wait_floor_until_killable_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    (void)wq;
    EXPECT(harness_locks_held() == 0);
    if (cond(arg))
        return 0;
    if (g_while_waiting != NULL)
        g_while_waiting();
    if (cond(arg))
        return 0;
    g_now += ns;
    return -ETIMEDOUT;
}

/* ---- the driver ---- */

#define SENT_MAX 16
static struct sent {
    uint8_t frame[1700];
    uint32_t len;
} g_sent[SENT_MAX];
static unsigned g_nsent;
static struct wlan_scan g_asked;
static struct wlan_join g_tuned;
static unsigned g_scans, g_tunes, g_assocs, g_drv_leaves;
static uint16_t g_aid;
static int g_tune_rc, g_assoc_rc, g_tx_rc;
static int g_cookie;
void wlan_sta_gone(uint32_t index);
static bool g_gone_in_assoc;
static int drv_scan(void *arg, const struct wlan_scan *req)
{
    EXPECT(arg == &g_cookie && g_mutexes == 1);
    g_asked = *req;
    g_scans++;
    return 0;
}
static int drv_join(void *arg, const struct wlan_join *req)
{
    EXPECT(arg == &g_cookie && harness_locks_held() == 0);   /* a driver may sleep here */
    EXPECT(g_mutexes == 2);   /* and nobody else's join, leave or frame is in the middle of this one */
    g_tuned = *req;
    g_tunes++;
    return g_tune_rc;
}
static int drv_assoc(void *arg, const struct wlan_assoc *req)
{
    EXPECT(arg == &g_cookie && harness_locks_held() == 0 && g_mutexes == 2);
    g_aid = req->aid;
    g_assocs++;
    /* The adapter is unregistered while the driver sleeps here: what the layer does to the station then. */
    if (g_gone_in_assoc)
        wlan_sta_gone(0);
    return g_assoc_rc;
}
static void drv_leave(void *arg) { EXPECT(arg == &g_cookie && g_mutexes == 2); g_drv_leaves++; }
static int drv_tx(void *arg, const uint8_t *frame, uint32_t len)
{
    EXPECT(arg == &g_cookie && len >= 24 && len <= sizeof(g_sent[0].frame));
    if (g_tx_rc != 0)
        return g_tx_rc;
    EXPECT(g_nsent < SENT_MAX);
    if (g_nsent < SENT_MAX && len <= sizeof(g_sent[0].frame)) {
        memcpy(g_sent[g_nsent].frame, frame, len);
        g_sent[g_nsent++].len = len;
    }
    return 0;
}
static const struct wlan_ops g_drv = { .scan = drv_scan, .join = drv_join, .assoc = drv_assoc, .leave = drv_leave, .tx = drv_tx };

/* ---- bytes ---- */

static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}
static uint8_t g_aa[6], g_spa[6], g_far[6], g_pmk[32], g_anonce[32], g_snonce[32];
static const uint8_t g_all[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t g_snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
/* The model's frame `hex` is what was sent as number `i`. */
static bool sent_is(unsigned i, const char *hex)
{
    static uint8_t want[1700];
    size_t n = unhex(want, hex);
    return i < g_nsent && g_sent[i].len == n && memcmp(g_sent[i].frame, want, n) == 0;
}

/* ---- the access point ---- */

static uint8_t g_frame[1700];
static size_t g_len;
static int g_dev = -1;
static uint8_t g_channel = 6;

static void put(const void *bytes, size_t n)
{
    memcpy(g_frame + g_len, bytes, n);
    g_len += n;
}
static void put16(uint16_t v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    put(b, 2);
}
static void ie(uint8_t id, const void *body, size_t n)
{
    uint8_t head[2] = { id, (uint8_t)n };
    put(head, 2);
    put(body, n);
}
static void header(uint8_t fc0, uint8_t fc1, const uint8_t *a1, const uint8_t *a2, const uint8_t *a3)
{
    uint8_t fc[4] = { fc0, fc1, 0, 0 }, seq[2] = { 0x10, 0x00 };
    g_len = 0;
    put(fc, 4);
    put(a1, 6);
    put(a2, 6);
    put(a3, 6);
    put(seq, 2);
}
static void deliver(void) { wlan_rx((uint32_t)g_dev, g_frame, (uint32_t)g_len, g_channel, -47); }
static void deliver_hex(const char *hex)
{
    g_len = unhex(g_frame, hex);
    deliver();
}
/* The worker, once through. */
static uint64_t work(void)
{
    uint64_t next = wlan_sta_work();
    /* Within a second while a network is joined or wanted; with none, only when it is woken (IDLE). */
    EXPECT(harness_locks_held() == 0 && next >= 10 * MS && (next <= SECOND || next == IDLE));
    return next;
}

#define CAP_ESS 0x0001
#define CAP_PRIVACY 0x0010
#define CAP_SHORT_SLOT 0x0400
static const uint8_t g_rsn[] = { 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
                                 0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x00 };
/* The network's beacon: "CosmoNet" on channel 6, with a passphrase or open; `rsn` is the element it announces. */
static void beacon(bool secure, const uint8_t *rsn, size_t rsn_len)
{
    static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const uint8_t more[4] = { 0x30, 0x48, 0x60, 0x6c };
    uint8_t stamp[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    header(0x80, 0, g_all, g_aa, g_aa);
    put(stamp, 8);
    put16(100);
    put16(CAP_ESS | CAP_SHORT_SLOT | (secure ? CAP_PRIVACY : 0));
    ie(0, "CosmoNet", 8);
    ie(1, rates, 8);
    ie(3, &g_channel, 1);
    ie(50, more, 4);
    if (secure)
        ie(48, rsn, rsn_len);
    deliver();
}
/* A beacon (0x80) or a probe response (0x50) of the open network with `name`, which may be none. */
static void announce(uint8_t fc0, const uint8_t *to, const char *name, size_t n)
{
    static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    uint8_t stamp[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    header(fc0, 0, to, g_aa, g_aa);
    put(stamp, 8);
    put16(100);
    put16(CAP_ESS | CAP_SHORT_SLOT);
    ie(0, name, n);
    ie(1, rates, 8);
    ie(3, &g_channel, 1);
    deliver();
}
static void auth_answer(uint16_t status)
{
    header(0xb0, 0, g_spa, g_aa, g_aa);
    put16(0), put16(2), put16(status);
    deliver();
}
static void assoc_answer(uint16_t status, uint16_t aid)
{
    static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    header(0x10, 0, g_spa, g_aa, g_aa);
    put16(CAP_ESS), put16(status), put16(aid | 0xc000);
    ie(1, rates, 8);
    deliver();
}
static void farewell(uint8_t subtype, const uint8_t *to, uint16_t reason)
{
    header(subtype, 0, to, g_aa, g_aa);
    put16(reason);
    deliver();
}
/* A frame of the handshake, as data that is not encrypted. */
static void eapol_down(const uint8_t *msg, size_t n)
{
    static const uint8_t type[2] = { 0x88, 0x8e };
    header(0x08, 0x02, g_spa, g_aa, g_aa);
    put(g_snap, 6);
    put(type, 2);
    put(msg, n);
    deliver();
}
static void eapol_down_hex(const char *hex)
{
    uint8_t msg[300];
    eapol_down(msg, unhex(msg, hex));
}
/* The handshake's frame in what was sent as number `i`, not encrypted: its length, 0 when it is none. */
static size_t eapol_up(unsigned i, const uint8_t **msg)
{
    static const uint8_t type[2] = { 0x88, 0x8e };
    const struct sent *s = &g_sent[i];
    if (i >= g_nsent || s->len < 32 || s->frame[0] != 0x08 || s->frame[1] != 0x01 || memcmp(s->frame + 4, g_aa, 6) != 0 ||
        memcmp(s->frame + 10, g_spa, 6) != 0 || memcmp(s->frame + 16, g_aa, 6) != 0 || memcmp(s->frame + 24, g_snap, 6) != 0 ||
        memcmp(s->frame + 30, type, 2) != 0)
        return 0;
    *msg = s->frame + 32;
    return s->len - 32;
}
static bool eapol_up_is(unsigned i, const char *hex)
{
    uint8_t want[300];
    const uint8_t *msg = NULL;
    size_t n = unhex(want, hex);
    return eapol_up(i, &msg) == n && memcmp(msg, want, n) == 0;
}

/* The access point's own arithmetic (12.7.1.2, 12.7.2), from the kernel's SHA-1 and AES. */
static void ap_prf(const uint8_t *key, size_t key_len, const char *label, const uint8_t *data, size_t n, uint8_t *out, size_t want)
{
    uint8_t text[160], digest[20];
    size_t l = strlen(label), done = 0;
    memcpy(text, label, l + 1);
    memcpy(text + l + 1, data, n);
    for (uint8_t i = 0; done < want; i++) {
        text[l + 1 + n] = i;
        hmac_sha1(key, key_len, text, l + n + 2, digest);
        memcpy(out + done, digest, want - done < 20 ? want - done : 20);
        done += 20;
    }
}
static struct ap_keys {
    uint8_t kck[16], kek[16], tk[16];
} g_ap;
static void ap_derive(const uint8_t *pmk, const uint8_t *anonce, const uint8_t *snonce)
{
    uint8_t data[76], ptk[48];
    bool aa_first = memcmp(g_aa, g_spa, 6) < 0, an_first = memcmp(anonce, snonce, 32) < 0;
    memcpy(data, aa_first ? g_aa : g_spa, 6);
    memcpy(data + 6, aa_first ? g_spa : g_aa, 6);
    memcpy(data + 12, an_first ? anonce : snonce, 32);
    memcpy(data + 44, an_first ? snonce : anonce, 32);
    ap_prf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
    memcpy(g_ap.kck, ptk, 16);
    memcpy(g_ap.kek, ptk + 16, 16);
    memcpy(g_ap.tk, ptk + 32, 16);
}
/* An EAPOL-Key frame as an access point writes it; with `kck` its check is filled in. Its length. */
static size_t ap_key(uint8_t *out, uint16_t info, uint64_t replay, const uint8_t *nonce, const uint8_t *data, size_t n,
                     const uint8_t *kck)
{
    static const uint8_t rsc[8] = { 0x0a };
    size_t body = 95 + n;
    memset(out, 0, 99 + n);
    out[0] = 2, out[1] = 3, out[2] = (uint8_t)(body >> 8), out[3] = (uint8_t)body;
    out[4] = 2;
    out[5] = (uint8_t)(info >> 8), out[6] = (uint8_t)info;
    out[8] = 16;
    for (int i = 0; i < 8; i++)
        out[9 + i] = (uint8_t)(replay >> (8 * (7 - i)));
    if (nonce != NULL)
        memcpy(out + 17, nonce, 32);
    if ((info & 0x1000) != 0)
        memcpy(out + 65, rsc, 8);
    out[97] = (uint8_t)(n >> 8), out[98] = (uint8_t)n;
    if (n != 0)
        memcpy(out + 99, data, n);
    if (kck != NULL) {
        uint8_t digest[20];
        hmac_sha1(kck, 16, out, 99 + n, digest);
        memcpy(out + 81, digest, 16);
    }
    return 99 + n;
}
/* The third message's key data: the RSN element `rsn` (with its two bytes of header) and the group's key `gtk` under
 * number `id`, padded and wrapped under the key-encryption key. Its length. */
static size_t ap_wrap(uint8_t *out, const uint8_t *rsn, size_t rsn_len, const uint8_t *gtk, uint8_t id)
{
    uint8_t plain[128];
    size_t n = 0;
    struct aes128_key key;
    memcpy(plain, rsn, rsn_len);
    n = rsn_len;
    if (gtk != NULL) {
        const uint8_t kde[8] = { 0xdd, 0x16, 0x00, 0x0f, 0xac, 0x01, id, 0x00 };
        memcpy(plain + n, kde, 8);
        memcpy(plain + n + 8, gtk, 16);
        n += 24;
    }
    if (n % 8 != 0 || n < 16) {
        plain[n++] = 0xdd;
        while (n % 8 != 0 || n < 16)
            plain[n++] = 0;
    }
    aes128_set_key(&key, g_ap.kek);
    EXPECT(aes_key_wrap(&key, plain, n, out));
    return n + 8;
}
/* The check of the station's frame `msg` under the access point's key. */
static bool ap_checks(const uint8_t *msg, size_t n)
{
    uint8_t copy[300], digest[20];
    if (n < 99 || n > sizeof(copy))
        return false;
    memcpy(copy, msg, n);
    memset(copy + 81, 0, 16);
    hmac_sha1(g_ap.kck, 16, copy, n, digest);
    return memcmp(digest, msg + 81, 16) == 0;
}

/* ---- /dev/net/wlan ---- */

static struct file g_file;
static char g_text[8192];
static ssize_t say(const char *line) { return g_ops->write_file(NULL, &g_file, 0, line, strlen(line)); }
/* The station's line of the state without its end, or "". */
static const char *link_line(void)
{
    static char line[256];
    ssize_t n = g_ops->read_file(NULL, &g_file, 0, g_text, sizeof(g_text) - 1);
    EXPECT(n >= 0);
    g_text[n < 0 ? 0 : n] = '\0';
    EXPECT(g_ops->read_file(NULL, &g_file, 0, g_text + sizeof(g_text) - 1, 1) == 0);
    line[0] = '\0';
    const char *at = strstr(g_text, "link ");
    if (at != NULL)
        snprintf(line, sizeof(line), "%.*s", (int)(strchr(at, '\n') - at), at);
    return line;
}
#define NAME "436f736d6f4e6574"
#define PASS "636f727265637420686f7273652062617474657279"
#define LINK "link wlan0 "
#define AP_TEXT "00:1d:7e:aa:bb:cc 6 -47 "

static bool g_begun;
static void begin(void)
{
    if (!g_begun) {
        unhex(g_aa, V_AA), unhex(g_spa, V_SPA), unhex(g_far, S_FAR), unhex(g_pmk, V_PMK);
        unhex(g_anonce, V_ANONCE), unhex(g_snonce, V_SNONCE);
        mbuf_init();
        EXPECT(wlan_dev_init() == 0 && g_ops != NULL && g_threads == 1);
        EXPECT(wlan_dev_init() == 0 && g_threads == 1);   /* asked twice, one worker */
        g_begun = true;
    }
    memcpy(g_random, g_snonce, 32);
    g_nonblock = true;
    g_while_waiting = NULL;
    g_tune_rc = g_assoc_rc = g_tx_rc = 0;
    g_nsent = 0;
    g_no_buffer = -1;
    g_carrier = false;
    g_carrier_changes = 0;
    g_scans = g_tunes = g_assocs = g_drv_leaves = g_ups = 0;
    g_dev = wlan_register(&g_cookie, &g_drv, g_spa);
    EXPECT(g_dev == 0 && g_nif != NULL && strcmp(link_line(), "") == 0);
}
static void end(void)
{
    wlan_unregister((uint32_t)g_dev);
    EXPECT(g_unregistered == g_registered && g_nif == NULL && g_live == 0 && g_bufs == 0);
    EXPECT(harness_locks_held() == 0);
    work();   /* nothing is left for the worker */
    EXPECT(g_bufs == 0);
    g_dev = -1;
    g_now += 1000 * SECOND;
}

/* The station is asked to join the network, which was heard; the first request is out. */
static void ask(bool secure)
{
    unsigned tunes = g_tunes;
    beacon(secure, g_rsn, sizeof(g_rsn));
    g_nsent = 0;
    if (secure)
        EXPECT(say("join " NAME " " PASS) > 0);
    else
        EXPECT(say("join " NAME) > 0);
    EXPECT(g_tunes == tunes + 1 && g_nsent == 1 && g_sent[0].len == 30 && g_sent[0].frame[0] == 0xb0);
}
/* The access point takes the station: both answers. */
static void take(void)
{
    auth_answer(0);
    work();
    assoc_answer(0, 1);
    work();
}
/* A whole joining with keys the access point makes of `anonce`; the frames out are counted from 0 again after. */
static void join_with(const uint8_t *anonce)
{
    static const uint8_t gtk[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1 };
    uint8_t msg[300], data[128], rsn[22] = { 0x30, 0x14 };
    const uint8_t *answer = NULL;
    size_t n;
    memcpy(rsn + 2, g_rsn, 20);
    ask(true);
    take();
    g_nsent = 0;
    eapol_down(msg, ap_key(msg, 0x008a, 1, anonce, NULL, 0, NULL));
    work();
    n = eapol_up(0, &answer);
    EXPECT(n == 99 + 22);
    ap_derive(g_pmk, anonce, n != 0 ? answer + 17 : anonce);
    EXPECT(n != 0 && ap_checks(answer, n));
    n = ap_wrap(data, rsn, 22, gtk, 1);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, anonce, data, n, g_ap.kck));
    work();
    EXPECT(g_nsent == 2 && eapol_up(1, &answer) == 99 && ap_checks(answer, 99));
    EXPECT(wlan_sta_settled(0) == 1 && g_carrier);
    g_nsent = 0;
}

/* An Ethernet frame from the stack: to `dst`, of `type`, with `n` bytes of payload. What the interface says. */
static int transmit(const uint8_t *dst, uint16_t type, const uint8_t *payload, size_t n)
{
    struct mbuf *m = m_getcl();
    uint8_t head[14];
    EXPECT(m != NULL);
    memcpy(head, dst, 6);
    memcpy(head + 6, g_spa, 6);
    head[12] = (uint8_t)(type >> 8), head[13] = (uint8_t)type;
    EXPECT(m_append(m, head, 14) == 0 && (n == 0 || m_append(m, payload, (uint32_t)n) == 0));
    return g_nif->ops->transmit(g_nif, m);
}
/* What the stack was handed last is the Ethernet frame from `src` to `dst` with the model's payload. */
static bool up_is(const uint8_t *dst, const uint8_t *src)
{
    uint8_t payload[100];
    size_t n = unhex(payload, S_PAYLOAD_DOWN);
    return g_up_len == 14 + n && memcmp(g_up, dst, 6) == 0 && memcmp(g_up + 6, src, 6) == 0 && g_up[12] == 0x08 &&
           g_up[13] == 0x00 && memcmp(g_up + 14, payload, n) == 0;
}

/* ---- the tests ---- */

/* An open network, from the request to the leaving. */
static void test_open(void)
{
    uint8_t payload[100];
    size_t n = unhex(payload, S_PAYLOAD_UP);
    begin();
    /* Before anything is asked: nowhere to send, nothing to say, and nothing happens with time. */
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENETUNREACH && g_bufs == 0);
    EXPECT(wlan_sta_settled(0) == -ENOTCONN && wlan_sta_settled(2) == -ENODEV);
    g_now += 100 * SECOND;
    EXPECT(work() == IDLE);   /* and the worker asks to be run only when something wakes it */
    EXPECT(g_nsent == 0 && g_tunes == 0);

    unsigned leaves = g_drv_leaves;
    ask(false);
    EXPECT(work() <= SECOND);   /* a network is wanted: time matters again */
    /* The driver is told where to listen, as the beacon said. */
    EXPECT(memcmp(g_tuned.bssid, g_aa, 6) == 0 && g_tuned.channel == 6 && g_tuned.band == 0 && g_tuned.interval == 100);
    EXPECT(g_tuned.capability == (CAP_ESS | CAP_SHORT_SLOT) && g_tuned.nrates == 12 && g_tuned.rates[0] == 0x82);
    /* The authentication's first frame: to the access point, the open system's. */
    static const uint8_t auth[6] = { 0, 0, 1, 0, 0, 0 };
    EXPECT(memcmp(g_sent[0].frame + 4, g_aa, 6) == 0 && memcmp(g_sent[0].frame + 10, g_spa, 6) == 0);
    EXPECT(memcmp(g_sent[0].frame + 16, g_aa, 6) == 0 && memcmp(g_sent[0].frame + 24, auth, 6) == 0);
    EXPECT(strcmp(link_line(), LINK "joining " AP_TEXT "error=0 rx=0 tx=0 dropped=0 " NAME) == 0);
    EXPECT(wlan_sta_settled(0) == 0 && !g_carrier);
    /* While it asks, the stack's frames have nowhere to go. */
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENETUNREACH);

    /* An answer that is not the second frame of the open system's is none; nor one for somebody else. */
    header(0xb0, 0, g_spa, g_aa, g_aa);
    put16(0), put16(1), put16(0);
    deliver();
    header(0xb0, 0, g_far, g_aa, g_aa);
    put16(0), put16(2), put16(0);
    deliver();
    work();
    EXPECT(g_nsent == 1);
    auth_answer(0);
    work();
    /* The association request: what the station can do, the name, the rates (those the access point calls basic
     * marked so), and no RSN element. */
    static const uint8_t want[] = { 0x21, 0x04, 10, 0, 0, 8, 'C', 'o', 's', 'm', 'o', 'N', 'e', 't',
                                    1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 50, 4, 0x30, 0x48, 0x60, 0x6c };
    EXPECT(g_nsent == 2 && g_sent[1].frame[0] == 0x00 && g_sent[1].len == 24 + sizeof(want));
    EXPECT(memcmp(g_sent[1].frame + 24, want, sizeof(want)) == 0 && memcmp(g_sent[1].frame + 4, g_aa, 6) == 0);
    EXPECT(g_assocs == 0 && wlan_sta_settled(0) == 0);
    unsigned wakes = g_wakes;
    assoc_answer(0, 5);
    work();
    EXPECT(g_assocs == 1 && g_aid == 5 && g_carrier && wlan_sta_settled(0) == 1 && g_wakes > wakes);
    EXPECT(strcmp(link_line(), LINK "joined " AP_TEXT "error=0 rx=0 tx=0 dropped=0 " NAME) == 0);
    /* Answers that come again change nothing. */
    auth_answer(0);
    assoc_answer(0, 9);
    work();
    EXPECT(g_assocs == 1 && g_nsent == 2);

    /* Up: the Ethernet frame as a data frame to the access point, the type behind the header of RFC 1042. */
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && g_nsent == 3 && g_bufs == 0);
    const uint8_t *f = g_sent[2].frame;
    EXPECT(g_sent[2].len == 32 + n && f[0] == 0x08 && f[1] == 0x01 && memcmp(f + 4, g_aa, 6) == 0);
    EXPECT(memcmp(f + 10, g_spa, 6) == 0 && memcmp(f + 16, g_far, 6) == 0 && memcmp(f + 24, g_snap, 6) == 0);
    EXPECT(f[30] == 0x08 && f[31] == 0x00 && memcmp(f + 32, payload, n) == 0);
    /* The longest the interface carries goes; one byte more does not, nor a frame without its header. */
    static uint8_t big[1501];
    EXPECT(transmit(g_far, 0x0800, big, 1500) == 0 && g_sent[3].len == 32 + 1500);
    EXPECT(transmit(g_far, 0x0800, big, 1501) == -EMSGSIZE && g_nsent == 4 && g_bufs == 0);
    struct mbuf *runt = m_getcl();
    EXPECT(m_append(runt, big, 13) == 0 && g_nif->ops->transmit(g_nif, runt) == -EMSGSIZE);
    /* What the driver says of a frame is the interface's answer; without a buffer, that. */
    g_tx_rc = -ENOBUFS;
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENOBUFS);
    g_tx_rc = 0;
    g_no_buffer = 2;   /* the stack's own two, then the station's */
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENOBUFS && g_bufs == 0);
    g_no_buffer = -1;
    EXPECT(strstr(link_line(), " rx=0 tx=2 dropped=0 ") != NULL);

    /* Down: a data frame from the access point is the stack's as an Ethernet frame. */
    uint8_t down[100];
    size_t dn = unhex(down, S_PAYLOAD_DOWN);
    static const uint8_t ip[2] = { 0x08, 0x00 };
    header(0x08, 0x02, g_spa, g_aa, g_far);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    work();
    EXPECT(g_ups == 1 && up_is(g_spa, g_far) && g_bufs == 0 && g_refs == 1);
    /* To everybody, and with a QoS header. */
    header(0x88, 0x02, g_all, g_aa, g_far);
    put16(0x0005);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    work();
    EXPECT(g_ups == 2 && up_is(g_all, g_far));
    /* Not the stack's: a frame for another station, one of another network, one that does not come from an access
     * point, the station's own broadcast as the access point repeats it, one without the header that names a type,
     * an empty one, a fragment, an aggregate, one that says it is encrypted, and the handshake's on a network that
     * has none. */
    header(0x08, 0x02, g_far, g_aa, g_far);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    header(0x08, 0x02, g_spa, g_far, g_far);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    header(0x08, 0x01, g_spa, g_aa, g_far);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    work();
    EXPECT(g_ups == 2 && strstr(link_line(), " rx=2 tx=2 dropped=0 ") != NULL);
    header(0x08, 0x02, g_all, g_aa, g_spa);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    work();
    EXPECT(g_ups == 2 && strstr(link_line(), " rx=2 tx=2 dropped=1 ") != NULL);
    header(0x08, 0x02, g_spa, g_aa, g_far);
    put(ip, 2), put(down, dn);
    deliver();
    header(0x48, 0x02, g_spa, g_aa, g_far);   /* "nothing to send" */
    deliver();
    header(0x08, 0x02, g_spa, g_aa, g_far);
    g_frame[22] = 0x01;   /* a second fragment */
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    header(0x08, 0x06, g_spa, g_aa, g_far);   /* more fragments follow */
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    header(0x88, 0x02, g_spa, g_aa, g_far);
    put16(0x0080);   /* several frames in one */
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    header(0x08, 0x42, g_spa, g_aa, g_far);
    put(g_snap, 6), put(ip, 2), put(down, dn);
    deliver();
    work();
    EXPECT(g_ups == 2 && g_bufs == 0);
    unsigned sent = g_nsent;
    eapol_down_hex(V_MSG1);
    work();
    EXPECT(g_nsent == sent && g_ups == 2);

    /* Leaving: the access point is told, the driver lets go, the link is down, and nothing is wanted. */
    g_nsent = 0;
    EXPECT(say("leave") == 5);
    static const uint8_t bye[2] = { 3, 0 };
    EXPECT(g_nsent == 1 && g_sent[0].frame[0] == 0xc0 && g_sent[0].len == 26 && memcmp(g_sent[0].frame + 24, bye, 2) == 0);
    EXPECT(g_drv_leaves == leaves + 1 && !g_carrier && strcmp(link_line(), "") == 0);
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENETUNREACH);
    g_now += 100 * SECOND;
    EXPECT(work() == IDLE);
    EXPECT(g_nsent == 1 && wlan_sta_settled(0) == -ENOTCONN);
    EXPECT(say("leave") == 5 && g_nsent == 1 && g_drv_leaves == leaves + 1);   /* twice is once */
    end();
}

/* A network with a passphrase, frame by frame against the model: what the station sends is the model's byte for
 * byte, and it takes what the model's access point sends. */
static void test_model(void)
{
    uint8_t payload[100];
    size_t n = unhex(payload, S_PAYLOAD_UP);
    begin();
    ask(true);
    auth_answer(0);
    work();
    /* The association request says "encrypted", and carries the RSN element the handshake will repeat. */
    uint8_t rsn[22];
    unhex(rsn, V_RSN);
    EXPECT(g_nsent == 2 && g_sent[1].len == 24 + 30 + 22 && g_sent[1].frame[24] == 0x31 && g_sent[1].frame[25] == 0x04);
    EXPECT(memcmp(g_sent[1].frame + 24 + 30, rsn, 22) == 0);
    assoc_answer(0, 1);
    work();
    /* Taken, and not joined before the keys: no link for the stack, nothing of the stack's goes out. */
    EXPECT(g_assocs == 1 && wlan_sta_settled(0) == 0 && !g_carrier);
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENETUNREACH);
    EXPECT(strcmp(link_line(), LINK "joining " AP_TEXT "error=0 rx=0 tx=0 dropped=0 " NAME) == 0);

    /* The first message; the second is the model's, with the station's number and the check under the new key. */
    eapol_down_hex(V_MSG1);
    work();
    EXPECT(g_nsent == 3 && eapol_up_is(2, V_MSG2) && wlan_sta_settled(0) == 0);
    /* Data before the keys is nobody's, in either direction (the frame down is counted as not taken). */
    deliver_hex(S_DOWN1);
    work();
    EXPECT(g_ups == 0 && transmit(g_far, 0x0800, payload, n) == -ENETUNREACH);
    /* The third; the fourth is the model's and goes out as the third came, not encrypted. Then: joined. */
    eapol_down_hex(V_MSG3);
    work();
    EXPECT(g_nsent == 4 && eapol_up_is(3, V_MSG4) && wlan_sta_settled(0) == 1 && g_carrier);
    EXPECT(strcmp(link_line(), LINK "joined " AP_TEXT "error=0 rx=0 tx=0 dropped=1 " NAME) == 0);

    /* Up: the first frame under the pairwise key has packet number 1. */
    g_nsent = 0;
    unsigned ups = g_ups;
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && sent_is(0, S_UP1));
    /* Down: decrypted, and the stack's. The same frame again is a recording: dropped. */
    deliver_hex(S_DOWN1);
    work();
    EXPECT(g_ups == ups + 1 && up_is(g_spa, g_far));
    deliver_hex(S_DOWN1);
    work();
    EXPECT(g_ups == ups + 1 && strstr(link_line(), " rx=1 tx=1 dropped=2 ") != NULL);
    /* A traffic class counts its own packet numbers (12.5.3.4.4): 2 in class 3 is new, once. */
    deliver_hex(S_DOWN_QOS);
    work();
    EXPECT(g_ups == ups + 2 && up_is(g_spa, g_far));
    deliver_hex(S_DOWN_QOS);
    work();
    EXPECT(g_ups == ups + 2);
    /* One bit of the encrypted part changed, and one of the header that the check covers: not the stack's, and no
     * packet number is used up by them. */
    g_len = unhex(g_frame, S_DOWN_QOS);
    g_frame[40] ^= 1;
    deliver();
    g_len = unhex(g_frame, S_DOWN_QOS);
    g_frame[16] ^= 1;
    deliver();
    work();
    EXPECT(g_ups == ups + 2 && strstr(link_line(), " dropped=5 ") != NULL);
    /* Not encrypted on a network that is: not the stack's, whatever it says. */
    static const uint8_t ip[2] = { 0x08, 0x00 };
    header(0x08, 0x02, g_spa, g_aa, g_far);
    put(g_snap, 6), put(ip, 2), put(payload, n);
    deliver();
    work();
    EXPECT(g_ups == ups + 2 && strstr(link_line(), " dropped=6 ") != NULL);

    /* The group's frames, under the group's key: its packet numbers begin after the one the third message gave
     * (10), and the station's own broadcast coming back is not news. */
    deliver_hex(S_GROUP_OLD);
    work();
    EXPECT(g_ups == ups + 2);
    deliver_hex(S_GROUP_OK);
    work();
    EXPECT(g_ups == ups + 3 && up_is(g_all, g_far));
    deliver_hex(S_GROUP_OK);
    deliver_hex(S_GROUP_ECHO);
    work();
    EXPECT(g_ups == ups + 3 && strstr(link_line(), " rx=3 tx=1 dropped=9 ") != NULL);

    /* The group's key changes: the message comes encrypted, the answer is the model's, encrypted, with the next
     * packet number. The new key's frames are taken, and the old key's still (it is another number's). */
    deliver_hex(S_REKEY_IN);
    work();
    EXPECT(g_nsent == 2 && sent_is(1, S_REKEY_OUT));
    deliver_hex(S_GROUP2_OK);
    work();
    EXPECT(g_ups == ups + 4 && up_is(g_all, g_far));
    /* The same message again is older than what was seen: no answer, no change. */
    deliver_hex(S_REKEY_IN);
    work();
    EXPECT(g_nsent == 2);

    /* The third message again, as an access point sends it that did not hear the fourth, with a newer counter. It
     * is answered, and the key that is in use stays in use as it is: the next frame out has the next packet number,
     * not 1 again, and frames taken once are not taken again. (Reinstalling the key here is the attack of
     * "Key Reinstallation Attacks", Vanhoef and Piessens, 2017.) */
    deliver_hex(S_MSG3_AGAIN);
    work();
    EXPECT(g_nsent == 3 && sent_is(2, S_MSG4_AGAIN));
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && sent_is(3, S_UP2));
    deliver_hex(S_DOWN1);
    deliver_hex(S_GROUP_OK);
    deliver_hex(S_GROUP2_OK);
    work();
    EXPECT(g_ups == ups + 4 && wlan_sta_settled(0) == 1);
    /* The third message as it first came, not encrypted, is nothing once there are keys; nor a first message that
     * anybody can write, which would otherwise put the handshake's state in a stranger's hands. */
    eapol_down_hex(V_MSG3);
    eapol_down_hex(V_MSG1);
    work();
    EXPECT(g_nsent == 4 && wlan_sta_settled(0) == 1);
    /* Nor one with a counter above every counter seen, which is all that an unencrypted frame can get right. */
    uint8_t forged[300];
    static const uint8_t stranger[32] = { 0x66 };
    eapol_down(forged, ap_key(forged, 0x008a, 1000, stranger, NULL, 0, NULL));
    work();
    EXPECT(g_nsent == 4 && wlan_sta_settled(0) == 1);
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && g_nsent == 5 && g_sent[4].frame[24] == 5);

    /* Leaving: the farewell goes out, and the keys with the network. */
    g_nsent = 0;
    EXPECT(say("leave wlan0") == 11 && g_nsent == 1 && g_sent[0].frame[0] == 0xc0 && !g_carrier);
    deliver_hex(S_DOWN_QOS);
    work();
    EXPECT(g_ups == ups + 4 && g_bufs == 0);
    end();
}

/* Requests that get no answer, and answers that say no. */
static void test_unanswered(void)
{
    begin();
    unsigned leaves = g_drv_leaves, tunes;
    ask(true);
    /* The request again after half a second, three times in all; then the try is over, and the driver lets go. */
    g_now += 499 * MS;
    work();
    EXPECT(g_nsent == 1);
    g_now += 1 * MS;
    EXPECT(work() == 500 * MS && g_nsent == 2 && g_sent[1].frame[0] == 0xb0);
    g_now += 500 * MS;
    work();
    EXPECT(g_nsent == 3 && wlan_sta_settled(0) == 0);
    g_now += 500 * MS;
    work();
    EXPECT(g_nsent == 3 && wlan_sta_settled(0) == -ETIMEDOUT && g_drv_leaves == leaves + 1);
    EXPECT(strcmp(link_line(), LINK "down " AP_TEXT "error=-110 rx=0 tx=0 dropped=0 " NAME) == 0);
    /* The network stays wanted: ten seconds later it is tried again, from the start. */
    tunes = g_tunes;
    g_now += 9 * SECOND;
    work();
    EXPECT(g_tunes == tunes && g_nsent == 3);
    g_now += 1 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 1 && g_nsent == 4 && g_sent[3].frame[0] == 0xb0 && wlan_sta_settled(0) == 0);

    /* The association request the same way. */
    auth_answer(0);
    work();
    EXPECT(g_nsent == 5 && g_sent[4].frame[0] == 0x00);
    g_now += 500 * MS;
    work();
    g_now += 500 * MS;
    work();
    EXPECT(g_nsent == 7 && g_sent[6].frame[0] == 0x00 && wlan_sta_settled(0) == 0);
    g_now += 500 * MS;
    work();
    /* The access point had taken the authentication, so it is told that the station goes. */
    EXPECT(g_nsent == 8 && g_sent[7].frame[0] == 0xc0 && wlan_sta_settled(0) == -ETIMEDOUT && g_drv_leaves == leaves + 2);

    /* An access point that takes the station and begins no handshake: five seconds. */
    g_now += 10 * SECOND;
    work();
    g_nsent = 0;
    take();
    EXPECT(g_nsent == 1 && wlan_sta_settled(0) == 0);
    g_now += 4999 * MS;
    work();
    EXPECT(wlan_sta_settled(0) == 0);
    g_now += 1 * MS;
    work();
    EXPECT(wlan_sta_settled(0) == -ETIMEDOUT && g_nsent == 2 && g_sent[1].frame[0] == 0xc0);

    /* Answers that say no: the status is in the log, the try is over, the next comes in ten seconds. */
    g_now += 10 * SECOND;
    work();
    auth_answer(13);
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNREFUSED);
    g_now += 10 * SECOND;
    work();
    auth_answer(0);
    work();
    unsigned assocs = g_assocs;
    assoc_answer(17, 0);   /* "no room for another station" */
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNREFUSED && g_assocs == assocs);
    /* A driver that cannot finish the association. */
    g_now += 10 * SECOND;
    work();
    g_assoc_rc = -EIO;
    take();
    EXPECT(wlan_sta_settled(0) == -EIO && g_assocs == assocs + 1);
    g_assoc_rc = 0;
    /* A driver that cannot tune when the try comes: the next try is in ten seconds again. */
    g_tune_rc = -EIO;
    tunes = g_tunes;
    g_now += 10 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 1 && wlan_sta_settled(0) == -EIO);
    g_now += 9 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 1);
    g_tune_rc = 0;
    g_now += 1 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 2 && wlan_sta_settled(0) == 0);

    /* Asked while the driver cannot: the command says so, and nothing is wanted. */
    EXPECT(say("leave") == 5);
    beacon(true, g_rsn, sizeof(g_rsn));
    g_tune_rc = -ENOTSUP;
    EXPECT(say("join " NAME " " PASS) == -ENOTSUP && wlan_sta_settled(0) == -ENOTSUP);
    g_tune_rc = 0;
    tunes = g_tunes;
    g_now += 100 * SECOND;
    work();
    EXPECT(g_tunes == tunes);
    end();
}

/* A passphrase that is not the network's: the access point cannot say so, and shows it in one of three ways. */
static void test_wrong_passphrase(void)
{
    static const uint8_t other[32] = { 1, 2, 3 };
    uint8_t msg[300];
    const uint8_t *answer = NULL;
    begin();
    /* It sends the first message again, and again: after the third repeat the station stops asking, for good. */
    ask(true);
    take();
    g_nsent = 0;
    size_t n = ap_key(msg, 0x008a, 1, other, NULL, 0, NULL);
    eapol_down(msg, n);
    work();
    EXPECT(g_nsent == 1 && eapol_up(0, &answer) == 121);
    for (int i = 0; i < 3; i++) {
        EXPECT(wlan_sta_settled(0) == 0);
        eapol_down(msg, n);
        work();
    }
    /* Each repeat got the same answer (the same number of the station's: it is no new handshake). */
    EXPECT(g_nsent == 5 && g_sent[3].len == g_sent[0].len && memcmp(g_sent[3].frame, g_sent[0].frame, g_sent[0].len) == 0);
    EXPECT(g_sent[4].frame[0] == 0xc0 && wlan_sta_settled(0) == -EKEYREJECTED && !g_carrier);
    EXPECT(strcmp(link_line(), LINK "down " AP_TEXT "error=-129 rx=0 tx=0 dropped=0 " NAME) == 0);
    unsigned tunes = g_tunes;
    g_now += 100 * SECOND;
    work();
    EXPECT(g_tunes == tunes);

    /* It sends the station away after the second message. */
    ask(true);
    take();
    eapol_down(msg, n);
    work();
    farewell(0xc0, g_spa, 2);
    work();
    EXPECT(wlan_sta_settled(0) == -EKEYREJECTED);
    g_now += 100 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 1);

    /* It says nothing more until the handshake's time is over. */
    ask(true);
    take();
    eapol_down(msg, n);
    work();
    g_now += 5 * SECOND;
    work();
    EXPECT(wlan_sta_settled(0) == -EKEYREJECTED);

    /* Sent away before the second message, that is something else: the access point's choice, tried again. */
    ask(true);
    take();
    farewell(0xa0, g_spa, 8);
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNRESET);
    g_now += 10 * SECOND;
    work();
    EXPECT(g_tunes == tunes + 4 && wlan_sta_settled(0) == 0);
    end();
}

/* What a handshake does not take. */
static void test_refused(void)
{
    static const uint8_t gtk[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1 };
    uint8_t msg[300], data[128], rsn[22] = { 0x30, 0x14 };
    const uint8_t *answer = NULL;
    size_t n;
    memcpy(rsn + 2, g_rsn, 20);
    begin();
    ask(true);
    take();
    g_nsent = 0;
    /* No first message: one that asks for no answer, one marked as an error or a request, one with a descriptor
     * that is not this handshake's, one cut short. */
    eapol_down(msg, ap_key(msg, 0x000a, 1, g_anonce, NULL, 0, NULL));
    eapol_down(msg, ap_key(msg, 0x048a, 1, g_anonce, NULL, 0, NULL));
    eapol_down(msg, ap_key(msg, 0x088a, 1, g_anonce, NULL, 0, NULL));
    eapol_down(msg, ap_key(msg, 0x0089, 1, g_anonce, NULL, 0, NULL));
    eapol_down(msg, ap_key(msg, 0x008a, 1, g_anonce, NULL, 0, NULL) - 1);
    /* A third message before any first has nothing to be checked with. */
    ap_derive(g_pmk, g_anonce, g_snonce);
    n = ap_wrap(data, rsn, 22, gtk, 1);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck));
    work();
    EXPECT(g_nsent == 0 && wlan_sta_settled(0) == 0);

    eapol_down(msg, ap_key(msg, 0x008a, 1, g_anonce, NULL, 0, NULL));
    work();
    EXPECT(g_nsent == 1 && eapol_up(0, &answer) == 121 && ap_checks(answer, 121));
    /* Third messages that are none: a check that is not the key's, another access point's number, key data that
     * is not encrypted, key data that does not unwrap, none of the group's key in it. Each leaves the handshake
     * where it was. */
    n = ap_wrap(data, rsn, 22, gtk, 1);
    size_t len = ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck);
    msg[81] ^= 1;
    eapol_down(msg, len);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_snonce, data, n, g_ap.kck));
    eapol_down(msg, ap_key(msg, 0x03ca, 2, g_anonce, data, n, g_ap.kck));
    data[n - 1] ^= 1;
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck));
    n = ap_wrap(data, rsn, 22, NULL, 0);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck));
    work();
    EXPECT(g_nsent == 1 && wlan_sta_settled(0) == 0 && !g_carrier);
    /* The real one still ends it. */
    n = ap_wrap(data, rsn, 22, gtk, 1);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck));
    work();
    EXPECT(g_nsent == 2 && eapol_up(1, &answer) == 99 && ap_checks(answer, 99) && wlan_sta_settled(0) == 1);
    EXPECT(say("leave") == 5);

    /* An access point whose third message, under the key, names other ciphers than its beacon did: somebody
     * changed one of the two on the way. No keys, no link, and no second try. */
    uint8_t weaker[22];
    memcpy(weaker, rsn, 22);
    weaker[13] = 0x02;   /* TKIP for the pair */
    ask(true);
    take();
    g_nsent = 0;
    eapol_down(msg, ap_key(msg, 0x008a, 1, g_anonce, NULL, 0, NULL));
    work();
    n = ap_wrap(data, weaker, 22, gtk, 1);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, n, g_ap.kck));
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNABORTED && !g_carrier && g_nsent == 2 && g_sent[1].frame[0] == 0xc0);
    unsigned tunes = g_tunes;
    g_now += 100 * SECOND;
    work();
    EXPECT(g_tunes == tunes);
    end();
}

/* A network that goes, and comes back. */
static void test_lost(void)
{
    static const uint8_t first[32] = { 0x11 }, second[32] = { 0x22 };
    uint8_t payload[100];
    size_t n = unhex(payload, S_PAYLOAD_UP);
    begin();
    unsigned leaves = g_drv_leaves;
    join_with(first);
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && transmit(g_far, 0x0800, payload, n) == 0);
    EXPECT(g_nsent == 2 && g_sent[1].frame[24] == 2);   /* the second packet number under this key */
    uint8_t old[16];
    memcpy(old, g_ap.tk, 16);

    /* As long as its beacons come, it is there; other networks' beacons do not count. */
    for (int i = 0; i < 5; i++) {
        g_now += 8 * SECOND;
        beacon(true, g_rsn, sizeof(g_rsn));
        work();
        EXPECT(wlan_sta_settled(0) == 1);
    }
    g_now += 8 * SECOND;
    g_aa[5] ^= 1;
    beacon(true, g_rsn, sizeof(g_rsn));
    g_aa[5] ^= 1;
    work();
    EXPECT(wlan_sta_settled(0) == 1);
    /* Ten seconds without one: gone. The driver lets go, the link is down, and nothing is said to an access point
     * that is not there. */
    g_now += 2 * SECOND + 1;
    work();
    EXPECT(wlan_sta_settled(0) == -EHOSTUNREACH && !g_carrier && g_drv_leaves == leaves + 1 && g_nsent == 2);
    EXPECT(strcmp(link_line(), LINK "down " AP_TEXT "error=-113 rx=0 tx=2 dropped=0 " NAME) == 0);
    EXPECT(transmit(g_far, 0x0800, payload, n) == -ENETUNREACH);

    /* Ten seconds later it is asked again, and joined with new keys: the access point's number is another, the
     * station's too, and the packet numbers begin again under the new key. */
    memset(g_random, 0x5a, 32);
    g_now += 10 * SECOND;
    work();
    EXPECT(g_nsent == 3 && g_sent[2].frame[0] == 0xb0);
    uint8_t msg[300], data[128], rsn[22] = { 0x30, 0x14 };
    static const uint8_t gtk[16] = { 1, 1, 2, 3, 5, 8 };
    const uint8_t *answer = NULL;
    memcpy(rsn + 2, g_rsn, 20);
    take();
    g_nsent = 0;
    eapol_down(msg, ap_key(msg, 0x008a, 1, second, NULL, 0, NULL));
    work();
    EXPECT(eapol_up(0, &answer) == 121 && memcmp(answer + 17, g_random, 32) == 0);
    ap_derive(g_pmk, second, g_random);
    EXPECT(ap_checks(answer, 121) && memcmp(old, g_ap.tk, 16) != 0);
    size_t dn = ap_wrap(data, rsn, 22, gtk, 2);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, second, data, dn, g_ap.kck));
    work();
    EXPECT(wlan_sta_settled(0) == 1 && g_carrier);
    g_nsent = 0;
    EXPECT(transmit(g_far, 0x0800, payload, n) == 0 && g_sent[0].frame[24] == 1 && (g_sent[0].frame[1] & 0x40) != 0);
    EXPECT(strstr(link_line(), "joined") != NULL && strstr(link_line(), " error=0 ") != NULL);

    /* Sent away while joined (to this station, or to everybody): down, and tried again. */
    farewell(0xc0, g_spa, 4);
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNRESET && !g_carrier && g_drv_leaves == leaves + 2);
    g_now += 10 * SECOND;
    work();
    EXPECT(wlan_sta_settled(0) == 0);
    EXPECT(say("leave") == 5);
    join_with(first);
    farewell(0xa0, g_all, 4);
    work();
    EXPECT(wlan_sta_settled(0) == -ECONNRESET);
    /* A farewell for another station, or from another network, is not this one's. */
    EXPECT(say("leave") == 5);
    join_with(second);
    farewell(0xc0, g_far, 4);
    g_aa[5] ^= 1;
    farewell(0xc0, g_spa, 4);
    g_aa[5] ^= 1;
    work();
    EXPECT(wlan_sta_settled(0) == 1);

    /* Asked to join again while joined: the old network is left first, then the new one asked. */
    g_nsent = 0;
    unsigned before = g_drv_leaves;
    beacon(true, g_rsn, sizeof(g_rsn));
    EXPECT(say("join " NAME " " PASS) > 0);
    EXPECT(g_nsent == 2 && g_sent[0].frame[0] == 0xc0 && g_sent[1].frame[0] == 0xb0 && g_drv_leaves == before + 1);
    EXPECT(!g_carrier && wlan_sta_settled(0) == 0);
    end();
}

/* More frames than the station holds, frames that are none, and an adapter that goes with frames waiting. */
static void test_flood(void)
{
    static const uint8_t ip[2] = { 0x08, 0x00 };
    begin();
    ask(false);
    take();
    EXPECT(wlan_sta_settled(0) == 1);
    /* Thirty-two wait for the worker; the rest are counted and gone. */
    for (int i = 0; i < 40; i++) {
        header(0x08, 0x02, g_spa, g_aa, g_far);
        put(g_snap, 6), put(ip, 2), put(g_snap, 6);
        deliver();
    }
    EXPECT(g_bufs == 64 && strstr(link_line(), " rx=0 tx=0 dropped=8 ") != NULL);
    unsigned ups = g_ups;
    work();
    EXPECT(g_ups == ups + 32 && g_bufs == 0 && strstr(link_line(), " rx=32 tx=0 dropped=8 ") != NULL);
    /* Without a buffer a frame is not kept, and nothing else happens. */
    g_no_buffer = 0;
    deliver();
    g_no_buffer = 1;
    deliver();
    g_no_buffer = -1;
    work();
    EXPECT(g_ups == ups + 32 && g_bufs == 0);
    /* No frames: shorter than a header, longer than any the station takes, a control frame. */
    g_len = 23;
    deliver();
    g_len = 1601;
    deliver();
    header(0xd4, 0x00, g_spa, g_aa, g_aa);
    deliver();
    EXPECT(g_bufs == 0);
    /* The longest that is one. */
    header(0x08, 0x02, g_spa, g_aa, g_far);
    put(g_snap, 6), put(ip, 2);
    g_len = 1600;
    deliver();
    work();
    EXPECT(g_ups == ups + 33 && g_up_len == 14 + 1600 - 32);

    /* The adapter goes with frames waiting and a frame of the stack's on its way: all are freed, the driver is not
     * called for a farewell, and the worker finds nothing. */
    for (int i = 0; i < 5; i++)
        deliver();
    EXPECT(g_bufs == 10);
    g_nsent = 0;
    unsigned leaves = g_drv_leaves;
    end();
    EXPECT(g_nsent == 0 && g_drv_leaves == leaves && wlan_sta_settled(0) == -ENOTCONN);
}

/* A program that waits for `join`: it returns when the network is joined. */
static void ap_plays(void)
{
    uint8_t msg[300], data[128], rsn[22] = { 0x30, 0x14 };
    static const uint8_t gtk[16] = { 7 };
    const uint8_t *answer = NULL;
    memcpy(rsn + 2, g_rsn, 20);
    g_while_waiting = NULL;
    take();
    g_nsent = 0;
    eapol_down(msg, ap_key(msg, 0x008a, 1, g_anonce, NULL, 0, NULL));
    work();
    if (eapol_up(0, &answer) != 121)
        return;
    ap_derive(g_pmk, g_anonce, answer + 17);
    eapol_down(msg, ap_key(msg, 0x13ca, 2, g_anonce, data, ap_wrap(data, rsn, 22, gtk, 1), g_ap.kck));
    work();
}
static void ap_is_silent(void)
{
    for (int i = 0; i < 4; i++) {
        g_now += 500 * MS;
        work();
    }
}
static void test_waiting(void)
{
    begin();
    beacon(true, g_rsn, sizeof(g_rsn));
    g_nonblock = false;
    g_while_waiting = ap_plays;
    EXPECT(say("join " NAME " " PASS) > 0 && wlan_sta_settled(0) == 1 && g_carrier);
    /* And with what ended the try, when it ends. */
    g_while_waiting = ap_is_silent;
    EXPECT(say("join " NAME " " PASS) == -ETIMEDOUT && wlan_sta_settled(0) == -ETIMEDOUT);
    g_nonblock = true;
    end();
}

/* Frames that are almost right: every model frame cut at every length, and with every byte changed, while joined.
 * The sanitizers watch the bounds; here: the station stays joined, keeps no buffer, hands the stack nothing whose
 * check does not hold, and its own packet numbers go on from where they were. */
static void test_almost(void)
{
    static const char *const sealed[] = { S_DOWN1, S_DOWN_QOS, S_GROUP_OK, S_REKEY_IN, S_MSG3_AGAIN, S_GROUP2_OK };
    static const char *const plain[] = { V_MSG1, V_MSG3, V_GROUP1, V_MSG2, V_MSG4 };
    static uint8_t original[1700];
    uint8_t payload[100];
    size_t pn = unhex(payload, S_PAYLOAD_UP);
    begin();
    ask(true);
    take();
    eapol_down_hex(V_MSG1);
    work();
    eapol_down_hex(V_MSG3);
    work();
    EXPECT(wlan_sta_settled(0) == 1);
    g_nsent = 0;
    EXPECT(transmit(g_far, 0x0800, payload, pn) == 0 && sent_is(0, S_UP1));
    unsigned ups = g_ups, whole = 0;
    for (unsigned v = 0; v < sizeof(sealed) / sizeof(sealed[0]) + sizeof(plain) / sizeof(plain[0]); v++) {
        bool is_sealed = v < sizeof(sealed) / sizeof(sealed[0]);
        size_t len;
        if (is_sealed) {
            len = unhex(original, sealed[v]);
        } else {
            uint8_t msg[300];
            static const uint8_t type[2] = { 0x88, 0x8e };
            size_t n = unhex(msg, plain[v - sizeof(sealed) / sizeof(sealed[0])]);
            header(0x08, 0x02, g_spa, g_aa, g_aa);
            put(g_snap, 6), put(type, 2), put(msg, n);
            len = g_len;
            memcpy(original, g_frame, len);
        }
        for (size_t cut = 0; cut < len; cut++) {
            memcpy(g_frame, original, cut);
            g_len = cut;
            deliver();
            g_nsent = 0;
            work();
        }
        for (size_t at = 0; at < len; at++) {
            for (unsigned bit = 0; bit < 8; bit += 7) {
                memcpy(g_frame, original, len);
                g_frame[at] ^= (uint8_t)(1u << bit);
                g_len = len;
                unsigned before = g_ups;
                deliver();
                g_nsent = 0;
                work();
                /* A frame is the stack's only when the changed byte is one the check does not cover: the duration,
                 * the sequence number, and the bits a retransmission sets (12.5.3.3.3). */
                if (g_ups != before) {
                    bool free_bit = at == 2 || at == 3 || at == 23 || (at == 22 && bit == 7) || (at == 1 && bit == 7);
                    EXPECT(is_sealed && free_bit && g_ups == before + 1);
                    whole++;
                }
            }
        }
        EXPECT(wlan_sta_settled(0) == 1 && g_bufs == 0);
    }
    /* Each of the four data frames got through once, in such a copy, and no more: what follows a copy is a
     * recording. (The fourth is under the group's second key, which a copy of the message that brings it set.) */
    EXPECT(g_ups == ups + whole && whole == 4);
    /* The station's own numbering was not touched by any of it: whatever it answered, the next frame of the
     * stack's has a number above the first's, under the same key. */
    g_nsent = 0;
    EXPECT(transmit(g_far, 0x0800, payload, pn) == 0 && g_nsent == 1);
    uint64_t number = g_sent[0].frame[24] | (uint64_t)g_sent[0].frame[25] << 8;
    EXPECT(number > 1 && g_sent[0].frame[28] == 0 && (g_sent[0].frame[27] & 0xc0) == 0);
    EXPECT(strstr(link_line(), "joined") != NULL);
    end();
}

/* What the review of the pull request found. */
static void named_and_done(void)
{
    /* The scan asked for the network by its name, and the network, which keeps its name out of its beacons,
     * answers that. */
    EXPECT(g_asked.ssid_len == 8 && memcmp(g_asked.ssid, "CosmoNet", 8) == 0);
    announce(0x50, g_spa, "CosmoNet", 8);
    g_while_waiting = NULL;
    wlan_scan_done(0, g_asked.id, 0);
}
static void test_review(void)
{
    begin();
    /* A frame that waited for the worker while its network was left and joined again is the earlier try's: it
     * does not answer the new try's question. */
    ask(false);
    auth_answer(0);
    EXPECT(say("leave") > 0);
    ask(false);
    work();
    EXPECT(g_nsent == 1 && g_assocs == 0 && strstr(link_line(), "joining") != NULL && strstr(link_line(), " dropped=1 ") != NULL);
    auth_answer(0);
    work();
    EXPECT(g_nsent == 2 && g_sent[1].frame[0] == 0x00);
    /* The adapter goes while the driver is told of the association: nothing is joined, and no link comes up. */
    g_gone_in_assoc = true;
    assoc_answer(0, 1);
    work();
    g_gone_in_assoc = false;
    EXPECT(g_assocs == 1 && !g_carrier && g_carrier_changes == 0 && wlan_sta_settled(0) == -ENOTCONN);
    EXPECT(strstr(link_line(), "joined") == NULL);
    end();

    /* A join that cannot begin leaves the driver as a join that ended does: it is told to leave, when it refused
     * and when it agreed and the first request could not be sent. */
    begin();
    beacon(false, NULL, 0);
    g_tune_rc = -EIO;
    EXPECT(say("join " NAME) == -EIO && g_tunes == 1 && g_drv_leaves == 1 && wlan_sta_settled(0) == -EIO);
    g_tune_rc = 0;
    g_tx_rc = -ENOBUFS;
    EXPECT(say("join " NAME) == -ENOBUFS && g_tunes == 2 && g_drv_leaves == 2 && g_nsent == 0);
    g_tx_rc = 0;
    end();

    /* A clock that is behind a stamp (another CPU's, or one read before the lock was had) is no time passed, and
     * nothing worse: for the network looked for among those heard, and for the joined network's last beacon. */
    begin();
    beacon(false, NULL, 0);
    g_now -= 2 * SECOND;
    g_nsent = 0;
    EXPECT(say("join " NAME) > 0 && g_tunes == 1 && g_nsent == 1);
    take();
    EXPECT(wlan_sta_settled(0) == 1 && g_carrier);
    g_now += 5 * SECOND;
    beacon(false, NULL, 0);
    g_now -= SECOND;
    work();
    EXPECT(wlan_sta_settled(0) == 1 && g_carrier);
    g_now += SECOND;
    end();

    /* A network that keeps its name to itself: a program that waits for the join has it looked for by name. */
    begin();
    announce(0x80, g_all, "", 0);
    EXPECT(say("join " NAME) == -ENOENT && g_scans == 0);   /* without waiting: not heard, and no scan */
    g_nonblock = false;
    g_while_waiting = named_and_done;
    EXPECT(say("join " NAME) == -ETIMEDOUT);   /* found, asked, and nobody plays the access point here */
    EXPECT(g_scans == 1 && g_tunes == 1 && memcmp(g_tuned.bssid, g_aa, 6) == 0);
    g_nonblock = true;
    end();
}

static const struct host_test tests[] = {
    { "wlansta: an open network", test_open },
    { "wlansta: WPA2, frame by frame against the model", test_model },
    { "wlansta: no answer, and the answer no", test_unanswered },
    { "wlansta: a passphrase that is not the network's", test_wrong_passphrase },
    { "wlansta: what a handshake does not take", test_refused },
    { "wlansta: a network that goes and comes back", test_lost },
    { "wlansta: more frames than it holds", test_flood },
    { "wlansta: a program that waits", test_waiting },
    { "wlansta: frames that are almost right", test_almost },
    { "wlansta: what the review found", test_review },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
