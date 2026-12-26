/*
 * test_disknodes.c - Disks as files in /dev (kernel-services/vfs/disknodes.cee;
 * docs/kernel-services/vfs/design.md, "Disks as files"), against a block
 * layer, a /dev and disks that are the test's.
 *
 * Disks come and go in any order, also while the thread that keeps /dev in
 * step is looking at them; files are opened, read and written at any place
 * and length, and compared with a copy of what each disk should hold. The
 * thread runs whenever something waits for it. Memory and disks fail now and
 * then, and at the end every reference and allocation is given back.
 */

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/loopdev_types.h>
#include <kernel/mutex.h>
#include <kernel/part.h>
#include <kernel/sched.h>
#include <kernel/thread.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

int printf(const char *fmt, ...);
int snprintf(char *to, size_t size, const char *fmt, ...);

#define CHECK(c) ((c) ? (void)0 : harness_fail(__FILE__, __LINE__, #c))   /* in any function */

static uint32_t g_seed = 1;
static uint32_t pick(uint32_t n)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % n;
}
static bool g_troubled;   /* things fail now and then */
static bool trouble(void) { return g_troubled && pick(16) == 0; }

/* ---- disks ---- */

#define DISKS 6u
#define BYTES (256u * 1024u + 512u)

struct disk {
    struct blkdev bd;
    bool registered, gone, claimed;
    unsigned refs;
    uint8_t held[BYTES], should[BYTES];
};
static struct disk g_disks[DISKS];
static void (*g_told)(void);
static unsigned g_writes, g_flushes, g_scans;

static struct disk *disk_of(struct blkdev *bd) { return (struct disk *)bd; }
void blk_on_change(void (*told)(void)) { g_told = told; }
void kobject_get(struct kobject *o) { disk_of((struct blkdev *)o)->refs++; }
void kobject_put(struct kobject *o)
{
    CHECK(disk_of((struct blkdev *)o)->refs > 0);
    disk_of((struct blkdev *)o)->refs--;
}

static bool g_loop_disk;   /* the last disk is loop1's */
static bool g_loop_part;   /* a partition of it */
static void come(unsigned i)
{
    struct disk *d = &g_disks[i];
    if (d->registered || d->refs)
        return;
    d->registered = true;
    d->gone = d->claimed = false;
    d->refs = 1;
    /* Two disks take turns with each name, and are not alike. */
    snprintf(d->bd.name, sizeof(d->bd.name), "vd%c", (char)('a' + i / 2));
    if (g_loop_disk && i == DISKS - 1)
        snprintf(d->bd.name, sizeof(d->bd.name), g_loop_part ? "loop1p1" : "loop1");
    d->bd.sector_size = i % 3 == 0 ? 4096 : 512;
    d->bd.capacity = (BYTES - (i % 2 ? 512 * (1 + pick(9)) : 0)) / d->bd.sector_size;
    d->bd.read_only = false;
    for (unsigned k = 0; k < BYTES; k++)
        d->held[k] = d->should[k] = (uint8_t)(k * (i + 3) + (k >> 9));
    if (g_told)
        g_told();
}
static bool name_taken(unsigned i) { return g_disks[i ^ 1].registered; }

static void go(unsigned i)
{
    struct disk *d = &g_disks[i];
    if (!d->registered)
        return;
    d->registered = false;
    d->gone = true;
    d->refs--;
    if (g_told)
        g_told();
}

static void something_changes(void)
{
    unsigned i = pick(DISKS);
    if (g_disks[i].registered)
        go(i);
    else if (!name_taken(i))
        come(i);
}
static bool g_restless;   /* disks come and go while the thread looks */

bool blk_nth_name(unsigned want, char *name, uint64_t *bytes)
{
    if (g_restless && pick(6) == 0)
        something_changes();
    for (unsigned i = 0, at = 0; i < DISKS; i++)
        if (g_disks[i].registered && at++ == want) {
            memcpy(name, g_disks[i].bd.name, 16);
            *bytes = g_disks[i].bd.capacity * g_disks[i].bd.sector_size;
            return true;
        }
    return false;
}
struct blkdev *blk_find(const char *name)
{
    for (unsigned i = 0; i < DISKS; i++)
        if (g_disks[i].registered && strcmp(g_disks[i].bd.name, name) == 0) {
            g_disks[i].refs++;
            return &g_disks[i].bd;
        }
    return NULL;
}

static int transfer(struct blkdev *bd, uint64_t sector, uint32_t n, void *to, const void *from)
{
    struct disk *d = disk_of(bd);
    CHECK(d->refs > 0 && n > 0 && sector < bd->capacity && n <= bd->capacity - sector);
    if (d->gone)
        return -ENODEV;
    if (trouble())
        return -EIO;
    if (to)
        memcpy(to, d->held + sector * bd->sector_size, (size_t)n * bd->sector_size);
    else
        memcpy(d->held + sector * bd->sector_size, from, (size_t)n * bd->sector_size);
    return 0;
}
int blk_read(struct blkdev *bd, uint64_t s, uint32_t n, void *buf) { return transfer(bd, s, n, buf, NULL); }
int blk_write(struct blkdev *bd, uint64_t s, uint32_t n, const void *buf)
{
    CHECK(!disk_of(bd)->claimed);
    g_writes++;
    return transfer(bd, s, n, NULL, buf);
}
int blk_flush(struct blkdev *bd) { return (void)bd, g_flushes++, 0; }
bool vfs_bdev_mounted(const struct blkdev *bd) { return disk_of((struct blkdev *)bd)->claimed; }
bool blk_part_info(const struct blkdev *bd, struct blk_part_info *out)
{
    if (disk_of((struct blkdev *)bd) != &g_disks[4])
        return false;
    out->start = 40;
    return true;
}
int blk_part_scan(struct blkdev *bd, unsigned *n) { return (void)n, g_scans++, disk_of(bd)->claimed ? -EBUSY : 0; }

/* ---- the numbers of loopdev.cee: three ---- */

static bool g_kept[3];
static int g_opens[3];
static uint32_t g_asked;
static bool g_asked_ro;
static bool g_loops;
void loop_init(void) { g_loops = true; }
int loop_index(const char *name)
{
    return strncmp(name, "loop", 4) == 0 && name[4] >= '0' && name[4] < '3' && !name[5] ? name[4] - '0' : -1;
}
int loop_whole(const char *name)
{
    return strcmp(name, "loop1p1") == 0 ? 1 : loop_index(name);
}
bool loop_name(uint32_t i, char *out)
{
    memset(out, 0, 16);
    if (i < 3 && g_kept[i])
        snprintf(out, 16, "loop%u", i);
    return i < 3;
}
void loop_opened(uint32_t i, bool now) { g_opens[i] += now ? 1 : -1; }
int64_t loop_request(uint32_t i, uint32_t req, uint64_t arg, bool ro)
{
    CHECK(i == 1 && arg == 77);
    g_asked = req, g_asked_ro = ro;
    return 5;
}

/* ---- memory, locks, the user, the audit ---- */

static long g_live;
void *kmalloc(size_t size, unsigned flags)
{
    if (trouble())
        return NULL;
    g_live++;
    void *p = malloc(size);
    return memset(p, (flags & KMEM_ZERO) ? 0 : 0xA5, size);
}
void kfree(void *p)
{
    if (p) {
        g_live--;
        free(p);
    }
}
void mutex_init(struct mutex *m, const char *name) { (void)m, (void)name; }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }
static bool g_trusted = true;
bool cred_use(uint32_t priv, const char *what, const char *on)
{
    CHECK(priv == PRIV_SYS_ADMIN && what && on && (strncmp(on, "vd", 2) == 0 || loop_whole(on) >= 0));
    return g_trusted;
}
int copy_to_user(uint64_t to, const void *from, size_t n)
{
    if (to == 0)
        return -EFAULT;
    memcpy((void *)(uintptr_t)to, from, n);
    return 0;
}

/* ---- /dev ---- */

struct node {
    struct vnode vn;
    struct node *next;
    char name[16];
    const struct chrdev_ops *ops;
    void *priv;
    unsigned refs;
    bool linked;
};
static struct vnode g_dev;
static struct node *g_nodes;
static uint64_t g_ino = 100;

int vfs_lookup(struct vnode *start, const char *path, struct vnode **out)
{
    CHECK(start == NULL && strcmp(path, "/dev") == 0);
    *out = &g_dev;
    return 0;
}
static struct node *node_named(const char *name)
{
    for (struct node *n = g_nodes; n; n = n->next)
        if (n->linked && strcmp(n->name, name) == 0)
            return n;
    return NULL;
}
int ramfs_mkchr_at(struct vnode *dir, const char *name, uint32_t mode, const struct chrdev_ops *ops, void *priv,
                   struct vnode **out)
{
    CHECK(dir == &g_dev && mode == 0600 && ops->block);
    if (node_named(name))
        return -EEXIST;
    if (trouble())
        return -ENOMEM;
    struct node *n = calloc(1, sizeof(*n));
    snprintf(n->name, sizeof(n->name), "%s", name);
    n->ops = ops;
    n->priv = priv;
    n->refs = 2;   /* its name's, and the caller's */
    n->linked = true;
    n->vn.ino = ++g_ino;
    n->next = g_nodes;
    g_nodes = n;
    *out = &n->vn;
    return 0;
}
static void node_put(struct node *n)
{
    CHECK(n->refs > 0);
    if (--n->refs == 0)
        for (struct node **at = &g_nodes; *at; at = &(*at)->next)
            if (*at == n) {
                *at = n->next;
                free(n);
                return;
            }
}
void vnode_put(struct vnode *vn) { node_put((struct node *)vn); }
int ramfs_unlink_chr_at(struct vnode *dir, const char *name, struct vnode *victim)
{
    struct node *n = (struct node *)victim;
    CHECK(dir == &g_dev && strcmp(n->name, name) == 0);
    if (!n->linked)
        return -ENOENT;
    n->linked = false;
    node_put(n);
    return 0;
}
void *ramfs_chr_priv(const struct vnode *vn) { return ((const struct node *)vn)->priv; }

/* ---- the thread ---- */

static void (*g_entry)(void *);
static bool g_in_thread;
static unsigned g_rounds;
static jmp_buf g_out;

struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int prio)
{
    CHECK(arg == NULL && strcmp(name, "devnodes") == 0 && prio == SCHED_PRIO_DEFAULT);
    g_entry = entry;
    return (struct thread *)&g_entry;
}
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { return wq != NULL; }

static void thread_runs(unsigned rounds)
{
    g_rounds = rounds;
    g_in_thread = true;
    if (setjmp(g_out) == 0)
        g_entry(NULL);
    g_in_thread = false;
}
bool wait_floor_until_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    CHECK(wq != NULL && ns != 0);
    if (g_in_thread) {
        if (g_rounds-- == 0)
            longjmp(g_out, 1);
        return cond(arg);
    }
    for (int i = 0; i < 100 && !cond(arg); i++)
        thread_runs(1);
    CHECK(cond(arg));
    return true;
}

/* ---- what must hold when the thread has nothing to do ---- */

static void settled(void)
{
    bool restless = g_restless, troubled = g_troubled;
    g_restless = g_troubled = false;
    disk_nodes_settle();
    unsigned disks = 0, nodes = 0;
    for (unsigned i = 0; i < 3; i++) {
        char name[16];
        snprintf(name, sizeof(name), "loop%u", i);
        bool disk = i == 1 && g_loop_disk && !g_loop_part && g_disks[DISKS - 1].registered;
        CHECK((node_named(name) != NULL) == (g_kept[i] || disk));
        disks += g_kept[i] && !disk;
    }
    for (unsigned i = 0; i < DISKS; i++) {
        if (!g_disks[i].registered)
            continue;
        disks++;
        struct node *n = node_named(g_disks[i].bd.name);
        CHECK(n != NULL && n->refs >= 2);
        CHECK(n && n->vn.size == g_disks[i].bd.capacity * g_disks[i].bd.sector_size);
        CHECK(n && disk_nodes_number(n->name) == (loop_index(n->name) >= 0 ? 7ull << 32 | 1 : 259ull << 32 | n->vn.ino));
        CHECK(n && disk_nodes_number_at(n->vn.ino) == disk_nodes_number(n->name));
    }
    for (struct node *n = g_nodes; n; n = n->next)
        nodes += n->linked;
    CHECK(nodes == disks);
    g_restless = restless;
    g_troubled = troubled;
}

/* ---- the tests ---- */

static void test_come_and_go(void)
{
    come(0);
    come(3);
    disk_nodes_init();
    CHECK(node_named("vda") && node_named("vdb") && g_told != NULL);
    settled();
    come(4);
    CHECK(node_named("vdc") == NULL);   /* the thread's to make, not the one who registers */
    settled();
    CHECK(node_named("vdc") != NULL && disk_nodes_number("vdz") == 259ull << 32);
    go(0);
    come(1);   /* another disk by the same name, of another size, before anybody looked */
    settled();
    go(4);
    settled();
    CHECK(node_named("vdc") == NULL);

    g_restless = g_troubled = true;
    for (int i = 0; i < 4000; i++) {
        something_changes();
        if (pick(3) == 0)
            thread_runs(1 + pick(3));
        if (pick(5) == 0)
            settled();
    }
    g_restless = g_troubled = false;
    settled();
}

struct open {
    struct file f;
    struct node *n;
    struct disk *d;
};

static int open_it(struct open *o, const char *name, unsigned flags)
{
    memset(o, 0, sizeof(*o));
    o->n = node_named(name);
    if (!o->n)
        return -ENOENT;
    o->f.flags = flags;
    o->f.vn = &o->n->vn;
    int rc = o->n->ops->open(o->f.vn, &o->f);
    if (rc == 0) {
        o->n->refs++;
        o->d = disk_of(o->f.priv);
    }
    return rc;
}
static void close_it(struct open *o)
{
    o->n->ops->release(o->f.vn, &o->f);
    CHECK(o->f.priv == NULL);
    node_put(o->n);
}

static void all_go(void)
{
    for (unsigned i = 0; i < DISKS; i++)
        go(i);
    settled();
}

static void test_bytes(void)
{
    static uint8_t buf[200000];
    all_go();
    for (unsigned i = 0; i < DISKS; i += 2)
        come(i + pick(2));
    settled();
    for (int round = 0; round < 6000; round++) {
        struct open o;
        char name[16];
        snprintf(name, sizeof(name), "vd%c", (char)('a' + pick(3)));
        CHECK(open_it(&o, name, COSMO_O_RDWR) == 0);
        uint64_t size = o.d->bd.capacity * o.d->bd.sector_size;
        uint64_t off = pick(4) ? pick((uint32_t)size + 600) : size - pick(5000);
        size_t len = 1 + (pick(8) ? pick(9000) : pick(sizeof(buf) - 1));
        if (pick(4) == 0)
            off -= off % 512, len += (512 - len % 512) % 512;
        size_t there = off >= size ? 0 : len < size - off ? len : (size_t)(size - off);
        g_troubled = pick(3) == 0;
        memset(buf, 0x5A, len);
        if (pick(2)) {
            int64_t got = o.n->ops->read_file(o.f.vn, &o.f, off, buf, len);
            CHECK(got == (int64_t)there || (g_troubled && (got < 0 || got < (int64_t)there)));
            for (int64_t i = 0; i < got; i++)
                CHECK(buf[i] == o.d->should[off + (uint64_t)i]);
            for (size_t i = got < 0 ? len : (size_t)got; i < len && got == (int64_t)there; i++)
                CHECK(buf[i] == 0x5A);   /* nothing past what it said */
        } else {
            for (size_t i = 0; i < len; i++)
                buf[i] = (uint8_t)pick(256);
            int64_t put = o.n->ops->write_file(o.f.vn, &o.f, off, buf, len);
            CHECK(there ? put == (int64_t)there || (g_troubled && put < (int64_t)there && put != 0) : put == -ENOSPC);
            for (int64_t i = 0; i < put; i++)
                o.d->should[off + (uint64_t)i] = buf[i];
        }
        g_troubled = false;
        if (round % 64 == 0)
            CHECK(memcmp(o.d->held, o.d->should, BYTES) == 0);
        close_it(&o);
    }
    for (unsigned i = 0; i < DISKS; i++)
        CHECK(!g_disks[i].registered || memcmp(g_disks[i].held, g_disks[i].should, BYTES) == 0);
}

static void test_refused(void)
{
    struct open o;
    uint8_t b[600] = { 0 };
    all_go();
    come(0);
    settled();
    g_trusted = false;
    CHECK(open_it(&o, "vda", COSMO_O_RDONLY) == -EPERM && g_disks[0].refs == 1);
    g_trusted = true;
    g_disks[0].bd.read_only = true;
    CHECK(open_it(&o, "vda", COSMO_O_WRONLY) == -EROFS && g_disks[0].refs == 1);
    CHECK(open_it(&o, "vda", COSMO_O_RDONLY) == 0);
    close_it(&o);
    g_disks[0].bd.read_only = false;
    CHECK(open_it(&o, "vda", COSMO_O_RDWR) == 0);
    g_disks[0].claimed = true;   /* mounted, after it was opened */
    unsigned before = g_writes;
    CHECK(o.n->ops->write_file(o.f.vn, &o.f, 0, b, 512) == -EBUSY && o.n->ops->write_file(o.f.vn, &o.f, 3, b, 5) == -EBUSY);
    CHECK(o.n->ops->read_file(o.f.vn, &o.f, 0, b, 512) == 512 && g_writes == before);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x125F, 0) == -EBUSY);
    g_disks[0].claimed = false;
    /* The disk goes, and another takes its name: the file never reaches the other. */
    go(0);
    come(1);
    settled();
    CHECK(o.n->ops->write_file(o.f.vn, &o.f, 0, b, 512) == -ENODEV && o.n->ops->read_file(o.f.vn, &o.f, 0, b, 5) == -ENODEV);
    CHECK(memcmp(g_disks[1].held, g_disks[1].should, BYTES) == 0 && g_disks[0].refs == 1);
    close_it(&o);
    CHECK(g_disks[0].refs == 0);
    struct node *n = node_named("vda");   /* one found by its name as the disk goes */
    n->refs++;
    go(1);
    settled();
    struct file f = { .flags = COSMO_O_RDONLY };
    CHECK(n->ops->open(&n->vn, &f) == -ENXIO && n->ops->sync(&n->vn) == -EIO);
    node_put(n);
}

static void test_asks(void)
{
    struct open o;
    uint64_t v[2] = { 0, 0 };
    const uint64_t at = (uint64_t)(uintptr_t)v;
    all_go();
    come(3);
    come(4);
    settled();
    CHECK(open_it(&o, "vdb", COSMO_O_RDONLY) == 0);
    uint64_t bytes = o.d->bd.capacity * o.d->bd.sector_size;
    static const struct { unsigned req; int size; } asks[] = {
        { 0x80081272, 8 }, { 0x1260, 8 }, { 0x1268, 4 }, { 0x127B, 4 }, { 0x1278, 4 }, { 0x80081270, 4 }, { 0x125E, 4 },
        { 0x1279, 4 }, { 0x127A, 4 },
    };
    const uint64_t want[] = { bytes, bytes / 512, 4096, 4096, 4096, 4096, 0, 0, 0 };
    for (unsigned i = 0; i < sizeof(asks) / sizeof(asks[0]); i++) {
        memset(v, 0xEE, sizeof(v));
        CHECK(o.n->ops->ioctl(o.f.vn, &o.f, asks[i].req, at) == 0 && memcmp(v, &want[i], (size_t)asks[i].size) == 0);
        CHECK(((uint8_t *)v)[asks[i].size] == 0xEE && o.n->ops->ioctl(o.f.vn, &o.f, asks[i].req, 0) == -EFAULT);
    }
    unsigned flushes = g_flushes, scans = g_scans;
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x1261, 0) == 0 && o.n->ops->sync(o.f.vn) == 0 && g_flushes == flushes + 2);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x125F, 0) == 0 && g_scans == scans + 1);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x5401, at) == -ENOTTY && o.n->ops->ioctl(o.f.vn, &o.f, 0x1277, at) == -ENOTSUP);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x0301, at) == 0 && v[1] == 0 && (v[0] & 0xFFFF) == (255 | 63 << 8));
    CHECK(v[0] >> 16 == bytes / 512 / (255 * 63));
    close_it(&o);
    CHECK(open_it(&o, "vdc", COSMO_O_RDONLY) == 0);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x0301, at) == 0 && v[1] == 40);   /* a partition, and where it starts */
    close_it(&o);
}

/* A loop device's number has its file before it is a disk and after: opened then, the file reaches whatever the number
 * is now. */
static void test_loops(void)
{
    struct open o, ro;
    uint64_t v = 1;
    uint8_t b[512];
    all_go();
    CHECK(g_loops);
    g_loop_disk = g_kept[1] = g_kept[2] = true;
    settled();
    CHECK(node_named("loop1")->vn.size == 0 && open_it(&o, "loop1", COSMO_O_RDWR) == 0 && g_opens[1] == 1);
    CHECK(o.n->ops->read_file(o.f.vn, &o.f, 0, b, 512) == 0 && o.n->ops->write_file(o.f.vn, &o.f, 0, b, 512) == -ENOSPC);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x80081272, (uint64_t)(uintptr_t)&v) == 0 && v == 0);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x1268, (uint64_t)(uintptr_t)&v) == -ENXIO && o.n->ops->sync(o.f.vn) == 0);
    CHECK(o.n->ops->ioctl(o.f.vn, &o.f, 0x4C05, 77) == 5 && g_asked == 0x4C05 && !g_asked_ro);
    CHECK(open_it(&ro, "loop1", COSMO_O_RDONLY) == 0 && ro.n->ops->ioctl(ro.f.vn, &ro.f, 0x4C00, 77) == 5 && g_asked_ro);
    come(DISKS - 1);
    settled();
    CHECK(o.n->ops->read_file(o.f.vn, &o.f, 512, b, 512) == 512 && memcmp(b, g_disks[DISKS - 1].held + 512, 512) == 0);
    CHECK(o.n->ops->write_file(o.f.vn, &o.f, 512, b, 512) == 512 && g_disks[DISKS - 1].refs == 1);
    g_disks[DISKS - 1].bd.read_only = true;
    CHECK(open_it(&ro, "loop1", COSMO_O_RDWR) == -EROFS && g_opens[1] == 2 && g_disks[DISKS - 1].refs == 1);
    go(DISKS - 1);
    settled();
    CHECK(o.n->ops->read_file(o.f.vn, &o.f, 0, b, 512) == 0 && node_named("loop1") == o.n);
    CHECK(open_it(&ro, "loop1", COSMO_O_RDONLY) == 0 && g_opens[1] == 3);
    close_it(&ro), close_it(&ro), close_it(&o);
    CHECK(g_opens[1] == 0);
    /* An open partition is an open file of the loop device's, which stays for it. */
    g_loop_part = true;
    come(DISKS - 1);
    settled();
    CHECK(open_it(&o, "loop1p1", COSMO_O_RDONLY) == 0 && g_opens[1] == 1 && g_disks[DISKS - 1].refs == 2);
    close_it(&o);
    CHECK(g_opens[1] == 0 && g_disks[DISKS - 1].refs == 1);
    go(DISKS - 1);
    g_kept[1] = g_kept[2] = g_loop_disk = g_loop_part = false;
    settled();
}

static void test_nothing_kept(void)
{
    all_go();
    CHECK(g_nodes == NULL && g_live == 6);   /* the six names there were */
    for (unsigned i = 0; i < DISKS; i++)
        CHECK(g_disks[i].refs == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "disks come and go", test_come_and_go },
        { "disks' bytes", test_bytes },
        { "disks refused", test_refused },
        { "disks' answers", test_asks },
        { "loop devices' files", test_loops },
        { "disks give all back", test_nothing_kept },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
