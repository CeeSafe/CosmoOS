/*
 * test_loopdev.c - Files as disks (kernel-services/vfs/loopdev.cee;
 * docs/kernel-services/vfs/design.md, "Files as disks"), against files, a
 * block layer and descriptors that are the test's.
 *
 * Files are attached, looked at, changed, read and written through and taken
 * away in any order by Linux's requests, with their numbers open or not and
 * mounted or not, and compared with a model of which number should be what.
 * Files move fewer bytes than asked for, fail, and are cut short under their
 * disks. No request to a file is made with the driver's lock held, and at the
 * end every reference and allocation is given back.
 */

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/handle.h>
#include <kernel/kmalloc.h>
#include <kernel/loopdev_types.h>
#include <kernel/mutex.h>
#include <kernel/part.h>
#include <kernel/process.h>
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
static bool g_troubled;
static bool trouble(void) { return g_troubled && pick(16) == 0; }

/* ---- locks and memory ---- */

static int g_locked;
void mutex_init(struct mutex *m, const char *name) { (void)m, (void)name; }
void mutex_lock(struct mutex *m) { (void)m, CHECK(g_locked++ == 0); }
void mutex_unlock(struct mutex *m) { (void)m, CHECK(--g_locked == 0); }
static long g_live;
void *kmalloc(size_t size, unsigned flags)
{
    if (trouble())
        return NULL;
    g_live++;
    return memset(malloc(size), (flags & KMEM_ZERO) ? 0 : 0xA5, size);
}
void kfree(void *p)
{
    if (p)
        g_live--;
    free(p);
}

/* ---- files, by descriptor ---- */

#define FILES 6u
#define ROOM  (96u * 1024u)
struct held {
    struct file f;
    struct vnode vn;
    unsigned refs, syncs;
    bool sick;
    uint8_t bytes[ROOM];
};
static struct held g_files[FILES];   /* 4 is a directory, 5 one only written to */
static struct mount g_mnt;
static struct process g_process;

static struct held *held_of(struct file *f) { return (struct held *)f; }
struct process *process_current(void) { return &g_process; }
struct kobject *handle_lookup(struct handle_table *t, int h, uint32_t rights)
{
    CHECK(t == &g_process.handles && rights == 0);
    if (h < 10 || h >= 10 + (int)FILES + 1)
        return NULL;
    if (h < 10 + (int)FILES)
        g_files[h - 10].refs++;
    return h < 10 + (int)FILES ? &g_files[h - 10].f.obj : &g_mnt.obj;   /* the last is not a file */
}
struct file *file_from_kobject(struct kobject *o) { return o == &g_mnt.obj ? NULL : (struct file *)o; }

static struct blkdev *g_disks[80];
static unsigned g_refs[80];
static int disk_at(const struct kobject *o)
{
    for (int i = 0; i < 80; i++)
        if (g_disks[i] && &g_disks[i]->obj == o)
            return i;
    return -1;
}
void kobject_get(struct kobject *o)
{
    int i = disk_at(o);
    if (i >= 0)
        g_refs[i]++;
    else
        CHECK(((struct held *)o)->refs > 0), ((struct held *)o)->refs++;
}
void kobject_put(struct kobject *o)
{
    if (o == &g_mnt.obj)
        return;
    CHECK(!g_locked);   /* the last reference to a file may do anything */
    int i = disk_at(o);
    if (i < 0) {
        CHECK(((struct held *)o)->refs > 0);
        ((struct held *)o)->refs--;
    } else if (--g_refs[i] == 0) {
        struct blkdev *bd = g_disks[i];
        g_disks[i] = NULL;
        CHECK(bd->gone);
        bd->ops->release(bd);
    }
}

static bool g_in_thread;
static size_t some(size_t len) { return len > 1 && pick(3) == 0 ? 1 + pick((uint32_t)len) : len; }
int64_t file_pread(struct file *f, void *buf, size_t len, uint64_t off)
{
    struct held *h = held_of(f);
    CHECK(g_in_thread && !g_locked && h->refs > 0 && len > 0);
    if (h->sick || trouble())
        return -EIO;
    if (off >= h->vn.size)
        return 0;
    if (len > h->vn.size - off)
        len = (size_t)(h->vn.size - off);
    len = some(len);
    memcpy(buf, h->bytes + off, len);
    return (int64_t)len;
}
int64_t file_pwrite_held(struct file *f, const void *buf, size_t len, uint64_t off)
{
    struct held *h = held_of(f);
    CHECK(g_in_thread && !g_locked && h->refs > 0 && len > 0 && off + len <= ROOM);
    CHECK((h->f.flags & COSMO_O_ACCMODE) == COSMO_O_RDWR);
    if (h->sick || trouble())
        return -ENOSPC;
    len = some(len);
    memcpy(h->bytes + off, buf, len);
    if (off + len > h->vn.size)
        h->vn.size = off + len;
    return (int64_t)len;
}
int file_sync(struct file *f)
{
    CHECK(!g_locked && held_of(f)->refs > 0);
    held_of(f)->syncs++;
    return held_of(f)->sick ? -EIO : 0;
}
static bool g_full;
bool pagecache_dirty_over(void) { return g_full; }

/* ---- the thread: a wait that would sleep leaves it, and it starts over ---- */

struct worker {
    void (*entry)(void *);
    void *arg;
    bool ended, joined;
};
static struct worker g_workers[4096];
static unsigned g_nworkers;
static jmp_buf g_out;

struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int prio)
{
    CHECK(strcmp(name, "loop") == 0 && prio == SCHED_PRIO_DEFAULT);
    if (trouble())
        return NULL;
    struct worker *w = &g_workers[g_nworkers++ % 4096];
    CHECK(w->entry == NULL || w->joined);
    *w = (struct worker){ .entry = entry, .arg = arg };
    return (struct thread *)w;
}
static void run(struct worker *w)
{
    CHECK(!g_in_thread);
    g_in_thread = true;
    if (setjmp(g_out) == 0) {
        w->entry(w->arg);
        w->ended = true;
    }
    g_in_thread = false;
}
void wait_floor_until(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    CHECK(g_in_thread && wq != NULL && !g_locked);
    if (!cond(arg))
        longjmp(g_out, 1);
}
int thread_join(struct thread *t)
{
    struct worker *w = (struct worker *)t;
    CHECK(!w->ended && !w->joined);
    run(w);
    CHECK(w->ended);
    w->joined = true;
    return 0;
}
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { return wq != NULL; }

/* ---- the block layer ---- */

static bool g_claimed[80];
static unsigned g_scans, g_settles;
int blk_register_named(struct blkdev *bd, const char *name)
{
    CHECK(bd->capacity && bd->ops->submit && bd->ops->release && bd->max_sectors && bd->timeout_ns == UINT64_MAX);
    if (trouble())
        return -ENOMEM;
    int at = 0;
    for (int i = 0; i < 80; i++) {
        CHECK(!g_disks[i] || g_disks[i]->gone || strcmp(g_disks[i]->name, name) != 0);
        if (!g_disks[i])
            at = i;
    }
    snprintf(bd->name, sizeof(bd->name), "%s", name);
    bd->gone = 0;
    g_disks[at] = bd;
    g_refs[at] = 2;
    g_claimed[at] = false;
    return 0;
}
void blk_unregister(struct blkdev *bd)
{
    int i = disk_at(&bd->obj);
    CHECK(i >= 0 && !bd->gone && !g_claimed[i] && !g_locked);
    bd->gone = 1;
    kobject_put(&bd->obj);
}
bool vfs_bdev_mounted(const struct blkdev *bd) { return g_claimed[disk_at(&bd->obj)]; }
int blk_part_scan(struct blkdev *bd, unsigned *n)
{
    CHECK(n == NULL && !g_locked && !bd->gone);
    return g_scans++, 0;
}
void disk_nodes_settle(void) { CHECK(!g_locked), g_settles++; }
void bio_segment(const struct bio *bio, unsigned i, struct bio_vec *out)
{
    if (bio->nr_vecs)
        *out = bio->vecs[i];
    else
        *out = (struct bio_vec){ bio->buf, bio->nsectors * bio->dev->sector_size };
}
void bio_complete(struct bio *bio, int status)
{
    CHECK(g_in_thread && bio->status == 1);
    bio->status = status;
}
static struct blkdev *disk_named(unsigned n)
{
    char name[16];
    snprintf(name, sizeof(name), "loop%u", n);
    for (int i = 0; i < 80; i++)
        if (g_disks[i] && !g_disks[i]->gone && strcmp(g_disks[i]->name, name) == 0)
            return g_disks[i];
    return NULL;
}
static void serve(void)   /* every thread that still runs, once */
{
    for (unsigned i = 0; i < 4096; i++)
        if (g_workers[i].entry && !g_workers[i].joined)
            run(&g_workers[i]);
}

/* ---- the user ---- */

int copy_to_user(uint64_t to, const void *from, size_t n)
{
    if (to == 0)
        return -EFAULT;
    memcpy((void *)(uintptr_t)to, from, n);
    return 0;
}
int copy_from_user(void *to, uint64_t from, size_t n)
{
    if (from == 0)
        return -EFAULT;
    memcpy(to, (const void *)(uintptr_t)from, n);
    return 0;
}
static const struct chrdev_ops *g_control;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    CHECK(strcmp(path, "/dev/loop-control") == 0 && mode == 0600 && ops->open_priv == PRIV_SYS_ADMIN && !priv && !out);
    g_control = ops;
    return 0;
}
static int control(uint32_t req, int n) { return (int)g_control->ioctl(NULL, NULL, req, (uint64_t)(int64_t)n); }

/* linux/loop.h, as a program has it. */
struct info64 {
    uint64_t device, inode, rdevice, offset, sizelimit;
    uint32_t number, encrypt_type, encrypt_key_size, flags;
    char file_name[64], crypt_name[64];
    uint8_t encrypt_key[32];
    uint64_t init[2];
};
struct config {
    uint32_t fd, block_size;
    struct info64 info;
    uint64_t reserved[8];
};
_Static_assert(sizeof(struct info64) == 232 && sizeof(struct config) == 304, "linux/loop.h");
enum { SET_FD = 0x4C00, CLR_FD, SET_STATUS = 0x4C04, GET_STATUS, SET_CAPACITY = 0x4C07, DIRECT_IO, CONFIGURE = 0x4C0A,
       ADD = 0x4C80, REMOVE, GET_FREE };
enum { RO = 1, AUTOCLEAR = 4, PARTSCAN = 8 };

static int64_t ask(unsigned n, uint32_t req, void *arg) { return loop_request(n, req, (uint64_t)(uintptr_t)arg, false); }

static void fresh(void)
{
    for (unsigned i = 0; i < FILES; i++) {
        struct held *h = &g_files[i];
        CHECK(h->refs == 0 || g_live == 0);
        memset(h, 0, sizeof(*h));
        h->refs = 1;
        h->f.vn = &h->vn;
        h->f.flags = i == 5 ? COSMO_O_WRONLY : i == 3 ? COSMO_O_RDONLY : COSMO_O_RDWR;
        h->vn.type = i == 4 ? VNODE_DIR : VNODE_REG;
        h->vn.mnt = &g_mnt;
        h->vn.ino = 40 + i;
        h->vn.size = i == 2 ? 700 : 40000 + 512 * i + i;
        for (unsigned j = 0; j < ROOM; j++)
            h->bytes[j] = (uint8_t)(pick(256));
    }
    g_mnt.id = 9;
}

/* One transfer, checked against the file itself. */
static int io(struct blkdev *bd, int dir, uint64_t sector, uint32_t n, void *buf, unsigned cut)
{
    struct bio_vec v[2] = { { buf, cut }, { cut ? (char *)buf + cut : NULL, n * bd->sector_size - cut } };
    struct bio b = { .dev = bd, .sector = sector, .nsectors = n, .dir = dir, .buf = cut ? NULL : buf,
                     .vecs = cut ? v : NULL, .nr_vecs = cut ? 2 : 0, .status = 1 };
    CHECK(bd->ops->submit(bd, &b) == 0 && b.status == 1);   /* by the thread, never by the caller */
    serve();
    CHECK(b.status <= 0);
    return b.status;
}

static void test_one(void)
{
    static uint8_t buf[65536];
    struct info64 s;
    char name[16];
    fresh();
    loop_init();
    CHECK(loop_index("loop0") == 0 && loop_index("loop63") == 63 && loop_index("loop64") == -1);
    CHECK(loop_index("loop07") == -1 && loop_index("loop0p1") == -1 && loop_index("vda") == -1 && loop_index("loop") == -1);
    CHECK(loop_whole("loop0p1") == 0 && loop_whole("loop63p128") == 63 && loop_whole("loop7") == 7);
    CHECK(loop_whole("loop64p1") == -1 && loop_whole("vda1") == -1 && loop_whole("loop") == -1 && loop_whole("loopp1") == -1);
    CHECK(loop_whole("nvme0n1p1") == -1 && loop_whole("") == -1 && loop_whole("loop1234567890123") == -1);
    CHECK(loop_name(0, name) && name[0] == 0 && !loop_name(64, name));
    CHECK(control(GET_FREE, 0) == 0 && control(GET_FREE, 0) == 0);
    CHECK(loop_name(0, name) && strcmp(name, "loop0") == 0);
    CHECK(control(0x4C83, 0) == -ENOTTY && control(ADD, 64) == -EINVAL && control(REMOVE, 5) == -ENODEV);
    CHECK(control(ADD, 7) == 7 && control(ADD, 7) == -EEXIST && control(REMOVE, 7) == 7 && control(ADD, -1) == 0);

    loop_opened(0, true);
    CHECK(ask(0, GET_STATUS, &s) == -ENXIO && ask(0, CLR_FD, NULL) == -ENXIO && ask(0, SET_CAPACITY, NULL) == -ENXIO);
    CHECK(ask(0, SET_STATUS, NULL) == -EFAULT && ask(0, 0x4C06, NULL) == -ENOTTY && ask(0, DIRECT_IO, NULL) == 0);
    CHECK(ask(0, SET_FD, (void *)3) == -EBADF && ask(0, SET_FD, (void *)16) == -EBADF);
    CHECK(ask(0, SET_FD, (void *)14) == -EINVAL && ask(0, SET_FD, (void *)15) == -EINVAL);   /* a directory; write-only */
    CHECK(ask(0, SET_FD, (void *)10) == 0 && g_files[0].refs == 2);
    CHECK(ask(0, SET_FD, (void *)11) == -EBUSY && g_files[1].refs == 1);
    struct blkdev *bd = disk_named(0);
    CHECK(bd && bd->capacity == 40000 / 512 && !bd->read_only && bd->sector_size == 512);

    /* Bytes both ways, in one piece and in two; a flush is the file's. */
    CHECK(io(bd, BIO_READ, 3, 20, buf, 0) == 0 && memcmp(buf, g_files[0].bytes + 1536, 10240) == 0);
    memset(buf, 0x77, 4096);
    CHECK(io(bd, BIO_WRITE, 10, 8, buf, 1024) == 0 && memcmp(buf, g_files[0].bytes + 5120, 4096) == 0);
    CHECK(io(bd, BIO_FLUSH, 0, 0, NULL, 0) == 0 && g_files[0].syncs == 1);
    g_full = true;   /* too much unwritten anywhere: this file is written back first */
    CHECK(io(bd, BIO_WRITE, 10, 8, buf, 0) == 0 && g_files[0].syncs == 2);
    g_full = false;
    g_files[0].sick = true;
    CHECK(io(bd, BIO_READ, 0, 1, buf, 0) == -EIO && io(bd, BIO_WRITE, 0, 1, buf, 0) == -ENOSPC &&
          io(bd, BIO_FLUSH, 0, 0, NULL, 0) == -EIO);
    g_files[0].sick = false;

    /* Cut short under its disk: what is gone is an error, and the size is looked at when somebody asks for it. */
    g_files[0].vn.size = 5000;
    CHECK(io(bd, BIO_READ, 9, 1, buf, 0) == -EIO && io(bd, BIO_READ, 8, 1, buf, 0) == 0 && bd->capacity == 78);
    CHECK(ask(0, SET_CAPACITY, NULL) == 0 && bd->capacity == 9);
    g_files[0].vn.size = 40000;

    /* Moved within the file, and not while it is mounted. */
    memset(&s, 0, sizeof(s));
    s.offset = 1024, s.sizelimit = 4096, s.flags = PARTSCAN | RO | 0x80;
    strcpy(s.file_name, "/tmp/disk");
    CHECK(ask(0, SET_STATUS, &s) == 0 && bd->capacity == 8 && g_scans == 1);
    CHECK(io(bd, BIO_READ, 1, 7, buf, 0) == 0 && memcmp(buf, g_files[0].bytes + 1536, 3584) == 0);
    memset(&s, 0xFF, sizeof(s));
    CHECK(ask(0, GET_STATUS, &s) == 0 && s.offset == 1024 && s.sizelimit == 4096 && s.flags == PARTSCAN && s.number == 0);
    CHECK(s.device == 9 && s.inode == 40 && s.rdevice == 0 && strcmp(s.file_name, "/tmp/disk") == 0 && s.init[1] == 0);
    CHECK(s.encrypt_type == 0 && s.encrypt_key_size == 0 && s.crypt_name[0] == 0);
    CHECK(ask(0, GET_STATUS, NULL) == -EFAULT);
    s.offset = 1000;
    CHECK(ask(0, SET_STATUS, &s) == -EINVAL);
    s.offset = 65536;
    CHECK(ask(0, SET_STATUS, &s) == -EINVAL);
    g_claimed[disk_at(&bd->obj)] = true;
    s.offset = 2048;
    CHECK(ask(0, SET_STATUS, &s) == -EBUSY);
    s.offset = 1024, s.flags = AUTOCLEAR;
    CHECK(ask(0, SET_STATUS, &s) == 0);   /* it stays where it is; that it goes by itself may be said */

    /* Not while it is used: closed, then unmounted, it goes. */
    loop_opened(0, false);
    CHECK(disk_named(0) == bd && g_files[0].refs == 2 && control(REMOVE, 0) == -EBUSY);
    g_claimed[disk_at(&bd->obj)] = false;
    loop_unused(bd);
    CHECK(disk_named(0) == NULL && g_files[0].refs == 1 && g_live == 0 && control(REMOVE, 0) == 0);

    /* Taken away with somebody else looking at it: when they are done. */
    loop_opened(1, true), loop_opened(1, true);
    CHECK(loop_request(1, SET_FD, 11, true) == 0);
    bd = disk_named(1);
    CHECK(bd && bd->read_only);
    CHECK(ask(1, CLR_FD, NULL) == 0 && disk_named(1) == bd);
    loop_opened(1, false);
    CHECK(disk_named(1) == bd);
    loop_opened(1, false);
    CHECK(disk_named(1) == NULL && g_live == 0);

    /* Nor while a partition of it is mounted, whose file system is told of alone. */
    loop_opened(1, true);
    CHECK(loop_request(1, SET_FD, 11, true) == 0);
    bd = disk_named(1);
    g_claimed[disk_at(&bd->obj)] = true;
    CHECK(ask(1, CLR_FD, NULL) == 0 && disk_named(1) == bd);
    loop_opened(1, false);
    CHECK(disk_named(1) == bd);
    g_claimed[disk_at(&bd->obj)] = false;
    struct blkdev part = { .name = "loop1p2" };
    loop_unused(&part);
    CHECK(disk_named(1) == NULL && g_live == 0);

    /* The sector size, a file that is only read, and one too small to be a disk. */
    struct config c = { .fd = 13, .block_size = 4096 };
    CHECK(ask(2, CONFIGURE, &c) == 0);
    bd = disk_named(2);
    CHECK(bd && bd->read_only && bd->sector_size == 4096 && bd->capacity == (40000 + 3 * 513) / 4096);
    CHECK(io(bd, BIO_READ, 2, 1, buf, 0) == 0 && memcmp(buf, g_files[3].bytes + 8192, 4096) == 0);
    CHECK(ask(2, CLR_FD, NULL) == 0 && disk_named(2) == NULL);
    c = (struct config){ .fd = 12, .block_size = 1000 };
    CHECK(ask(2, CONFIGURE, &c) == -EINVAL);
    c.block_size = 1024;
    CHECK(ask(2, CONFIGURE, &c) == -EINVAL);
    c.block_size = 0;
    CHECK(ask(2, CONFIGURE, &c) == 0 && disk_named(2)->capacity == 1 && ask(2, CLR_FD, NULL) == 0);
    CHECK(g_live == 0 && g_settles > 0);

    /* Held open by nobody but still referenced: the memory stays, the file does not. */
    CHECK(ask(2, SET_FD, (void *)10) == 0);
    bd = disk_named(2);
    kobject_get(&bd->obj);
    CHECK(ask(2, CLR_FD, NULL) == 0 && g_files[0].refs == 1 && g_live == 1);
    kobject_put(&bd->obj);
    CHECK(g_live == 0);
}

/* Everything in any order, beside a model. */
static void test_any_order(void)
{
    static uint8_t buf[16384];
    enum { N = 5 };
    struct { int file, opens; uint64_t offset, limit; bool ro, clear, mounted; uint32_t ss; } m[N];
    fresh();
    memset(m, 0, sizeof(m));
    for (int i = 0; i < N; i++)
        m[i].file = -1;
    for (int round = 0; round < 60000; round++) {
        unsigned i = pick(N);
        struct blkdev *bd = disk_named(i);
        CHECK((bd != NULL) == (m[i].file >= 0));
        bool gone = false;
        g_troubled = pick(4) == 0;
        switch (pick(9)) {
        case 0: case 1: {
            struct config c = { .fd = 10 + pick(4), .block_size = pick(2) ? 0 : 512u << pick(4) };
            c.info.offset = pick(3) ? 0 : 512 * pick(90);
            c.info.sizelimit = pick(3) ? 0 : pick(50000);
            c.info.flags = (pick(4) ? 0 : RO) | (pick(3) ? 0 : AUTOCLEAR);
            struct held *h = &g_files[c.fd - 10];
            uint32_t ss = c.block_size ? c.block_size : 512;
            uint64_t there = c.info.offset < h->vn.size ? h->vn.size - c.info.offset : 0;
            if (c.info.sizelimit && c.info.sizelimit < there)
                there = c.info.sizelimit;
            int64_t rc = ask(i, CONFIGURE, &c);
            if (there / ss == 0)
                CHECK(rc == -EINVAL);
            else if (rc != -ENOMEM || !g_troubled)
                CHECK(rc == (m[i].file >= 0 ? -EBUSY : 0));
            if (rc == 0) {
                m[i].file = (int)c.fd - 10, m[i].offset = c.info.offset, m[i].limit = c.info.sizelimit, m[i].ss = ss;
                m[i].ro = (c.info.flags & RO) || c.fd == 13, m[i].clear = c.info.flags & AUTOCLEAR, m[i].mounted = false;
                CHECK(disk_named(i)->capacity == there / ss && disk_named(i)->read_only == m[i].ro);
            }
            break;
        }
        case 2: {
            loop_opened(i, true);
            m[i].opens++;
            break;
        }
        case 3:
            if (m[i].opens) {
                gone = m[i].file >= 0 && --m[i].opens == 0 && m[i].clear && !m[i].mounted;
                if (m[i].file < 0)
                    m[i].opens--;
                loop_opened(i, false);
            }
            break;
        case 4:
            if (m[i].opens) {   /* it is asked through an open file */
                int64_t rc = ask(i, CLR_FD, NULL);
                CHECK(rc == (m[i].file >= 0 ? 0 : -ENXIO));
                if (m[i].file >= 0) {
                    gone = m[i].opens == 1 && !m[i].mounted;
                    m[i].clear = true;
                }
            }
            break;
        case 5:
            if (bd && !m[i].mounted) {
                g_claimed[disk_at(&bd->obj)] = m[i].mounted = true;
            } else if (bd) {
                g_claimed[disk_at(&bd->obj)] = m[i].mounted = false;
                gone = m[i].clear && m[i].opens == 0;
                kobject_get(&bd->obj);
                loop_unused(bd);
                kobject_put(&bd->obj);
            }
            break;
        case 6: {
            struct info64 s;
            int64_t rc = ask(i, GET_STATUS, &s);
            CHECK(rc == (m[i].file >= 0 ? 0 : -ENXIO));
            if (rc == 0)
                CHECK(s.offset == m[i].offset && s.sizelimit == m[i].limit && s.inode == 40u + (unsigned)m[i].file &&
                      s.flags == ((m[i].ro ? RO : 0u) | (m[i].clear ? AUTOCLEAR : 0u)));
            break;
        }
        default:
            if (bd) {
                uint32_t n = 1 + pick((uint32_t)(sizeof(buf) / bd->sector_size));
                if (n > bd->capacity)
                    n = (uint32_t)bd->capacity;
                uint64_t at = pick((uint32_t)(bd->capacity - n + 1)), byte = m[i].offset + at * bd->sector_size;
                size_t len = (size_t)n * bd->sector_size;
                struct held *h = &g_files[m[i].file];
                bool writes = !m[i].ro && pick(2);
                if (writes)
                    for (size_t j = 0; j < len; j++)
                        buf[j] = (uint8_t)pick(256);
                int rc = io(bd, writes ? BIO_WRITE : BIO_READ, at, n, buf, pick(2) ? 0 : 1 + pick((uint32_t)len - 1));
                CHECK(rc == 0 || g_troubled);
                if (rc == 0)
                    CHECK(memcmp(buf, h->bytes + byte, len) == 0);
            }
            break;
        }
        if (gone)
            m[i].file = -1, m[i].clear = m[i].mounted = false;
        CHECK((disk_named(i) != NULL) == (m[i].file >= 0));
        unsigned refs[4] = { 1, 1, 1, 1 };
        long disks = 0;
        for (int k = 0; k < N; k++)
            if (m[k].file >= 0)
                refs[m[k].file]++, disks++;
        for (int k = 0; k < 4; k++)
            CHECK(g_files[k].refs == refs[k]);
        CHECK(g_live == disks);
    }
    g_troubled = false;
    for (int i = 0; i < N; i++) {
        struct blkdev *bd = disk_named((unsigned)i);
        if (bd)
            g_claimed[disk_at(&bd->obj)] = false;
        while (m[i].opens-- > 0)
            loop_opened((unsigned)i, false);
        if (disk_named((unsigned)i))
            CHECK(ask((unsigned)i, CLR_FD, NULL) == 0);
    }
    CHECK(g_live == 0);
}

/* Every number taken: the next one is told so, and one given back is found again. */
static void test_all_numbers(void)
{
    fresh();
    for (int i = 0; i < 64; i++) {
        CHECK(control(GET_FREE, 0) == i);
        CHECK(ask((unsigned)i, SET_FD, (void *)10) == 0);
    }
    CHECK(control(GET_FREE, 0) == -ENOSPC && g_files[0].refs == 65);
    CHECK(ask(17, CLR_FD, NULL) == 0 && control(GET_FREE, 0) == 17);
    for (unsigned i = 0; i < 64; i++)
        CHECK(ask(i, CLR_FD, NULL) == (i == 17 ? -ENXIO : 0));
    CHECK(g_live == 0 && g_files[0].refs == 1);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "a file is a disk", test_one },
        { "files and disks in any order", test_any_order },
        { "every number taken", test_all_numbers },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
