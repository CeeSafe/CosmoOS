/*
 * test_swap.c - Memory kept on a disk (kernel/memory/swap.cee;
 * docs/kernel/memory/design.md, "Swap"), against page tables, disks and
 * programs that are the test's.
 *
 * A program here is a space of 1536 pages and the number that each page
 * should hold. It reads, writes, forks, unmaps and ends in any order, and
 * so do the others while a run is being written, a page is being read or a
 * translation is being taken down, which is where the kernel lets them.
 * Every page a program gets back is compared, stale translations write
 * until the shootdown, disks and allocations fail now and then, and at the
 * end every frame, slot and allocation is where it was.
 */

#include "harness.h"

#include <arch/mmu.h>
#include <kernel/blk.h>
#include <kernel/chacha20.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mutex.h>
#include <kernel/page.h>
#include <kernel/pagecache.h>
#include <kernel/part.h>
#include <kernel/pmm.h>
#include <kernel/random.h>
#include <kernel/swap.h>
#include <kernel/thread.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>

#include <stdlib.h>
#include <string.h>

int printf(const char *fmt, ...);

#define CHECK(c) ((c) ? (void)0 : harness_fail(__FILE__, __LINE__, #c))   /* in any function */

#define BASE   ((vaddr_t)0x10100000)   /* not at a leaf's start: four leaves */
#define PAGES  1536u
#define SPACES 6u
#define FRAMES 1024u
#define DISKS  6u

static uint32_t g_seed = 1;
static uint32_t pick(uint32_t n)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % n;
}

/* ---- programs ---- */

struct space {
    struct vm_space s;                 /* first: the tables' context is its first member */
    struct vm_region r[4];
    struct page *pte[PAGES];
    bool writable[PAGES];
    uint32_t want[PAGES];              /* 0: never written, so zeros or nothing */
    bool live;
};
static struct space *g_space[SPACES];
static struct vm_file_map g_private = { .shared = false }, g_shared = { .shared = true };
static const struct { unsigned first, n; int kind; struct vm_file_map *map; vm_prot_t prot; } g_layout[4] = {
    { 0, 600, VM_REGION_ANON, NULL, VM_PROT_RW },
    { 620, 380, VM_REGION_FILE, &g_private, VM_PROT_RW },
    { 1000, 100, VM_REGION_FILE, &g_shared, VM_PROT_RW },
    { 1100, 436, VM_REGION_ANON, NULL, VM_PROT_RWX | VM_PROT_TURNS },
};

static struct vm_region *region_of(struct space *p, unsigned i)
{
    for (unsigned k = 0; k < 4; k++)
        if (i >= g_layout[k].first && i < g_layout[k].first + g_layout[k].n)
            return &p->r[k];
    return NULL;
}

static bool of_file(unsigned i) { return i >= 1000 && i < 1100; }

static unsigned index_of(vaddr_t va)
{
    CHECK(va >= BASE && (va & (PAGE_SIZE - 1)) == 0 && (va - BASE) / PAGE_SIZE < PAGES);
    return (unsigned)((va - BASE) / PAGE_SIZE);
}

static unsigned g_stale;
static bool g_nested, g_quiet;         /* others run already; nobody else runs */
static bool g_faulty;                  /* disks and allocations fail now and then */

static void put_stamp(struct page *f, uint32_t stamp, unsigned i)
{
    uint32_t *w = page_to_virt(f);
    for (unsigned k = 0; k < PAGE_SIZE / 4; k += 73)
        w[k] = stamp ^ (i * 2654435761u) ^ k;
}

static bool has_stamp(struct page *f, uint32_t stamp, unsigned i)
{
    const uint32_t *w = page_to_virt(f);
    for (unsigned k = 0; k < PAGE_SIZE / 4; k += 73)
        if (w[k] != (stamp == 0 ? 0 : (stamp ^ (i * 2654435761u) ^ k)))
            return false;
    return true;
}

static bool held(const spinlock_t *lock) { return lock->locked != 0; }

/* ---- the page tables ---- */

bool arch_mmu_query(const struct arch_mmu_context *ctx, vaddr_t va, paddr_t *pa, vm_prot_t *prot, vm_cache_t *cache,
                    size_t *page_size)
{
    const struct space *p = (const struct space *)ctx;
    CHECK(held(&p->s.lock) && prot == NULL && cache == NULL && page_size == NULL);
    struct page *f = p->pte[index_of(va)];
    if (f != NULL && pa != NULL)
        *pa = page_to_phys(f);
    return f != NULL;
}

/* To the end of the 2 MiB when nothing in them is there. */
size_t arch_mmu_absent_span(const struct arch_mmu_context *ctx, vaddr_t va)
{
    const struct space *p = (const struct space *)ctx;
    vaddr_t first = va & ~(vaddr_t)0x1fffff;
    for (vaddr_t at = first; at < first + 0x200000; at += PAGE_SIZE)
        if (at >= BASE && at < BASE + PAGES * PAGE_SIZE && p->pte[(at - BASE) / PAGE_SIZE] != NULL)
            return 0;
    return first + 0x200000 - va;
}

int arch_mmu_map(struct arch_mmu_context *ctx, vaddr_t va, paddr_t pa, size_t len, vm_prot_t prot, vm_cache_t cache,
                 unsigned flags)
{
    struct space *p = (struct space *)ctx;
    unsigned i = index_of(va);
    CHECK(held(&p->s.lock) && p->pte[i] == NULL && len == PAGE_SIZE);
    CHECK(cache == VM_CACHE_WB && flags == ARCH_MMU_MAP_USER && prot == VM_PROT_RW);
    if (g_faulty && pick(40) == 0)
        return -ENOMEM;
    p->pte[i] = phys_to_page(pa);
    p->writable[i] = true;
    return 0;
}

static struct { struct space *p; unsigned i; struct page *f; } g_flying[64];
static unsigned g_nflying;

int arch_mmu_unmap(struct arch_mmu_context *ctx, vaddr_t va, size_t len)
{
    struct space *p = (struct space *)ctx;
    unsigned i = index_of(va);
    struct page *f = p->pte[i];
    CHECK(held(&p->s.lock) && f != NULL && len == PAGE_SIZE);
    CHECK(!of_file(i) && !(f->flags & PG_PAGECACHE) && f->refcount == 2);   /* the page's and swapd's */
    CHECK(region_of(p, i) != NULL && !(region_of(p, i)->flags & VM_REGION_QUIESCED));
    CHECK(g_nflying < 64);
    if (p->writable[i]) {
        g_flying[g_nflying].p = p;
        g_flying[g_nflying].i = i;
        g_flying[g_nflying++].f = f;
    }
    p->pte[i] = NULL;
    return 0;
}

void arch_mmu_sync_icache_user(vaddr_t va, size_t len) { (void)va, (void)len; }

static void others(void);
static uint32_t g_stamp = 1;

void user_shootdown(struct vm_space *space, vaddr_t va, size_t len)
{
    CHECK(!held(&space->lock) && len > 0 && va >= BASE);
    /* A processor that has not heard yet still writes. */
    for (unsigned k = 0; k < g_nflying; k++) {
        CHECK(&g_flying[k].p->s == space);
        if (pick(4) == 0) {
            g_flying[k].p->want[g_flying[k].i] = ++g_stamp;
            put_stamp(g_flying[k].f, g_stamp, g_flying[k].i);
            g_stale++;
        }
    }
    g_nflying = 0;
    others();
}

/* ---- memory ---- */

static unsigned g_allocations;
void *kmalloc(size_t size, unsigned flags)
{
    CHECK(flags == 0);
    if (g_faulty && pick(50) == 0)
        return NULL;
    g_allocations++;
    return malloc(size);
}
void kfree(void *p)
{
    CHECK(p != NULL);
    g_allocations--;
    free(p);
}
vaddr_t vm_kernel_alloc(size_t size, unsigned flags, vm_prot_t prot)
{
    CHECK((size & (PAGE_SIZE - 1)) == 0 && size > 0 && flags == VM_KALLOC_POPULATE && prot == VM_PROT_RW);
    g_allocations++;
    return (vaddr_t)calloc(1, size);
}
void vm_kernel_free(vaddr_t base)
{
    g_allocations--;
    free((void *)base);
}
void pmm_page_get(struct page *p)
{
    CHECK(p->refcount > 0);
    p->refcount++;
}
void pmm_page_put(struct page *p)
{
    CHECK(p->refcount > 0);
    if (p->refcount > 1) {
        p->refcount--;
        return;
    }
    p->flags &= ~PG_PAGECACHE;
    memset(page_to_virt(p), 0xdb, PAGE_SIZE);   /* whoever still reads it finds out */
    pmm_free_pages(p, p->order);
}
void pmm_get_stats(struct pmm_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->total_pages = FRAMES;
    out->free_pages = host_arena_free_pages();
}

static struct page *g_cache[256];
static unsigned g_ncache, g_reclaimed;
void pagecache_get_stats(struct pagecache_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->pages = g_ncache;
}
unsigned pagecache_reclaim(unsigned max)
{
    unsigned n = 0;
    while (g_ncache > 0 && n < max) {
        pmm_page_put(g_cache[--g_ncache]);
        n++;
    }
    g_reclaimed += n;
    return n;
}
vm_prot_t vm_face(vm_prot_t prot) { return (prot & VM_PROT_WRITE) ? prot & VM_PROT_RW : prot & VM_PROT_RWX; }
void random_get_bytes(void *buf, size_t len)
{
    for (size_t i = 0; i < len; i++)
        ((uint8_t *)buf)[i] = (uint8_t)pick(256);
}

/* ---- disks ---- */

static struct blkdev g_disk[DISKS];
static uint8_t *g_bytes[DISKS];
static uint32_t *g_last[DISKS];        /* the first word written last to each slot */
static unsigned g_refs[DISKS], g_reads, g_writes, g_bad_reads, g_bad_writes;

static unsigned disk_of(const struct blkdev *bd)
{
    CHECK(bd >= g_disk && bd < g_disk + DISKS);
    return (unsigned)(bd - g_disk);
}
void kobject_get(struct kobject *o) { g_refs[disk_of(container_of(o, struct blkdev, obj))]++; }
void kobject_put(struct kobject *o) { CHECK(g_refs[disk_of(container_of(o, struct blkdev, obj))]-- > 0); }
/* The last is a partition of the one before it. */
const struct blkdev *blk_part_disk(const struct blkdev *bd) { return bd == &g_disk[DISKS - 1] ? &g_disk[DISKS - 2] : NULL; }

int blk_read(struct blkdev *bd, uint64_t sector, uint32_t n, void *buf)
{
    unsigned d = disk_of(bd), per = PAGE_SIZE / bd->sector_size;
    CHECK(harness_locks_held() == 0 && n == per && sector % per == 0 && sector + n <= bd->capacity);
    others();
    if (g_faulty && sector != 0 && pick(60) == 0) {
        g_bad_reads++;
        return -EIO;
    }
    memcpy(buf, g_bytes[d] + sector * bd->sector_size, PAGE_SIZE);
    g_reads++;
    return 0;
}

int blk_write(struct blkdev *bd, uint64_t sector, uint32_t n, const void *buf)
{
    unsigned d = disk_of(bd), per = PAGE_SIZE / bd->sector_size;
    CHECK(harness_locks_held() == 0 && n % per == 0 && n / per >= 1 && n / per <= 16);
    CHECK(sector % per == 0 && sector >= per && sector + n <= bd->capacity);
    others();
    if (g_faulty && pick(30) == 0) {
        g_bad_writes++;
        return -EIO;
    }
    memcpy(g_bytes[d] + sector * bd->sector_size, buf, (size_t)n * bd->sector_size);
    for (unsigned k = 0; k < n / per; k++) {
        /* Never the same bytes twice, whatever the page: the key's stream is another each time. */
        const uint32_t *w = (const uint32_t *)((const uint8_t *)buf + k * PAGE_SIZE);
        CHECK(w[1] != g_last[d][sector / per + k]);
        g_last[d][sector / per + k] = w[1];
    }
    g_writes += n / per;
    return 0;
}

/* What mkswap writes, for `slots` slots. */
static void mkswap(unsigned d, unsigned sector_size, unsigned slots)
{
    free(g_bytes[d]);
    free(g_last[d]);
    g_bytes[d] = calloc(slots, PAGE_SIZE);
    g_last[d] = calloc(slots, 4);
    memset(&g_disk[d], 0, sizeof(g_disk[d]));
    memcpy(g_disk[d].name, "vd", 2);
    g_disk[d].name[2] = (char)('a' + d);
    g_disk[d].sector_size = sector_size;
    g_disk[d].capacity = (uint64_t)slots * (PAGE_SIZE / sector_size);
    uint32_t *w = (uint32_t *)(void *)(g_bytes[d] + 1024);
    w[0] = 1;
    w[1] = slots - 1;
    memcpy(g_bytes[d] + PAGE_SIZE - 10, "SWAPSPACE2", 10);
}

/* ---- threads ---- */

static const struct mutex *g_mutex;    /* the one mutex, while it is held */
void mutex_init(struct mutex *m, const char *name) { (void)m, (void)name; }
void mutex_lock(struct mutex *m)
{
    CHECK(g_mutex == NULL && harness_locks_held() == 0);
    g_mutex = m;
}
void mutex_unlock(struct mutex *m)
{
    CHECK(g_mutex == m);
    g_mutex = NULL;
}
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { return wq != NULL; }

static void (*g_swapd)(void *);
static jmp_buf g_swapd_idle;
struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int priority)
{
    CHECK(arg == NULL && strcmp(name, "swapd") == 0 && priority == SCHED_PRIO_DEFAULT);
    g_swapd = entry;
    return (struct thread *)&g_swapd;
}
void thread_sleep_ns(uint64_t ns) { CHECK(ns == 0); }   /* nothing is on its way when swapoff looks */

/* swapd until it has nothing to do: what it is asked for, and one look of its own. */
static unsigned g_runs, g_looks;
static void run_swapd(void)
{
    if (g_swapd == NULL || g_nested)
        return;
    g_runs++;
    g_looks = 0;
    if (setjmp(g_swapd_idle) == 0)
        g_swapd(NULL);
}

bool wait_floor_until_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    CHECK(wq != NULL && ns > 0 && harness_locks_held() == 0 && (g_mutex == NULL || g_nested));
    if (arg == NULL) {                 /* swapd's own */
        if (cond(NULL))
            return true;
        if (g_looks++ > 0)
            longjmp(g_swapd_idle, 1);
        return false;
    }
    if (!g_nested)
        run_swapd();
    return cond(arg);
}

/* ---- control groups ---- */

/* Every frame is counted for one of three, by its number, from the start. */
static int64_t g_swapped[4];
static bool g_no_swap, g_group_full;
static unsigned g_rooms;
void cgroup_swap_count(uint32_t group, bool more)
{
    CHECK(group >= 1 && group <= 3);
    g_swapped[group] += more ? 1 : -1;
    CHECK(g_swapped[group] >= 0);
}
bool cgroup_swap_full(uint32_t group) { return g_no_swap && group != 0; }
bool cgroup_full(void) { return g_group_full; }
static bool g_in_group;
bool cgroup_limited(void) { return g_in_group; }
static uint32_t g_charged_to[4];   /* by group: the frames that came back when a disk was given up */
void cgroup_page_charge_to(struct page *pg, uint32_t group)
{
    CHECK(group >= 1 && group <= 3 && g_swapped[group] > 0 && harness_locks_held() == 0);   /* the slot still counts */
    pg->group = group;
    g_charged_to[group]++;
}
bool cgroup_make_room(void)
{
    g_rooms++;
    g_group_full = false;   /* another process of the group has gone */
    return true;
}

/* ---- what a program does ---- */

static struct vm_space g_kernel = { .limit_anon_pages = ~0ull };   /* one that is never at its limit */

static struct page *frame(bool sleeps)
{
    struct page *f = pmm_alloc_pages(0, PMM_FLAGS_ZERO);
    while (f == NULL && vm_swap_wait(&g_kernel, sleeps))
        f = pmm_alloc_pages(0, PMM_FLAGS_ZERO);
    return f;
}

/* One access, with vmm.c's part of a fault: 0, or why the program would get a signal. */
static int touch(struct space *p, unsigned i, bool write)
{
    struct vm_region *r = region_of(p, i);
    if (r == NULL)
        return 0;
    write = write && !of_file(i);      /* others see those */
    for (unsigned tries = 0;; tries++) {
        CHECK(tries < 50);
        if (tries >= 50)
            return -EINVAL;
        if (p->pte[i] != NULL && (!write || p->writable[i]))
            break;
        if (p->pte[i] != NULL) {       /* a copy on write */
            struct page *old = p->pte[i];
            if (old->refcount == 1) {
                p->writable[i] = true;
                continue;
            }
            struct page *copy = pmm_alloc_pages(0, 0);
            if (copy == NULL) {
                if (!vm_swap_wait(&p->s, true))
                    return -ENOMEM;
                continue;
            }
            memcpy(page_to_virt(copy), page_to_virt(old), PAGE_SIZE);
            p->pte[i] = copy;
            p->writable[i] = true;
            pmm_page_put(old);
            continue;
        }
        arch_irq_state_t state = spin_lock_irqsave(&p->s.lock);
        bool out = vm_swap_has(&p->s, BASE + i * PAGE_SIZE);
        int rc = vm_swap_fault(&p->s, r, BASE + i * PAGE_SIZE + pick(PAGE_SIZE), true, state);
        CHECK(out == (rc != 1) && held(&p->s.lock) == (rc == 1));
        if (rc < 0)
            return rc;
        if (rc == 0)
            continue;
        spin_unlock_irqrestore(&p->s.lock, state);
        CHECK(p->want[i] == 0);        /* what was written is somewhere */
        if (p->s.anon_pages >= p->s.limit_anon_pages) {
            if (!vm_swap_wait(&p->s, true))
                return -ENOMEM;
            continue;
        }
        struct page *f = frame(true);
        if (f == NULL)
            return -ENOMEM;
        state = spin_lock_irqsave(&p->s.lock);
        out = p->pte[i] != NULL || vm_swap_has(&p->s, BASE + i * PAGE_SIZE);
        spin_unlock_irqrestore(&p->s.lock, state);
        if (out) {                     /* another thread was first */
            pmm_page_put(f);
            continue;
        }
        if (of_file(i))
            f->flags |= PG_PAGECACHE;
        else
            p->s.anon_pages++;
        p->pte[i] = f;
        p->writable[i] = true;
        CHECK(harness_locks_held() == 0);
        vm_swap_balance(&p->s, true);         /* the page may be out again by now */
    }
    CHECK(has_stamp(p->pte[i], p->want[i], i));
    if (write) {
        p->want[i] = ++g_stamp;
        put_stamp(p->pte[i], g_stamp, i);
    }
    return 0;
}

static struct space *program(void)
{
    struct space *p = calloc(1, sizeof(*p));
    spinlock_init(&p->s.lock, "space");
    list_init(&p->s.regions);
    for (unsigned k = 0; k < 4; k++) {
        p->r[k].base = BASE + g_layout[k].first * PAGE_SIZE;
        p->r[k].size = g_layout[k].n * PAGE_SIZE;
        p->r[k].prot = g_layout[k].prot;
        p->r[k].kind = g_layout[k].kind;
        p->r[k].fmap = g_layout[k].map;
        list_push_back(&p->s.regions, &p->r[k].link);
    }
    p->s.tlb_cpus = 1;
    p->s.limit_anon_pages = ~0ull;
    if (vm_swap_add(&p->s) != 0) {
        free(p);
        return NULL;
    }
    p->live = true;
    return p;
}

static void unmap(struct space *p, unsigned from, unsigned n)
{
    arch_irq_state_t state = spin_lock_irqsave(&p->s.lock);
    struct page *gone[PAGES];
    unsigned ngone = 0;
    for (unsigned i = from; i < from + n; i++) {
        if (p->pte[i] != NULL) {
            p->s.anon_pages -= !of_file(i);
            gone[ngone++] = p->pte[i];
            p->pte[i] = NULL;
        }
        p->want[i] = 0;
    }
    vm_swap_drop(&p->s, BASE + from * PAGE_SIZE, (uint64_t)n * PAGE_SIZE);
    spin_unlock_irqrestore(&p->s.lock, state);
    while (ngone > 0)
        pmm_page_put(gone[--ngone]);
    for (unsigned k = 0; k < g_nflying; k++)   /* its owner waits for the shootdown of its own */
        if (g_flying[k].p == p && g_flying[k].i >= from && g_flying[k].i < from + n)
            g_flying[k--] = g_flying[--g_nflying];
}

static void end(struct space *p)
{
    unmap(p, 0, PAGES);
    CHECK(vm_swap_pages(&p->s) == 0 && p->s.anon_pages == 0);
    p->s.tlb_cpus = 0;
    vm_swap_remove(&p->s);
    free(p);
}

static struct space *fork_of(struct space *p)
{
    struct space *c = program();
    if (c == NULL)
        return NULL;
    arch_irq_state_t s1 = spin_lock_irqsave(&p->s.lock), s2 = spin_lock_irqsave(&c->s.lock);
    int rc = 0;
    for (unsigned k = 0; k < 4 && rc == 0; k++) {
        rc = vm_swap_fork(&p->s, &c->s, &p->r[k]);
        for (unsigned i = g_layout[k].first; i < g_layout[k].first + g_layout[k].n && rc == 0; i++) {
            c->want[i] = p->want[i];
            if (p->pte[i] == NULL)
                continue;
            pmm_page_get(p->pte[i]);
            c->pte[i] = p->pte[i];
            c->writable[i] = p->writable[i] = of_file(i);
            c->s.anon_pages += !of_file(i);
        }
    }
    spin_unlock_irqrestore(&c->s.lock, s2);
    spin_unlock_irqrestore(&p->s.lock, s1);
    if (rc != 0) {
        CHECK(rc == -ENOMEM);
        end(c);
        return NULL;
    }
    return c;
}

static unsigned g_enomem, g_eio;
static void one_thing(void)
{
    unsigned k = pick(SPACES);
    struct space *p = g_space[k];
    if (p == NULL) {
        if (g_mutex == NULL)
            g_space[k] = program();
        return;
    }
    unsigned what = pick(1000);
    if (what < 940) {
        unsigned from = pick(PAGES), n = 1 + pick(12);
        bool write = pick(2) == 0;
        for (unsigned i = from; i < from + n && i < PAGES; i++) {
            int rc = touch(p, i, write);
            CHECK(rc == 0 || rc == -ENOMEM || (rc == -EIO && g_faulty));
            g_enomem += rc == -ENOMEM;
            g_eio += rc == -EIO;
        }
    } else if (what < 965) {
        unsigned from = pick(PAGES), n = 1 + pick(400);
        unmap(p, from, from + n > PAGES ? PAGES - from : n);
    } else if (what < 985) {
        unsigned to = pick(SPACES);
        if (g_mutex == NULL && g_space[to] == NULL)
            g_space[to] = fork_of(p);
    } else if (what < 987) {
        unsigned from = pick(PAGES);
        if (g_mutex == NULL)
            vm_swap_out(&p->s, BASE + from * PAGE_SIZE, (1 + pick(PAGES - from)) * PAGE_SIZE);
    } else if (what < 995) {
        if (g_mutex == NULL && !g_nested) {
            end(p);
            g_space[k] = NULL;
        }
    } else if (g_ncache < 100) {
        struct page *f = pmm_alloc_pages(0, 0);
        if (f != NULL) {
            f->flags |= PG_PAGECACHE;
            g_cache[g_ncache++] = f;
        }
    }
}

/* What the others do while this thread waits. */
static void others(void)
{
    if (g_nested || g_quiet)
        return;
    g_nested = true;
    for (unsigned n = pick(4); n > 0; n--)
        one_thing();
    g_nested = false;
}

static unsigned swaps(uint64_t *used);
static void look_over(void)
{
    uint64_t used;
    (void)swaps(&used);
    CHECK((uint64_t)(g_swapped[1] + g_swapped[2] + g_swapped[3]) == used);
    for (unsigned k = 0; k < SPACES; k++) {
        struct space *p = g_space[k];
        if (p == NULL)
            continue;
        arch_irq_state_t state = spin_lock_irqsave(&p->s.lock);
        uint64_t out = 0, there = 0;
        for (unsigned i = 0; i < PAGES; i++) {
            bool has = vm_swap_has(&p->s, BASE + i * PAGE_SIZE);
            CHECK(!has || p->pte[i] == NULL);
            CHECK(p->want[i] == 0 || has || p->pte[i] != NULL);
            CHECK(!has || (region_of(p, i) != NULL && !of_file(i)));
            out += has;
            there += p->pte[i] != NULL && !of_file(i);
        }
        CHECK(out == vm_swap_pages(&p->s) && there == p->s.anon_pages);
        spin_unlock_irqrestore(&p->s.lock, state);
    }
}

static void end_all(void)
{
    for (unsigned k = 0; k < SPACES; k++) {
        if (g_space[k] != NULL)
            end(g_space[k]);
        g_space[k] = NULL;
    }
    while (g_ncache > 0)
        pmm_page_put(g_cache[--g_ncache]);
}

static unsigned swaps(uint64_t *used)
{
    uint8_t name[16];
    uint64_t total, in_use;
    unsigned n = 0;
    *used = 0;
    while (vm_swap_nth(n, name, &total, &in_use)) {
        CHECK(in_use <= total);
        *used += in_use;
        n++;
    }
    return n;
}

/* ---- the tests ---- */

static void test_disks(void)
{
    uint64_t used;
    g_quiet = true;
    CHECK(!vm_swap_wait(&g_kernel, true));   /* nothing to wait for without one */
    mkswap(0, 512, 100);
    CHECK(!vm_swap_uses(&g_disk[0]) && vm_swap_off(&g_disk[0]) == -EINVAL);
    g_bytes[0][PAGE_SIZE - 1] = '3';
    CHECK(vm_swap_on(&g_disk[0]) == -EINVAL);
    g_bytes[0][PAGE_SIZE - 1] = '2';
    uint32_t *w = (uint32_t *)(void *)(g_bytes[0] + 1024);
    static const uint32_t bad[][3] = { { 0, 99, 0 }, { 2, 99, 0 }, { 1, 0, 0 }, { 1, 100, 0 }, { 1, 0xffffffff, 0 }, { 1, 99, 1 } };
    for (unsigned k = 0; k < sizeof(bad) / sizeof(bad[0]); k++) {
        memcpy(w, bad[k], sizeof(bad[k]));
        CHECK(vm_swap_on(&g_disk[0]) == -EINVAL && swaps(&used) == 0);
    }
    w[0] = 1, w[1] = 60, w[2] = 0;     /* less than the disk */
    g_disk[0].read_only = true;
    CHECK(vm_swap_on(&g_disk[0]) == -EROFS);
    g_disk[0].read_only = false;
    CHECK(vm_swap_on(&g_disk[0]) == 0 && vm_swap_on(&g_disk[0]) == -EBUSY);
    CHECK(vm_swap_uses(&g_disk[0]) && !vm_swap_uses(&g_disk[1]) && !vm_swap_uses(NULL));
    uint8_t name[16];
    uint64_t total;
    CHECK(vm_swap_nth(0, name, &total, &used) && strcmp((char *)name, "vda") == 0 && total == 60 && used == 0);
    CHECK(!vm_swap_nth(1, name, &total, &used));
    for (unsigned d = 1; d < DISKS; d++)
        mkswap(d, d % 2 ? 4096 : 512, 50 + d);
    CHECK(vm_swap_on(&g_disk[5]) == 0 && vm_swap_uses(&g_disk[4]) && vm_swap_uses(&g_disk[5]));   /* the disk it is on */
    CHECK(vm_swap_on(&g_disk[1]) == 0 && vm_swap_on(&g_disk[2]) == 0 && vm_swap_on(&g_disk[3]) == -EBUSY);
    uint64_t t[4];
    vm_swap_totals(t);
    CHECK(swaps(&used) == 4 && t[0] == 60 + 54 + 50 + 51 && t[1] == t[0]);
    for (unsigned d = 0; d < DISKS; d++) {
        CHECK(vm_swap_off(&g_disk[d]) == (d == 3 || d == 4 ? -EINVAL : 0));
        CHECK(g_refs[d] == 0);
    }
    CHECK(swaps(&used) == 0 && !vm_swap_wait(&g_kernel, true));
}

/* Programs that need more than there is, with and without. */
static void test_more_than_memory(void)
{
    g_quiet = true;
    unsigned kept[2];
    for (unsigned with = 0; with < 2; with++) {
        mkswap(0, 512, 1500);
        if (with)
            CHECK(vm_swap_on(&g_disk[0]) == 0);
        g_space[0] = program();
        kept[with] = 0;
        for (unsigned i = 0; i < PAGES; i++)
            kept[with] += region_of(g_space[0], i) != NULL && touch(g_space[0], i, true) == 0;
        for (unsigned i = 0; i < PAGES; i++)
            if (g_space[0]->want[i] != 0)
                CHECK(touch(g_space[0], i, false) == 0);
        look_over();
        end_all();
        if (with)
            CHECK(vm_swap_off(&g_disk[0]) == 0);
    }
    printf("  %u pages in %u frames without, %u with\n", kept[0], FRAMES, kept[1]);
    CHECK(kept[0] <= FRAMES && kept[1] == PAGES - 20);
    g_quiet = false;
}

/* A program at its own limit has what is over it on the disk, for as long as the disk has place. */
static void test_limit(void)
{
    g_quiet = true;
    uint64_t used, most = 0;
    struct space *p = g_space[0] = program();
    p->s.limit_anon_pages = 400;
    unsigned n = 0;
    while (touch(p, n, true) == 0)
        n++;
    CHECK(n == 400);                             /* no disk: the limit is the limit */
    mkswap(0, 512, 700);
    CHECK(vm_swap_on(&g_disk[0]) == 0);
    for (unsigned i = 0; i < 900; i++) {
        CHECK(region_of(p, i) == NULL || touch(p, i, true) == 0);
        most = p->s.anon_pages > most ? p->s.anon_pages : most;
    }
    CHECK(most == 400 && swaps(&used) == 1 && used >= 400);
    for (unsigned i = 0; i < 900; i++) {         /* and none of it comes back over the limit */
        CHECK(touch(p, i, false) == 0);
        most = p->s.anon_pages > most ? p->s.anon_pages : most;
    }
    CHECK(most == 400);
    vm_swap_lock(&p->s, true);
    while (n < 900 && (region_of(p, n) == NULL || p->pte[n] != NULL))
        n++;
    p->s.limit_anon_pages = p->s.anon_pages;
    CHECK(!vm_swap_wait(&p->s, true));           /* it keeps what it has, so it gets no more */
    for (n = 0; n < 900 && (region_of(p, n) == NULL || p->pte[n] != NULL); n++)
        ;
    CHECK(n < 900 && touch(p, n, false) == 0);   /* but what it had it has: this one was out */
    CHECK(p->s.anon_pages == p->s.limit_anon_pages + 1);
    vm_swap_lock(&p->s, false);
    p->s.limit_anon_pages = 100;
    for (n = 0; n < PAGES && (region_of(p, n) == NULL || touch(p, n, true) == 0); n++)
        ;
    CHECK(n > 900 && n < PAGES);                 /* until the disk is full */
    look_over();
    end_all();
    CHECK(vm_swap_off(&g_disk[0]) == 0);
    g_quiet = false;
}

/* A program whose control group is at its limit has its own pages go, and one of the group ends when none can. */
static void test_group(void)
{
    g_quiet = true;
    uint64_t used;
    struct space *p = g_space[0] = program();
    mkswap(0, 512, 700);
    CHECK(vm_swap_on(&g_disk[0]) == 0);
    for (unsigned i = 0; i < 300; i++)
        CHECK(region_of(p, i) == NULL || touch(p, i, true) == 0);
    CHECK(!g_group_full && vm_swap_wait(&p->s, false) == false);
    g_group_full = true;
    uint64_t had = p->s.anon_pages;
    CHECK(vm_swap_wait(&p->s, true) && g_rooms == 0 && p->s.anon_pages < had);
    CHECK(swaps(&used) == 1 && used >= had - p->s.anon_pages);
    CHECK(!vm_swap_wait(&p->s, false) && g_rooms == 0);   /* where it may not sleep */
    g_no_swap = true;                                     /* memory.swap.max */
    had = p->s.anon_pages;
    CHECK(vm_swap_wait(&p->s, true) && g_rooms == 1 && !g_group_full && p->s.anon_pages == had);
    g_no_swap = false;
    look_over();
    /* What a disk held comes back for whoever it was counted for, not for who gives the disk up, and past a limit. */
    int64_t were[4];
    memcpy(were, g_swapped, sizeof(were));
    memset(g_charged_to, 0, sizeof(g_charged_to));
    g_group_full = true;
    CHECK(were[1] + were[2] + were[3] > 0 && vm_swap_off(&g_disk[0]) == 0 && g_rooms == 1);
    for (unsigned g = 1; g <= 3; g++)
        CHECK(g_charged_to[g] == were[g] && g_swapped[g] == 0);
    look_over();
    end_all();
    /* And with no disk at all. Once it is not at its limit any more, by the time the fault asks, there is place. */
    p = g_space[0] = program();
    g_in_group = true;
    CHECK(touch(p, 0, true) == 0 && vm_swap_wait(&p->s, true) && g_rooms == 2 && !g_group_full);
    CHECK(vm_swap_wait(&p->s, true) && g_rooms == 2);
    /* One that is in no group has what it had: there was no frame. */
    g_in_group = false;
    CHECK(!vm_swap_wait(&p->s, true));
    /* And its own limit is no group's: nothing of its own can go. */
    g_in_group = true;
    uint64_t limit = p->s.limit_anon_pages;
    p->s.limit_anon_pages = p->s.anon_pages;
    CHECK(!vm_swap_wait(&p->s, true));
    p->s.limit_anon_pages = limit;
    /* Asked for by no fault: a new program's stack. */
    struct page *f = vm_page_charged(&p->s);
    CHECK(f != NULL);
    pmm_page_put(f);
    end_all();
    g_in_group = false;
    g_quiet = false;
}

/* What a program says it will not need soon goes, though there is memory. */
static void test_page_out(void)
{
    g_quiet = true;
    uint64_t used;
    struct space *p = g_space[0] = program();
    for (unsigned i = 0; i < 300; i++)
        CHECK(touch(p, i, true) == 0);
    vm_swap_out(&p->s, BASE, 300 * PAGE_SIZE);   /* no disk */
    CHECK(vm_swap_pages(&p->s) == 0);
    mkswap(0, 4096, 250);
    CHECK(vm_swap_on(&g_disk[0]) == 0);
    vm_swap_out(&p->s, BASE + 10 * PAGE_SIZE, 200 * PAGE_SIZE);
    CHECK(vm_swap_pages(&p->s) == 200 && swaps(&used) == 1 && used == 200);
    for (unsigned i = 0; i < 300; i++)
        CHECK((p->pte[i] == NULL) == (i >= 10 && i < 210));
    struct space *c = g_space[1] = fork_of(p);   /* both have the slots now */
    CHECK(c != NULL && vm_swap_pages(&c->s) == 200 && swaps(&used) == 1 && used == 200);
    for (unsigned i = 0; i < 300; i++)
        CHECK(touch(c, i, i % 2 == 0) == 0 && touch(p, i, i % 3 == 0) == 0);
    CHECK(swaps(&used) == 1 && used == 0);
    vm_swap_out(&p->s, BASE, 300 * PAGE_SIZE);   /* more than the disk holds: the rest is set aside, and safe */
    CHECK(swaps(&used) == 1 && used <= 249 && used > 200);
    for (unsigned i = 0; i < 300; i++)
        CHECK(touch(p, i, false) == 0 && touch(c, i, false) == 0);
    end_all();
    CHECK(vm_swap_off(&g_disk[0]) == 0);
    g_quiet = false;
}

/* A program that says its memory is to stay keeps it; another's goes. */
static void test_keep(void)
{
    static struct vm_space kernel;   /* the kernel's own space, whose memory faults in too */
    CHECK(vm_swap_pages(&kernel) == 0 && !vm_swap_has(&kernel, BASE));
    g_quiet = true;
    mkswap(0, 512, 1500);
    CHECK(vm_swap_on(&g_disk[0]) == 0);
    g_space[0] = program();
    for (unsigned i = 0; i < 300; i++)
        CHECK(touch(g_space[0], i, true) == 0);
    vm_swap_lock(&g_space[0]->s, true);
    vm_swap_lock(&g_space[0]->s, true);
    g_space[1] = program();
    for (unsigned i = 0; i < PAGES; i++)
        CHECK(touch(g_space[1], i, true) == 0);
    CHECK(vm_swap_pages(&g_space[0]->s) == 0 && vm_swap_pages(&g_space[1]->s) > 500);
    vm_swap_lock(&g_space[0]->s, false);   /* once is enough */
    for (unsigned round = 0; round < 4; round++)
        for (unsigned i = 0; i < PAGES; i++)
            CHECK(touch(g_space[1], i, false) == 0);
    CHECK(vm_swap_pages(&g_space[0]->s) > 0);
    /* Taken back, all of it is readable, in memory or not. */
    end(g_space[1]);
    g_space[1] = NULL;
    CHECK(vm_swap_off(&g_disk[0]) == 0);
    uint64_t used;
    CHECK(swaps(&used) == 0);
    for (unsigned i = 0; i < 300; i++)
        CHECK(touch(g_space[0], i, false) == 0);
    CHECK(vm_swap_pages(&g_space[0]->s) == 0);
    /* No room for what is on it: it stays, and nothing is lost. */
    CHECK(vm_swap_on(&g_disk[0]) == 0);
    g_space[1] = program();
    for (unsigned i = 0; i < PAGES; i++)
        CHECK(touch(g_space[1], i, true) == 0);
    CHECK(vm_swap_off(&g_disk[0]) == -ENOMEM && swaps(&used) == 1);
    for (unsigned i = 0; i < PAGES; i++)
        CHECK(touch(g_space[1], i, false) == 0);
    end_all();
    CHECK(vm_swap_off(&g_disk[0]) == 0);
    g_quiet = false;
}

static void test_any_order(void)
{
    uint64_t used;
    for (unsigned round = 0; round < 9; round++) {
        g_seed = 77 + round;
        g_faulty = round % 3 == 2;
        mkswap(0, 512, 200 + pick(600));
        mkswap(1, 4096, 300 + pick(900));
        for (unsigned n = 0; n < 4000; n++) {
            one_thing();
            if (pick(200) == 0)
                run_swapd();
            if (pick(700) == 0) {
                unsigned d = pick(2);
                int rc = vm_swap_uses(&g_disk[d]) ? vm_swap_off(&g_disk[d]) : vm_swap_on(&g_disk[d]);
                CHECK(rc == 0 || rc == -ENOMEM || (rc == -EIO && g_faulty));
            }
            if (n % 500 == 0)
                look_over();
        }
        look_over();
        end_all();
        g_faulty = false;
        unsigned in_use = swaps(&used);
        CHECK(in_use == vm_swap_uses(&g_disk[0]) + (unsigned)vm_swap_uses(&g_disk[1]) && used == 0);
        for (unsigned d = 0; d < 2; d++)
            CHECK(!vm_swap_uses(&g_disk[d]) || vm_swap_off(&g_disk[d]) == 0);
    }
    printf("  %u pages written, %u read, %u writes while they left, %u without memory, %u and %u bad reads and writes, "
           "%u of files\n", g_writes, g_reads, g_stale, g_enomem, g_bad_reads, g_bad_writes, g_reclaimed);
    CHECK(g_writes > 20000 && g_reads > 20000 && g_stale > 5000 && g_bad_reads > 50 && g_bad_writes > 20);
}

/* Everything is back: but swapd's buffer, and the leaf it keeps by it. */
static void test_nothing_kept(void)
{
    CHECK(g_allocations <= 1 && host_arena_free_pages() == FRAMES - 16 - g_allocations);
    for (unsigned d = 0; d < DISKS; d++) {
        CHECK(g_refs[d] == 0);
        free(g_bytes[d]);
        free(g_last[d]);
    }
}

int main(void)
{
    static const struct host_test tests[] = {
        { "swap disks", test_disks },
        { "swap more than memory", test_more_than_memory },
        { "a program at its limit", test_limit },
        { "a group at its limit", test_group },
        { "swap on request", test_page_out },
        { "swap memory that stays", test_keep },
        { "swap in any order", test_any_order },
        { "swap gives all back", test_nothing_kept },
    };
    host_arena_init((size_t)FRAMES * PAGE_SIZE);
    for (unsigned i = 0; i < pmm_max_pfn; i++)
        pmm_page_array[i].group = 1 + i % 3;
    vm_swap_init();
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    host_arena_destroy();
    return rc;
}
