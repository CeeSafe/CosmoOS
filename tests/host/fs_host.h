/*
 * fs_host.h - What a read-only file system on a disk calls, over a device in memory, for its host test and its fuzz
 * target (fat.cee, ext.cee): the vnode table, the device, the heap with a count of what is live, and mutexes for one
 * thread that notice a second lock and a missing unlock. HOST_FS names the file system's type.
 */

#ifndef COSMO_FS_HOST_H
#define COSMO_FS_HOST_H

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mutex.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

void *malloc(size_t size);
void *calloc(size_t n, size_t size);
void free(void *p);
void abort(void);
int printf(const char *fmt, ...);

/* What the rest of a test cannot do without. */
#define TEST_CHECK(cond)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            abort();                                                           \
        }                                                                      \
    } while (0)

extern struct fs_type HOST_FS;
static struct fs_type *g_fs = &HOST_FS;   /* a test of two sets the other */

/* ---- the device ---- */

static struct blkdev g_dev;
static const uint8_t *g_disk;       /* g_dev.capacity sectors, */
static const uint8_t *(*g_sector)(uint64_t lba);   /* or, for the fuzz target, one sector; NULL for one of zeros */
static unsigned g_reads, g_fail_at; /* the g_fail_at'th read from now fails; 0 for none */

int blk_read(struct blkdev *bd, uint64_t sector, unsigned nsectors, void *buf)
{
    TEST_CHECK(bd == &g_dev && nsectors > 0 && sector < bd->capacity && nsectors <= bd->capacity - sector);
    g_reads++;
    if (g_fail_at != 0 && --g_fail_at == 0)
        return -EIO;
    if (g_sector == NULL) {
        memcpy(buf, g_disk + sector * bd->sector_size, (size_t)nsectors * bd->sector_size);
        return 0;
    }
    memset(buf, 0, (size_t)nsectors * bd->sector_size);
    for (unsigned i = 0; i < nsectors; i++) {
        const uint8_t *from = g_sector(sector + i);
        if (from != NULL)
            memcpy((uint8_t *)buf + (size_t)i * bd->sector_size, from, bd->sector_size);
    }
    return 0;
}

/* ---- the heap ---- */

static long g_live;
static unsigned g_oom_at;   /* the g_oom_at'th allocation from now fails */

void *kmalloc(size_t size, unsigned flags)
{
    if (g_oom_at != 0 && --g_oom_at == 0)
        return NULL;
    g_live++;
    uint8_t *p = malloc(size);
    memset(p, (flags & KMEM_ZERO) != 0 ? 0 : 0xa5, size);
    return p;
}

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- mutexes ---- */

static struct thread *const g_me = (struct thread *)&g_live;

void mutex_init(struct mutex *m, const char *name)
{
    memset(m, 0, sizeof(*m));
    (void)name;
}

void mutex_lock(struct mutex *m)
{
    TEST_CHECK(m->owner == NULL);
    m->owner = g_me;
}

void mutex_unlock(struct mutex *m)
{
    TEST_CHECK(m->owner == g_me);
    m->owner = NULL;
}

/* ---- vnodes: a list, and a count of references each ---- */

struct held {
    struct vnode vn;   /* first */
    struct held *next;
    unsigned refs;
    bool hashed;
};

static struct held *g_vnodes;

struct vnode *vnode_alloc(struct mount *mnt, uint64_t ino)
{
    if (g_oom_at != 0 && --g_oom_at == 0)
        return NULL;
    struct held *h = calloc(1, sizeof(*h));
    h->vn.mnt = mnt;
    h->vn.ino = ino;
    h->vn.nlink = 1;
    h->refs = 1;
    h->next = g_vnodes;
    g_vnodes = h;
    return &h->vn;
}

void vnode_hash_insert(struct vnode *vn) { ((struct held *)vn)->hashed = true; }

struct vnode *vnode_lookup_cached(struct mount *mnt, uint64_t ino)
{
    for (struct held *h = g_vnodes; h != NULL; h = h->next)
        if (h->hashed && h->vn.mnt == mnt && h->vn.ino == ino) {
            h->refs++;
            return &h->vn;
        }
    return NULL;
}

void kobject_get(struct kobject *obj) { ((struct held *)obj)->refs++; }   /* vnode_get's: a vnode begins with it */

void vnode_put(struct vnode *vn)
{
    struct held *h = (struct held *)vn;
    TEST_CHECK(h->refs > 0);
    if (--h->refs != 0)
        return;
    for (struct held **p = &g_vnodes; *p != NULL; p = &(*p)->next)
        if (*p == h) {
            *p = h->next;
            break;
        }
    if (vn->ops != NULL && vn->ops->evict != NULL)
        vn->ops->evict(vn);
    free(h);
}

/* ---- the clock's calendar, as kernel/timer/wallclock.cee computes it ---- */

int64_t time_days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400), doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097 + (int64_t)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}

/* ---- a mount ---- */

static struct mount g_mnt;

static int fs_try(const uint8_t *disk, uint64_t bytes, unsigned sector)
{
    g_disk = disk;
    memset(&g_dev, 0, sizeof(g_dev));
    g_dev.sector_size = sector;
    g_dev.capacity = bytes / sector;
    memset(&g_mnt, 0, sizeof(g_mnt));
    g_mnt.bdev = &g_dev;
    g_mnt.fs = g_fs;
    int rc = g_fs->mount(g_fs, &g_dev, 0, &g_mnt);
    if (rc != 0)
        TEST_CHECK(g_live == 0 && g_vnodes == NULL);   /* a refused mount keeps nothing */
    else
        TEST_CHECK((g_mnt.flags & MOUNT_RDONLY) != 0);
    return rc;
}

static void fs_done(void)
{
    TEST_CHECK(g_vnodes != NULL && g_vnodes->next == NULL && &g_vnodes->vn == g_mnt.root && g_vnodes->refs == 1);
    TEST_CHECK(g_fs->unmount(&g_mnt) == 0);
    vnode_put(g_mnt.root);
    TEST_CHECK(g_live == 0 && g_vnodes == NULL);
}

#endif
