/*
 * test_overlay.c - overlays (kernel-services/vfs/overlay.cee) on the host, over the VFS and ramfs themselves. What an
 * overlay shows is held against a plain tree: the same calls are made in both, and answer the same and leave the
 * same, whatever the layers under it have, but for the renames of directories that Linux refuses too. The layers
 * below the topmost are as they were at the end, a mount made anew over the same directories shows the same, no lock
 * of an overlay is taken under one of a layer, and where there is no memory for something nothing is lost or kept.
 */

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/bootarchive.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/fifo.h>
#include <kernel/kmalloc.h>
#include <kernel/lockdep.h>
#include <kernel/log.h>
#include <kernel/mountns.h>
#include <kernel/mutex.h>
#include <kernel/object.h>
#include <kernel/pagecache.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/process.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#include "vfs_internal.h"

/* overlay.cee's, which only CeeSafe calls. */
int vfs_overlay_at(struct vnode *start, const char *startname, const char *target, const char *lower, const char *upper,
                   const char *work, unsigned opts);
bool vfs_is_opaque(struct vnode *dir);
int vfs_set_opaque(struct vnode *dir, bool yes);

/* The C library's headers are not included: their pid_t is not the kernel's. */
void *malloc(size_t size);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t size);
void free(void *p);
int printf(const char *fmt, ...);
int snprintf(char *out, size_t n, const char *fmt, ...);

extern struct fs_type ramfs_fs_type;

/* nsfs.cee's: no file here is a namespace's. */
struct mount_ns *mountns_of_file(struct vnode *vn) { (void)vn; return NULL; }


/* ---- the kernel under the VFS: an allocator that counts and can fail, objects, locks that know their order ---- */

static uint64_t g_rng = 0x5EED0F0A1DE2026Dull;
static unsigned pick(unsigned n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (unsigned)(g_rng % n);
}

size_t (strlcpy)(char *dst, const char *src, size_t size)   /* parenthesised: a fortified libc makes strlcpy a macro */
{
    size_t n = strlen(src);
    if (size > 0) {
        size_t k = n < size - 1 ? n : size - 1;
        memcpy(dst, src, k);
        dst[k] = '\0';
    }
    return n;
}

static long g_live, g_objects, g_until = -1;   /* allocations until one fails, and all after it; below 0: none does */
static bool g_once, g_failed;                  /* just the one; one has */

static void *alloc(size_t size, bool zero)
{
    if (g_until == 0 || (g_until > 0 && --g_until == 0)) {
        g_failed = true;
        g_until = g_once ? -1 : 0;
        return NULL;
    }
    void *p = zero ? calloc(1, size) : malloc(size);
    EXPECT(p != NULL);
    if (!zero)
        memset(p, 0xa5, size);
    g_live++;
    return p;
}
void *kmalloc(size_t size, unsigned flags) { return alloc(size, (flags & KMEM_ZERO) != 0); }
void *kzalloc(size_t size) { return alloc(size, true); }
void kfree(void *p)
{
    if (p != NULL) {
        g_live--;
        free(p);
    }
}

void kobject_init(struct kobject *obj, const struct kobject_type *type)
{
    obj->type = type;
    obj->refcount = 1;
    g_objects++;
}
void kobject_get(struct kobject *obj)
{
    EXPECT(obj->refcount > 0 && obj->refcount < 100000);
    obj->refcount++;
}
void kobject_release_final(struct kobject *obj)
{
    g_objects--;
    if (obj->type->release)
        obj->type->release(obj);
}
void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    if (--obj->refcount == 0)
        kobject_release_final(obj);
}
bool kobject_put_and_lock(struct kobject *obj, spinlock_t *lock, arch_irq_state_t *state)
{
    EXPECT(obj->refcount > 0);
    if (obj->refcount == 1)
        *state = spin_lock_irqsave(lock);
    return --obj->refcount == 0;
}
uint32_t kobject_refcount(const struct kobject *obj) { return obj->refcount; }

static unsigned g_ours, g_layers;   /* the locks held: an overlay's, and those under them */

void mutex_init(struct mutex *m, const char *name)
{
    m->owner = NULL;
    m->name = (char *)(uintptr_t)name;
}
static bool layers(const struct mutex *m) { return m->name != NULL && strcmp(m->name, "vnode") == 0; }
static bool ours(const struct mutex *m) { return m->name != NULL && strncmp(m->name, "overlay", 7) == 0; }
void mutex_lock(struct mutex *m)
{
    EXPECT(m->owner == NULL);
    m->owner = (struct thread *)1;
    if (ours(m))
        EXPECT(g_layers == 0);   /* never one of an overlay's under a layer's */
    g_ours += ours(m);
    g_layers += layers(m);
}
void mutex_lock_nested(struct mutex *m, unsigned subclass) { (void)subclass, mutex_lock(m); }
void mutex_unlock(struct mutex *m)
{
    EXPECT(m->owner != NULL);
    m->owner = NULL;
    g_ours -= ours(m);
    g_layers -= layers(m);
}
bool lockdep_is_held(const void *l, unsigned kind) { return (void)kind, ((const struct mutex *)l)->owner != NULL; }

static uint64_t g_clock = 1762560000000000000ull;
uint64_t clock_realtime_ns(void) { return g_clock += 1000003; }
uint64_t clock_now_ns(void) { return (g_clock += 7) - 1762560000000000000ull; }

static struct thread g_thread;
static struct percpu g_cpu = { .current = &g_thread };
static struct credentials g_cred = { .privs = PRIV_ALL };
static const struct credentials g_kernel = { .privs = PRIV_ALL };
struct percpu *arch_percpu_get(void) { return &g_cpu; }
struct process *process_current(void) { return NULL; }
const struct credentials *cred_current(void) { return g_thread.fsacts ? &g_kernel : &g_cred; }
struct mount_ns *view_mounts(void) { return NULL; }
struct vnode *vfs_current_root(void) { return vfs_root(); }

static void as(uint32_t uid)
{
    g_cred = (struct credentials){ .ruid = uid, .euid = uid, .rgid = uid, .egid = uid, .privs = uid == 0 ? PRIV_ALL : 0 };
}

bool notify_active(void) { return false; }
void thread_sleep_ns(uint64_t ns) { EXPECT(ns == 0); }   /* nothing is on its way elsewhere */
void notify_file(struct vnode *vn, uint32_t mask) { (void)vn, (void)mask; }
void notify_self(struct vnode *vn, uint32_t mask) { (void)vn, (void)mask; }
void notify_entry(struct vnode *dir, struct vnode *vn, uint32_t mask, uint32_t cookie, const char *name, size_t len)
{
    (void)dir, (void)vn, (void)mask, (void)cookie, (void)name, (void)len;
}
uint32_t notify_cookie(void) { return 1; }
void notify_gone(struct vnode *vn) { (void)vn; }
void notify_unmount(struct mount *mnt) { (void)mnt; }
void notify_name(struct vnode *dir, struct vnode *vn, const char *name, size_t len) { (void)dir, (void)vn, (void)name, (void)len; }
void pmm_get_stats(struct pmm_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->total_pages = 4096;
}
bool vm_swap_uses(const struct blkdev *bd) { return (void)bd, false; }
void loop_unused(struct blkdev *bd);
void loop_unused(struct blkdev *bd) { (void)bd; }
const struct blkdev *blk_part_disk(const struct blkdev *bd) { return (void)bd, NULL; }
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { return (void)wq, 0; }
void wait_floor_until(struct waitqueue *wq, bool (*cond)(void *), void *arg) 
{
    (void)wq;
    EXPECT(cond(arg));
}
int wait_floor_until_killable_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    return (void)wq, (void)ns, cond(arg) ? 0 : -ETIMEDOUT;
}
struct thread *thread_create(void (*entry)(void *arg), void *arg, const char *name, int priority)
{
    (void)entry, (void)arg, (void)name, (void)priority;
    return &g_thread;   /* the orphan reaper: the test reaps by hand */
}

/* What of a named pipe's file nobody here opens. */
struct fifo *fifo_alloc(void) { return (struct fifo *)alloc(1, true); }
void fifo_free(struct fifo *f) { kfree(f); }
int fifo_open(struct fifo *p, struct file *f) { return (void)p, (void)f, -EIO; }
void fifo_release(struct fifo *p, struct file *f) { (void)p, (void)f; }
int64_t fifo_read(struct fifo *p, struct file *f, void *buf, size_t len) { return (void)p, (void)f, (void)buf, (void)len, -EIO; }
int64_t fifo_write(struct fifo *p, struct file *f, const void *buf, size_t len) { return (void)p, (void)f, (void)buf, (void)len, -EIO; }
unsigned fifo_ready(struct fifo *p, struct file *f) { return (void)p, (void)f, 0; }
struct waitqueue *fifo_poll_wq(struct fifo *p, struct file *f, unsigned events) { return (void)p, (void)f, (void)events, NULL; }
int fifo_set_nonblock(struct fifo *p, struct file *f, int on) { return (void)p, (void)f, (void)on, -EIO; }
unsigned bootarchive_count(void) { return 0; }
const struct bootarchive_entry *bootarchive_entry(unsigned index) { return (void)index, NULL; }

/* ---- the page cache: a file's bytes, kept for as long as its vnode ---- */

static struct kept { struct vnode *vn; char *b; size_t n; struct kept *next; } *g_kept[256];

static struct kept **kept(struct vnode *vn)
{
    struct kept **at = &g_kept[((uintptr_t)vn >> 6) % 256];
    while (*at != NULL && (*at)->vn != vn)
        at = &(*at)->next;
    return at;
}
static void sized(struct vnode *vn, size_t n)
{
    struct kept **at = kept(vn);
    if (*at == NULL) {
        *at = calloc(1, sizeof(**at));
        (*at)->vn = vn;
    }
    if (n > (*at)->n) {
        (*at)->b = realloc((*at)->b, n);
        memset((*at)->b + (*at)->n, 0, n - (*at)->n);
    }
    (*at)->n = n;
}
void pagecache_init(struct pagecache *pc) { memset(pc, 0, sizeof(*pc)); }
int pagecache_sync(struct vnode *vn) { return (void)vn, 0; }
unsigned pagecache_drop(struct vnode *vn, bool isnamed)
{
    struct kept **at = kept(vn), *k = *at;
    (void)isnamed;
    if (k != NULL) {
        *at = k->next;
        free(k->b);
        free(k);
    }
    return 0;
}
void pagecache_truncate(struct vnode *vn, uint64_t size) { sized(vn, size); }
void pagecache_punch(struct vnode *vn, uint64_t first, uint64_t stop) { (void)vn, (void)first, (void)stop; }
int64_t pagecache_read(struct vnode *vn, uint64_t off, void *buf, size_t len)
{
    struct kept *k = *kept(vn);
    size_t n = off >= vn->size ? 0 : vn->size - off < len ? (size_t)(vn->size - off) : len;
    memset(buf, 0, n);
    if (k != NULL && off < k->n)
        memcpy(buf, k->b + off, k->n - off < n ? k->n - off : n);
    return (int64_t)n;
}
int64_t pagecache_write(struct vnode *vn, uint64_t off, const void *buf, size_t len)
{
    struct kept *k = *kept(vn);
    if (k == NULL || k->n < off + len)
        sized(vn, off + len);
    memcpy((*kept(vn))->b + off, buf, len);
    if (vn->size < off + len)
        vn->size = off + len;
    return (int64_t)len;
}
void pagecache_throttle(struct vnode *vn) { (void)vn; }
void pagecache_lock(struct vnode *vn) { (void)vn; }
void pagecache_unlock(struct vnode *vn) { (void)vn; }
bool pagecache_text_busy(struct vnode *vn) { return (void)vn, false; }
bool programs_link(struct vnode *vn, bool text, bool writes) { return (void)vn, (void)text, writes; }
uint32_t pagecache_wb_seq(struct pagecache *pc) { return pc->wb_seq; }
bool pagecache_error_since(struct pagecache *pc, uint32_t seen, int *err, uint32_t *now)
{
    return (void)err, *now = pc->wb_seq, seen != pc->wb_seq;
}
void pagecache_set_limit(uint64_t pages) { (void)pages; }
void pagecache_dirty_init(void) { }

/* ---- trees by name ---- */

static bool g_apart_links;   /* what is compared was made of the layers' files one by one: two names are two files */

#define PATH 512
#define WHITE "(overlay whiteout)"

struct names { unsigned n; char name[64][24]; uint64_t ino[64]; unsigned type[64]; };

static bool there(const char *path, struct cosmo_stat *st) { return vfs_lstat(NULL, path, st) == 0; }

/* A directory's names, read a few bytes at a time and sorted; "." and ".." are there once each. */
static void list(const char *path, struct names *out)
{
    static _Alignas(8) char buf[512];
    struct file *f = NULL;
    unsigned dots = 0;
    out->n = 0;
    int rc = vfs_open(NULL, path, COSMO_O_RDONLY | COSMO_O_DIRECTORY, 0, &f);
    if (rc != 0) {
        printf("  %s: open says %d\n", path, rc);
        EXPECT(rc == 0);
        return;
    }
    for (;;) {
        int64_t n = file_readdir(f, buf, 64 + pick(4) * 100);
        EXPECT(n >= 0);
        if (n <= 0)
            break;
        for (int64_t at = 0; at < n;) {
            struct cosmo_dirent *d = (struct cosmo_dirent *)(void *)(buf + at);
            const char *name = d->name;
            at += d->reclen;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
                dots++;
                continue;
            }
            EXPECT(out->n < 64);
            unsigned i = out->n++;
            for (; i > 0 && strcmp(out->name[i - 1], name) > 0; i--) {
                memcpy(out->name[i], out->name[i - 1], 24);
                out->ino[i] = out->ino[i - 1];
                out->type[i] = out->type[i - 1];
            }
            strlcpy(out->name[i], name, 24);
            out->ino[i] = d->ino;
            out->type[i] = d->type;
        }
    }
    EXPECT(dots == 2);
    file_put(f);
}

static size_t content(const char *path, char *buf, size_t n)
{
    struct file *f = NULL;
    if (vfs_open(NULL, path, COSMO_O_RDONLY, 0, &f) != 0)
        return 0;
    int64_t got = file_pread(f, buf, n, 0);
    file_put(f);
    return got < 0 ? 0 : (size_t)got;
}

/* Whether the trees at `a` and `b` are the same; `a`'s numbers are looked at too: the listing's are stat's. */
static bool same_tree(const char *a, const char *b)
{
    struct names *x = malloc(sizeof(*x)), *y = malloc(sizeof(*y));
    char pa[PATH], pb[PATH];
    static char ca[200000], cb[200000];
    bool same = true;
    list(a, x);
    list(b, y);
    for (unsigned i = 0; i < x->n || i < y->n; i++) {
        if (i >= x->n || i >= y->n || strcmp(x->name[i], y->name[i]) != 0) {
            printf("  %s has %s where %s has %s\n", a, i < x->n ? x->name[i] : "nothing", b, i < y->n ? y->name[i] : "nothing");
            same = false;
            break;
        }
        struct cosmo_stat s = { 0 }, t = { 0 };
        snprintf(pa, sizeof(pa), "%s/%s", a, x->name[i]);
        snprintf(pb, sizeof(pb), "%s/%s", b, x->name[i]);
        bool ok = there(pa, &s) && there(pb, &t) && s.type == t.type && s.mode == t.mode && s.uid == t.uid && s.gid == t.gid &&
                  s.type == x->type[i] && s.ino == x->ino[i] && (s.type == VNODE_DIR || (s.size == t.size && (g_apart_links || s.nlink == t.nlink)));
        if (ok && s.type == VNODE_REG) {
            size_t n = content(pa, ca, sizeof(ca));
            ok = n == content(pb, cb, sizeof(cb)) && memcmp(ca, cb, n) == 0;
        } else if (ok && s.type == VNODE_LNK) {
            int n = vfs_readlink(NULL, pa, ca, sizeof(ca));
            ok = n > 0 && n == vfs_readlink(NULL, pb, cb, sizeof(cb)) && memcmp(ca, cb, (size_t)n) == 0;
        }
        if (!ok) {
            printf("  %s: type %u mode %o uid %u size %llu nlink %u ino %llu (listed %llu); %s: type %u mode %o uid %u size %llu nlink %u\n", pa,
                   s.type, s.mode, s.uid, (unsigned long long)s.size, s.nlink, (unsigned long long)s.ino, (unsigned long long)x->ino[i], pb, t.type,
                   t.mode, t.uid, (unsigned long long)t.size, t.nlink);
            same = false;
        } else if (s.type == VNODE_DIR && !same_tree(pa, pb)) {
            same = false;
        }
    }
    free(x);
    free(y);
    return same;
}

static void wipe(const char *path)
{
    struct cosmo_stat st;
    if (!there(path, &st))
        return;
    if (st.type != VNODE_DIR) {
        EXPECT(vfs_unlink(NULL, path) == 0);
        return;
    }
    struct names *x = malloc(sizeof(*x));
    list(path, x);
    for (unsigned i = 0; i < x->n; i++) {
        char p[PATH];
        snprintf(p, sizeof(p), "%s/%s", path, x->name[i]);
        wipe(p);
    }
    free(x);
    EXPECT(vfs_rmdir(NULL, path) == 0);
}

static void put(const char *path, unsigned flags, uint32_t mode, const char *text, size_t n)
{
    struct file *f = NULL;
    EXPECT(vfs_open(NULL, path, COSMO_O_WRONLY | COSMO_O_CREAT | flags, mode, &f) == 0);
    EXPECT(file_write(f, text, n) == (int64_t)n);
    file_put(f);
}

static void dress(const char *path, uint32_t uid, uint32_t gid, uint32_t mode)
{
    struct vnode *vn = NULL;
    EXPECT(vfs_lookup_nofollow(NULL, path, &vn) == 0 && vfs_chown(vn, uid, gid) == 0 && vfs_setattr(vn, VFS_SET_MODE, mode, 0) == 0);
    vnode_put(vn);
}

/* Whether a layer's directory says that nothing below it is seen. */
static bool opaque(const char *path)
{
    struct vnode *vn = NULL;
    EXPECT(vfs_lookup_nofollow(NULL, path, &vn) == 0);
    bool is = vfs_is_opaque(vn);
    vnode_put(vn);
    return is;
}

/* What `from`, one layer, makes of the tree at `to`: the rule of an image's layers, written out once more. */
static void apply(const char *from, const char *to)
{
    struct names *x = malloc(sizeof(*x));
    char a[PATH], b[PATH];
    static char text[200000];
    list(from, x);
    for (unsigned i = 0; i < x->n; i++) {
        struct cosmo_stat s, t;
        snprintf(a, sizeof(a), "%s/%s", from, x->name[i]);
        snprintf(b, sizeof(b), "%s/%s", to, x->name[i]);
        EXPECT(there(a, &s));
        bool dir = s.type == VNODE_DIR;
        if (s.type == VNODE_LNK && vfs_readlink(NULL, a, text, sizeof(text)) == (int)strlen(WHITE) && memcmp(text, WHITE, strlen(WHITE)) == 0) {
            wipe(b);
            continue;
        }
        if (!dir || !there(b, &t) || t.type != VNODE_DIR || opaque(a))
            wipe(b);
        if (dir) {
            if (!there(b, &t))
                EXPECT(vfs_mkdir(NULL, b, s.mode) == 0);
            dress(b, s.uid, s.gid, s.mode);
            apply(a, b);
        } else if (s.type == VNODE_LNK) {
            int n = vfs_readlink(NULL, a, text, sizeof(text) - 1);
            text[n] = 0;
            EXPECT(vfs_symlink(NULL, b, text) == 0);
        } else if (s.type == VNODE_SOCK) {
            struct vnode *vn = NULL;
            EXPECT(vfs_mknod(NULL, b, s.mode, VNODE_SOCK, &vn) == 0);
            vnode_put(vn);
            dress(b, s.uid, s.gid, s.mode);
        } else {
            put(b, COSMO_O_EXCL, 0600, text, content(a, text, sizeof(text)));
            dress(b, s.uid, s.gid, s.mode);
        }
    }
    free(x);
}

/* ---- layers ---- */

static const char *const g_name[] = { "a", "bin", "c", "etc", "e" };
static const uint32_t g_dirmode[] = { 0755, 0777, 0755, 01777, 0711 }, g_filemode[] = { 0644, 0600, 0666, 04755 };

static void fill(const char *path, unsigned depth, bool above)
{
    static char text[150000];
    for (unsigned i = 0; i < 5; i++) {
        char p[PATH];
        snprintf(p, sizeof(p), "%s/%s", path, g_name[i]);
        switch (pick(above ? 8 : 6)) {
        case 0: case 1: case 2:
            if (depth < 3) {
                EXPECT(vfs_mkdir(NULL, p, 0755) == 0);
                fill(p, depth + 1, above);
                if (above && pick(4) == 0) {
                    struct vnode *vn = NULL;
                    EXPECT(vfs_lookup_nofollow(NULL, p, &vn) == 0 && vfs_set_opaque(vn, true) == 0);
                    vnode_put(vn);
                }
                dress(p, pick(2) * 1000, pick(2) * 1000, g_dirmode[pick(5)]);
            }
            break;
        case 3: case 4: {
            size_t n = pick(20) == 0 ? 60000 + pick(80000) : pick(60);
            for (size_t k = 0; k < n; k++)
                text[k] = (char)(k > 70000 ? 0 : 'a' + (k * 7 + i) % 26);
            put(p, 0, 0600, text, n);
            dress(p, pick(2) * 1000, pick(2) * 1000, g_filemode[pick(4)]);
            break;
        }
        case 5:
            EXPECT(vfs_symlink(NULL, p, pick(2) ? "a" : "nowhere") == 0);
            break;
        case 6:
            EXPECT(vfs_symlink(NULL, p, WHITE) == 0);
            break;
        default:
            break;
        }
    }
}

static int mount_over(bool writes)
{
    return vfs_overlay_at(NULL, NULL, "/o", "/l/a:/l/b", writes ? "/l/u" : NULL, writes ? "/l/w" : NULL, 0);
}

static void set_up(void)
{
    static const char *const dirs[] = { "/o", "/p", "/l", "/l/a", "/l/b", "/l/u", "/l/w", "/keep", "/keep/a", "/keep/b" };
    as(0);
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        EXPECT(vfs_mkdir(NULL, dirs[i], 0755) == 0);
    fill("/l/b", 0, false);
    fill("/l/a", 0, true);
    apply("/l/b", "/p");
    apply("/l/a", "/p");
    apply("/l/b", "/keep/b");
}

/* ---- the same call in both ---- */

/* A name to call with: often one that there is, and otherwise mostly one in a directory that there is. */
static void path_in(char *out)
{
    size_t n = 0;
    unsigned deep = pick(4);
    static struct names x;
    char p[PATH];
    struct cosmo_stat st;
    bool real = pick(8) != 0;
    out[0] = 0;
    for (unsigned i = 0; i <= deep; i++) {
        const char *name = g_name[pick(5)];
        snprintf(p, sizeof(p), "/p%s", out);
        if (real && there(p, &st) && st.type == VNODE_DIR) {
            list(p, &x);
            if (x.n > 0 && (i < deep || pick(2)))
                name = x.name[pick(x.n)];
        } else if (real) {
            break;
        }
        n += (size_t)snprintf(out + n, 100 - n, "/%s", name);
    }
}

struct held { struct file *o, *p; };

static int one_call(const char *root, unsigned what, const char *a, const char *b, unsigned k, struct file **out)
{
    char p[PATH], q[PATH], text[40];
    struct file *f = NULL;
    struct vnode *vn = NULL;
    int rc;
    snprintf(p, sizeof(p), "%s%s", root, a);
    snprintf(q, sizeof(q), "%s%s", root, b);
    size_t n = (size_t)snprintf(text, sizeof(text), "%u%.*s", k, (int)(k % 20), "abcdefghijklmnopqrstuvwxyz");
    static const unsigned flags[] = {
        COSMO_O_WRONLY | COSMO_O_CREAT, COSMO_O_RDWR, COSMO_O_WRONLY | COSMO_O_APPEND, COSMO_O_RDWR | COSMO_O_CREAT | COSMO_O_TRUNC,
        COSMO_O_WRONLY | COSMO_O_CREAT | COSMO_O_EXCL, COSMO_O_RDONLY,
    };
    switch (what) {
    case 0: case 1: case 2:
        rc = vfs_open(NULL, p, flags[k % 6], g_filemode[k % 4], &f);
        if (rc != 0)
            return rc;
        if (k % 6 == 5) {
            char got[300];
            rc = (int)file_read(f, got, sizeof(got));
        } else {
            if (k % 5 == 0)
                file_seek(f, k % 3000, 0);
            rc = (int)file_write(f, text, n);
        }
        if (k % 6 != 5 && out != NULL && *out == NULL && k % 7 == 0)
            *out = f;
        else
            file_put(f);
        return rc;
    case 3: return vfs_mkdir(NULL, p, g_dirmode[k % 5]);
    case 4: return vfs_rmdir(NULL, p);
    case 5: case 6: return vfs_unlink(NULL, p);
    case 7: case 8: return vfs_rename(NULL, p, q);
    case 9: return vfs_symlink(NULL, p, k % 2 ? "bin" : "etc/../a");
    case 10: return vfs_link(NULL, p, NULL, q, false);
    case 11: case 12:
        rc = vfs_lookup(NULL, p, &vn);
        if (rc == 0) {
            rc = what == 11 ? vfs_setattr(vn, VFS_SET_MODE, vn->type == VNODE_DIR ? g_dirmode[k % 5] : g_filemode[k % 4], 0)
                            : vfs_chown(vn, k % 2 * 1000, k % 3 == 0 ? VFS_ID_KEEP : k % 2 * 1000);
            vnode_put(vn);
        }
        return rc;
    case 13: return vfs_truncate(NULL, p, k % 100);
    case 14:
        rc = vfs_mknod(NULL, p, 0644, VNODE_SOCK, &vn);
        if (rc == 0)
            vnode_put(vn);
        return rc;
    default: {
        struct cosmo_stat st;
        rc = vfs_stat(NULL, p, &st);
        return rc != 0 ? rc : (int)st.type;
    }
    }
}

/* A directory that a lower layer has a part of, which is what a rename may refuse for. */
static bool below(const char *path)
{
    char p[PATH], a[VFS_PATH_MAX];
    struct cosmo_stat st;
    struct vnode *vn = NULL;
    bool is = false;
    snprintf(p, sizeof(p), "/o%s", path);
    if (vfs_lookup_named(NULL, NULL, p, &vn, a, sizeof(a)) != 0)   /* links on the way */
        return false;
    vnode_put(vn);
    for (unsigned i = 0; i < 2; i++) {
        snprintf(p, sizeof(p), "/l/%c%s", "ab"[i], a + 2);
        is |= vfs_stat(NULL, p, &st) == 0 && st.type == VNODE_DIR;
    }
    return is;
}

static long g_objects0, g_live0;   /* with nothing but the root there */

static void clear_up(void)
{
    as(0);
    EXPECT(vfs_umount("/o") == 0);
    wipe("/o");
    wipe("/p");
    wipe("/l");
    wipe("/keep");
    if (g_objects != g_objects0 || g_live != g_live0)
        printf("  %ld objects and %ld allocations are left\n", g_objects - g_objects0, g_live - g_live0);
    EXPECT(g_objects == g_objects0 && g_live == g_live0);
}

static bool quiet(void) { return g_ours == 0 && g_layers == 0 && !g_thread.fsacts; }

static unsigned g_did[16], g_apart;   /* the calls that did something, by kind, and the renames refused */

static void history(unsigned calls)
{
    struct held open[4] = { 0 };
    static char was[PATH], will[PATH];
    set_up();
    EXPECT(mount_over(true) == 0);
    EXPECT(same_tree("/o", "/p"));
    for (unsigned i = 0; i < calls; i++) {
        unsigned what = pick(16), k = pick(1000000), h = pick(4);
        path_in(was);
        path_in(will);
        uint32_t uid = pick(3) == 0 ? 1000 : 0;
        as(uid);
        int a = one_call("/o", what, was, will, k, &open[h].o);
        EXPECT(quiet());
        if ((what == 7 || what == 8) && a == -EXDEV) {
            as(0);
            EXPECT(below(was));
            g_apart++;
        } else {
            int b = one_call("/p", what, was, will, k, &open[h].p);
            if (a != b)
                printf("  call %u: %u of %s, %s with %u as %u: %d in the overlay, %d in the tree\n", i, what, was, will, k, uid, a, b);
            EXPECT(a == b);
            g_did[what] += b >= 0;
        }
        EXPECT((open[h].o == NULL) == (open[h].p == NULL));
        if (open[h].o != NULL && pick(3) == 0) {   /* a file held open is still the same one, removed or not */
            char x[64], y[64];
            struct cosmo_stat s, t;
            int64_t n = file_pwrite(open[h].o, was, strlen(was), k % 50), m = file_pwrite(open[h].p, was, strlen(was), k % 50);
            EXPECT(n == m && file_stat(open[h].o, &s) == 0 && file_stat(open[h].p, &t) == 0 && s.size == t.size && s.mode == t.mode && s.nlink == t.nlink);
            if (pick(2)) {
                file_put(open[h].o);
                file_put(open[h].p);
                open[h] = (struct held){ 0 };
            } else {
                (void)x, (void)y;
            }
        }
        as(0);
        if (harness_failures > 0 || (pick(10) == 0 && !same_tree("/o", "/p"))) {
            printf("  after call %u: %u of %s, %s with %u as %u\n", i, what, was, will, k, uid);
            EXPECT(harness_failures == 0 && false);
            break;
        }
        if (pick(60) == 0 && open[0].o == NULL && open[1].o == NULL && open[2].o == NULL && open[3].o == NULL) {
            EXPECT(vfs_umount("/o") == 0);
            EXPECT(mount_over(true) == 0);
            EXPECT(same_tree("/o", "/p"));
        }
    }
    for (unsigned h = 0; h < 4; h++)
        if (open[h].o != NULL) {
            file_put(open[h].o);
            file_put(open[h].p);
        }
    EXPECT(same_tree("/o", "/p") && same_tree("/l/b", "/keep/b"));
    struct names left;
    list("/l/w", &left);
    EXPECT(left.n == 0);   /* nothing waits in the work directory */
    clear_up();
}

static void test_histories(void)
{
    vfs_init();
    EXPECT(vfs_register_fs(&ramfs_fs_type) == 0 && vfs_mount_root("ramfs", NULL, 0) == 0);
    g_objects0 = g_objects;
    g_live0 = g_live;
    for (unsigned i = 0; i < 100 && harness_failures == 0; i++)
        history(400);
    for (unsigned i = 0; i < 16; i++)
        EXPECT(g_did[i] > 30);
    EXPECT(g_apart > 10);
}

/* What a program sees that a comparison with a plain tree does not say. */
static void test_marks(void)
{
    static const char *const dirs[] = { "/o", "/l", "/l/a", "/l/b", "/l/u", "/l/w", "/l/b/d", "/l/b/d/in", "/l/b/gone", "/l/b/gone/x", "/t" };
    struct cosmo_stat s, t, was;
    struct vnode *vn = NULL;
    char text[64];
    as(0);
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        EXPECT(vfs_mkdir(NULL, dirs[i], 0755) == 0);
    put("/l/b/d/f", 0, 0644, "lower", 5);
    put("/l/b/f", 0, 0644, "lower", 5);
    put("/l/a/top", 0, 0644, "above", 5);

    /* What is not a set of layers. */
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a:/l/none", "/l/u", "/l/w", 0) == -ENOENT);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a:", "/l/u", "/l/w", 0) == -EINVAL);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a:/l/b/f", "/l/u", "/l/w", 0) == -ENOTDIR);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a", "/l/u", NULL, 0) == -EINVAL);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a", "/l/u", "/l/u", 0) == -EINVAL);
    EXPECT(vfs_overlay_at(NULL, NULL, "/l/b/f", "/l/a", "/l/u", "/l/w", 0) == -ENOTDIR);
    EXPECT(vfs_mount("/t", "ramfs", NULL, 0) == 0);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a", "/l/u", "/t", 0) == -EXDEV);   /* two mounts: no rename between them */
    EXPECT(vfs_umount("/t") == 0);

    /* Without a topmost layer it can only be read. */
    EXPECT(mount_over(false) == 0);
    EXPECT(content("/o/d/f", text, 64) == 5 && content("/o/top", text, 64) == 5 && memcmp(text, "above", 5) == 0);
    struct file *f = NULL;
    EXPECT(vfs_open(NULL, "/o/f", COSMO_O_RDWR, 0, &f) == -EROFS && vfs_open(NULL, "/o/new", COSMO_O_WRONLY | COSMO_O_CREAT, 0644, &f) == -EROFS);
    EXPECT(vfs_unlink(NULL, "/o/f") == -EROFS && vfs_mkdir(NULL, "/o/n", 0755) == -EROFS && vfs_rename(NULL, "/o/f", "/o/g") == -EROFS);
    EXPECT(vfs_overlay_at(NULL, NULL, "/t", "/o", NULL, NULL, 0) == -EINVAL);      /* nor is one a layer of another */
    EXPECT(vfs_umount("/o") == 0);

    /* A directory's number stays when it is copied up and when all is mounted again; the marks are in the topmost layer
     * alone, and are not seen. */
    EXPECT(mount_over(true) == 0);
    EXPECT(there("/o/d", &was) && was.nlink == 1);
    EXPECT(vfs_lookup(NULL, "/o/d", &vn) == 0 && vfs_setattr(vn, VFS_SET_MODE, 0700, 0) == 0);
    vnode_put(vn);
    EXPECT(there("/o/d", &s) && s.ino == was.ino && s.dev == was.dev && s.mode == 0700 && there("/l/b/d", &t) && t.mode == 0755);
    EXPECT(there("/l/u/d", &t) && t.mode == 0700 && !there("/l/u/d/f", &t));
    EXPECT(vfs_unlink(NULL, "/o/d/f") == 0 && there("/l/u/d/f", &t) && t.type == VNODE_LNK && t.size == strlen(WHITE));
    EXPECT(vfs_unlink(NULL, "/o/top") == 0 && vfs_unlink(NULL, "/o/f") == 0);
    EXPECT(vfs_rmdir(NULL, "/o/gone") == -ENOTEMPTY && vfs_rmdir(NULL, "/o/gone/x") == 0 && vfs_rmdir(NULL, "/o/gone") == 0);
    EXPECT(vfs_mkdir(NULL, "/o/gone", 0755) == 0 && opaque("/l/u/gone") && !there("/o/gone/x", &t));
    EXPECT(vfs_symlink(NULL, "/o/no", WHITE) == -EPERM);
    EXPECT(vfs_umount("/o") == 0 && mount_over(true) == 0);
    EXPECT(there("/o/d", &s) && s.ino == was.ino && s.mode == 0700 && !there("/o/d/f", &t) && !there("/o/gone/x", &t) && !there("/o/f", &t));

    /* A bind of a part of it: a file is copied up through that too, and what the bind refuses is refused first. */
    EXPECT(vfs_bind_at(NULL, NULL, "/o/d", "/t", 0, false) == 0);
    put("/l/b/d/in/g", 0, 0644, "lower", 5);
    EXPECT(vfs_remount_at(NULL, "/t", MOUNT_RDONLY) == 0);
    EXPECT(vfs_open(NULL, "/t/in/g", COSMO_O_RDWR, 0, &f) == -EROFS && !there("/l/u/d/in", &t));
    EXPECT(vfs_remount_at(NULL, "/t", 0) == 0);
    put("/t/in/g", COSMO_O_TRUNC, 0, "up", 2);
    EXPECT(content("/o/d/in/g", text, 64) == 2 && content("/l/u/d/in/g", text, 64) == 2 && content("/l/b/d/in/g", text, 64) == 5);
    EXPECT(vfs_umount("/o") == -EBUSY && vfs_umount("/t") == 0 && vfs_umount("/o") == 0);
    wipe("/t");
    wipe("/o");
    wipe("/l");
    EXPECT(g_objects == g_objects0 && g_live == g_live0);
}

/* What the histories seldom come by: directories larger than a listing's batch, vnodes held across a rename, and what a
 * lower layer alone has. */
static void test_corners(void)
{
    static const char *const dirs[] = { "/o", "/l", "/l/a", "/l/b", "/l/u", "/l/w", "/l/b/many", "/l/b/d", "/l/b/low", "/l/b/low/x", "/l/b/c:n", "/l/b/c:n/z" };
    enum { MANY = 400 };
    static unsigned char seen[MANY];
    static char text[200000], got[200000];
    struct cosmo_stat s, t;
    struct vnode *vn = NULL, *in = NULL, *at = NULL;
    struct file *f = NULL, *g = NULL;
    char p[PATH];
    as(0);
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        EXPECT(vfs_mkdir(NULL, dirs[i], 0755) == 0);
    for (unsigned i = 0; i < MANY; i++) {
        snprintf(p, sizeof(p), "/l/b/many/%u%.*s", i, (int)(i % 40), "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
        put(p, 0, 0644, "x", 1);
    }
    for (size_t k = 0; k < 90000; k++)
        text[k] = (char)('a' + k % 26);   /* and zeros behind them */
    put("/l/b/d/f", 0, 0644, text, sizeof(text));
    put("/l/b/d/g", 0, 0644, "other", 5);
    EXPECT(vfs_mknod(NULL, "/l/b/d/sock", 0644, VNODE_SOCK, &vn) == 0);
    vnode_put(vn);
    EXPECT(vfs_symlink(NULL, "/l/b/d/ln", "f") == 0);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a:/l/b", "/l/u", "/l/w", 0) == 0);

    /* Every name once, however little is asked for at a time; and all of them away again, with what hides them. */
    memset(seen, 0, sizeof(seen));
    unsigned dots = 0;
    static _Alignas(8) char buf[256];
    EXPECT(vfs_open(NULL, "/o/many", COSMO_O_RDONLY | COSMO_O_DIRECTORY, 0, &f) == 0);
    for (unsigned turn = 0;; turn++) {
        int64_t n = file_readdir(f, buf, turn < 2 ? 32 : 80 + turn % 3 * 60);
        EXPECT(n >= 0);
        if (n <= 0)
            break;
        for (int64_t o = 0; o < n; o += ((struct cosmo_dirent *)(void *)(buf + o))->reclen) {
            const char *name = ((struct cosmo_dirent *)(void *)(buf + o))->name;
            unsigned i = 0;
            dots += name[0] == '.';
            for (const char *c = name; *c >= '0' && *c <= '9'; c++)
                i = i * 10 + (unsigned)(*c - '0');
            if (name[0] != '.')
                seen[i < MANY ? i : 0]++;
        }
    }
    file_put(f);
    EXPECT(dots == 2);
    for (unsigned i = 0; i < MANY; i++) {
        EXPECT(seen[i] == 1);
        snprintf(p, sizeof(p), "/o/many/%u%.*s", i, (int)(i % 40), "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
        EXPECT(vfs_unlink(NULL, p) == 0);
    }
    EXPECT(vfs_rmdir(NULL, "/o/many") == 0 && there("/l/u/many", &t) && t.type == VNODE_LNK);

    /* A directory only a lower layer has can be synced: there is nothing to write. */
    EXPECT(vfs_open(NULL, "/o/low", COSMO_O_RDONLY | COSMO_O_DIRECTORY, 0, &f) == 0 && file_sync(f) == 0);
    file_put(f);

    /* Copied up with the zeros at its end; a socket and a link as what they are. */
    EXPECT(vfs_open(NULL, "/o/d/f", COSMO_O_RDWR, 0, &f) == 0 && file_pwrite(f, "A", 1, 0) == 1);
    text[0] = 'A';
    EXPECT(content("/l/u/d/f", got, sizeof(got)) == sizeof(got) && memcmp(got, text, sizeof(got)) == 0);
    dress("/o/d/sock", 5, 6, 0600);
    EXPECT(there("/l/u/d/sock", &s) && s.type == VNODE_SOCK && s.mode == 0600 && s.uid == 5 && s.gid == 6);
    EXPECT(vfs_rename(NULL, "/o/d/ln", "/o/low/ln") == 0 && vfs_readlink(NULL, "/l/u/low/ln", got, 8) == 1 && got[0] == 'f');

    /* A file held open while its name goes to another: it goes with its new name, and a new one of the old name is
     * another file; what was replaced has no name left. */
    EXPECT(vfs_open(NULL, "/o/d/g", COSMO_O_RDWR, 0, &g) == 0);
    EXPECT(vfs_rename(NULL, "/o/d/f", "/o/d/g") == 0 && file_stat(g, &s) == 0 && s.nlink == 0 && file_stat(f, &s) == 0 && s.nlink == 1);
    file_put(g);
    put("/o/d/f", COSMO_O_EXCL, 0644, "new", 3);
    EXPECT(file_pwrite(f, "B", 1, 0) == 1 && content("/o/d/f", got, 8) == 3 && content("/o/d/g", got, 1) == 1 && got[0] == 'B');
    file_put(f);

    /* The directory that something came into has changed, as well as the one that it left. */
    EXPECT(vfs_mkdir(NULL, "/o/to", 0755) == 0 && there("/o/to", &s));
    EXPECT(vfs_rename(NULL, "/o/d/f", "/o/to/f") == 0 && there("/o/to", &t) && t.mtime_ns > s.mtime_ns);

    /* What is held below a renamed directory is there by its new name, and by no other; a directory whose name only
     * begins with the old one stays. */
    EXPECT(vfs_mkdir(NULL, "/o/up", 0755) == 0 && vfs_mkdir(NULL, "/o/up/in", 0755) == 0 && vfs_mkdir(NULL, "/o/upper", 0755) == 0);
    EXPECT(vfs_lookup(NULL, "/o/up/in", &in) == 0 && vfs_lookup(NULL, "/o/upper", &vn) == 0);
    EXPECT(vfs_rename(NULL, "/o/up", "/o/moved") == 0);
    EXPECT(vfs_lookup(NULL, "/o/moved/in", &at) == 0 && at == in);
    vnode_put(at);
    EXPECT(vfs_lookup(NULL, "/o/upper", &at) == 0 && at == vn);
    vnode_put(at);
    EXPECT(vfs_lookup(in, "..", &at) == 0 && vfs_stat(NULL, "/o/moved", &s) == 0 && at->ino == s.ino);
    vnode_put(at);
    vnode_put(in);
    vnode_put(vn);

    /* One in the place of a lower layer's that is empty by now shows nothing of it, and one that is not empty is kept. */
    EXPECT(vfs_rename(NULL, "/o/moved", "/o/low") == -ENOTEMPTY);
    EXPECT(vfs_unlink(NULL, "/o/low/ln") == 0 && vfs_rename(NULL, "/o/moved", "/o/low") == -ENOTEMPTY && vfs_rmdir(NULL, "/o/low/x") == 0);
    EXPECT(vfs_rename(NULL, "/o/moved", "/o/low") == 0 && there("/o/low/in", &s) && !there("/o/low/x", &s) && opaque("/l/u/low"));

    /* The mark is a directory's, and not where nothing can be written. */
    EXPECT(vfs_lookup(NULL, "/l/b/d/g", &vn) == 0 && vfs_set_opaque(vn, true) == -EOPNOTSUPP);
    vnode_put(vn);
    EXPECT(vfs_umount("/o") == 0);
    struct names left;
    list("/l/w", &left);
    EXPECT(left.n == 0);
    EXPECT(vfs_bind_at(NULL, NULL, "/l/b", "/o", MOUNT_RDONLY, false) == 0);
    EXPECT(vfs_lookup(NULL, "/o/d", &vn) == 0 && vfs_set_opaque(vn, true) == -EROFS && !opaque("/l/b/d"));
    vnode_put(vn);
    EXPECT(vfs_umount("/o") == 0);

    /* A colon in a layer's name has a backslash before it. */
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/a:/l/b/c\\:n", NULL, NULL, 0) == 0 && there("/o/z", &s) && vfs_umount("/o") == 0);
    wipe("/o");
    static char rest[PATH];
    for (unsigned i = 0; i < MANY; i++) {
        snprintf(rest, sizeof(rest), "/l/b/many/%u%.*s", i, (int)(i % 40), "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
        EXPECT(vfs_unlink(NULL, rest) == 0);
    }
    wipe("/l");
    EXPECT(g_objects == g_objects0 && g_live == g_live0);
}

/* What goes on at the same time: a listing, a bind, an open file and a second overlay, each beside a copy. */
static void test_meanwhile(void)
{
    static const char *const dirs[] = { "/o", "/o2", "/l", "/l/b", "/l/b/d", "/l/u", "/l/u/in", "/l/u2", "/l/w", "/l/w/in" };
    enum { MANY = 60 };
    unsigned seen[MANY] = { 0 };
    static _Alignas(8) char buf[256];
    struct cosmo_stat s, t;
    struct vnode *vn = NULL;
    struct file *f = NULL, *g = NULL;
    char p[PATH], text[16];
    as(0);
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        EXPECT(vfs_mkdir(NULL, dirs[i], 0755) == 0);
    for (unsigned i = 0; i < MANY; i++) {
        snprintf(p, sizeof(p), "/l/b/d/%u", 100 + i);
        put(p, 0, 0644, "x", 1);
    }
    put("/l/b/one", 0, 0644, "lower", 5);
    put("/l/b/two", 0, 0644, "lower", 5);
    put("/t", 0, 0644, "", 0);
    EXPECT(vfs_mknod(NULL, "/l/b/pipe", 0666, VNODE_FIFO, &vn) == 0);
    vnode_put(vn);

    /* The work directory is a place of its own: not the topmost layer, not in it, and not around it. */
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b", "/l/u", "/l/u", 0) == -EINVAL);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b", "/l/u", "/l/u/in", 0) == -EINVAL);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b", "/l/w/in", "/l/w", 0) == -EINVAL);
    EXPECT(vfs_rmdir(NULL, "/l/u/in") == 0 && vfs_rmdir(NULL, "/l/w/in") == 0);

    /* Two may share one: what is there while another works there is not swept away, and goes with the next alone. */
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b", "/l/u", "/l/w", 0) == 0);
    put("/l/w/#before", 0, 0600, "x", 1);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o2", "/l/b", "/l/u2", "/l/w", 0) == 0 && there("/l/w/#before", &t));
    EXPECT(vfs_unlink(NULL, "/o/one") == 0 && !there("/o/one", &t) && there("/o2/one", &t) && vfs_unlink(NULL, "/o2/one") == 0);
    EXPECT(vfs_umount("/o2") == 0 && vfs_umount("/o") == 0 && vfs_unlink(NULL, "/l/u/one") == 0);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b", "/l/u", "/l/w", 0) == 0 && !there("/l/w/#before", &t));

    /* Every name once, though each is copied while the directory is read. */
    EXPECT(vfs_open(NULL, "/o/d", COSMO_O_RDONLY | COSMO_O_DIRECTORY, 0, &f) == 0);
    for (unsigned turn = 0;; turn++) {
        int64_t n = file_readdir(f, buf, sizeof(buf));
        EXPECT(n >= 0);
        if (n <= 0)
            break;
        for (int64_t o = 0; o < n; o += ((struct cosmo_dirent *)(void *)(buf + o))->reclen) {
            const char *name = ((struct cosmo_dirent *)(void *)(buf + o))->name;
            if (name[0] != '.')
                seen[((unsigned)(name[0] - '0') * 100 + (unsigned)(name[1] - '0') * 10 + (unsigned)(name[2] - '0') - 100) % MANY]++;
        }
        for (unsigned i = turn; i < MANY; i += 3) {
            snprintf(p, sizeof(p), "/o/d/%u", 100 + i);
            put(p, 0, 0, "y", 1);
        }
    }
    file_put(f);
    for (unsigned i = 0; i < MANY; i++)
        EXPECT(seen[i] == 1);

    /* A bind of one file: what is written through it is the overlay's, and the lower layer stays as it was. */
    EXPECT(vfs_bind_at(NULL, NULL, "/o/one", "/t", 0, false) == 0);
    put("/t", COSMO_O_TRUNC, 0, "new", 3);
    EXPECT(content("/o/one", text, 16) == 3 && content("/t", text, 16) == 3 && content("/l/b/one", text, 16) == 5);
    EXPECT(vfs_truncate(NULL, "/t", 1) == 0 && content("/o/one", text, 16) == 1 && content("/l/b/one", text, 16) == 5);
    EXPECT(vfs_umount("/t") == 0);

    /* A file that is open to be read when another copies it: it reads the copy, and its lock holds for both. */
    EXPECT(vfs_open(NULL, "/o/two", COSMO_O_RDONLY, 0, &f) == 0 && file_pread(f, text, 16, 0) == 5);
    EXPECT(vfs_file_lock(f, 1, 0, 0) == 0);
    EXPECT(vfs_open(NULL, "/o/two", COSMO_O_RDWR, 0, &g) == 0 && there("/l/u/two", &t));
    EXPECT(vfs_file_lock(g, 2 | 8, 0, 0) == 1);
    EXPECT(file_pwrite(g, "UPPER+", 6, 0) == 6 && file_pread(f, text, 16, 0) == 6 && memcmp(text, "UPPER+", 6) == 0);
    EXPECT(file_stat(f, &s) == 0 && s.size == 6 && file_stat(g, &t) == 0 && s.ino == t.ino);
    file_put(f);
    EXPECT(vfs_file_lock(g, 2, 0, 0) == 0);
    file_put(g);

    /* What goes through a pipe is not in its file system: nothing is copied for it. */
    EXPECT(vfs_open(NULL, "/o/pipe", COSMO_O_RDWR, 0, &f) == -EIO && !there("/l/u/pipe", &t));

    /* One that is taken away while it is held has a copy without a name: it does not come back. */
    EXPECT(vfs_lookup(NULL, "/o/d", &vn) == 0 && vfs_unlink(NULL, "/o/two") == 0);
    vnode_put(vn);
    EXPECT(vfs_mkdir(NULL, "/l/b/away", 0755) == 0 && vfs_lookup(NULL, "/o/away", &vn) == 0 && vfs_rmdir(NULL, "/o/away") == 0);
    EXPECT(vfs_setattr(vn, VFS_SET_MODE, 0700, 0) == 0 && there("/l/u/away", &t) && t.type == VNODE_LNK);
    vnode_put(vn);
    EXPECT(vfs_umount("/o") == 0);
    wipe("/t");
    wipe("/o");
    wipe("/o2");
    wipe("/l");
    EXPECT(g_objects == g_objects0 && g_live == g_live0);
}

static struct vnode *held(const char *path)
{
    struct vnode *vn = NULL;
    EXPECT(vfs_lookup_nofollow(NULL, path, &vn) == 0);
    return vn;
}

/* What the review of overlays asked about: which node a name is, places that no listing gave, and a chown of nothing. */
static void test_reviewed(void)
{
    static const char *const dirs[] = { "/o", "/l", "/l/b", "/l/c", "/l/u", "/l/w" };
    static _Alignas(8) char buf[256];
    struct cosmo_stat s, t;
    struct file *f = NULL, *g = NULL;
    as(0);
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        EXPECT(vfs_mkdir(NULL, dirs[i], 0755) == 0);
    EXPECT(vfs_mount("/l/b", "ramfs", NULL, 0) == 0 && vfs_mount("/l/c", "ramfs", NULL, 0) == 0);
    put("/l/b/one", 0, 0644, "1", 1);
    put("/l/c/two", 0, 0644, "2", 1);
    put("/l/b/open", 0, 0666, "x", 1);
    put("/l/b/setuid", 0, 0755, "x", 1);
    dress("/l/b/setuid", 0, 0, 04755);
    EXPECT(vfs_overlay_at(NULL, NULL, "/o", "/l/b:/l/c", "/l/u", "/l/w", 0) == 0);

    /* Files of two layers with one number are two to whoever goes by the node's. */
    EXPECT(there("/l/b/one", &s) && there("/l/c/two", &t) && s.ino == t.ino);
    struct vnode *a = held("/o/one"), *b = held("/o/two");
    EXPECT(a->ino != b->ino && a->mnt == b->mnt);
    vnode_put(a);
    vnode_put(b);

    /* A file with two names is one node, and lives on when one of them goes: a lock is still seen through the other. */
    put("/o/h1", 0, 0644, "x", 1);
    struct vnode *kept = held("/o/one");   /* held while it is copied up for its second name */
    EXPECT(vfs_link(NULL, "/o/h1", NULL, "/o/h2", false) == 0 && vfs_link(NULL, "/o/one", NULL, "/o/one2", false) == 0);
    static const char *const pairs[][2] = { { "/o/h1", "/o/h2" }, { "/o/one", "/o/one2" } };
    for (unsigned i = 0; i < 2; i++) {
        EXPECT(vfs_open(NULL, pairs[i][0], COSMO_O_RDWR, 0, &f) == 0 && vfs_file_lock(f, 2, 0, 0) == 0);
        a = held(pairs[i][0]);
        b = held(pairs[i][1]);
        EXPECT(a == b);
        vnode_put(b);
        if (i == 0) {
            EXPECT(vfs_unlink(NULL, pairs[i][0]) == 0);
        } else {
            put("/o/new", 0, 0644, "n", 1);
            EXPECT(vfs_rename(NULL, "/o/new", pairs[i][0]) == 0);
        }
        b = held(pairs[i][1]);
        EXPECT(a == b && (a->flags & VNODE_DEAD) == 0);
        vnode_put(b);
        EXPECT(vfs_open(NULL, pairs[i][1], COSMO_O_RDWR, 0, &g) == 0 && vfs_file_lock(g, 2 | 8, 0, 0) == 2);
        file_put(g);
        EXPECT(vfs_unlink(NULL, pairs[i][1]) == 0 && (a->flags & VNODE_DEAD) != 0);
        vnode_put(a);
        file_put(f);
    }
    vnode_put(kept);

    /* A listing goes on from any place that a program makes up. */
    for (int64_t at = 2; at > 0 && at < INT64_MAX / 3; at = at * 3 + 1) {
        EXPECT(vfs_open(NULL, "/o", COSMO_O_RDONLY | COSMO_O_DIRECTORY, 0, &f) == 0 && file_seek(f, at, 0) == at);
        EXPECT(file_readdir(f, buf, sizeof(buf)) >= 0);
        file_put(f);
    }

    /* Anybody may change no owner, and the lower layer stays as it was; nobody but the owner takes set-id bits off. */
    EXPECT(there("/l/b/open", &s));
    as(1000);
    a = held("/o/open");
    b = held("/o/setuid");
    EXPECT(vfs_chown(a, VFS_ID_KEEP, VFS_ID_KEEP) == 0 && vfs_chown(b, VFS_ID_KEEP, VFS_ID_KEEP) == -EPERM);
    as(0);
    EXPECT(there("/l/b/open", &t) && t.ctime_ns == s.ctime_ns && there("/l/u/open", &t) && !there("/l/u/setuid", &t));
    EXPECT(there("/l/b/setuid", &t) && t.mode == 04755 && vfs_chown(b, VFS_ID_KEEP, VFS_ID_KEEP) == 0);
    EXPECT(there("/l/u/setuid", &t) && t.mode == 0755 && there("/l/b/setuid", &t) && t.mode == 04755);
    vnode_put(a);
    vnode_put(b);

    EXPECT(vfs_umount("/o") == 0 && vfs_umount("/l/b") == 0 && vfs_umount("/l/c") == 0);
    wipe("/o");
    wipe("/l");
    EXPECT(g_objects == g_objects0 && g_live == g_live0);
}

/* No memory for the nth allocation: the call says so or has done all of it, and nothing is kept or left locked. */
static void test_no_memory(void)
{
    static char was[PATH], will[PATH];
    static struct names left;
    g_apart_links = true;
    for (unsigned round = 0; round < 12 && harness_failures == 0; round++) {
        set_up();
        for (long n = 1;; n++) {
            g_failed = false;
            g_until = n;
            int rc = mount_over(true);
            g_until = -1;
            EXPECT(quiet() && (g_failed ? rc == -ENOMEM : rc == 0));
            if (rc == 0)
                break;
        }
        for (unsigned i = 0; i < 150; i++) {
            unsigned what = pick(16), k = pick(1000000);
            path_in(was);
            path_in(will);
            g_once = round % 2 == 0;
            for (long n = 1; n == 1 || g_failed; n++) {   /* the first one, then the second, until there is enough */
                g_failed = false;
                g_until = n;
                one_call("/o", what, was, will, k, NULL);
                g_until = -1;
                EXPECT(quiet());
            }
            list("/l/w", &left);
            EXPECT(!g_once || left.n == 0);
            if (left.n > 0) {   /* there was no memory to clean up either: the next mount does, and goes on */
                EXPECT(vfs_umount("/o") == 0 && mount_over(true) == 0);
                list("/l/w", &left);
                EXPECT(left.n == 0);
            }
        }
        wipe("/p");
        EXPECT(vfs_mkdir(NULL, "/p", 0755) == 0);
        apply("/l/b", "/p");
        apply("/l/a", "/p");
        apply("/l/u", "/p");   /* what is on the disk says what is shown, however a call ended */
        EXPECT(same_tree("/o", "/p") && same_tree("/l/b", "/keep/b"));
        clear_up();
    }
}

int main(void)
{
    static const struct host_test tests[] = {
        { "overlay_histories", test_histories },
        { "overlay_marks", test_marks },
        { "overlay_corners", test_corners },
        { "overlay_meanwhile", test_meanwhile },
        { "overlay_reviewed", test_reviewed },
        { "overlay_no_memory", test_no_memory },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
