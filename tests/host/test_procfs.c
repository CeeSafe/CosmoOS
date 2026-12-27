/*
 * test_procfs.c - /proc (kernel-services/filesystem/procfs/procfs.c) on the host: roadmap 2.0 SA7. A digest recorded
 * from the C over random process tables -- processes visible and not, running, stopped and exited, with threads,
 * terminals, limits, privileges, command lines, environments, roots, namespaces and open handles of every kind --
 * walked from the mount's root: every directory listed, from the start and resumed where a callback stopped it,
 * every name it lists and the names it must refuse looked up, every file read page by page, every link read into
 * buffers of every size, environ opened once and twice, while the allocator and the vnode cache fail now and then.
 * Every call the code makes into the kernel, with its arguments, and every result are in the digest; every vnode,
 * text, process, terminal, record and handle reference taken is given back.
 */

#include "harness.h"

#include <kernel/blk.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/handle.h>
#include <kernel/kmalloc.h>
#include <kernel/mountns.h>
#include <kernel/net/procnet.h>
#include <kernel/pagecache.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/printf.h>
#include <kernel/process.h>
#include <kernel/random.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/tty.h>
#include <kernel/utsns.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>

#include <arch/cpu.h>

/* The C library's headers are not included: their pid_t is not the kernel's. */
void *malloc(size_t size);
void *calloc(size_t n, size_t size);
void free(void *p);
int printf(const char *fmt, ...);

extern struct fs_type procfs_fs_type;
unsigned procfs_texts_live(void);

/* The digest of the C (procfs.c, 2026-11-07), which the CeeSafe port gave, as
 * handles up to HANDLE_TABLE_MAX changed it (2026-12-14): a process's fd
 * directory is walked to 1024, not 64 (a handle_get per slot, noted), its
 * listing ends at offset 1026, not 66, and the walk's later picks follow
 * from those offsets. Recorded again on 2026-12-23, from the CeeSafe, when
 * procmore.cee's files came: maps, statm, comm and mounts of a process, and
 * /proc/sys; and again that day for /proc/filesystems, and for
 * /proc/net/ipv6_route: without that name it is 0xc29df0459c2c3897 still;
 * and for a process's auxv: without that name it is 0x0de30a4c5fc7c44a.
 * And for a process's threads (LX-41): task, mem, thread-self, a comm that
 * is written, threads in the random tables, one directory deeper, and
 * positions in /proc that follow from the pids, not from their places in
 * the table. Before it was 0x3992419da2895db7. And for swap (MEM-10):
 * /proc/swaps, the totals in meminfo, and VmSwap; it was
 * 0x4613f46d9fac5e38.
 * And for exfat, iso9660 and the three names of ext.cee in /proc/filesystems: without them it is
 * 0xdad8dbd7c1a9eb00 still. And for /proc/PID/mountinfo, with a process's mounts read under its lock: it was
 * 0x8d0aa478e6cee59c. And for /proc/PID/ns, with mountinfo listed before task: without both it is
 * 0xb7b670408c428120 still. And for smaps and cgroup in a process's list: without the two it is
 * 0xa3c3e9faf4f61c5f still. And for the ns in a thread's directory, where it had none, and net/ipv4/ip_forward
 * under /proc/sys: it was 0x7cd196c95ff0cd9b. And for a thread's own view, by which the machine's root and mounts are
 * asked for at other times: it was 0x247fbb585e72fc34, and without the notes of those asks the traces are the same.
 * And for a thread's own mounts and mountinfo in its directory, and the exe of its own process, which it asks of
 * itself: it was 0x2d0ff9d001552b4a. And for a thread that has
 * ended, whose mounts are none and no longer the machine's: it was 0x81c40ba4fab5f02e, and without the notes of the
 * asks for the machine's the traces are the same.
 * And for the capabilities in status, and uid_map, gid_map and setgroups: it was 0xf00104b6e5f1cae9.
 * And for arguments of any length, exe by its file, and a terminal by its descriptor: it was 0xecbfabbbf41def46.
 * And for net/ipv4/conf and ping_group_range under /proc/sys: it was 0x57d06ae719b950ae.
 * And for NoNewPrivs and Seccomp in status: it was 0x930d2e92e4bb6c54.
 * And for status's two lines about speculation: without them it is 0x96fd2c61c2cdb078 still. */
#define PROCFS_DIGEST 0x8c76e279b9f595d4ull
#define ROUNDS 3000u
#define SEED 0x9F0C0F5A2026B10Cull

static uint64_t g_rng, g_digest;

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static unsigned pick(unsigned n) { return (unsigned)(next() % n); }

static void mix(const void *bytes, size_t n)
{
    const uint8_t *b = bytes;
    for (size_t i = 0; i < n; i++) {
        g_digest ^= b[i];
        g_digest *= 0x100000001b3ull;
    }
}

static void note(uint32_t which, uint64_t value)
{
#ifdef PROCFS_TRACE   /* every note, one per line: two runs' first difference is where they part */
    printf("N %u %llu\n", which, (unsigned long long)value);
#endif
    mix(&which, sizeof(which));
    mix(&value, sizeof(value));
}

static bool g_faults;

static bool chance(unsigned n) { return g_faults && pick(n) == 0; }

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

/* ---- the allocator: malloc, counted, filled with a pattern; an allocation fails now and then ---- */

static long g_live;

void *kmalloc(size_t size, unsigned flags)
{
    note(2, size);
    note(3, flags);
    if (chance(25))
        return NULL;
    void *p = malloc(size ? size : 1);
    EXPECT(p != NULL);
    memset(p, 0xA5, size);
    g_live++;
    return p;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size, 0);
    if (p != NULL)
        memset(p, 0, size);
    return p;
}

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- references: vnodes the code made are evicted and freed at their last put ---- */

static const struct kobject_type g_vnode_type = { .name = "vnode" };
static const struct kobject_type g_proc_type = { .name = "process" };
static long g_vnodes;

void kobject_get(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    obj->refcount++;
}

void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    if (--obj->refcount != 0 || obj->type != &g_vnode_type)
        return;
    struct vnode *vn = (struct vnode *)obj;
    note(5, vn->ino);
    if (vn->ops != NULL && vn->ops->evict != NULL)
        vn->ops->evict(vn);
    EXPECT(vn->fs_priv == NULL);
    free(vn);
    g_vnodes--;
}

void vnode_put(struct vnode *vn) { kobject_put(&vn->obj); }

struct vnode *vnode_alloc(struct mount *mnt, uint64_t ino)
{
    note(6, ino);
    if (chance(30))
        return NULL;
    struct vnode *vn = calloc(1, sizeof(*vn));
    EXPECT(vn != NULL);
    vn->obj.type = &g_vnode_type;
    vn->obj.refcount = 1;
    vn->mnt = mnt;
    vn->ino = ino;
    vn->nlink = 1;
    g_vnodes++;
    return vn;
}

/* The roots a process may stand in: the global one and another. */
static struct vnode g_global_root = { .obj = { .refcount = 1 } }, g_other_root = { .obj = { .refcount = 1 } };
static struct mount_ns *g_ns_initial = (struct mount_ns *)&g_global_root.ino;   /* two addresses told apart */
static struct mount_ns *g_ns_other = (struct mount_ns *)&g_other_root.ino;
static bool g_reader_chrooted;

struct vnode *vfs_root(void)
{
    note(7, 0);
    vnode_get(&g_global_root);
    return &g_global_root;
}

struct vnode *vfs_current_root(void)
{
    note(7, 1);
    struct vnode *r = g_reader_chrooted ? &g_other_root : &g_global_root;
    vnode_get(r);
    return r;
}

/* Every process here has one view, its own (view.cee). */
struct mount_ns *view_mounts(void)
{
    struct process *p = process_current();
    return p != NULL ? p->mntns : NULL;
}

struct mount_ns *view_mounts_of(struct process *p, uint32_t tid)
{
    (void)tid;
    return p->mntns != NULL ? p->mntns : mountns_initial();
}
uint32_t view_umask_of(struct process *p, uint32_t tid) { return (void)tid, p->umask; }
bool view_chrooted(struct process *p) { return p->chrooted_since_exec; }

struct vnode *view_directory(struct process *p, bool root, char *name)
{
    if (name != NULL)
        ksnprintf(name, VFS_PATH_MAX, "%s", p->cwd_path_locked);
    struct vnode *at = root ? p->root : p->cwd_locked;
    if (at != NULL)
        vnode_get(at);
    return at;
}

struct mount_ns *mountns_initial(void)
{
    note(7, 2);
    return g_ns_initial;
}

/* ---- the process table ---- */

#define NPROC 6u
#define NTHREAD 3u

struct fake_obj {
    struct kobject obj;
    unsigned kind;   /* 1 a terminal, 2 a file by its path, 3 a file by its inode, 4 a file with no vnode, 5-7 other */
    char name[1200];
    struct file file;
    struct vnode vn;
};

static const struct kobject_type g_pipe_type = { .name = "pipe" }, g_anon_type = { .name = NULL };

#define NFDS 1024   /* the slots every fake table has */
#define NREGION 90u   /* past the 64 a first look has room for */

struct fake_proc {
    struct process p;
    struct thread t[NTHREAD];
    bool visible, exists;
    struct fake_obj *fds[NFDS];
    struct exec_record *rec;
    struct vm_space space;
    struct vm_region regions[NREGION];
    struct vm_file_map fmap;
    struct vnode mapped;
    struct mount mnt;
};

static struct fake_proc *g_procs[NPROC];
static struct process *g_current;
static struct credentials g_kernel_cred;
static unsigned g_last_pid;

static struct fake_proc *fake_of(struct process *p)
{
    for (unsigned i = 0; i < NPROC; i++)
        if (&g_procs[i]->p == p)
            return g_procs[i];
    EXPECT(false);
    return g_procs[0];
}

struct process *process_lookup(pid_t pid)
{
    note(10, (uint64_t)(uint32_t)pid);
    for (unsigned i = 0; i < NPROC; i++)
        if (g_procs[i]->exists && g_procs[i]->p.pid == pid) {
            kobject_get(&g_procs[i]->p.obj);
            return &g_procs[i]->p;
        }
    return NULL;
}

/* domain.cee's: the reader's number of a process is its number less g_base; those up to it are from outside. */
static uint32_t g_base;
uint32_t pid_own(uint32_t number) { return number < PROCESS_TID_FIRST ? number - g_base : number; }
uint32_t pid_shown(uint32_t pid) { return pid > g_base ? pid_own(pid) : 0; }
uint32_t pid_meant(uint32_t number) { return number && number < PROCESS_TID_FIRST ? number + g_base : number; }

/* nsfs.cee's, two of its names, and mountns.cee's root. */
static struct vnode g_ns_file = { .type = VNODE_REG };
static const char *const g_ns_names[] = { "mnt", "pid_for_children" };
uint32_t nsfs_count(void) { return 2; }
size_t nsfs_name(uint32_t i, char *out) { return strlcpy(out, g_ns_names[i], 20); }
size_t cgroup_path(uint32_t id, uint32_t root, uint8_t *out, size_t room)
{
    int n = ksnprintf((char *)out, room, id == root ? "/" : "/%u/%u", root, id);
    return (size_t)n < room ? (size_t)n : 0;
}
/* A thread other than the first has namespaces that say so. */
uint64_t nsfs_number(struct process *p, uint32_t tid, uint32_t i) { return 4026531840u + p->pid * 8u + i + (tid != (uint32_t)p->pid ? tid * 1000ull : 0); }
int nsfs_file(struct process *p, uint32_t tid, uint32_t i, struct vnode **out)
{
    g_ns_file.ino = nsfs_number(p, tid, i);
    *out = &g_ns_file;
    return 0;
}
/* netns.c's and netdev.c's, and who may: for /proc/sys/net/ipv4/ip_forward. */
static bool g_forwards, g_may;
bool cred_use(uint32_t priv, const char *what, const char *on) { (void)what, (void)on; EXPECT(priv == PRIV_NET); return g_may; }
bool netdev_forwards(void) { return g_forwards; }
void netdev_set_forwards(bool on) { g_forwards = on; }
struct mount *mountns_root(const struct mount_ns *ns)
{
    (void)ns;
    static struct mount top = { .root = &g_other_root };
    return &top;
}

bool process_visible_to_current(const struct process *p)
{
    struct fake_proc *f = fake_of((struct process *)p);
    if (chance(40))
        f->visible = !f->visible;   /* a process that leaves the reader's view between two calls */
    note(11, f->visible);
    return f->visible;
}

struct process *process_current(void)
{
    note(12, g_current ? (uint64_t)g_current->pid : 0);
    return g_current;
}

const struct credentials *cred_current(void)
{
    note(13, 0);
    return g_current ? &g_current->cred : &g_kernel_cred;
}

/* Set: a table of so many processes, in the order they started. */
static pid_t *g_crowd;
static unsigned g_crowd_n;

unsigned process_list_visible(pid_t *out, unsigned max)
{
    if (g_crowd != NULL) {
        for (unsigned i = 0; i < g_crowd_n && i < max; i++)
            out[i] = g_crowd[i];
        return g_crowd_n;
    }
    note(14, max);
    unsigned total = 0;
    if (pick(8) == 0) {   /* more than a listing names */
        total = 250 + pick(20);
        for (unsigned i = 0; i < total && i < max; i++)
            out[i] = (pid_t)(1000 + i);
    } else {
        for (unsigned i = 0; i < NPROC; i++)
            if (g_procs[i]->exists && g_procs[i]->visible && total < max)
                out[total++] = g_procs[i]->p.pid;
        if (pick(4) == 0 && total < max)
            out[total++] = 99999;   /* gone by the time it is looked up */
    }
    note(15, total);
    return total;
}

unsigned process_last_pid(void)
{
    note(16, g_last_pid);
    return g_last_pid;
}

/* Two disks and a partition, one disk of sectors of 4096 bytes. */
static struct blkdev g_blk[3] = {
    { .obj = { .refcount = 1 }, .name = "vda", .sector_size = 512, .capacity = 4194304 },
    { .obj = { .refcount = 1 }, .name = "vda1", .sector_size = 512, .capacity = 4194207 },
    { .obj = { .refcount = 1 }, .name = "nvme0n1", .sector_size = 4096, .capacity = 1000000000 },
};
struct blkdev *blk_nth(unsigned i)
{
    if (i > 2)
        return NULL;
    blkdev_get(&g_blk[i]);
    return &g_blk[i];
}
uint64_t disk_nodes_number(const char *name) { return 259ull << 32 | (name[0] == 'n' ? 1048575 : name[3] ? 21 : 20); }

/* Two disks of swap, the second half full. */
void vm_swap_totals(uint64_t *out)
{
    out[0] = 3 * 256;
    out[1] = 2 * 256;
    out[2] = out[3] = 7;
}

bool vm_swap_nth(uint32_t i, uint8_t *name, uint64_t *total, uint64_t *used)
{
    if (i > 1)
        return false;
    memcpy(name, i == 0 ? "vdb" : "nvme0n1p3", i == 0 ? 4 : 10);
    *total = i == 0 ? 256 : 512;
    *used = i == 0 ? 0 : 256;
    return true;
}

bool process_space_usage(struct process *p, uint64_t *pages)
{
    note(17, (uint64_t)p->pid);
    pages[0] = next() % 100000;
    pages[1] = next() % 50000;
    pages[2] = pages[1] / 3;
    return p->state != PROCESS_EXITED && pick(6) != 0;
}

int process_getpgid(pid_t pid, pid_t *out)
{
    note(18, (uint64_t)(uint32_t)pid);
    for (unsigned i = 0; i < NPROC; i++)
        if (g_procs[i]->p.pid == pid) {
            *out = g_procs[i]->p.pgid;
            return 0;
        }
    return -ESRCH;
}

int process_getsid(pid_t pid, pid_t *out)
{
    note(19, (uint64_t)(uint32_t)pid);
    for (unsigned i = 0; i < NPROC; i++)
        if (g_procs[i]->p.pid == pid) {
            *out = g_procs[i]->p.sid;
            return 0;
        }
    return -ESRCH;
}

int process_nice_get(struct process *p)
{
    note(20, (uint64_t)(int64_t)p->nice);
    return p->nice;
}

void process_cpu_times_locked(struct process *p, uint64_t now_ns, struct cputime_pair *self,
                              struct cputime_pair *children)
{
    note(21, (uint64_t)p->pid);
    note(22, now_ns);
    self->user_ns = next() % 90000000000ull;
    self->system_ns = next() % 9000000000ull;
    children->user_ns = next() % 5000000000ull;
    children->system_ns = next() % 500000000ull;
}

uint64_t sched_thread_run_ns(struct thread *t, uint64_t now)
{
    note(23, (uint64_t)t->cpu);
    note(24, now);
    return next() % 1000000000ull;
}

/* The split a thread's times are given by: here, the run time whole as user time. */
void cputime_adjust(uint64_t run_ns, const struct cputime_pair *sample, struct cputime_pair *reported)
{
    note(27, sample->user_ns + sample->system_ns);
    reported->user_ns = run_ns;
    reported->system_ns = sample->system_ns;
}

static struct thread g_reader = { .user_tid = 65543 };

static struct percpu g_cpu = { .current = &g_reader };

struct percpu *arch_percpu_get(void) { return &g_cpu; }

/* Another process's memory, and the reader's own: byte `a` of either is a's
 * low eight bits, and there is none past MEMORY_END. */
#define MEMORY_END 0x7000u
static uint32_t g_stopped_tid;   /* a thread the reader traces, stopped */
static unsigned g_poked;

/* A machine on which a thread's wishes count, for the two lines of status about them (spec_control.cee). */
uint32_t arch_spec_has(void)
{
    return SPEC_STORE_SWITCH | SPEC_HAS_TARGETS | SPEC_TARGETS_KEPT | SPEC_TARGETS_SWITCH;
}

void arch_spec_wish(uint8_t wishes, void *frame)
{
    (void)wishes;
    (void)frame;
    EXPECT(!"nothing here wishes");
}

bool trace_is_stopped(uint32_t tid)
{
    note(28, tid);
    return tid != 0 && tid == g_stopped_tid;
}

static int at_memory(uint64_t address, void *buf, size_t n, bool write)
{
    EXPECT(n != 0 && address / PAGE_SIZE == (address + n - 1) / PAGE_SIZE);
    if (address >= MEMORY_END)
        return -EFAULT;
    for (size_t i = 0; i < n; i++) {
        if (write)
            g_poked += ((uint8_t *)buf)[i];
        else
            ((uint8_t *)buf)[i] = (uint8_t)(address + i);
    }
    return 0;
}

int trace_memory(uint32_t tid, uint64_t address, uint8_t *buf, size_t n, bool write)
{
    EXPECT(tid == g_stopped_tid);
    return at_memory(address, buf, n, write);
}

int copy_from_user(void *dst, uint64_t src, size_t n) { return at_memory(src, dst, n, false); }
int copy_to_user(uint64_t dst, const void *src, size_t n) { return at_memory(dst, (void *)src, n, true); }

struct exec_record *process_exec_record(struct process *p)
{
    struct fake_proc *f = fake_of(p);
    note(25, f->rec != NULL);
    if (f->rec != NULL)
        f->rec->refs++;
    return f->rec;
}

void exec_record_put(struct exec_record *r)
{
    note(26, r != NULL);
    if (r != NULL) {
        EXPECT(r->refs > 1);
        r->refs--;
    }
}

/* ---- terminals ---- */

static struct tty g_ttys[3];
static unsigned g_tty_refs;

struct tty *tty_controlling(pid_t sid)
{
    note(30, (uint64_t)(uint32_t)sid);
    unsigned k = pick(4);
    if (k == 3)
        return NULL;
    g_ttys[k].fg_pgid = pick(3) == 0 ? 0 : (pid_t)(1 + pick(40));
    g_tty_refs++;
    return &g_ttys[k];
}

void tty_put(struct tty *t)
{
    EXPECT(g_tty_refs > 0);
    note(31, (uint64_t)(t - g_ttys));
    g_tty_refs--;
}

bool tty_name_of_open(struct kobject *obj, char *buf, size_t n)
{
    struct fake_obj *o = (struct fake_obj *)obj;
    note(32, o->kind);
    if (o->kind != 1)
        return false;
    strlcpy(buf, o->name, n);
    return true;
}

/* ---- handles ---- */

struct kobject *handle_get(struct handle_table *t, int h, unsigned *rights_out)
{
    note(33, (uint64_t)(int64_t)h);
    struct fake_proc *f = NULL;
    for (unsigned i = 0; i < NPROC; i++)
        if (&g_procs[i]->p.handles == t)
            f = g_procs[i];
    EXPECT(f != NULL);
    EXPECT(h >= 0 && h < HANDLE_TABLE_MAX);
    struct fake_obj *o = h < NFDS ? f->fds[h] : NULL;
    if (o == NULL || chance(30))
        return NULL;   /* closed, or closed since it was listed */
    *rights_out = 0x3;
    o->obj.refcount++;
    return &o->obj;
}

int handle_table_slots(struct handle_table *t)
{
    EXPECT(t != NULL);
    return NFDS;
}

struct vnode *file_named(struct file *f) { return f->vn; }
struct file *file_from_kobject(struct kobject *obj)
{
    struct fake_obj *o = (struct fake_obj *)obj;
    note(34, o->kind);
    return o->kind >= 2 && o->kind <= 4 ? &o->file : NULL;
}


/* ---- clocks, CPUs, the scheduler, memory ---- */

static uint64_t g_now, g_cpu_mask;

uint64_t clock_now_ns(void)
{
    g_now += next() % 3000000000ull;
    note(40, g_now);
    return g_now;
}

uint64_t clock_realtime_ns(void)
{
    uint64_t rt = pick(5) == 0 ? g_now / 2 : g_now + 1700000000000000000ull + next() % 1000000000000ull;
    note(41, rt);
    return rt;
}

bool cpu_online(unsigned cpu)
{
    return cpu < 64 && (g_cpu_mask >> cpu & 1);
}

uint64_t sched_cpu_idle_ns(unsigned cpu, uint64_t now)
{
    note(42, cpu);
    note(43, now);
    return pick(6) == 0 ? now + next() % 1000 : next() % (now + 1);
}

uint64_t sched_switch_count(unsigned cpu)
{
    note(44, cpu);
    return next() % 100000000;
}

unsigned sched_cpu_load(unsigned cpu)
{
    note(45, cpu);
    return pick(4);
}

void sched_loadavg(unsigned long out[3], unsigned shift)
{
    note(46, shift);
    for (unsigned i = 0; i < 3; i++) {
        if (pick(3) == 0) {   /* a whole number, or just below one: where the rounding carries */
            unsigned long whole = (unsigned long)pick(4) << shift;
            out[i] = whole - pick(2);
        } else {
            out[i] = (unsigned long)(next() % (40ul << shift));
        }
    }
}

unsigned thread_count(void)
{
    note(47, 0);
    return 3 + pick(300);
}

void pmm_get_stats(struct pmm_stats *st)
{
    note(48, 0);
    memset(st, 0, sizeof(*st));
    st->total_pages = 1u << 20;
    st->free_pages = next() % st->total_pages;
}

void pagecache_get_stats(struct pagecache_stats *st)
{
    note(49, 0);
    memset(st, 0, sizeof(*st));
    st->pages = next() % 100000;
}

int arch_cpu_info(char *buf, size_t len)
{
    note(50, len);
    static const char line[] = "vendor_id\t: HostVendor\nmodel name\t: A host CPU at a speed nobody measured\n";
    unsigned reps = 1 + pick(6);
    int used = 0;
    for (unsigned i = 0; i < reps; i++)
        used += ksnprintf((size_t)used < len ? buf + used : buf, (size_t)used < len ? len - (size_t)used : 0, "%s",
                          line);
    return used;
}

/* ---- the VFS's mount listing and the network stack's tables ---- */

unsigned vfs_mount_count(void) { return 0; }

int vfs_mounts_render(struct mount_ns *ns, bool info, char *out, size_t n)
{
    (void)ns;
    note(51 + (info ? 1000 : 0), n);
    if (pick(12) == 0)
        return -ENOMEM;
    unsigned lines = pick(3) == 0 ? 60 + pick(80) : pick(6);
    int used = 0;
    for (unsigned i = 0; i < lines && (size_t)used < n; i++)
        used += ksnprintf(out + used, n - (size_t)used, "dev%u /mnt/m%u cosmofs rw 0 0\n", i, i * 7);
    return used;
}

const char *const procnet_names[PROCNET_COUNT] = {
    [PROCNET_DEV] = "dev",   [PROCNET_ROUTE] = "route", [PROCNET_ARP] = "arp",   [PROCNET_TCP] = "tcp",
    [PROCNET_TCP6] = "tcp6", [PROCNET_UDP] = "udp",     [PROCNET_UDP6] = "udp6", [PROCNET_IF_INET6] = "if_inet6",
    [PROCNET_IPV6_ROUTE] = "ipv6_route",
};

int procnet_render(enum procnet_file f, char **out)
{
    note(52, f);
    if (pick(8) == 0)
        return -ENOMEM;
    size_t len = pick(3) == 0 ? 4000 + pick(9000) : pick(300);
    char *buf = malloc(len + 1);
    EXPECT(buf != NULL);
    g_live++;
    for (size_t i = 0; i < len; i++)
        buf[i] = (char)('a' + (i * 7 + f) % 26);
    buf[len] = '\0';
    *out = buf;
    return (int)len;
}

void random_get_bytes(void *buf, size_t len)
{
    note(53, len);
    for (size_t i = 0; i < len; i++)
        ((uint8_t *)buf)[i] = (uint8_t)(1 + i * 37 + len);
}

unsigned random_entropy_bits(void) { return 100 + pick(400); }

struct uts_ns *utsns_current(void) { return NULL; }

size_t utsns_gethostname(struct uts_ns *ns, char *out, size_t n)
{
    static const char *const hosts[] = { "", "cosmo", "a-host-name-of-sixty-three-bytes-which-is-all-that-the-kernel-keeps" };
    EXPECT(ns == NULL);
    ksnprintf(out, n, "%s", hosts[pick(3)]);
    return strlen(out);
}

/* The page tables: nothing is in memory but what test_smaps puts there. */
#define FRAMES 8u
static struct page g_frames[FRAMES];
static struct { vaddr_t va; vm_prot_t prot; } g_ptes[FRAMES];
static unsigned g_queries;

bool arch_mmu_query(const struct arch_mmu_context *ctx, vaddr_t va, paddr_t *pa, vm_prot_t *prot, vm_cache_t *cache,
                    size_t *page_size)
{
    (void)ctx, (void)cache, (void)page_size;
    g_queries++;
    for (unsigned i = 0; i < FRAMES; i++)
        if (g_ptes[i].va == va && va != 0) {
            *pa = (paddr_t)i << 12;
            *prot = g_ptes[i].prot;
            return true;
        }
    return false;
}

size_t arch_mmu_absent_span(const struct arch_mmu_context *ctx, vaddr_t va)
{
    (void)ctx;   /* a table of 2 MiB is there where a page is, and no other */
    for (unsigned i = 0; i < FRAMES; i++)
        if (g_ptes[i].va >> 21 == va >> 21)
            return 4096;
    return (2u << 20) - (va & ((2u << 20) - 1));
}

/* ---- a random world ---- */

/* An address space of `n` regions, named and mapped as exec, brk, mmap and
 * a file mapping leave them. */
static void make_space(struct fake_proc *f, unsigned n)
{
    static const char *const makers[] = { "elf-text", "elf-segment", "brk", "mmap", "stack", "sigtramp", "shm" };
    list_init(&f->space.regions);
    f->mnt.id = pick(1000);
    f->mapped.mnt = &f->mnt;
    f->mapped.ino = next() >> pick(64);
    uint64_t at = 0x400000;
    f->fmap = (struct vm_file_map){ .vn = &f->mapped, .base = at, .off = (uint64_t)pick(50) << 12, .shared = pick(2) };
    for (unsigned i = 0; i < n; i++) {
        struct vm_region *r = &f->regions[i];
        at += (uint64_t)pick(4) << (12 + pick(20));
        r->base = at;
        r->size = (size_t)(1 + pick(9)) << 12;
        at += r->size;
        r->prot = (vm_prot_t)pick(8);
        r->name = makers[pick(7)];
        r->fmap = pick(3) == 0 ? &f->fmap : NULL;
        list_push_back(&f->space.regions, &r->link);
    }
    f->p.space = &f->space;
}

static void make_world(void)
{
    g_cpu_mask = pick(4) == 0 ? ~0ull : pick(3) == 0 ? (1ull << (1 + pick(63))) | 1 : 1 + next() % 0xffff;
    g_last_pid = pick(70000);
    g_reader_chrooted = pick(6) == 0;
    static const char *const tty_names[3] = { "console", "pts/", "ttyS0" };
    static char names[3][24];
    for (unsigned k = 0; k < 3; k++) {
        memset(&g_ttys[k], 0, sizeof(g_ttys[k]));
        if (k == 1) {
            unsigned minor = pick(3) == 0 ? 300 + pick(2000) : pick(255);
            ksnprintf(names[k], sizeof(names[k]), "pts/%u%s", minor, pick(5) == 0 ? "x" : "");
        } else
            ksnprintf(names[k], sizeof(names[k]), "%s", tty_names[k]);
        g_ttys[k].name = names[k];
    }
    for (unsigned i = 0; i < NPROC; i++) {
        struct fake_proc *f = calloc(1, sizeof(*f));
        EXPECT(f != NULL);
        g_procs[i] = f;
        struct process *p = &f->p;
        p->obj.type = &g_proc_type;
        p->obj.refcount = 1;
        p->pid = pick(5) == 0 ? (pid_t)(100000000 + pick(800000000)) : (pid_t)(1 + i * 7 + pick(7));
        p->parent_pid = (pid_t)pick(30);
        ksnprintf(p->name, sizeof(p->name), pick(6) == 0 ? "a-name-that-fills-its-buffer-to-the-end" : "proc%u", i);
        f->exists = pick(8) != 0;
        f->visible = pick(5) != 0;
        p->state = pick(6) == 0 ? PROCESS_EXITED : pick(8) == 0 ? PROCESS_EXITING : PROCESS_RUNNING;
        p->stopped = pick(6) == 0;
        p->umask = pick(0777);
        p->domain = pick(4);
        p->syscalls = next() % 10000000;
        p->start_ns = next() % 100000000000ull;
        p->nice = (int32_t)pick(40) - 20;
        p->pgid = (pid_t)pick(20);
        p->sid = (pid_t)pick(20);
        p->dumpable = pick(5) != 0;
        p->chrooted_since_exec = pick(7) == 0;
        p->root = pick(5) == 0 ? &g_other_root : pick(2) ? &g_global_root : NULL;
        p->mntns = pick(6) == 0 ? g_ns_other : pick(2) ? g_ns_initial : NULL;
        ksnprintf(p->cwd_path_locked, sizeof(p->cwd_path_locked), pick(8) == 0 ? "/" : "/home/u%u/work", i);
        uint32_t uid = pick(3) == 0 ? 0 : 1000 + pick(3), gid = pick(3) == 0 ? 0 : 100 + pick(3);
        p->cred.ruid = uid;
        p->cred.euid = pick(6) == 0 ? uid + 1 : uid;
        p->cred.suid = pick(8) == 0 ? 0 : uid;
        p->cred.rgid = gid;
        p->cred.egid = pick(8) == 0 ? gid + 2 : gid;
        p->cred.sgid = pick(8) == 0 ? gid + 1 : gid;
        p->cred.privs = pick(3) == 0 ? COSMO_PRIV_ALL : (uint32_t)pick(1u << COSMO_PRIV_COUNT);
        for (unsigned r = 0; r < COSMO_RLIMIT_COUNT; r++)
            p->rlim.v[r] = pick(2) ? COSMO_RLIM_INFINITY : next() % 100000;
        list_init(&p->threads);
        unsigned nt = pick(NTHREAD + 1);
        p->nr_threads = nt;
        p->main_thread = nt ? &f->t[0] : NULL;
        for (unsigned t = 0; t < nt; t++) {
            f->t[t].state = (enum thread_state)pick(5);
            f->t[t].cpu = pick(5) == 0 ? -1 : (int)pick(8);
            f->t[t].user_tid = t == 0 ? (uint32_t)p->pid : 65536 + i * NTHREAD + (t ^ 3);
            f->t[t].cpu_sample = (struct cputime_pair){ next() % 1000, next() % 1000 };
            f->t[t].spec = (uint8_t)(f->t[t].user_tid * 37u);
            ksnprintf(f->t[t].name, sizeof(f->t[t].name), "worker%u", t);
            list_push_back(&p->threads, &f->t[t].proc_link);
        }
        p->cputime.gone_run_ns = next() % 1000000000;
        if (pick(4) != 0) {
            size_t exe = pick(4) == 0 ? 0 : 5 + pick(60);
            size_t env = pick(3) == 0 ? 0 : pick(2) ? 3000 + pick(4000) : pick(200);
            size_t arg = pick(4) == 0 ? PROCESS_CMDLINE_MAX : pick(40);
            struct exec_record *r = calloc(1, sizeof(*r) + exe + 1 + arg + env + 1);
            EXPECT(r != NULL);
            r->refs = 1;
            r->exe_len = (uint16_t)exe;
            r->arg_len = (uint16_t)arg;
            r->env_len = (uint16_t)env;
            for (size_t c = 0; c < exe; c++)
                r->data[c] = c == 0 ? '/' : (char)('a' + (c * 3 + i) % 26);
            for (size_t c = 0; c < arg; c++)
                r->data[exe + 1 + c] = c % 5 == 4 ? '\0' : (char)('A' + (c + i) % 26);
            for (size_t c = 0; c < env; c++)
                r->data[exe + 1 + arg + c] = c % 9 == 8 ? '\0' : (char)('K' + c % 10);
            r->auxv_words = 2 * ((unsigned)(exe + env) % 33u);
            for (unsigned c = 0; c < r->auxv_words; c++)
                r->auxv[c] = (uint64_t)c * 0x0123456789abcdefull + i;
            f->rec = r;
        }
        p->exec_rec = f->rec;
        if (pick(5) != 0)
            make_space(f, pick(4) == 0 ? NREGION - pick(30) : pick(12));
        for (unsigned h = 0; h < HANDLE_TABLE_SIZE; h++) {
            if (pick(4) != 0 && h > 3)
                continue;
            if (pick(3) == 0)
                continue;
            struct fake_obj *o = calloc(1, sizeof(*o));
            EXPECT(o != NULL);
            o->obj.refcount = 1;
            o->kind = 1 + pick(7);
            o->obj.type = o->kind == 6 ? &g_anon_type : o->kind == 7 ? NULL : &g_pipe_type;
            if (o->kind == 1)
                ksnprintf(o->name, sizeof(o->name), pick(4) == 0 ? "/dev/pts/a-terminal-whose-path-is-longer-than-"
                                                                  "sixty-four-bytes-%u" : "/dev/pts/%u", h);
            o->file.path = o->kind == 2 ? o->name : NULL;
            if (o->kind == 2 && pick(6) == 0) {   /* longer than a link's buffer */
                memset(o->name, 'd', 1100);
                o->name[0] = '/';
                o->name[1100] = '\0';
            } else if (o->kind == 2) {
                ksnprintf(o->name, sizeof(o->name), "/srv/dir%u", h);
            }
            o->vn.ino = 4096 + h;
            o->file.vn = o->kind == 3 ? &o->vn : NULL;
            f->fds[h] = o;
        }
    }
    unsigned cur = pick(NPROC + 2);
    g_current = cur < NPROC ? &g_procs[cur]->p : cur == NPROC ? &g_procs[0]->p : NULL;
    g_kernel_cred = (struct credentials){ .privs = COSMO_PRIV_ALL };
}

static void free_world(void)
{
    EXPECT(g_tty_refs == 0);
    for (unsigned i = 0; i < NPROC; i++) {
        struct fake_proc *f = g_procs[i];
        EXPECT(f->p.obj.refcount == 1);
        if (f->rec != NULL) {
            EXPECT(f->rec->refs == 1);
            free(f->rec);
        }
        for (unsigned h = 0; h < NFDS; h++) {
            EXPECT(f->fds[h] == NULL || f->fds[h]->obj.refcount == 1);   /* every handle_get's reference put */
            free(f->fds[h]);
        }
        free(f);
    }
}

/* ---- the walk ---- */

#define MAX_NAMES 96u

struct listing {
    unsigned n, stop_at;
    char names[MAX_NAMES][24];
};

static int on_dirent(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct listing *l = arg;
    note(60, len);
    mix(name, len);
    note(61, ino);
    note(62, type);
    if (l->stop_at != 0 && --l->stop_at == 0)
        return 7;   /* the caller's buffer is full: the walk resumes from *pos */
    if (l->n < MAX_NAMES && len < sizeof(l->names[0])) {
        memcpy(l->names[l->n], name, len);
        l->names[l->n][len] = '\0';
        l->n++;
    }
    return 0;
}

static void list_dir(struct vnode *vn, struct listing *l)
{
    uint64_t pos = 0;
    l->n = 0;
    for (unsigned guard = 0; guard < 400; guard++) {
        l->stop_at = pick(3) == 0 ? 1 + pick(6) : 0;
        int rc = vn->ops->readdir(vn, &pos, on_dirent, l);
        note(63, (uint64_t)(int64_t)rc);
        note(64, pos);
        if (rc != 7)
            break;
    }
    if (pick(4) == 0) {   /* a walk resumed far past the end */
        uint64_t far = pos + pick(400);
        l->stop_at = 0;
        struct listing spare = { 0 };
        int rc = vn->ops->readdir(vn, &far, on_dirent, &spare);
        note(65, (uint64_t)(int64_t)rc);
        note(66, far);
    }
}

static void explore(struct vnode *vn, unsigned depth);

static void look(struct vnode *dir, const char *name, size_t len, unsigned depth)
{
    struct vnode *child = NULL;
    int rc = dir->ops->lookup(dir, name, len, &child);
    note(70, len);
    mix(name, len);
    note(71, (uint64_t)(int64_t)rc);
    if (rc != 0) {
        EXPECT(child == NULL);
        return;
    }
    EXPECT(child != NULL);
    explore(child, depth + 1);
    vnode_put(child);
}

static void read_pages(struct vnode *vn)
{
    static uint8_t page[PAGE_SIZE];
    for (uint64_t i = 0; i <= vn->size / PAGE_SIZE + 1; i++) {
        memset(page, 0x5A, sizeof(page));
        int rc = vn->ops->readpage(vn, i, page);
        note(80, (uint64_t)(int64_t)rc);
        mix(page, sizeof(page));
    }
}

static void explore(struct vnode *vn, unsigned depth)
{
    const struct vnode_ops *o = vn->ops;
    EXPECT(o != NULL);
    note(90, vn->ino);
    note(91, vn->type);
    note(92, vn->mode);
    note(93, vn->uid);
    note(94, vn->gid);
    note(95, vn->size);
    note(96, vn->flags);
    note(97, (uint64_t)(o->lookup != NULL) | (uint64_t)(o->readdir != NULL) << 1 |
                 (uint64_t)(o->readpage != NULL) << 2 | (uint64_t)(o->readlink != NULL) << 3 |
                 (uint64_t)(o->open != NULL) << 4 | (uint64_t)(o->evict != NULL) << 5);
    EXPECT(vn->mnt != NULL);
    if (o->open != NULL) {
        struct file f = { 0 };
        for (unsigned k = 0, opens = 1 + pick(2); k < opens; k++) {
            int rc = o->open(vn, &f);
            note(98, (uint64_t)(int64_t)rc);
            note(99, vn->size);
        }
    }
    if (o->readpage != NULL)
        read_pages(vn);
    if (o->read_file != NULL) {
        uint8_t some[64];
        memset(some, 0x33, sizeof(some));
        g_stopped_tid = pick(2) ? (uint32_t)(vn->ino >> 8) : 0;
        note(102, (uint64_t)o->read_file(vn, NULL, PAGE_SIZE - pick(64), some, 1 + pick(64)));
        mix(some, sizeof(some));
    }
    if (o->write_file != NULL) {
        note(103, (uint64_t)o->write_file(vn, NULL, pick(3) * (uint64_t)MEMORY_END / 2, "a-thread's-new-name", 1 + pick(19)));
        note(104, g_poked);
    }
    if (o->truncate != NULL)
        note(105, (uint64_t)(int64_t)o->truncate(vn, 0));
    if (o->readlink != NULL) {
        static const size_t sizes[] = { 0, 1, 3, 64, VFS_PATH_MAX };
        for (unsigned k = 0; k < 2; k++) {
            char buf[VFS_PATH_MAX + 8];
            memset(buf, 0x77, sizeof(buf));
            size_t len = sizes[pick(5)];
            struct process *reader = g_current;
            if (pick(6) == 0)
                g_current = NULL;   /* read by the kernel, or after the reader left */
            int rc = o->readlink(vn, buf, len);
            g_current = reader;
            note(100, len);
            note(101, (uint64_t)(int64_t)rc);
            mix(buf, len + 4);
        }
    }
    if (o->readdir == NULL || o->lookup == NULL || depth >= 4)
        return;
    struct listing *l = calloc(1, sizeof(*l));
    EXPECT(l != NULL);
    list_dir(vn, l);
    static const char *const extra[] = { "..", "", "0", "01", "1x", "1234567890", "999999999", "statu", "status",
                                         "limits", "stat", "cmdline", "fd", "environ", "cwd", "exe", "root", "self", "thread-self", "task", "mem",
                                         "net", "dev", "route", "meminfo", "mounts", "maps", "statm", "comm", "auxv", "sys", "kernel", "007", "63", "64", "100", "1000", "99999", "x",
                                         ".x" };
    for (unsigned i = 0; i < l->n; i++)
        if (pick(4) != 0)
            look(vn, l->names[i], strlen(l->names[i]), depth);
    for (unsigned i = 0; i < sizeof(extra) / sizeof(extra[0]); i++)
        if (pick(3) == 0)
            look(vn, extra[i], strlen(extra[i]), depth);
    if (pick(2) == 0) {
        char name[12];
        int n = ksnprintf(name, sizeof(name), "%u", g_procs[pick(NPROC)]->p.pid);
        look(vn, name, (size_t)n, depth);
    }
    free(l);
}

static void test_walk(void)
{
    g_rng = SEED;
    g_digest = 0xcbf29ce484222325ull;
    for (unsigned round = 0; round < ROUNDS; round++) {
        g_faults = round % 4 != 0;
        make_world();
        struct mount mnt;
        memset(&mnt, 0, sizeof(mnt));
        struct fs_type *fs = &procfs_fs_type;
        note(110, fs->magic);
        mix(fs->name, strlen(fs->name));
        if (pick(20) == 0) {
            int rc = fs->mount(fs, (struct blkdev *)&mnt, 0, &mnt);
            note(111, (uint64_t)(int64_t)rc);
            EXPECT(rc == -EINVAL);
        }
        int rc = fs->mount(fs, NULL, 0, &mnt);
        note(112, (uint64_t)(int64_t)rc);
        if (rc == 0) {
            EXPECT(mnt.root != NULL && (mnt.root->flags & VNODE_PINNED));
            explore(mnt.root, 0);
            note(113, procfs_texts_live());
            struct vnode *root = mnt.root;
            rc = fs->unmount(&mnt);
            note(114, (uint64_t)(int64_t)rc);
            EXPECT(rc == 0 && root->flags == 0 && root->nlink == 0);
            vnode_put(root);
        }
        EXPECT(procfs_texts_live() == 0);
        EXPECT(g_vnodes == 0);
        EXPECT(g_live == 0);
        EXPECT(g_global_root.obj.refcount == 1 && g_other_root.obj.refcount == 1);
        free_world();
    }
    printf("procfs digest 0x%016llx\n", (unsigned long long)g_digest);
    EXPECT(g_digest == PROCFS_DIGEST);
}

/* ---- a process's threads, and a listing longer than one read ---- */

static struct vnode *g_root;
static struct mount g_mnt;

static struct vnode *at_path(const char *path)
{
    struct vnode *vn = g_root;
    vnode_get(vn);
    while (*path != '\0') {
        size_t n = 0;
        while (path[n] != '\0' && path[n] != '/')
            n++;
        struct vnode *child = NULL;
        int rc = vn->ops->lookup(vn, path, n, &child);
        vnode_put(vn);
        if (rc != 0)
            return NULL;
        vn = child;
        path += n + (path[n] == '/');
    }
    return vn;
}

static const char *text_at(const char *path)
{
    static char page[PAGE_SIZE + 1];
    struct vnode *vn = at_path(path);
    EXPECT(vn != NULL);
    EXPECT(vn->ops->readpage(vn, 0, page) == 0);
    EXPECT(strlen(page) == vn->size);
    vnode_put(vn);
    return page;
}

static int64_t write_at(const char *path, const char *text)
{
    struct vnode *vn = at_path(path);
    EXPECT(vn != NULL);
    int64_t n = vn->ops->write_file(vn, NULL, 0, text, strlen(text));
    vnode_put(vn);
    return n;
}

static bool starts(const char *s, const char *with) { return strncmp(s, with, strlen(with)) == 0; }

static bool holds(const char *s, const char *what)
{
    for (; *s != '\0'; s++)
        if (starts(s, what))
            return true;
    return false;
}

static void small_world(void)
{
    g_rng = SEED;
    g_faults = false;
    make_world();
    for (unsigned i = 0; i < NPROC; i++)
        g_procs[i]->exists = i < 2;
    for (unsigned i = 0; i < 2; i++) {
        struct process *p = &g_procs[i]->p;
        p->pid = i == 0 ? 40 : 50;
        p->state = PROCESS_RUNNING;
        p->stopped = false;
        p->cred = (struct credentials){ .ruid = 1000 + i, .euid = 1000 + i, .suid = 1000 + i };
        p->dumpable = true;
        p->nr_threads = NTHREAD;
        p->main_thread = &g_procs[i]->t[0];
        ksnprintf(p->name, sizeof(p->name), "server%u", i);
        list_init(&p->threads);
        g_procs[i]->visible = true;
        for (unsigned t = 0; t < NTHREAD; t++) {
            struct thread *th = &g_procs[i]->t[t];
            th->user_tid = t == 0 ? (uint32_t)p->pid : 70000 + 10 * i - t;   /* not in their order */
            th->state = t == 2 ? THREAD_BLOCKED : THREAD_RUNNING;
            th->cpu = (int)t + 1;
            ksnprintf(th->name, sizeof(th->name), "worker%u", t);
            list_push_back(&p->threads, &th->proc_link);
        }
    }
    g_current = &g_procs[0]->p;
    g_reader.user_tid = 69999;
    memset(&g_mnt, 0, sizeof(g_mnt));
    EXPECT(procfs_fs_type.mount(&procfs_fs_type, NULL, 0, &g_mnt) == 0);
    g_root = g_mnt.root;
}

static void end_world(void)
{
    EXPECT(procfs_fs_type.unmount(&g_mnt) == 0);
    vnode_put(g_root);
    EXPECT(procfs_texts_live() == 0 && g_vnodes == 0 && g_live == 0);
    free_world();
}

static void test_threads(void)
{
    small_world();
    struct vnode *task = at_path("40/task");
    EXPECT(task != NULL && task->uid == 1000);
    static struct listing l;
    l.n = 0;
    l.stop_at = 0;
    uint64_t pos = 0;
    EXPECT(task->ops->readdir(task, &pos, on_dirent, &l) == 0);
    EXPECT(l.n == 5 && strcmp(l.names[2], "40") == 0 && strcmp(l.names[3], "69998") == 0 &&
           strcmp(l.names[4], "69999") == 0);
    vnode_put(task);

    EXPECT(strcmp(text_at("40/task/69999/comm"), "worker1\n") == 0);
    EXPECT(strcmp(text_at("40/task/40/comm"), "server0\n") == 0);   /* the first thread's name is the process's */
    EXPECT(starts(text_at("40/task/69998/stat"), "69998 (worker2) S "));
    EXPECT(holds(text_at("40/task/69998/stat"), " 0 -1 3 "));        /* no signal at its end; its CPU */
    EXPECT(starts(text_at("40/task/69999/stat"), "69999 (worker1) R "));
    EXPECT(starts(text_at("40/stat"), "40 (server0) R ") && holds(text_at("40/stat"), " 0 17 1 "));
    EXPECT(holds(text_at("40/task/69999/status"), "\nTgid:\t40\n") &&
           holds(text_at("40/task/69999/status"), "\nPid:\t69999\n") &&
           starts(text_at("40/task/69999/status"), "Name:\tworker1\n"));
    struct vnode *line = at_path("40/task/69999/cmdline");   /* the process's file */
    EXPECT(line != NULL && line->ino == (40ull << 8 | 8u));
    vnode_put(line);

    static const char *const none[] = { "40/task/50", "40/task/69989", "40/task/0", "40/task/x", "40/task/40/task",
                                        "50/task/40", "60/task", "40/task/69999/nothing" };
    for (unsigned i = 0; i < sizeof(none) / sizeof(none[0]); i++)
        EXPECT(at_path(none[i]) == NULL);
    struct vnode *up = at_path("40/task/69999/../../stat");
    EXPECT(up != NULL && up->ino == (40u << 8 | 7u));
    vnode_put(up);

    /* A thread that ends takes its directory along. */
    struct vnode *gone = at_path("40/task/69998");
    g_procs[0]->t[2].state = THREAD_EXITED;
    EXPECT(at_path("40/task/69998") == NULL);
    struct vnode *none_there = NULL;
    EXPECT(gone->ops->lookup(gone, "stat", 4, &none_there) == -ENOENT);
    vnode_put(gone);

    char buf[40];
    struct vnode *own = at_path("thread-self");
    EXPECT(own != NULL && own->size == 13);
    EXPECT(own->ops->readlink(own, buf, sizeof(buf)) == 13 && memcmp(buf, "40/task/69999", 13) == 0);
    vnode_put(own);
    end_world();
}

/* A reader in a domain with numbers of its own (domain.cee): what is 40 on the machine is 10 there. */
static void test_numbers(void)
{
    small_world();
    g_base = 30;
    g_procs[0]->p.parent_pid = 7; /* from outside */
    EXPECT(at_path("40") == NULL && at_path("40/stat") == NULL);
    EXPECT(starts(text_at("10/stat"), "10 (server0) R 0 "));
    EXPECT(holds(text_at("10/status"), "\nTgid:\t10\nPid:\t10\nPPid:\t0\n"));
    char buf[40];
    struct vnode *own = at_path("self");
    EXPECT(own->size == 2 && own->ops->readlink(own, buf, sizeof(buf)) == 2 && memcmp(buf, "10", 2) == 0);
    vnode_put(own);
    struct vnode *task = at_path("10/task");
    static struct listing l;
    l.n = 0;
    l.stop_at = 0;
    uint64_t pos = 0;
    EXPECT(task->ops->readdir(task, &pos, on_dirent, &l) == 0 && strcmp(l.names[2], "10") == 0);
    vnode_put(task);
    g_base = 0;

    /* Its namespaces: the names, what a link reads as, and that it leads to the file itself. */
    struct vnode *dir = at_path("40/ns"), *link = at_path("40/ns/pid_for_children"), *file = NULL;
    EXPECT(dir != NULL && link != NULL && at_path("40/ns/uts") == NULL && at_path("60/ns") == NULL);
    l.n = 0;
    pos = 0;
    EXPECT(dir->ops->readdir(dir, &pos, on_dirent, &l) == 0 && l.n == 4 && strcmp(l.names[2], "mnt") == 0 &&
           strcmp(l.names[3], "pid_for_children") == 0);
    EXPECT(link->ops->readlink(link, buf, sizeof(buf)) == 16 && memcmp(buf, "pid:[4026532161]", 16) == 0);
    EXPECT(link->ops->follow(link, &file) == 0 && file == &g_ns_file && file->ino == 4026532161u);
    g_procs[0]->visible = false;
    EXPECT(link->ops->follow(link, &file) == -ENOENT && link->ops->readlink(link, buf, sizeof(buf)) == -ENOENT);
    vnode_put(dir);
    vnode_put(link);

    /* A thread's own, which may be others. */
    g_procs[0]->visible = true;
    link = at_path("40/task/69999/ns/mnt");
    EXPECT(link != NULL && at_path("40/task/69999/ns/uts") == NULL);
    EXPECT(link->ops->follow(link, &file) == 0 && file->ino == 4026531840u + 320 + 69999000u);
    vnode_put(link);
    end_world();
}

/* The one setting that can be written: who may, what it takes, and in which network. */
static void test_settings(void)
{
    small_world();
    static const char at[] = "sys/net/ipv4/ip_forward";
    struct vnode *v = at_path(at);
    EXPECT(v != NULL && (v->mode & 0777) == 0644);
    vnode_put(v);
    v = at_path("sys/kernel/osrelease");
    EXPECT(v != NULL && (v->mode & 0777) == 0444);
    vnode_put(v);
    EXPECT(strcmp(text_at(at), "0\n") == 0);
    EXPECT(write_at(at, "1\n") == -EPERM && !g_forwards);
    g_may = true;
    EXPECT(write_at(at, "1\n") == 2 && g_forwards && strcmp(text_at(at), "1\n") == 0);
    EXPECT(write_at(at, "x") == -EINVAL && write_at(at, "10") == -EINVAL && g_forwards);
    harness_net = 3;   /* a network of its own forwards nothing, and says so */
    EXPECT(strcmp(text_at(at), "0\n") == 0 && write_at(at, "1") == -EPERM && write_at(at, "0") == 1 && g_forwards);
    harness_net = 0;
    EXPECT(write_at(at, "0") == 1 && !g_forwards);
    g_may = false;
    end_world();
}

static void test_names(void)
{
    small_world();
    /* A thread names another of its process: pthread_setname_np. */
    EXPECT(write_at("40/task/69999/comm", "reader") == 6);
    EXPECT(strcmp(g_procs[0]->t[1].name, "reader") == 0 && strcmp(g_procs[0]->p.name, "server0") == 0);
    EXPECT(strcmp(text_at("40/task/69999/comm"), "reader\n") == 0);
    EXPECT(write_at("40/comm", "a-name-longer-than-fifteen") == 26);
    EXPECT(strcmp(g_procs[0]->p.name, "a-name-longer-t") == 0 && strcmp(g_procs[0]->t[0].name, "a-name-longer-t") == 0);
    EXPECT(write_at("40/task/40/comm", "main") == 4 && strcmp(g_procs[0]->p.name, "main") == 0);
    /* Another process's are not its to name. */
    EXPECT(write_at("50/comm", "mine") == -EINVAL && write_at("50/task/70009/comm", "mine") == -EINVAL);
    EXPECT(strcmp(g_procs[1]->p.name, "server1") == 0 && strcmp(g_procs[1]->t[1].name, "worker1") == 0);
    end_world();
}

static void test_memory(void)
{
    small_world();
    static uint8_t some[3 * PAGE_SIZE];
    struct vnode *mem = at_path("40/mem");
    EXPECT(mem != NULL && mem->ops->open(mem, NULL) == 0);
    EXPECT(mem->ops->read_file(mem, NULL, 0x1ff0, some, 0x1020) == 0x1020);   /* across three pages */
    for (unsigned i = 0; i < 0x1020; i++)
        EXPECT(some[i] == (uint8_t)(0xf0 + i));
    EXPECT(mem->ops->read_file(mem, NULL, MEMORY_END - 16, some, 64) == 16);  /* what there is */
    EXPECT(mem->ops->read_file(mem, NULL, MEMORY_END, some, 64) == -EIO);
    g_poked = 0;
    EXPECT(mem->ops->write_file(mem, NULL, 0x2000, "\1\2\3", 3) == 3 && g_poked == 6);
    /* The open file handed to another process reads nothing there. */
    g_current = &g_procs[1]->p;
    EXPECT(mem->ops->read_file(mem, NULL, 0x1000, some, 8) == -EIO);
    EXPECT(mem->ops->write_file(mem, NULL, 0x1000, "x", 1) == -EIO);
    vnode_put(mem);

    /* Another user's: refused at the open. The same user's: opened, and read while a thread is traced and stopped. */
    mem = at_path("40/task/69999/mem");
    EXPECT(mem != NULL && mem->ops->open(mem, NULL) == -EACCES);
    g_procs[1]->p.cred = g_procs[0]->p.cred;
    EXPECT(mem->ops->open(mem, NULL) == 0);
    EXPECT(mem->ops->read_file(mem, NULL, 0x1000, some, 8) == -EIO);
    g_stopped_tid = 69999;
    EXPECT(mem->ops->read_file(mem, NULL, 0x1005, some, 8) == 8 && some[0] == 5);
    g_stopped_tid = 0;
    EXPECT(mem->ops->read_file(mem, NULL, 0x1005, some, 8) == -EIO);
    vnode_put(mem);
    end_world();
}

/* Processes that end while a reader is between two reads of /proc move none
 * of the others: each that stays is told once. The old listing named 256 at
 * most, by their places in the table, and passed over one for every one
 * that ended. */
static void test_crowd(void)
{
    enum { CROWD = 5000 };
    static pid_t crowd[CROWD];
    static uint8_t told[2 * CROWD + 2], ended[2 * CROWD + 2];
    small_world();
    memset(told, 0, sizeof(told));
    memset(ended, 0, sizeof(ended));
    for (unsigned i = 0; i < CROWD; i++)
        crowd[i] = (pid_t)(i == 3 ? 1 : 2 + 2 * i);   /* init after some of the kernel's own */
    g_crowd = crowd;
    g_crowd_n = CROWD;
    static struct listing l;
    uint64_t pos = 0;
    int rc;
    do {
        l.n = 0;
        l.stop_at = 1 + pick(60);
        rc = g_root->ops->readdir(g_root, &pos, on_dirent, &l);
        for (unsigned i = 0; i < l.n; i++) {
            unsigned pid = 0;
            for (const char *c = l.names[i]; *c >= '0' && *c <= '9'; c++)
                pid = pid * 10 + (unsigned)(*c - '0');
            EXPECT(pid < sizeof(told));
            told[pid]++;
        }
        for (unsigned k = pick(4); k > 0 && g_crowd_n > 100; k--) {
            unsigned at = pick(g_crowd_n);
            ended[crowd[at]] = 1;
            for (unsigned i = at + 1; i < g_crowd_n; i++)
                crowd[i - 1] = crowd[i];
            g_crowd_n--;
        }
    } while (rc != 0);
    unsigned stayed = 0;
    for (unsigned i = 0; i < CROWD; i++) {
        unsigned pid = i == 3 ? 1 : 2 + 2 * i;
        EXPECT(told[pid] <= 1 && (told[pid] == 1 || ended[pid]));
        stayed += !ended[pid];
    }
    EXPECT(stayed > 4000 && stayed < CROWD);
    g_crowd = NULL;
    end_world();
}

/* The disks as fdisk -l and blkid read them. */
static void test_partitions(void)
{
    small_world();
    EXPECT(strcmp(text_at("partitions"), "major minor  #blocks  name\n\n"
                                         " 259       20    2097152 vda\n"
                                         " 259       21    2097103 vda1\n"
                                         " 259  1048575 4000000000 nvme0n1\n") == 0);
    EXPECT(g_blk[0].obj.refcount == 1 && g_blk[1].obj.refcount == 1 && g_blk[2].obj.refcount == 1);
    end_world();
}

/* Swap as free, swapon --show and htop read it. */
static void test_swap(void)
{
    small_world();
    EXPECT(strcmp(text_at("swaps"),
                  "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"
                  "/dev/vdb                                partition\t1024\t\t0\t\t-2\n"
                  "/dev/nvme0n1p3                          partition\t2048\t\t1024\t\t-3\n") == 0);
    EXPECT(holds(text_at("meminfo"), "SwapTotal:          3072 kB\nSwapFree:           2048 kB\n"));
    unsigned with = 0;   /* a process that is ending has no memory lines */
    for (unsigned i = 0; i < 20; i++) {
        const char *text = text_at("40/status");
        with += holds(text, " kB\nVmSwap:\t");
        EXPECT(holds(text, "VmRSS") == holds(text, "VmSwap"));
    }
    EXPECT(with > 0);
    end_world();
}

/* smaps: a gigabyte with four of its pages in memory, and a file's two pages. */
int procmore_maps(struct process *p, bool detail, char **out);
static void test_smaps(void)
{
    static struct fake_proc f;
    g_faults = false;
    make_space(&f, 2);
    f.regions[0].base = 0x10000000, f.regions[0].size = 1ul << 30, f.regions[0].prot = VM_PROT_READ | VM_PROT_WRITE;
    f.regions[0].fmap = NULL, f.regions[0].name = "brk";
    f.fmap.shared = true;
    f.regions[1].base = 0x7f0000000000, f.regions[1].size = 4 * 4096, f.regions[1].prot = VM_PROT_READ;
    f.regions[1].fmap = &f.fmap, f.regions[1].name = "mmap";
    static const struct { vaddr_t va; vm_prot_t prot; uint32_t flags, refs; } there[] = {
        { 0x10000000, 3, 0, 1 }, { 0x10001000, 1, 0, 2 }, { 0x10002000, 1, 0, 4 }, { 0x4ffff000, 3, 0, 1 },
        { 0x7f0000001000, 1, PG_PAGECACHE, 2 }, { 0x7f0000002000, 3, PG_PAGECACHE, 3 },
    };
    for (unsigned i = 0; i < 6; i++) {
        g_ptes[i].va = there[i].va, g_ptes[i].prot = there[i].prot;
        g_frames[i].flags = there[i].flags, g_frames[i].refcount = there[i].refs;
    }
    struct page *array = pmm_page_array;
    pfn_t frames = pmm_max_pfn;
    pmm_page_array = g_frames, pmm_max_pfn = FRAMES, g_queries = 0;
    char *text = NULL;
    int n = procmore_maps(&f.p, true, &text);
    EXPECT(n > 0 && (size_t)n == strlen(text) && g_queries < 3000);
    char *second = strstr(text, "7f0000000000-");
    EXPECT(strncmp(text, "10000000-50000000 rw-p ", 23) == 0 && second != NULL);
    second[-1] = 0;
    EXPECT(strstr(text, "\nSize:            1048576 kB\nKernelPageSize:        4 kB\n") != NULL);
    EXPECT(strstr(text, "\nRss:                  16 kB\nPss:                  11 kB\n") != NULL);
    EXPECT(strstr(text, "\nShared_Clean:          0 kB\nShared_Dirty:          8 kB\n") != NULL);
    EXPECT(strstr(text, "\nPrivate_Clean:         0 kB\nPrivate_Dirty:         8 kB\n") != NULL);
    EXPECT(strstr(text, "\nAnonymous:            16 kB\nVmFlags: rd wr mr mw me") != NULL);
    EXPECT(strstr(second, "\nShared_Clean:          0 kB\nShared_Dirty:          4 kB\nPrivate_Clean:         4 kB\n") != NULL);
    EXPECT(strstr(second, "\nAnonymous:             0 kB\nVmFlags: rd sh mr mw me\n") != NULL);
    kfree(text);
    pmm_page_array = array, pmm_max_pfn = frames;
    memset(g_ptes, 0, sizeof(g_ptes));
}

int main(void)
{
    static const struct host_test tests[] = {
        { "procfs_walk", test_walk },
        { "procfs_smaps", test_smaps },
        { "procfs_threads", test_threads },
        { "procfs_numbers", test_numbers },
        { "procfs_settings", test_settings },
        { "procfs_names", test_names },
        { "procfs_memory", test_memory },
        { "procfs_crowd", test_crowd },
        { "procfs_swap", test_swap },
        { "procfs_partitions", test_partitions },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
