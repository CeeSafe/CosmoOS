/*
 * lxspec.c - What a program may ask of the processor's running ahead
 * (docs/kernel/security/speculation.md, "What a program may ask"):
 * prctl(PR_SET_SPECULATION_CTRL), and AArch64's bits for it in PSTATE.
 * Freestanding, and passes on Linux too, but for two things in `bit`:
 * a program starts there with stores kept in order, and what a signal's
 * handler asked for is undone by its return.
 *   ask      the calls' arguments, what each answers, /proc/self/status
 *   change   a thread's wish: taken back, forced, and until exec
 *   heirs    its threads and children have it, its own later wish is its own
 *   exec     the next program keeps it, but for one that was until then
 *   bit      AArch64: the wish is in PSTATE, and a signal leaves it there,
 *            or takes it away for good when its handler asks for that
 * Where the processor offers no switch (QEMU's x86-64, its Cortex-A72),
 * the last four are the refusals: the guard boot's Cortex-A76 has one.
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x, a) (x)
#else
#define N(x, a) (a)
#endif
enum { NR_prctl = N(157, 167), NR_kill = N(62, 129), NR_execve = N(59, 221), NR_getpid = N(39, 172) };
enum { GET = 52, SET = 53, STORE = 0, TARGETS = 1, FIRST_CACHE = 2, PER = 1, ON = 2, OFF = 4, FORCE = 8, NOEXEC = 16 };
enum { INVAL = 22, PERM = 1, NXIO = 6, NODEV = 19, RANGE = 34 };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxspec: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static long get(long which) { return sc5(NR_prctl, GET, which, 0, 0, 0); }
static long set(long which, long to) { return sc5(NR_prctl, SET, which, to, 0, 0); }
static long fork_(void) { return sc5(LX_clone, 17, 0, 0, 0, 0); }
static int ended(long pid)
{
    int st = 0;
    return sc4(LX_wait4, pid, &st, 0, 0) == pid && (st & 0x7f) == 0 ? (st >> 8) & 0xff : -1;
}

/* What follows `name` in /proc/self/status is `want`. */
static int says(const char *name, const char *want)
{
    static char text[4096];
    long fd = sc4(LX_openat, -100, "/proc/self/status", 0, 0), n = 0, got;
    while (fd >= 0 && n < (long)sizeof(text) - 1 && (got = sc3(LX_read, fd, text + n, sizeof(text) - 1 - n)) > 0)
        n += got;
    sc1(LX_close, fd);
    text[n < 0 ? 0 : n] = 0;
    for (long i = 0; text[i]; i++) {
        long k = 0, m = 0;
        while (name[k] && text[i + k] == name[k])
            k++;
        if (name[k] || (i > 0 && text[i - 1] != '\n'))
            continue;
        while (want[m] && text[i + k + m] == want[m])
            m++;
        return want[m] == 0 && text[i + k + m] == '\n';
    }
    return 0;
}

static const char *store_words(long state)
{
    return state == 0 ? "not vulnerable" : state == ON ? "vulnerable" : state == OFF ? "globally mitigated" :
           state == PER + ON ? "thread vulnerable" : state == PER + FORCE ? "thread force mitigated" : "thread mitigated";
}

static void ask(void)
{
    long store = get(STORE), targets = get(TARGETS);
    CHECK(store == 0 || store == ON || store == OFF || store == PER + ON || store == PER + OFF);
    CHECK(targets == -NODEV || targets == 0 || targets == ON || targets == OFF || targets == PER + ON || targets == PER + OFF);
    CHECK(get(3) == -NODEV && get(-1) == -NODEV && set(3, ON) == -NODEV);
    CHECK(sc5(NR_prctl, GET, STORE, 1, 0, 0) == -INVAL && sc5(NR_prctl, GET, STORE, 0, 0, 1) == -INVAL);
    CHECK(sc5(NR_prctl, SET, STORE, OFF, 1, 0) == -INVAL && sc5(NR_prctl, SET, STORE, OFF, 0, 1) == -INVAL);
#if defined(__x86_64__)
    CHECK(targets != -NODEV && get(FIRST_CACHE) == FORCE && set(FIRST_CACHE, ON) == -PERM);
#else
    CHECK(targets == -NODEV && get(FIRST_CACHE) == -NODEV);
#endif
    CHECK(says("Speculation_Store_Bypass:\t", store_words(store)));
    if (targets == -NODEV)
        CHECK(says("SpeculationIndirectBranch:\t", "unsupported"));
    else if (targets == ON)
        CHECK(says("SpeculationIndirectBranch:\t", "always enabled"));
    if (!(store & PER))
        CHECK(set(STORE, OFF) == -NXIO && set(STORE, ON) == -NXIO && get(STORE) == store);
    if (!g_failed)
        lx_part_ok("lxspec", "ask");
}

static int change_in_a_child(void)
{
    CHECK(set(STORE, 0) == -RANGE && set(STORE, 3) == -RANGE && set(STORE, 32) == -RANGE);
    CHECK(set(STORE, ON) == 0 && get(STORE) == PER + ON && says("Speculation_Store_Bypass:\t", "thread vulnerable"));
    CHECK(set(STORE, OFF) == 0 && get(STORE) == PER + OFF && says("Speculation_Store_Bypass:\t", "thread mitigated"));
    CHECK(set(STORE, NOEXEC) == 0 && get(STORE) == PER + NOEXEC && set(STORE, ON) == 0 && get(STORE) == PER + ON);
    CHECK(set(STORE, FORCE) == 0 && get(STORE) == PER + FORCE && set(STORE, ON) == -PERM && set(STORE, NOEXEC) == -PERM);
    CHECK(set(STORE, OFF) == 0 && get(STORE) == PER + FORCE);
    CHECK(says("Speculation_Store_Bypass:\t", "thread force mitigated"));
    return g_failed;
}

static void change(long was)
{
    long id = fork_();
    if (id == 0)
        lx_exit(change_in_a_child());
    CHECK(ended(id) == 0 && get(STORE) == was);     /* a child's wish is not its maker's */
    if (!g_failed)
        lx_part_ok("lxspec", "change");
}

static volatile long g_seen, g_go, g_later;
static char g_stack[16384] __attribute__((aligned(16)));

static int another_thread(void *unused)
{
    (void)unused;
    g_seen = get(STORE);
    while (!g_go)
        sc0(LX_sched_yield);
    g_later = get(STORE);
    return 0;
}

static void heirs(long was)
{
    int32_t gone = 1;
    CHECK(set(STORE, ON) == 0);
    long id = fork_();
    if (id == 0)
        lx_exit(get(STORE) == PER + ON ? 0 : 1);
    CHECK(ended(id) == 0);
    /* VM FS FILES SIGHAND THREAD SYSVSEM CHILD_CLEARTID */
    CHECK(lx_clone(another_thread, g_stack + sizeof(g_stack), 0, 0x250f00ul, 0, &gone, 0) > 0);
    while (!g_seen)
        sc0(LX_sched_yield);
    CHECK(set(STORE, OFF) == 0);
    g_go = 1;
    for (int32_t v; (v = __atomic_load_n(&gone, __ATOMIC_SEQ_CST)) != 0;)
        sc4(LX_futex, &gone, 0, v, 0);
    CHECK(g_seen == PER + ON && g_later == PER + ON && get(STORE) == PER + OFF);
    CHECK(set(STORE, was - PER) == 0);
    if (!g_failed)
        lx_part_ok("lxspec", "heirs");
}

/* The state the next program finds, once a child has asked for `to`. */
static long after_exec(long to)
{
    long id = fork_();
    if (id == 0) {
        const char *argv[] = { "lxspec", "state", 0 }, *envp[] = { 0 };
        set(STORE, to);
        sc3(NR_execve, "/proc/self/exe", argv, envp);
        lx_exit(99);
    }
    return ended(id);
}

static void exec(void)
{
    long plain = after_exec(0);                     /* refused: the wish it had */
    CHECK(plain == get(STORE));
    CHECK(after_exec(ON) == PER + ON && after_exec(OFF) == PER + OFF && after_exec(FORCE) == PER + FORCE);
    CHECK(after_exec(NOEXEC) == plain);
    if (!g_failed)
        lx_part_ok("lxspec", "exec");
}

#if defined(__aarch64__)
#define SSBS (1ull << 12)
#define DIT (1ull << 24)
static volatile uint64_t g_pstate, g_inside;
static int g_dit, g_ssbs_readable;
static long g_ask;     /* what the handler asks for */

__asm__(".text\n"
        ".globl lx_restorer\n"
        "lx_restorer:\n"
        "    mov x8, #139\n"
        "    svc #0\n");
extern void lx_restorer(void);

static uint64_t dit(void)
{
    uint64_t v = 0;
    if (g_dit)
        __asm__ volatile("mrs %0, S3_3_C4_C2_5" : "=r"(v));
    return v;
}

static void handler(int sig, struct lx_siginfo *si, void *uc)
{
    (void)sig;
    (void)si;
    g_pstate = ((struct lx_ucontext_a64 *)uc)->uc_mcontext.pstate;
    g_inside = dit();
    if (g_ask)
        CHECK(set(STORE, g_ask) == 0);
}

/* PSTATE as a signal finds it. */
static uint64_t pstate(void)
{
    g_pstate = ~0ull;
    sc2(NR_kill, sc0(NR_getpid), 10);
    return g_pstate;
}

static uint64_t ssbs(void)
{
    uint64_t v = pstate(), again = pstate(), own = v;
    if (g_ssbs_readable)
        __asm__ volatile("mrs %0, S3_3_C4_C2_6" : "=r"(own));
    CHECK((v & SSBS) == (again & SSBS) && (v & SSBS) == (own & SSBS));
    return v & SSBS;
}

static void bit(int argc, char **argv, long was)
{
    char **p = argv + argc + 1;
    while (*p)
        p++;
    for (const uint64_t *a = (const uint64_t *)(p + 1); a[0]; a += 2)
        if (a[0] == 16)     /* AT_HWCAP */
            g_dit = a[1] >> 24 & 1, g_ssbs_readable = a[1] >> 28 & 1;
    struct lx_sigaction act = { .handler = (uint64_t)(uintptr_t)handler, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                .restorer = (uint64_t)(uintptr_t)lx_restorer };
    CHECK(sc4(LX_rt_sigaction, 10, &act, 0, 8) == 0);
    if (was & PER) {
        CHECK(ssbs() == (was == PER + ON ? SSBS : 0));
        CHECK(set(STORE, ON) == 0 && ssbs() == SSBS);
        long id = fork_();
        if (id == 0)
            lx_exit(ssbs() == SSBS && set(STORE, OFF) == 0 && ssbs() == 0 ? g_failed : 1);
        CHECK(ended(id) == 0 && ssbs() == SSBS);
        CHECK(set(STORE, OFF) == 0 && ssbs() == 0);
        CHECK(set(STORE, ON) == 0 && ssbs() == SSBS);
        g_ask = OFF;            /* asked in a handler: the registers that come back after it have the old bit */
        CHECK((pstate() & SSBS) && get(STORE) == PER + OFF);
        g_ask = 0;
        CHECK(ssbs() == 0);
        lx_puts("lxspec: stores kept in order but for a program that asks\n");   /* the guard boot asks for this line */
    } else {
        CHECK(ssbs() == 0);
    }
    if (g_dit) {    /* the program's word that its instructions' time shall tell nothing: a signal must not end it */
        __asm__ volatile("msr S3_3_C4_C2_5, %0" ::"r"(DIT));
        CHECK(dit() == DIT && (pstate() & DIT) && g_inside == DIT && dit() == DIT);
        long id = fork_();
        if (id == 0)
            lx_exit(dit() == DIT ? 0 : 1);
        CHECK(ended(id) == 0);
        __asm__ volatile("msr S3_3_C4_C2_5, xzr");
        CHECK(!(pstate() & DIT) && dit() == 0);
        if (!g_failed)
            lx_puts("lxspec: a signal leaves DIT as it was\n");
    }
    if (!g_failed)
        lx_part_ok("lxspec", "bit");
}
#endif

int main(int argc, char **argv)
{
    if (argc > 1 && argv[1])
        return (int)get(STORE);
    ask();
    long was = get(STORE);
    if (was & PER) {
        change(was);
        heirs(was);
        exec();
    }
#if defined(__aarch64__)
    bit(argc, argv, was);
#endif
    if (!g_failed)
        lx_puts("lxspec: ok\n");
    return g_failed;
}
