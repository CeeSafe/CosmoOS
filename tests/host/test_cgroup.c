/*
 * test_cgroup.c - Control groups (kernel/process/cgroup.c, generated from CeeSafe) on the host: groups made, limited,
 * moved between, removed and used again at random, with processes, threads, frames and pages in swap in them, against
 * the same tree kept plainly here, where every number is counted anew from who is where (cgroups.md, C1, C2, C4 and
 * C5). Then what a limit does: who is ended, how a processor is divided, and how long a group stops.
 */

#include "harness.h"

#include <kernel/cgroup_types.h>
#include <kernel/errno.h>
#include <kernel/fair.h>
#include <kernel/kmalloc.h>
#include <kernel/page.h>
#include <kernel/percpu.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/string.h>
#include <kernel/thread.h>
#include <kernel/vmm.h>

int printf(const char *fmt, ...);
void *calloc(size_t n, size_t size);
void free(void *p);

#define NONE UINT64_MAX
#define GROUPS 64u
#define PROCS 24u
#define THREADS 3u
#define FRAMES 600u
#define FILE_FRAME 0x80000000u

void *kmalloc(size_t size, unsigned flags)
{
    uint8_t *p = calloc(1, size);
    for (size_t i = 0; i < size && !(flags & KMEM_ZERO); i++)
        p[i] = 0xa5;
    return p;
}
void kfree(void *p) { free(p); }

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t pick(uint32_t n)
{
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return (uint32_t)((g_rng >> 16) % n);
}

static struct proc {
    struct process p;
    struct vm_space space;
    struct thread t[THREADS];
    bool alive[THREADS], runs[THREADS];
} g_p[PROCS];
static struct percpu g_cpu;
#define g_me g_cpu.current
struct percpu *arch_percpu_get(void) { return &g_cpu; }
static uint64_t g_now = 1000000000ull;
static unsigned g_kills, g_events, g_quiet, g_gates;
static uint32_t g_thaw;

static struct proc *g_newborn;
static void start(struct proc *x, pid_t pid);
static int add_thread(struct proc *x, unsigned k, bool first);
struct process *process_current(void) { return g_me ? g_me->proc : NULL; }
void kobject_put(struct kobject *obj) { (void)obj; }
void process_kill(struct process *p, int sig)
{
    EXPECT(sig == SIGKILL);
    if (g_newborn != NULL) {      /* one of the group is being made just now */
        struct thread *me = g_me;
        g_me = &g_p[1].t[0];
        start(g_newborn, 1);      /* a number that is behind already */
        EXPECT(add_thread(g_newborn, 0, true) == -EAGAIN);
        g_newborn->p.pid = 0;
        g_newborn = NULL;
        g_me = me;
    }
    g_kills++;
    p->kill_sig = sig;
}
uint64_t clock_now_ns(void) { return g_now; }
void thread_set_nice(struct thread *t, int nice) { t->nice = nice; }
static struct page *g_late;      /* a frame that is counted by the old number just before everybody is known to have the new one */
static uint32_t g_late_group;
void synchronize_quiesce(void)
{
    g_quiet++;
    if (g_late != NULL)
        cgroup_page_charge_to(g_late, g_late_group), g_late = NULL;
}
static uint32_t g_told;          /* whom an event was about last */
void cgroupfs_event(uint32_t id, bool memory) { (void)memory, g_events += id != 0, g_told = id; }
static void (*g_looker)(void *);
struct thread *thread_create(void (*entry)(void *arg), void *arg, const char *name, int priority)
{
    (void)arg, (void)name, (void)priority;
    g_looker = entry;
    return NULL;
}
void klog_write_line(int level, const char *line) { (void)level, (void)line; }
void wait_floor_until(struct waitqueue *wq, bool (*cond)(void *), void *arg) { (void)wq, (void)cond, (void)arg; }
void kobject_get(struct kobject *obj) { (void)obj; }
struct process *process_set_next(bool (*in)(const struct process *p, uint32_t id), uint32_t id, pid_t after)
{
    struct process *best = NULL;
    for (unsigned i = 0; i < PROCS; i++)
        if (g_p[i].p.pid > after && (best == NULL || g_p[i].p.pid < best->pid) && in(&g_p[i].p, id))
            best = &g_p[i].p;
    return best;
}

/* What was ended goes, with its memory, while the one that waits sleeps. */
static struct page g_frames[FRAMES];
static struct { bool there, swapped; uint32_t group; } g_f[FRAMES];
static struct process *g_of[FRAMES];
static void leave_all(struct proc *x);
void thread_sleep_ns(uint64_t ns)
{
    g_now += ns;
    for (unsigned i = 0; i < PROCS; i++)
        if (g_p[i].p.kill_sig != 0 && &g_p[i].p != process_current()) {
            for (unsigned k = 0; k < FRAMES; k++)
                if (g_of[k] == &g_p[i].p) {
                    cgroup_page_uncharge(&g_frames[k]);
                    g_of[k] = NULL;
                }
            leave_all(&g_p[i]);
        }
}
int wait_floor_until_killable_timeout(struct waitqueue *wq, bool (*cond)(void *), void *arg, uint64_t ns)
{
    (void)wq;
    if (g_thaw != 0) {   /* what is frozen is told to go on at the third wait; the first ends with a signal */
        EXPECT(cgroup_ask(g_thaw, CGROUP_STILL) == 1);
        if (++g_gates == 3)
            cgroup_tell(g_thaw, CGROUP_SET_FROZEN, 0), g_thaw = 0;
        return g_gates == 1 ? -EINTR : 1;
    }
    if (!cond(arg))
        g_now += ns;
    return 1;
}
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq, (void)name; }
static unsigned g_woken;
unsigned waitqueue_wake_all(struct waitqueue *wq) { (void)wq, g_woken++; return 0; }

/* ---- the tree, plainly ---- */

struct plain { uint32_t id, parent, refs; bool there; uint32_t enabled; uint64_t tasks_max, pages_max, weight; };
static struct plain g_g[GROUPS]; /* 0 is the root */
static unsigned g_n = 1;

static unsigned index_of(uint32_t id)
{
    for (unsigned i = g_n; i-- > 1;)
        if (g_g[i].id == id)
            return i;   /* the newest with the number: a record is used again */
    return 0;
}
static bool below(unsigned i, unsigned top)
{
    while (i != top && i != 0)
        i = g_g[i].parent;
    return i == top;
}

static void start(struct proc *x, pid_t pid)
{
    *x = (struct proc){ 0 };
    x->p.pid = pid;
    x->p.space = &x->space;
    list_init(&x->p.threads);
}
static int add_thread(struct proc *x, unsigned k, bool first)
{
    struct thread *t = &x->t[k];
    *t = (struct thread){ .proc = &x->p };
    int rc = cgroup_join(&x->p, t, first);
    if (rc != 0)
        return rc;
    list_push_back(&x->p.threads, &t->proc_link);
    x->p.nr_live++;
    x->alive[k] = true;
    x->runs[k] = false;
    return 0;
}
static void leave_one(struct proc *x, unsigned k)
{
    struct thread *me = g_me;
    g_me = &x->t[k];
    x->p.nr_live--;
    bool last = x->p.nr_live == 0;
    cgroup_leave(&x->p, last);
    if (last)
        cgroup_left(&x->p);
    list_remove(&x->t[k].proc_link);
    x->alive[k] = false;
    if (last)
        x->p.pid = 0;
    g_me = me;
}
static void leave_all(struct proc *x)
{
    for (unsigned k = 0; k < THREADS; k++)
        if (x->alive[k])
            leave_one(x, k);
}
static struct proc *someone(void)
{
    struct proc *x;
    do
        x = &g_p[pick(PROCS)];
    while (x->p.pid == 0);   /* the first never ends */
    return x;
}
static unsigned living(void)
{
    unsigned i;
    do
        i = pick(g_n);
    while (i != 0 && !g_g[i].there);
    return i;
}

static void agree(void)
{
    for (unsigned i = 1; i < g_n; i++) {
        if (!g_g[i].there)
            continue;
        uint64_t tasks = 0, pages = 0, files = 0, swapped = 0, below_n = 0;
        bool members = false;
        for (unsigned k = 0; k < PROCS; k++)
            if (g_p[k].p.pid != 0 && g_p[k].p.cgroup != 0 && below(index_of(g_p[k].p.cgroup), i))
                tasks += g_p[k].p.nr_live, members = true;
        for (unsigned k = 0; k < FRAMES; k++)
            if (g_f[k].there && g_f[k].group != 0 && below(g_f[k].group, i)) {
                swapped += g_f[k].swapped;
                pages += !g_f[k].swapped;
                files += !g_f[k].swapped && (g_frames[k].group & FILE_FRAME) != 0;
            }
        for (unsigned k = 1; k < g_n; k++)
            below_n += k != i && g_g[k].there && below(k, i);
        uint32_t id = g_g[i].id;
        EXPECT(cgroup_ask(id, CGROUP_TASKS) == tasks && cgroup_ask(id, CGROUP_POPULATED) == members);
        EXPECT(cgroup_ask(id, CGROUP_PAGES) == pages && cgroup_ask(id, CGROUP_PAGES_FILE) == files);
        EXPECT(cgroup_ask(id, CGROUP_SWAPPED) == swapped && cgroup_ask(id, CGROUP_DESCENDANTS) == below_n);
        EXPECT(cgroup_ask(id, CGROUP_THERE) == 1 && cgroup_ask(id, CGROUP_ENABLED) == g_g[i].enabled);
        EXPECT(cgroup_ask(id, CGROUP_PAGES_PEAK) >= pages);
    }
}

/* Whether one more of `what` fits everywhere above. */
static bool fits(unsigned g, bool pages)
{
    for (; g != 0; g = g_g[g].parent)
        if (cgroup_ask(g_g[g].id, pages ? CGROUP_PAGES : CGROUP_TASKS) >= (pages ? g_g[g].pages_max : g_g[g].tasks_max))
            return false;
    return true;
}

static void test_tree(void)
{
    cgroup_init();
    start(&g_p[0], 1);
    g_me = NULL;
    EXPECT(add_thread(&g_p[0], 0, true) == 0 && g_p[0].p.cgroup == 0);
    pid_t next_pid = 2;
    unsigned again = 0;
    for (unsigned round = 0; round < 60000; round++) {
        struct proc *x = someone();
        unsigned g = living(), what = pick(100);
        g_me = NULL;
        for (unsigned k = 0; k < THREADS; k++)
            if (x->alive[k])
                g_me = &x->t[k];
        unsigned mine = index_of(x->p.cgroup);
        if (what < 6 && g_n < GROUPS) {
            char name[8] = { 'g', (char)('a' + pick(26)), (char)('a' + pick(26)), 0 };
            uint32_t id = 0;
            int rc = cgroup_make(g_g[g].id, name, 3, 7, &id);
            EXPECT(rc == 0 || rc == -EEXIST);
            if (rc == 0) {
                again += index_of(id) != 0;
                for (unsigned i = 1; i < g_n; i++)
                    EXPECT(g_g[i].id != id || !g_g[i].there);
                g_g[g_n++] = (struct plain){ id, g, 0, true, 0, NONE, NONE, 100 };
                EXPECT(cgroup_child(g_g[g].id, name, 3) == id);
                cgroup_put(id);
                cgroup_put(id);
            }
        } else if (what < 10 && g != 0) {
            bool busy = cgroup_ask(g_g[g].id, CGROUP_POPULATED) || cgroup_ask(g_g[g].id, CGROUP_DESCENDANTS);
            EXPECT(cgroup_remove(g_g[g].id) == (busy ? -EBUSY : 0));
            g_g[g].there = busy;
        } else if (what < 25) {
            struct proc *n = &g_p[pick(PROCS)];
            if (n->p.pid == 0) {
                start(n, next_pid);
                bool ok = fits(mine, false);
                EXPECT(add_thread(n, 0, true) == (ok ? 0 : -EAGAIN));
                if (ok)
                    next_pid++;
                else
                    n->p.pid = 0;
                EXPECT(!ok || n->p.cgroup == x->p.cgroup);
            }
        } else if (what < 35) {
            unsigned k = pick(THREADS);
            if (x->p.nr_live > 0 && !x->alive[k]) {
                bool ok = fits(mine, false);
                EXPECT(add_thread(x, k, false) == (ok ? 0 : -EAGAIN));
            }
        } else if (what < 45) {
            unsigned k = pick(THREADS);
            if (x->alive[k] && (x != &g_p[0] || x->p.nr_live > 1))
                leave_one(x, k);
        } else if (what < 55) {
            EXPECT(cgroup_move(&x->p, g_g[g].id) == (g_g[g].enabled && g != mine && g ? -EBUSY : g_g[g].enabled && g ? -EBUSY : 0));
        } else if (what < 78) {
            unsigned f = pick(FRAMES);
            if (!g_f[f].there) {
                bool file = pick(3) == 0, ok = fits(mine, true);
                EXPECT(cgroup_page_charge(&g_frames[f], file) == ok && cgroup_full() == !fits(mine, true));
                if (ok) {
                    g_f[f].there = true, g_f[f].swapped = false, g_f[f].group = mine;
                    EXPECT((g_frames[f].group & ~FILE_FRAME) == x->p.cgroup);
                }
            } else if (g_f[f].swapped) {
                cgroup_swap_count(g_g[g_f[f].group].id, false);
                g_f[f].there = false;
            } else {
                uint32_t group = g_frames[f].group;
                if (group != 0 && (group & FILE_FRAME) == 0 && pick(2) == 0)
                    cgroup_swap_count(group, true), g_f[f].swapped = true;
                else
                    g_f[f].there = false;
                if (group != 0)
                    cgroup_page_uncharge(&g_frames[f]);
            }
        } else if (what < 90) {
            unsigned k = pick(THREADS);
            if (x->alive[k] && x->t[k].cgroup != 0) {
                x->runs[k] = !x->runs[k];
                cgroup_runs(&x->t[k], x->runs[k]);
            }
        } else if (what < 93 && g != 0) {
            uint64_t v = pick(3) == 0 ? NONE : pick(12);
            cgroup_tell(g_g[g].id, CGROUP_SET_TASKS_MAX, v), g_g[g].tasks_max = v;
        } else if (what < 96 && g != 0) {
            uint64_t v = pick(3) == 0 ? NONE : pick(100);
            cgroup_tell(g_g[g].id, CGROUP_SET_PAGES_MAX, v), g_g[g].pages_max = v;
        } else if (what < 98) {
            uint32_t more = pick(8), less = pick(8), now = (g_g[g].enabled | more) & ~less;
            bool busy = false;
            for (unsigned k = 0; k < PROCS; k++)
                busy |= g != 0 && g_p[k].p.pid != 0 && index_of(g_p[k].p.cgroup) == g && (now & ~g_g[g].enabled) != 0;
            for (unsigned i = 1; i < g_n; i++)
                busy |= g_g[i].there && g_g[i].parent == g && (g_g[i].enabled & ~now) != 0;
            EXPECT(cgroup_enable(g_g[g].id, more, less) == (busy ? -EBUSY : 0));
            for (unsigned i = 1; i < g_n && !busy; i++)
                if (g_g[i].there && g_g[i].parent == g) { /* a controller taken away takes its limits along */
                    if (g_g[g].enabled & ~now & 4)
                        g_g[i].tasks_max = NONE;
                    if (g_g[g].enabled & ~now & 2)
                        g_g[i].pages_max = NONE;
                }
            if (!busy)
                g_g[g].enabled = now;
        }
        if (g_n == GROUPS) { /* room again: the plain list forgets what nothing names, the oldest first */
            unsigned to = 1, map[GROUPS] = { 0 };
            for (unsigned i = 1; i < g_n; i++) {
                bool named = g_g[i].there;
                for (unsigned k = 0; k < FRAMES; k++)
                    named |= g_f[k].there && g_f[k].group == i;
                for (unsigned k = i + 1; k < g_n; k++)
                    named |= g_g[k].parent == i;
                if (named) {
                    g_g[to] = g_g[i];
                    g_g[to].parent = map[g_g[i].parent];
                    map[i] = to++;
                }
            }
            for (unsigned k = 0; k < FRAMES; k++)
                g_f[k].group = map[g_f[k].group];
            if (to == g_n) { /* every one is in use: all processes go to the root, and the limits */
                for (unsigned k = 0; k < PROCS; k++)
                    if (g_p[k].p.pid != 0)
                        EXPECT(cgroup_move(&g_p[k].p, 0) == 0);
                for (unsigned i = to; i-- > 1;)
                    if (g_g[i].there && cgroup_remove(g_g[i].id) == 0)
                        g_g[i].there = false;
            }
            g_n = to;
        }
        if (round % 64 == 0)
            agree();
    }
    agree();
    EXPECT(again > 100 && g_quiet > 100);
    /* All goes, and nothing is left counted. */
    for (unsigned k = 0; k < FRAMES; k++) {
        if (g_f[k].there && g_f[k].swapped)
            cgroup_swap_count(g_g[g_f[k].group].id, false);
        else if (g_f[k].there && g_frames[k].group != 0)
            cgroup_page_uncharge(&g_frames[k]);
        g_f[k].there = false;
    }
    for (unsigned k = 0; k < PROCS; k++)
        if (g_p[k].p.pid != 0)
            leave_all(&g_p[k]);
    agree();
    for (unsigned i = g_n; i-- > 1;)
        if (g_g[i].there) {
            EXPECT(cgroup_ask(g_g[i].id, CGROUP_PAGES) == 0 && cgroup_ask(g_g[i].id, CGROUP_STILL) == 0);
            EXPECT(cgroup_remove(g_g[i].id) == 0);
            g_g[i].there = false;
        }
    EXPECT(cgroup_ask(0, CGROUP_DESCENDANTS) == 0);
}

/* ---- what a limit does ---- */

static uint32_t group(uint32_t parent, const char *name)
{
    uint32_t id = 0;
    EXPECT(cgroup_make(parent, name, 1, 0, &id) == 0);
    return id;
}
static void place(unsigned i, uint32_t g, unsigned pages)
{
    g_me = NULL;
    start(&g_p[i], (pid_t)(10 + i));
    EXPECT(add_thread(&g_p[i], 0, true) == 0 && cgroup_move(&g_p[i].p, g) == 0);
    g_p[i].space.anon_pages = pages;
    g_me = &g_p[i].t[0];
    for (unsigned k = 0; pages > 0 && k < FRAMES; k++)
        if (g_of[k] == NULL) {
            EXPECT(cgroup_page_charge(&g_frames[k], false));
            g_of[k] = &g_p[i].p;
            pages--;
        }
}

static void test_room(void)
{
    uint32_t a = group(0, "a"), b = group(a, "b"), c = group(a, "c");
    cgroup_tell_met();
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, 100);
    place(1, b, 20), place(2, c, 50), place(3, b, 30);
    g_kills = 0;
    /* The third wants more: the largest below the limit goes, though it is in another group. */
    EXPECT(cgroup_full() && !cgroup_page_charge(&g_frames[FRAMES - 1], false));
    EXPECT(cgroup_make_room() && g_kills == 1 && g_p[2].p.pid == 0 && !cgroup_full());
    EXPECT(cgroup_ask(a, CGROUP_PAGES) == 50 && cgroup_ask(c, CGROUP_PAGES) == 0);
    EXPECT(cgroup_ask(a, CGROUP_EV_OOM_KILL) == 1 && cgroup_ask(b, CGROUP_EV_OOM_KILL) == 0);
    EXPECT(cgroup_ask(c, CGROUP_EV_OOM_KILL) == 1 && cgroup_ask(c, CGROUP_EV_MAX) == 0);   /* its own counts it */
    EXPECT(cgroup_ask(a, CGROUP_EV_MAX) == 1);
    /* Whoever watches either hears of it once, from the thread that looks. */
    g_events = 0;
    cgroup_tell_met();
    EXPECT(g_events == 2 && g_told == c);
    cgroup_tell_met();
    EXPECT(g_events == 2);
    /* It is itself the largest: it ends, and does not wait for itself. */
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, 50);
    EXPECT(!cgroup_make_room() && g_p[3].p.kill_sig == SIGKILL && g_kills == 2);
    g_me = &g_p[1].t[0];
    thread_sleep_ns(1);
    /* All of a group that says so. */
    place(2, b, 5), place(3, b, 5);
    cgroup_tell(b, CGROUP_SET_OOM_GROUP, 1);
    cgroup_tell(b, CGROUP_SET_PAGES_MAX, 30);
    g_kills = 0;
    uint64_t ended = cgroup_ask(b, CGROUP_EV_OOM_KILL);
    EXPECT(!cgroup_make_room() && g_kills == 3 && cgroup_ask(b, CGROUP_EV_OOM_KILL) == ended + 3);
    g_me = NULL;
    thread_sleep_ns(1);
    /* Also when the limit is a higher one's: the highest that says so between that one and the largest process. */
    cgroup_tell(b, CGROUP_SET_PAGES_MAX, NONE), cgroup_tell(a, CGROUP_SET_PAGES_MAX, 40);
    place(1, c, 10), place(2, b, 20), place(3, b, 1);
    g_me = &g_p[1].t[0];
    EXPECT(cgroup_page_charge(&g_frames[FRAMES - 1], true) && g_kills == 3);
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, 32);
    EXPECT(cgroup_make_room() && g_kills == 5 && g_p[1].p.kill_sig == 0 && cgroup_ask(b, CGROUP_POPULATED) == 0);
    cgroup_page_uncharge(&g_frames[FRAMES - 1]);
    cgroup_tell(a, CGROUP_SET_OOM_GROUP, 1), cgroup_tell(b, CGROUP_SET_OOM_GROUP, 0);
    place(2, b, 20);
    cgroup_tell(b, CGROUP_SET_PAGES_MAX, 20);   /* a's setting is above the limit that is met */
    EXPECT(!cgroup_make_room() && g_kills == 6 && g_p[1].p.kill_sig == 0 && g_p[2].p.kill_sig == SIGKILL);
    g_p[1].p.kill_sig = SIGKILL;
    g_me = NULL;
    thread_sleep_ns(1);
    EXPECT(cgroup_ask(a, CGROUP_PAGES) == 0 && cgroup_ask(a, CGROUP_POPULATED) == 0);
    EXPECT(cgroup_remove(b) == 0 && cgroup_remove(c) == 0 && cgroup_remove(a) == 0);
    cgroup_put(a), cgroup_put(b), cgroup_put(c);
}

/* One processor that gives each of these threads what cgroup_ran's weight says, as the fair level does. */
static void divide(const unsigned *who, unsigned n, uint64_t *got)
{
    uint64_t vruntime[8] = { 0 };
    for (unsigned i = 0; i < n; i++)
        got[i] = 0, cgroup_runs(&g_p[who[i]].t[0], true);
    for (unsigned step = 0; step < 20000; step++) {
        unsigned at = 0;
        for (unsigned i = 1; i < n; i++)
            if (vruntime[i] < vruntime[at])
                at = i;
        struct thread *t = &g_p[who[at]].t[0];
        uint32_t weight = t->cgroup != 0 ? cgroup_ran(t, fair_weight(0), 1000000) : fair_weight(0);
        vruntime[at] += 1000000ull * 1024 / weight;
        got[at]++;
        g_now += 1000000;
    }
    for (unsigned i = 0; i < n; i++)
        cgroup_runs(&g_p[who[i]].t[0], false);
}
static bool near(uint64_t a, uint64_t b) { return a > b * 95 / 100 && a < b * 105 / 100; }

static void test_time(void)
{
    uint32_t a = group(0, "a"), b = group(0, "b"), c = group(a, "c");
    place(1, 0, 0), place(2, a, 0), place(3, c, 0), place(4, c, 0), place(5, b, 0), place(6, b, 0), place(7, b, 0);
    static const unsigned all[] = { 1, 2, 3, 4, 5, 6, 7 };
    uint64_t got[8];
    divide(all, 7, got);
    /* A third each for the one alone, a and b. In a: half for the thread, half for c's two. */
    EXPECT(near(got[0], 6667) && near(got[1] + got[2] + got[3], 6667) && near(got[4] + got[5] + got[6], 6667));
    EXPECT(near(got[1], 3333) && near(got[2], 1667) && near(got[3], 1667) && near(got[4], got[6]));
    cgroup_tell(b, CGROUP_SET_CPU_WEIGHT, 300);
    divide(all, 7, got);
    EXPECT(near(got[4] + got[5] + got[6], 12000) && near(got[0], 4000));
    EXPECT(cgroup_ask(b, CGROUP_CPU_NS) == cgroup_ask(b, CGROUP_CPU_NS));

    /* One that gets nicer while it runs: alone in its group it has the group's share still, and stands behind beside others. */
    struct thread *t = &g_p[2].t[0];
    cgroup_renice(t, 5);
    EXPECT(t->nice == 5 && t->cgroup == a);   /* it does not run: it is weighed when it does */
    cgroup_renice(t, 0);
    cgroup_runs(t, true);
    uint32_t weighs = cgroup_ran(t, fair_weight(0), 1000000);
    cgroup_renice(t, 19);
    EXPECT(cgroup_ran(t, fair_weight(19), 1000000) == weighs);
    cgroup_runs(&g_p[3].t[0], true);
    EXPECT(cgroup_ran(t, fair_weight(19), 1000000) < weighs / 20);
    cgroup_renice(t, 0);
    EXPECT(cgroup_ran(t, fair_weight(0), 1000000) == weighs / 2);
    cgroup_runs(&g_p[3].t[0], false), cgroup_runs(t, false);

    /* 20 ms of every 100: what is run over is taken off the next, so the average is exact. */
    cgroup_tell(b, CGROUP_SET_CPU_QUOTA, 20000000);
    g_me = &g_p[5].t[0];
    uint64_t begun = g_now, ran = 0;
    while (g_now - begun < 10000000000ull) {
        g_now += 7000000, ran += 7000000;
        (void)cgroup_ran(g_me, 1024, 7000000);
        cgroup_gate();
    }
    EXPECT(near(ran, 2000000000ull) && cgroup_ask(b, CGROUP_CPU_STOPPED) > 60);
    cgroup_tell(b, CGROUP_SET_CPU_QUOTA, NONE);

    /* Told to stop: it stands still once its last thread has come to the gate, and goes on when it is told. */
    cgroup_runs(&g_p[5].t[0], true), cgroup_runs(&g_p[6].t[0], true);
    cgroup_tell(b, CGROUP_SET_FROZEN, 1);
    EXPECT(cgroup_ask(b, CGROUP_STILL) == 0);
    cgroup_runs(&g_p[5].t[0], false);
    EXPECT(cgroup_ask(b, CGROUP_STILL) == 0);
    cgroup_runs(&g_p[6].t[0], false);
    EXPECT(cgroup_ask(b, CGROUP_STILL) == 1);
    g_p[5].p.kill_sig = SIGKILL;
    cgroup_gate();   /* whoever is to end is not held */
    cgroup_tell(b, CGROUP_SET_FROZEN, 0);
    g_p[5].p.kill_sig = 0;
    cgroup_gate();
    for (unsigned i = 1; i <= 7; i++)
        leave_all(&g_p[i]);
    g_me = NULL;
    EXPECT(cgroup_remove(c) == 0 && cgroup_remove(a) == 0 && cgroup_remove(b) == 0);
    cgroup_put(a), cgroup_put(b), cgroup_put(c);
}

static void test_path(void)
{
    uint32_t a = group(0, "a"), b = group(a, "b"), c = group(a, "c");
    uint8_t text[64];
    EXPECT(cgroup_path(b, 0, text, 64) == 4 && strcmp((char *)text, "/a/b") == 0);
    EXPECT(cgroup_path(b, b, text, 64) == 1 && strcmp((char *)text, "/") == 0);
    EXPECT(cgroup_path(b, a, text, 64) == 2 && strcmp((char *)text, "/b") == 0);
    EXPECT(cgroup_path(c, b, text, 64) == 5 && strcmp((char *)text, "/../c") == 0);
    EXPECT(cgroup_path(0, b, text, 64) == 6 && strcmp((char *)text, "/../..") == 0);
    EXPECT(cgroup_path(b, 0, text, 4) == 0 && cgroup_path(b, 0, text, 5) == 4);
    EXPECT(cgroup_within(b, a) && cgroup_within(b, 0) && !cgroup_within(a, b) && !cgroup_within(0, b));
    uint8_t name[256];
    uint64_t first = cgroup_child_after(a, 0, name);
    EXPECT(first == cgroup_ask(b, CGROUP_SERIAL) && name[0] == 'b');
    EXPECT(cgroup_child_after(a, first, name) == cgroup_ask(c, CGROUP_SERIAL) && name[0] == 'c');
}

/* What the others come by too seldom, or not at all. */
static void test_corners(void)
{
    uint32_t a = group(0, "a"), b = group(a, "b"), c = group(0, "c"), id = 0;
    /* When files have it all whoever wants more ends, and nobody does while one is on its way out. */
    g_kills = 0;
    place(1, a, 0), place(2, a, 0);
    for (unsigned k = 0; k < 4; k++)
        EXPECT(cgroup_page_charge(&g_frames[k], true));
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, 4);
    EXPECT(!cgroup_make_room() && g_kills == 1 && g_p[2].p.kill_sig == SIGKILL && cgroup_ask(a, CGROUP_EV_OOM_KILL) == 1);
    g_kills = 0;
    for (unsigned k = 0; k < 4; k++)
        cgroup_page_uncharge(&g_frames[k]);
    leave_all(&g_p[1]), leave_all(&g_p[2]);
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, 60);
    place(1, a, 30), place(2, a, 10), place(3, a, 20);
    EXPECT(cgroup_make_room() && g_kills == 1 && g_p[1].p.pid == 0 && g_p[2].p.kill_sig == 0);   /* the largest, though it comes first */
    place(1, a, 30);
    g_p[2].p.kill_sig = SIGKILL;
    g_kills = 0;
    EXPECT(cgroup_make_room() && g_kills == 0 && g_p[2].p.pid == 0 && cgroup_ask(a, CGROUP_PAGES) == 50);
    for (unsigned i = 1; i <= 3; i += 2)
        g_p[i].p.kill_sig = SIGKILL;
    g_me = NULL;
    thread_sleep_ns(1);
    cgroup_tell(a, CGROUP_SET_PAGES_MAX, NONE);

    /* The most there were, who hears of a move, and what cannot be one. */
    place(1, a, 0), place(2, a, 0);
    EXPECT(cgroup_ask(a, CGROUP_TASKS_PEAK) == 3);
    leave_all(&g_p[2]);
    EXPECT(cgroup_ask(a, CGROUP_TASKS_PEAK) == 3 && cgroup_ask(a, CGROUP_TASKS) == 1);
    g_events = 0;
    EXPECT(cgroup_move(&g_p[1].p, a) == 0 && g_events == 0);
    EXPECT(cgroup_move(&g_p[1].p, c) == 0 && g_events == 2 && cgroup_move(&g_p[1].p, 0) == 0 && g_events == 3);
    EXPECT(cgroup_move(&g_p[1].p, c) == 0 && g_events == 4);
    leave_all(&g_p[1]);
    EXPECT(cgroup_move(&g_p[1].p, a) == -ESRCH);
    place(1, a, 0);
    EXPECT(cgroup_make(c, "x", 1, 0, &id) == 0 && cgroup_remove(id) == 0 && cgroup_remove(id) == -ENOENT);
    EXPECT(cgroup_move(&g_p[1].p, id) == -ENOENT && cgroup_make(id, "y", 1, 0, &id) == -ENOENT);
    cgroup_put(id);
    uint32_t twice = 0;
    EXPECT(cgroup_make(a, "b", 1, 0, &twice) == -EEXIST && twice == 0 && cgroup_child(a, "bb", 2) == 0 && cgroup_child(a, "", 0) == 0);

    /* The time in the program and in the kernel, there and above. */
    EXPECT(cgroup_move(&g_p[1].p, b) == 0);
    cgroup_tick(true, 3), cgroup_tick(false, 4);
    EXPECT(cgroup_ask(a, CGROUP_CPU_USER) == 3 && cgroup_ask(b, CGROUP_CPU_USER) == 3 && cgroup_ask(b, CGROUP_CPU_SYSTEM) == 4);
    EXPECT(cgroup_ask(c, CGROUP_CPU_USER) == 0);

    /* One that runs when it comes into a group counts there at once, and not where it was. */
    g_p[1].t[0].state = THREAD_BLOCKED;
    cgroup_runs(&g_p[1].t[0], false);
    cgroup_tell(b, CGROUP_SET_FROZEN, 1), cgroup_tell(c, CGROUP_SET_FROZEN, 1);
    EXPECT(cgroup_ask(b, CGROUP_STILL) == 1 && cgroup_ask(c, CGROUP_STILL) == 1);
    g_p[1].t[0].state = THREAD_RUNNING;
    EXPECT(cgroup_move(&g_p[1].p, c) == 0 && cgroup_ask(c, CGROUP_STILL) == 0 && cgroup_ask(b, CGROUP_STILL) == 1);

    /* At the gate it stands still, which whoever froze it hears once; a signal lets it look around before it waits on. */
    g_events = 0, g_gates = 0, g_thaw = c;
    uint64_t before = g_now;
    cgroup_gate();
    EXPECT(g_gates == 3 && g_events == 1 && g_now == before + 10000000 && cgroup_ask(c, CGROUP_STILL) == 0);
    g_p[1].t[0].state = THREAD_BLOCKED;
    EXPECT(cgroup_move(&g_p[1].p, b) == 0 && cgroup_ask(b, CGROUP_STILL) == 1);
    cgroup_tell(b, CGROUP_SET_FROZEN, 0);

    /* Nobody is held who has to leave: the process is ending, or another of its threads execs. */
    cgroup_tell(b, CGROUP_SET_FROZEN, 1);
    g_p[1].p.state = PROCESS_EXITING;
    cgroup_gate();
    g_p[1].p.state = PROCESS_RUNNING;
    g_p[1].p.exec_thread = &g_p[1].t[1];
    cgroup_gate();
    /* The one that execs is. Every group that stands still by waiting for something else is told of by the looker, once. */
    g_p[1].p.exec_thread = &g_p[1].t[0];
    g_gates = 0, g_thaw = b;
    cgroup_gate();
    EXPECT(g_gates == 3);
    g_p[1].p.exec_thread = NULL;
    EXPECT(!cgroup_look());
    cgroup_runs(&g_p[1].t[0], true);
    g_events = 0;
    cgroup_tell(a, CGROUP_SET_FROZEN, 1);
    EXPECT(g_events == 0 && cgroup_look() && g_events == 0);
    cgroup_runs(&g_p[1].t[0], false);
    EXPECT(g_events == 0 && !cgroup_look() && g_events == 2 && !cgroup_look() && g_events == 2);   /* a, and b in it */
    cgroup_runs(&g_p[1].t[0], true);                      /* it wakes, and goes to the gate */
    EXPECT(!cgroup_look() && g_events == 2);
    cgroup_tell(a, CGROUP_SET_FROZEN, 0);
    EXPECT(g_events == 4 && !cgroup_look() && g_events == 4 && g_looker != NULL);

    /* The weight of a group changes what the one above gives, also while something runs in it. */
    leave_all(&g_p[1]);
    place(1, b, 0), place(2, a, 0);
    g_me = NULL;
    cgroup_runs(&g_p[1].t[0], true), cgroup_runs(&g_p[2].t[0], true);
    uint32_t even = cgroup_ran(&g_p[2].t[0], fair_weight(0), 1);
    cgroup_tell(b, CGROUP_SET_CPU_WEIGHT, 300);
    uint32_t less = cgroup_ran(&g_p[2].t[0], fair_weight(0), 1);
    EXPECT(near(even, less * 2));
    cgroup_runs(&g_p[1].t[0], false), cgroup_runs(&g_p[2].t[0], false);
    leave_all(&g_p[1]), leave_all(&g_p[2]);

    /* Swap has a limit of its own, and one above it. */
    cgroup_swap_count(b, true), cgroup_swap_count(b, true);
    EXPECT(!cgroup_swap_full(b));
    cgroup_tell(b, CGROUP_SET_SWAP_MAX, 2);
    EXPECT(cgroup_swap_full(b) && !cgroup_swap_full(a));
    cgroup_tell(b, CGROUP_SET_SWAP_MAX, 3), cgroup_tell(a, CGROUP_SET_SWAP_MAX, 1);
    EXPECT(cgroup_swap_full(b) && cgroup_swap_full(a));
    cgroup_swap_count(b, false), cgroup_swap_count(b, false);

    /* A new quota begins a new period, with nothing used. */
    cgroup_tell(c, CGROUP_SET_CPU_QUOTA, 1000000);
    place(1, c, 0);
    (void)cgroup_ran(&g_p[1].t[0], 1024, 9000000);
    cgroup_tell(c, CGROUP_SET_CPU_QUOTA, 2000000);
    before = g_now;
    cgroup_gate();
    EXPECT(g_now == before);
    cgroup_tell(c, CGROUP_SET_CPU_QUOTA, NONE);
    leave_all(&g_p[1]);

    /* A thread on its way out counts what it touches still for its process's group; the last of it for none. */
    place(1, c, 0);
    EXPECT(add_thread(&g_p[1], 1, false) == 0);
    struct page *late_page = &g_frames[0];
    leave_one(&g_p[1], 1);
    g_me = &g_p[1].t[1];
    EXPECT(g_me->cgroup == 0 && cgroup_get_mine() == c && cgroup_page_charge(late_page, false));
    cgroup_put(c);
    EXPECT(cgroup_ask(c, CGROUP_PAGES) == 1);
    cgroup_page_uncharge(late_page);
    leave_all(&g_p[1]);
    EXPECT(cgroup_page_charge(late_page, false) && cgroup_ask(c, CGROUP_PAGES) == 0);

    /* What is asked of a group is not told. */
    cgroup_tell(c, CGROUP_PAGES_PEAK, 5), cgroup_tell(c, 31, 5);

    /* Nothing starts in a group while it is being ended, nor for one that is to end. */
    place(1, c, 0), place(2, c, 0);
    g_newborn = &g_p[4], g_kills = 0;
    cgroup_kill(c);
    EXPECT(g_kills == 2 && g_newborn == NULL && g_p[4].p.cgroup == 0);
    g_me = NULL;
    thread_sleep_ns(1);
    place(1, c, 0);
    start(&g_p[4], 14);
    EXPECT(add_thread(&g_p[4], 0, true) == 0 && g_p[4].p.cgroup == c);
    leave_all(&g_p[4]);
    g_p[1].p.kill_sig = SIGKILL;
    start(&g_p[4], 14);
    EXPECT(add_thread(&g_p[4], 0, true) == -EAGAIN);
    g_p[4].p.pid = 0;
    g_p[1].p.kill_sig = 0;

    /* As many groups in one, and as deep, as it may have; and the last ones are the machine's. */
    cgroup_tell(a, CGROUP_SET_GROUPS_MAX, 2), cgroup_tell(a, CGROUP_SET_DEPTH_MAX, 1);
    EXPECT(cgroup_make(b, "x", 1, 0, &id) == -EAGAIN && cgroup_make(a, "x", 1, 0, &id) == 0);
    EXPECT(cgroup_make(a, "y", 1, 0, &twice) == -EAGAIN && cgroup_ask(a, CGROUP_DESCENDANTS) == 2);
    cgroup_tell(a, CGROUP_SET_DEPTH_MAX, 2);
    EXPECT(cgroup_make(b, "y", 1, 0, &twice) == -EAGAIN && cgroup_remove(id) == 0 && cgroup_make(b, "y", 1, 0, &twice) == 0);
    EXPECT(cgroup_ask(a, CGROUP_DESCENDANTS) == 2 && cgroup_ask(b, CGROUP_DESCENDANTS) == 1 && cgroup_remove(twice) == 0);
    cgroup_put(id), cgroup_put(twice);
    static uint32_t many[4096];
    unsigned had = (unsigned)cgroup_ask(0, CGROUP_DESCENDANTS), made = 0;
    g_me->proc->cgroupns = c;
    for (uint32_t v; made < 4096; many[made++] = v) {
        char name[4] = { 'm', (char)('0' + made / 256), (char)(1 + made % 256), 0 };
        if (name[2] == 0)
            name[2] = 1, name[1] += 64;
        if (cgroup_make(c, name, 3, 0, &v) != 0)
            break;
    }
    EXPECT(made + had == 4096 - 512);
    g_me->proc->cgroupns = 0;
    EXPECT(cgroup_make(c, "z", 1, 0, &many[made]) == 0);
    made++;
    /* One that is removed but still named, as by a page, is a taken one; when nothing names it, it is free. */
    g_me->proc->cgroupns = c;
    EXPECT(cgroup_remove(many[0]) == 0 && cgroup_make(c, "w", 1, 0, &id) == -EAGAIN);
    cgroup_put(many[0]);
    EXPECT(cgroup_make(c, "w", 1, 0, &id) == -EAGAIN);   /* that makes up for the machine's "z" */
    EXPECT(cgroup_remove(many[1]) == 0 && cgroup_make(c, "w", 1, 0, &id) == -EAGAIN);
    cgroup_put(many[1]);
    EXPECT(cgroup_make(c, "w", 1, 0, &id) == 0 && cgroup_remove(id) == 0);
    cgroup_put(id);
    g_me->proc->cgroupns = 0;
    while (made-- > 2) {
        EXPECT(cgroup_remove(many[made]) == 0);
        cgroup_put(many[made]);
    }
    EXPECT(cgroup_get_mine() == c);
    cgroup_put(c);
    leave_all(&g_p[1]);

    /* From a removed group the one above is still where it was, though that is removed too and others are made. */
    uint32_t up_ = group(c, "u"), in_ = group(up_, "i");
    EXPECT(cgroup_remove(in_) == 0 && cgroup_remove(up_) == 0);
    cgroup_put(up_);
    for (unsigned i = 0; i < 4; i++) {
        uint32_t other = group(0, "o");
        EXPECT(other != up_ && cgroup_ask(in_, CGROUP_PARENT) == up_ && cgroup_remove(other) == 0);
        cgroup_put(other);
    }
    cgroup_put(in_);

    /* A frame that was counted for the old group while the record was taken for the new one: it goes to another. */
    uint32_t late = group(c, "l");
    place(1, late, 0);
    leave_all(&g_p[1]);
    EXPECT(cgroup_remove(late) == 0);
    cgroup_put(late);
    g_late = &g_frames[0], g_late_group = late;
    uint32_t next = group(c, "n");
    EXPECT(g_late == NULL && next != late && cgroup_ask(next, CGROUP_PAGES) == 0);
    cgroup_page_uncharge(&g_frames[0]);
    EXPECT(cgroup_remove(next) == 0);
    cgroup_put(next);

    /* A record is used again, that of one that could not be made and that of one with a group in it too. */
    uint32_t most = 0;
    for (unsigned i = 0; i < 300; i++) {
        uint32_t p = group(c, "p"), q = group(p, "q");
        EXPECT(cgroup_make(c, "p", 1, 0, &id) == -EEXIST);
        EXPECT(cgroup_remove(q) == 0 && cgroup_remove(p) == 0);
        cgroup_put(p), cgroup_put(q);
        if (i == 0)
            most = p > q ? p : q;
        EXPECT(p <= most && q <= most + 1);
    }

    /* No deeper than it goes, and then all of it away. */
    uint32_t deep[64], at = c;
    unsigned n = 0;
    int rc = 0;
    while (n < 64 && (rc = cgroup_make(at, "d", 1, 0, &deep[n])) == 0)
        at = deep[n++];
    EXPECT(n < 64 && rc == -EAGAIN);
    while (n-- > 0) {
        EXPECT(cgroup_remove(deep[n]) == 0);
        cgroup_put(deep[n]);
    }
    EXPECT(cgroup_remove(b) == 0 && cgroup_remove(a) == 0 && cgroup_remove(c) == 0);
    cgroup_put(a), cgroup_put(b), cgroup_put(c);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "cgroup_tree", test_tree }, { "cgroup_room", test_room }, { "cgroup_time", test_time },
        { "cgroup_corners", test_corners }, { "cgroup_path", test_path },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
