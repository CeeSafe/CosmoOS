/*
 * test_domain.c - Process domains (kernel/process/domain.c, generated from CeeSafe) on the host: a tree of domains,
 * some with numbers of their own, that grows and shrinks at random with processes starting and ending in it, against
 * the same tree kept plainly here: a parent's index, and each process's list of what every domain above it calls it.
 * The process table, and the time that the end of a domain waits, are this file's.
 */

#include "harness.h"

#include <kernel/domain_types.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/process.h>
#include <kernel/signal.h>

int printf(const char *fmt, ...);
void *malloc(size_t n);
void free(void *p);

#define DOMAINS 4000u
#define PROCS 24u

static long g_live;
void *kmalloc(size_t size, unsigned flags)
{
    void *p = malloc(size);
    for (size_t i = 0; i < size; i++)
        ((uint8_t *)p)[i] = (flags & KMEM_ZERO) ? 0 : 0xa5;
    g_live++;
    return p;
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t pick(uint32_t n)
{
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return (uint32_t)((g_rng >> 16) % n);
}

/* The reference. Domain 0 is the machine's. A process holds its domain; `hold` counts this test's own references. */
struct plain { uint32_t id, parent, depth, first, init, hold; bool numbered, ended; };
static struct plain g_d[DOMAINS];
static uint32_t g_n = 1;
static struct process g_p[PROCS], *g_me;
static uint32_t g_at[PROCS]; /* a process's domain, by index */
static uint32_t g_next = 100, g_gone, g_waits, g_stubborn;

struct process *process_current(void) { return g_me; }
void kobject_put(struct kobject *obj) { (void)obj; }
void cgroup_left(struct process *p) { (void)p; }
void shm_namespace_gone(uint32_t ns) { g_gone = ns; }
struct process *process_lookup(pid_t pid)
{
    for (uint32_t i = 0; i < PROCS; i++)
        if (g_p[i].pid == pid && pid != 0)
            return &g_p[i];
    return NULL;
}
static bool within(uint32_t d, uint32_t top)
{
    while (d != top && d != 0)
        d = g_d[d].parent;
    return d == top;
}
static uint32_t index_of(uint32_t id)
{
    uint32_t i = 0;
    while (g_d[i].id != id)
        i++;
    return i;
}
struct process *process_set_next(bool (*in)(const struct process *p, uint32_t id), uint32_t domain, pid_t after)
{
    struct process *best = NULL;
    for (uint32_t i = 0; i < PROCS; i++)
        if (g_p[i].pid > after && g_p[i].pid != 0 && in(&g_p[i], domain) && (best == NULL || g_p[i].pid < best->pid))
            best = &g_p[i];
    return best;
}
static void leave(uint32_t i)
{
    domain_put(g_p[i].domain);
    g_p[i].pid = 0;
}
void process_kill(struct process *p, int sig)
{
    EXPECT(sig == 9 && p != g_me);
    if (g_stubborn && pick(3))
        g_stubborn--; /* it is on its way */
    else
        leave((uint32_t)(p - g_p));
}
int process_wait_child(int pid, unsigned flags, uint32_t who[2], int *status, struct cputime_pair *usage)
{
    (void)pid, (void)flags, (void)who, (void)status, (void)usage;
    return -ECHILD;
}
void thread_sleep_ns(uint64_t ns) { g_waits += ns != 0; }

/* The nearest domain at or above `d` with numbers of its own; 0 the machine. */
static uint32_t numbering(uint32_t d)
{
    while (d != 0 && !g_d[d].numbered)
        d = g_d[d].parent;
    return d;
}
static uint32_t called(uint32_t d, uint32_t pid)
{
    uint32_t n = numbering(d);
    return n == 0 ? pid : g_d[n].init == 0 ? pid : pid >= g_d[n].first ? pid - g_d[n].first + 1 : 0;
}

static void compare(void)
{
    for (uint32_t k = 0; k < PROCS; k++) {
        uint32_t i = pick(PROCS), d = pick(3) ? g_at[i] : pick(g_n), v = pick(g_n);
        if (g_p[i].pid == 0 || (v != 0 && g_d[v].hold == 0))
            continue;
        d = g_at[i];
        EXPECT(domain_sees(g_d[v].id, g_d[d].id) == within(d, v));
        EXPECT(process_number_in(g_d[v].id, &g_p[i]) == (within(d, v) ? called(v, g_p[i].pid) : 0));
        EXPECT(domain_number(g_d[v].id, 0x20000007u) == 0x20000007u && domain_pid(g_d[v].id, 0) == 0);
        if (called(v, g_p[i].pid) != 0)
            EXPECT(domain_pid(g_d[v].id, called(v, g_p[i].pid)) == g_p[i].pid);
        EXPECT(domain_init(g_d[d].id) == g_d[numbering(d)].init);
        /* The first process of a domain with numbers is 1 to all its members, and no signal of theirs ends it. */
        uint32_t n = numbering(d);
        g_me = &g_p[i];
        EXPECT(pid_own(g_p[i].pid) == called(d, g_p[i].pid) && pid_meant(pid_own(g_p[i].pid)) == g_p[i].pid);
        struct process *first = n ? process_lookup(g_d[n].init) : NULL;
        if (first != NULL) {
            uint32_t f = (uint32_t)(first - g_p);
            EXPECT(pid_own(first->pid) == 1);
            enum signal_source by = (enum signal_source)pick(3);
            struct signal_info from = { .sig = 9, .source = by, .sender_pid = process_number_in(first->domain, g_me) };
            EXPECT(f == i || g_p[f].domain == g_d[n].id);
            EXPECT(domain_spares(first, &from) == (by != SIGSRC_FAULT));
            from.sender_pid = 0; /* from outside */
            EXPECT(!domain_spares(first, &from) && !domain_spares(first, NULL));
            from.sender_pid = 1;
            EXPECT(first == g_me || !domain_spares(g_me, &from));
        }
        EXPECT(pid_shown(g_p[k].pid) == (g_p[k].pid && within(g_at[k], d) ? called(d, g_p[k].pid)
                                         : g_p[k].pid ? 0 : pid_shown(0)));
        g_me = NULL;
    }
    EXPECT(domain_current() == 0 && pid_shown(77) == 77);
}

static void test_tree(void)
{
    g_d[0].hold = 1;
    uint32_t ended = 0, refused = 0, withdrawn = 0;
    for (uint32_t round = 0; round < 60000; round++) {
        uint32_t i = pick(PROCS), d = pick(2) ? pick(g_n) : g_n - 1 - pick(g_n < 20 ? g_n : 20);
        switch (pick(5)) {
        case 0:
            d = g_p[i].pid ? g_at[i] : 0; /* a process starts one, inside its own */
            if (g_n < DOMAINS && (d == 0 ? pick(8) == 0 : g_d[d].hold != 0)) {
                struct plain x = { .parent = d, .depth = g_d[d].depth + 1, .numbered = pick(2) != 0, .hold = 1 };
                int rc = domain_alloc(g_d[d].id, x.numbered, &x.id);
                EXPECT(rc == (x.depth > 32 ? -ENOSPC : 0));
                if (rc == 0)
                    g_d[g_n++] = x;
            }
            break;
        case 1:
        case 2:
            if (g_p[i].pid == 0 && (d == 0 || g_d[d].hold)) {
                bool may = true;
                for (uint32_t up = d; up != 0; up = g_d[up].parent)
                    may = may && !(g_d[up].numbered && g_d[up].ended);
                /* As process_publish does: nothing starts below a domain with numbers that has no init yet. */
                uint32_t n = numbering(d);
                if (g_d[n].init == 0 && n != 0 && n != d)
                    break;
                g_next += 1 + pick(3);
                int rc = domain_enter(g_d[d].id, g_next);
                EXPECT(rc == (may ? 0 : -ENOMEM));
                refused += rc != 0;
                if (rc)
                    break;
                if (pick(6) == 0) { /* it never ran: the next one may be the first */
                    domain_withdraw(g_d[d].id, g_next);
                    withdrawn += g_d[d].numbered && g_d[d].init == 0;
                    break;
                }
                g_p[i].pid = g_next;
                g_p[i].domain = domain_get(g_d[d].id);
                g_at[i] = d;
                if (g_d[d].numbered && g_d[d].init == 0)
                    g_d[d].init = g_d[d].first = g_next;
            }
            break;
        case 3:
            if (g_p[i].pid != 0) {
                bool init = g_d[g_at[i]].numbered && g_d[g_at[i]].init == g_p[i].pid;
                g_me = &g_p[i];
                g_stubborn = pick(4);
                domain_end(&g_p[i]);
                g_me = NULL;
                for (uint32_t k = 0; init && k < PROCS; k++)
                    EXPECT(k == i || g_p[k].pid == 0 || !within(g_at[k], g_at[i])); /* all that was in it is gone */
                g_d[g_at[i]].ended |= init;
                ended += init;
                leave(i);
            }
            break;
        default:
            if (d != 0 && g_d[d].hold && pick(3) == 0) {
                g_d[d].hold = 0;
                domain_put(g_d[d].id);
            }
        }
        if (round % 8 == 0)
            compare();
    }
    printf("%u inits ended, %u starts refused, %u waits, %u domains\n", ended, refused, g_waits, g_n);
    EXPECT(withdrawn > 20 && ended > 100 && refused > 20 && g_waits > 20 && g_n > 300);
    for (uint32_t i = 0; i < PROCS; i++)
        if (g_p[i].pid)
            leave(i);
    for (uint32_t d = 1; d < g_n; d++)
        if (g_d[d].hold)
            domain_put(g_d[d].id);
    EXPECT(g_live == 0 && g_gone != 0);
}

int main(void)
{
    static const struct host_test tests[] = { { "domain_tree", test_tree } };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
