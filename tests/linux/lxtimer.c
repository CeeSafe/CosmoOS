/*
 * lxtimer.c - timer_create and its family (docs/compat/linux/testing.md):
 * timers with a signal and a value of their own, on the clocks and on CPU
 * time. Freestanding, and passes on Linux too.
 *   value    what a timer's signal carries, by handler, wait and signalfd
 *   counter  the processor's own counter, which a program reads with no call
 *   overrun  expiries that pass while the signal waits
 *   share    three timers on one signal number: each one's arrives
 *   thread   a signal to one thread
 *   read     timer_gettime, timers without a signal, absolute times
 *   cpu      timers and clocks on CPU time
 *   end      timer_delete, fork, exec, what is refused
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_timer_create N(222, 107)
#define NR_timer_settime N(223, 110)
#define NR_timer_gettime N(224, 108)
#define NR_timer_getoverrun N(225, 109)
#define NR_timer_delete N(226, 111)
#define NR_rt_sigtimedwait N(128, 137)
#define NR_clock_getres N(229, 114)
#define NR_getpid N(39, 172)
#define NR_kill N(62, 129)
#define NR_signalfd4 N(289, 74)

enum { E_AGAIN = 11, E_FAULT = 14, E_INVAL = 22, E_OPNOTSUPP = 95 };
enum { REALTIME, MONOTONIC, PROCESS_CPU, THREAD_CPU, MONOTONIC_RAW, BOOTTIME = 7, TAI = 11 };
enum { SIGNAL, NONE, THREAD_ID = 4, SI_TIMER = -2, ABSTIME = 1, USR1 = 10, ALRM = 14, RT = 40 };

struct event {
    uint64_t value;
    int sig, notify, tid, pad[11];
};
struct setting {
    struct lx_timespec every, first;
};
/* A siginfo of a timer: the signal, an errno, SI_TIMER, then the timer's id, its overruns and its value. */
struct info {
    int sig, err, code, pad, id, overrun;
    uint64_t value;
    int rest[24];
};

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxtimer: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static const uint64_t MS = 1000000;

static uint64_t now(long clock)
{
    struct lx_timespec t = { 0, 0 };
    sc2(LX_clock_gettime, clock, &t);
    return (uint64_t)t.tv_sec * 1000 * MS + (uint64_t)t.tv_nsec;
}

static struct lx_timespec span(uint64_t ns)
{
    struct lx_timespec t = { (long)(ns / (1000 * MS)), (long)(ns % (1000 * MS)) };
    return t;
}

static uint64_t ns_of(struct lx_timespec t)
{
    return (uint64_t)t.tv_sec * 1000 * MS + (uint64_t)t.tv_nsec;
}

static void nap(uint64_t ms)
{
    struct lx_timespec t = span(ms * MS);
    while (sc2(LX_nanosleep, &t, &t) == -4)
        ;
}

static int make(long clock, int notify, int sig, uint64_t value, int tid)
{
    struct event e = { .value = value, .sig = sig, .notify = notify, .tid = tid };
    int id = -1;
    long rc = sc3(NR_timer_create, clock, &e, &id);
    return rc == 0 ? id : (int)rc;
}

static long set(int id, uint64_t first, uint64_t every)
{
    struct setting s = { span(every), span(first) };
    return sc4(NR_timer_settime, id, 0, &s, 0);
}

/* The next signal `sig`, blocked, within `ms`: its number, or -EAGAIN. */
static long wait_for(int sig, struct info *i, uint64_t ms)
{
    uint64_t mask = 1ull << (sig - 1);
    struct lx_timespec t = span(ms * MS);
    return sc4(NR_rt_sigtimedwait, &mask, i, &t, 8);
}

static long block(int how, int sig)
{
    uint64_t mask = 1ull << (sig - 1);
    return sc4(LX_rt_sigprocmask, how, &mask, 0, 8);
}

/* The restorer every handler returns through: rt_sigreturn. */
#if defined(__x86_64__)
__asm__(".text\n"
        ".globl lx_restorer\n"
        "lx_restorer:\n"
        "    movl $15, %eax\n"
        "    syscall\n");
#else
__asm__(".text\n"
        ".globl lx_restorer\n"
        "lx_restorer:\n"
        "    mov x8, #139\n"
        "    svc #0\n");
#endif
extern void lx_restorer(void);

static volatile int g_hits, g_code, g_id;
static volatile uint64_t g_value;

static void on_signal(int sig, struct lx_siginfo *raw, void *uc)
{
    const struct info *i = (const struct info *)(const void *)raw;
    (void)uc;
    (void)sig;
    g_code = i->code;
    g_id = i->id;
    g_value = i->value;
    g_hits++;
}

static void value(void)
{
    struct info i = { 0 };
    int id = -1, t, fd;
    uint64_t mask = 1ull << (RT - 1);
    int record[32];

    /* Without an event the signal is SIGALRM, and carries the timer's id. */
    CHECK(sc3(NR_timer_create, MONOTONIC, 0, &id) == 0 && id >= 0);
    CHECK(block(0, ALRM) == 0 && set(id, 5 * MS, 0) == 0);
    CHECK(wait_for(ALRM, &i, 5000) == ALRM && i.sig == ALRM && i.code == SI_TIMER && i.id == id && (int)i.value == id);
    CHECK(wait_for(ALRM, &i, 20) == -E_AGAIN);   /* once */
    CHECK(block(1, ALRM) == 0 && sc1(NR_timer_delete, id) == 0);

    /* To a handler, with a value of the program's. */
    struct lx_sigaction act = { .handler = (uint64_t)(uintptr_t)on_signal, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                .restorer = (uint64_t)(uintptr_t)lx_restorer };
    CHECK(sc4(LX_rt_sigaction, USR1, &act, 0, 8) == 0);
    t = make(MONOTONIC, SIGNAL, USR1, 0x123456789abcdefull, 0);
    CHECK(t >= 0 && set(t, 2 * MS, 0) == 0);
    for (int n = 0; n < 1000 && g_hits == 0; n++)
        nap(5);
    CHECK(g_hits == 1 && g_code == SI_TIMER && g_id == t && g_value == 0x123456789abcdefull);
    CHECK(sc1(NR_timer_delete, t) == 0);

    /* And as a signalfd's record: ssi_tid, ssi_overrun, ssi_int, ssi_ptr. */
    t = make(REALTIME, SIGNAL, RT, 77, 0);
    CHECK(block(0, RT) == 0);
    fd = (int)sc4(NR_signalfd4, -1, &mask, 8, 0);
    CHECK(t >= 0 && fd >= 0 && set(t, 2 * MS, 0) == 0);
    CHECK(sc3(LX_read, fd, record, sizeof(record)) == 128);
    CHECK(record[0] == RT && record[2] == SI_TIMER && record[6] == t && record[8] == 0 && record[11] == 77 && record[12] == 77);
    CHECK(sc1(LX_close, fd) == 0 && sc1(NR_timer_delete, t) == 0);
}

static void overrun(void)
{
    struct info i = { 0 };
    int t = make(MONOTONIC, SIGNAL, RT, 1, 0);
    uint64_t began = now(MONOTONIC);
    CHECK(t >= 0 && set(t, 5 * MS, 5 * MS) == 0);
    nap(60);
    CHECK(wait_for(RT, &i, 0) == RT);
    uint64_t took = now(MONOTONIC) - began;
    /* One signal, and in it every expiry it stands for but the first. */
    CHECK(i.overrun >= 10 && (uint64_t)i.overrun < took / (5 * MS));
    CHECK(wait_for(RT, &i, 5000) == RT);
    nap(20); /* another signal waits, with more than one expiry in it */
    CHECK(set(t, 0, 0) == 0);
    /* Set anew it counts from nothing, and so does what waits still. */
    i.overrun = 0;
    while (wait_for(RT, &i, 0) == RT)
        ;
    CHECK(i.overrun == 0 && sc1(NR_timer_getoverrun, t) == 0);
    /* A very short interval costs no signal per expiry. */
    CHECK(set(t, 1, 100) == 0);
    nap(20);
    CHECK(wait_for(RT, &i, 0) == RT && i.overrun > 1000);
    CHECK(sc1(NR_timer_delete, t) == 0);
    while (wait_for(RT, &i, 0) == RT)
        ;
}

static void share(void)
{
    struct info i = { 0 };
    int t[3], seen = 0;
    for (int n = 0; n < 3; n++) {
        t[n] = make(MONOTONIC, SIGNAL, RT, (uint64_t)n, 0);
        CHECK(t[n] >= 0);
    }
    for (int n = 0; n < 3; n++)
        CHECK(set(t[n], 3 * MS, 0) == 0);
    nap(20);   /* all three are over before the first is taken */
    for (int n = 0; n < 3; n++) {
        CHECK(wait_for(RT, &i, 5000) == RT && i.overrun == 0 && i.value < 3 && i.id == t[i.value]);
        seen |= 1 << i.value;
    }
    CHECK(seen == 7 && wait_for(RT, &i, 100) == -E_AGAIN);
    for (int n = 0; n < 3; n++)
        CHECK(sc1(NR_timer_delete, t[n]) == 0);
}

#define THREAD_FLAGS                                                                                                   \
    (LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_FILES | LX_CLONE_SIGHAND | LX_CLONE_THREAD | LX_CLONE_SYSVSEM |              \
     LX_CLONE_SETTLS | LX_CLONE_PARENT_SETTID | LX_CLONE_CHILD_CLEARTID)
static char g_stack[16384] __attribute__((aligned(16)));
static uint64_t g_tcb[8];
static volatile int g_took, g_spin;

static int waiter(void *arg)
{
    struct info i = { 0 };
    (void)arg;
    g_took = (int)wait_for(RT, &i, 5000) == RT && i.value == 9;
    while (g_spin)
        ;
    return 0;
}

static void thread(void)
{
    struct info i = { 0 };
    int tid = 0;
    int gone = 1;
    volatile int *const running = &gone;   /* the kernel clears it as the thread ends */
    g_spin = 1;
    long c = lx_clone(waiter, g_stack + sizeof(g_stack), 0, THREAD_FLAGS, &tid, &gone, g_tcb);
    CHECK(c > 0 && tid == c);
    if (c <= 0)
        return;
    int t = make(MONOTONIC, THREAD_ID, RT, 9, tid), mine = make(MONOTONIC, THREAD_ID, RT, 8, (int)sc0(LX_gettid));
    CHECK(t >= 0 && mine >= 0 && set(t, 10 * MS, 0) == 0 && set(mine, 10 * MS, 0) == 0);
    CHECK(wait_for(RT, &i, 5000) == RT && i.value == 8);   /* this thread's own, never the other's */
    for (int n = 0; n < 1000 && !g_took; n++)
        nap(5);
    CHECK(g_took == 1);
    /* The other thread computes now: its clock runs, and a timer on it is due soon. */
    unsigned theirs = ((~(unsigned)tid) << 3) | 6, whole = ((~(unsigned)sc0(NR_getpid)) << 3) | 2;
    uint64_t a = now((int)theirs), b = now((int)whole);
    int cpu = make((int)theirs, SIGNAL, RT, 7, 0);
    CHECK(a != 0 && b != 0 && cpu >= 0 && set(cpu, 20 * MS, 0) == 0);
    CHECK(wait_for(RT, &i, 20000) == RT && i.value == 7);
    CHECK(now((int)theirs) - a >= 20 * MS && now((int)whole) - b >= 20 * MS);
    g_spin = 0;
    while (*running)
        nap(1);
    CHECK(sc1(NR_timer_delete, t) == 0 && sc1(NR_timer_delete, mine) == 0 && sc1(NR_timer_delete, cpu) == 0);
    CHECK(make(MONOTONIC, THREAD_ID, RT, 0, tid) == -E_INVAL && make(MONOTONIC, THREAD_ID, RT, 0, 0) == -E_INVAL);
}

static void read_back(void)
{
    struct setting s = { { 1, 1 }, { 1, 1 } }, old;
    struct info i = { 0 };
    int t = make(MONOTONIC, SIGNAL, RT, 0, 0), quiet = make(BOOTTIME, NONE, 0, 0, 0);
    CHECK(t >= 0 && quiet >= 0);
    CHECK(sc2(NR_timer_gettime, t, &s) == 0 && ns_of(s.first) == 0 && ns_of(s.every) == 0);
    CHECK(set(t, 10000 * MS, 7 * MS) == 0 && sc2(NR_timer_gettime, t, &s) == 0);
    CHECK(ns_of(s.first) <= 10000 * MS && ns_of(s.first) > 5000 * MS && ns_of(s.every) == 7 * MS);
    /* A new setting gives the old one back, and 0 disarms. */
    s = (struct setting){ { 0, 0 }, { 0, 0 } };
    CHECK(sc4(NR_timer_settime, t, 0, &s, &old) == 0 && ns_of(old.first) > 5000 * MS && ns_of(old.every) == 7 * MS);
    CHECK(sc2(NR_timer_gettime, t, &s) == 0 && ns_of(s.first) == 0);
    /* No signal, whatever its number says, so no overruns; and the time left runs all the same. */
    static const int numbers[] = { 0, 65, 1000, -1, 0x7fffffff, -0x7fffffff - 1 };
    for (unsigned n = 0; n < sizeof(numbers) / sizeof(numbers[0]); n++) {
        int odd = make(BOOTTIME, NONE, numbers[n], 0, 0);
        CHECK(odd >= 0 && sc1(NR_timer_getoverrun, odd) == 0 && set(odd, 10 * MS, 0) == 0);
        CHECK(sc1(NR_timer_getoverrun, odd) == 0 && sc1(NR_timer_delete, odd) == 0);
    }
    CHECK(set(quiet, 10 * MS, 0) == 0);
    nap(20);
    CHECK(sc2(NR_timer_gettime, quiet, &s) == 0 && ns_of(s.first) == 0);
    CHECK(set(quiet, 10 * MS, 50 * MS) == 0);
    nap(20);
    CHECK(sc2(NR_timer_gettime, quiet, &s) == 0 && ns_of(s.first) > 0 && ns_of(s.first) <= 50 * MS);
    /* Absolute times: one to come, and one long past, which is due at once. */
    uint64_t at = now(REALTIME) + 20 * MS;
    int real = make(REALTIME, SIGNAL, RT, 3, 0);
    s = (struct setting){ { 0, 0 }, span(at) };
    CHECK(real >= 0 && sc4(NR_timer_settime, real, ABSTIME, &s, 0) == 0);
    CHECK(wait_for(RT, &i, 5000) == RT && i.value == 3 && now(REALTIME) >= at);
    s = (struct setting){ { 0, 0 }, { 0, 1 } };
    CHECK(sc4(NR_timer_settime, real, ABSTIME, &s, 0) == 0 && wait_for(RT, &i, 5000) == RT);
    CHECK(sc4(NR_timer_settime, t, ABSTIME, &s, 0) == 0 && wait_for(RT, &i, 5000) == RT && i.id == t);
    CHECK(sc1(NR_timer_delete, t) == 0 && sc1(NR_timer_delete, quiet) == 0 && sc1(NR_timer_delete, real) == 0);
}

static void cpu(void)
{
    struct info i = { 0 };
    struct setting s;
    int p = make(PROCESS_CPU, SIGNAL, RT, 1, 0), t = make(THREAD_CPU, SIGNAL, RT, 2, 0);
    volatile unsigned long work = 0;
    uint64_t began = now(PROCESS_CPU); /* before it is set: a busy host's time between the two is the process's own */
    CHECK(p >= 0 && t >= 0 && set(p, 30 * MS, 0) == 0);
    /* Asleep the time does not pass. */
    CHECK(wait_for(RT, &i, 100) == -E_AGAIN);
    CHECK(sc2(NR_timer_gettime, p, &s) == 0 && ns_of(s.first) > 0 && ns_of(s.first) <= 30 * MS);
    while (wait_for(RT, &i, 0) != RT)
        for (int n = 0; n < 1000; n++)
            work += (unsigned long)n;
    CHECK(i.value == 1 && now(PROCESS_CPU) - began >= 30 * MS);
    began = now(THREAD_CPU);
    CHECK(set(t, 10 * MS, 10 * MS) == 0);
    for (int hits = 0; hits < 3;)
        if (wait_for(RT, &i, 0) == RT)
            hits++;
    CHECK(i.value == 2 && now(THREAD_CPU) - began >= 30 * MS);
    CHECK(sc1(NR_timer_delete, p) == 0 && sc1(NR_timer_delete, t) == 0);
    while (wait_for(RT, &i, 0) == RT)
        ;
    /* The same clocks by the process's and the thread's id; and no others. */
    int pid = (int)sc0(NR_getpid);
    struct lx_timespec at;
    long mine = (int)(((~(unsigned)pid) << 3) | 6);
    uint64_t a = now(THREAD_CPU), b = now(mine), c = now(THREAD_CPU);
    CHECK(a <= b && b <= c && sc2(NR_clock_getres, mine, &at) == 0);
    CHECK(sc2(LX_clock_gettime, (int)(((~0x3ffffffu) << 3) | 2), &at) == -E_INVAL);
    CHECK(sc2(LX_clock_gettime, 99, &at) == -E_INVAL && sc2(LX_clock_gettime, -1, &at) == -E_INVAL);
}

/* Runtimes and databases (Valkey among them) tell the time with it: it moves on, and on ARM64, where another
 * register says how fast, at the rate of the clock. */
static uint64_t counted(void)
{
#if defined(__x86_64__)
    uint32_t low, high;
    __asm__ volatile("lfence; rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
#else
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
#endif
}

static void counter(void)
{
    uint64_t was = counted(), from = now(1);
    for (int i = 0; i < 1000; i++) {
        uint64_t is = counted();
        CHECK(is >= was);
        was = is;
    }
#if defined(__aarch64__)
    uint64_t hz, first = counted();
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    CHECK(hz >= 1000000);
    from = now(1);
    nap(50);
    uint64_t took = now(1) - from, ticks = counted() - first, ns = ticks * 1000 / (hz / 1000000);
    CHECK(ns + 5 * MS > took && ns < took * 2 + 20 * MS);
#else
    nap(5);
    CHECK(counted() > was && now(1) > from);
#endif
}

static void end(void)
{
    struct info i = { 0 };
    struct setting s = { { 0, 0 }, { 0, 1000 * 1000 * 1000 } };
    struct event bad = { .sig = 65 };
    int t = make(MONOTONIC, SIGNAL, RT, 0, 0), id;
    CHECK(sc4(NR_timer_settime, t, 0, &s, 0) == -E_INVAL && sc4(NR_timer_settime, t, 0, 0, 0) == -E_INVAL);
    s.first.tv_nsec = -1;
    CHECK(sc4(NR_timer_settime, t, 0, &s, 0) == -E_INVAL && sc4(NR_timer_settime, t, 0, 8, 0) == -E_FAULT);
    CHECK(sc2(NR_timer_gettime, 12345, &s) == -E_INVAL && sc1(NR_timer_getoverrun, 12345) == -E_INVAL);
    CHECK(sc1(NR_timer_delete, 12345) == -E_INVAL && sc1(NR_timer_delete, -1) == -E_INVAL);
    CHECK(sc3(NR_timer_create, MONOTONIC, &bad, &id) == -E_INVAL && sc3(NR_timer_create, MONOTONIC, 8, &id) == -E_FAULT);
    bad = (struct event){ .sig = RT, .notify = 3 };
    CHECK(sc3(NR_timer_create, MONOTONIC, &bad, &id) == -E_INVAL && sc3(NR_timer_create, MONOTONIC, 0, 8) == -E_FAULT);
    CHECK(sc3(NR_timer_create, MONOTONIC_RAW, 0, &id) == -E_OPNOTSUPP && sc3(NR_timer_create, 99, 0, &id) == -E_INVAL);
    /* A child has none of its parent's. */
    CHECK(set(t, 10000 * MS, 0) == 0);
    long c = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (c == 0)
        sc1(LX_exit_group, sc2(NR_timer_gettime, t, &s) == -E_INVAL && make(MONOTONIC, SIGNAL, RT, 0, 0) >= 0 ? 0 : 1);
    int st = -1;
    CHECK(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0);
    /* One deleted while it runs is gone; ends with several armed, too. */
    for (int n = 0; n < 200; n++) {
        int fast = make(MONOTONIC, SIGNAL, RT, 5, 0);
        CHECK(fast >= 0 && set(fast, 1, 20000) == 0 && sc1(NR_timer_delete, fast) == 0);
    }
    while (wait_for(RT, &i, 0) == RT)
        ;
    CHECK(wait_for(RT, &i, 20) == -E_AGAIN);
    CHECK(set(t, MS, MS) == 0 && set(make(PROCESS_CPU, SIGNAL, RT, 0, 0), MS, MS) == 0);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxtimer", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    static char self[] = "/proc/self/exe", again[] = "again";
    char *args[] = { self, again, 0 }, *env[] = { 0 };
    if (argc > 1) {
        /* After an exec no timer is left, and none of the old ones fires. */
        struct setting s;
        struct info i;
        int left = 0;
        for (int id = 0; id < 8; id++)
            left += sc2(NR_timer_gettime, id, &s) == 0;
        while (wait_for(RT, &i, 0) == RT)
            ;   /* one that was pending stays so */
        CHECK(left == 0 && wait_for(RT, &i, 30) == -E_AGAIN);
        lx_puts(g_failed ? "lxtimer: FAIL\n" : "lxtimer: ok\n");
        return g_failed;
    }
    (void)argv;
    part("value", value);
    part("counter", counter);
    part("overrun", overrun);
    part("share", share);
    part("thread", thread);
    part("read", read_back);
    part("cpu", cpu);
    part("end", end);
    if (!g_failed)
        sc3(LX_execve, self, args, env);
    lx_puts("lxtimer: FAIL\n");
    return 1;
}
