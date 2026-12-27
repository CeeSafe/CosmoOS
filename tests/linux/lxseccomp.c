/*
 * lxseccomp.c - the filters a program puts on its own calls (seccomp(2),
 * prctl; docs/compat/linux/design.md, "Filters a program puts on itself"):
 * a refusal with an error of the filter's choosing, the arguments a filter
 * sees, SIGSYS with the call in it, a filter that ends the process or one
 * thread, a child's and a new thread's filters, TSYNC, the strict mode, and
 * what an exec keeps. Freestanding, and it passes on Linux: what it asserts
 * is Linux's behaviour.
 */
#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#define THIS_ARCH 0xC000003Eu
#else
#define N(x86, generic) generic
#define THIS_ARCH 0xC00000B7u
#endif
#define NR_seccomp N(317, 277)
#define NR_prctl N(157, 167)
#define NR_getppid N(110, 173)
#define NR_getpid N(39, 172)
#define NR_getuid N(102, 174)
#define NR_getgid N(104, 176)
#define NR_exit N(60, 93)
#define NR_sched_yield N(24, 124)
#define NONE 1000   /* a number nobody has */

enum { E_SRCH = 3, E_ACCES = 13, E_FAULT = 14, E_INVAL = 22, E_NOSYS = 38, E_OPNOTSUPP = 95 };
enum { SIGKILL_ = 9, SIGSYS_ = 31, PR_NO_NEW_PRIVS = 38, PR_GET = 21, PR_SET = 22, FILTER = 1, TSYNC = 1, TSYNC_ESRCH = 16 };
#define ALLOW 0x7fff0000u
#define ERRNO 0x00050000u
#define TRAP 0x00030000u
#define TRACE 0x7ff00000u
#define KILL_PROCESS 0x80000000u
#define KILL_THREAD 0u

struct insn { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct prog { uint16_t len; const struct insn *insns; };
#define LD(at) { 0x20, 0, 0, at }
#define SAME(k, t, f) { 0x15, t, f, k }
#define RET(k) { 0x06, 0, 0, k }
#define PROG(a) { sizeof(a) / sizeof((a)[0]), a }

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxseccomp: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static long filter(const struct prog *p, unsigned flags) { return sc3(NR_seccomp, FILTER, flags, p); }

/* `fn` in a child: its wait status. A filter is for good, so each part has a process of its own. */
static int apart(int (*fn)(void))
{
    long c = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (c == 0)
        lx_exit(fn());
    int st = -1;
    return c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c ? st : -1;
}

/* getppid refused with EACCES; getuid with a first argument of 7 in its high half with 9; the rest goes ahead. */
static const struct insn some[] = { LD(4), SAME(THIS_ARCH, 1, 0), RET(KILL_PROCESS), LD(0), SAME(NR_getppid, 0, 1),
                                    RET(ERRNO | E_ACCES), SAME(NR_getuid, 0, 3), LD(20), SAME(7, 0, 1), RET(ERRNO | 9),
                                    RET(ALLOW) };
static const struct prog g_some = PROG(some);

static int refuse(void)
{
    static const struct insn endless[] = { LD(0) };
    static const struct prog wrong = PROG(endless), nothing = { 0, some };
    uint32_t action = ERRNO, unknown = 0x12340000u;
    CHECK(sc2(NR_prctl, PR_GET, 0) == 0);
    CHECK(sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
    CHECK(filter(&wrong, 0) == -E_INVAL && filter(&nothing, 0) == -E_INVAL && filter(0, 0) == -E_FAULT);
    CHECK(filter(&g_some, 0x8000) == -E_INVAL && sc3(NR_seccomp, 99, 0, 0) == -E_INVAL);
    CHECK(sc3(NR_seccomp, 2, 0, &action) == 0 && sc3(NR_seccomp, 2, 0, &unknown) == -E_OPNOTSUPP);
    CHECK(sc0(NR_getppid) > 0 && sc2(NR_prctl, PR_GET, 0) == 0);
    CHECK(filter(&g_some, 0) == 0 && sc2(NR_prctl, PR_GET, 0) == 2);
    CHECK(sc0(NR_getppid) == -E_ACCES && sc0(NR_getpid) > 0);
    CHECK(sc1(NR_getuid, 7) >= 0 && sc1(NR_getuid, 7L << 32) == -9 && sc1(NR_getuid, 8L << 32) >= 0);
    /* Another one: both are asked, and the stricter answer counts. */
    static const struct insn more[] = { LD(0), SAME(NR_getppid, 1, 0), SAME(NONE, 1, 0), RET(ALLOW), RET(TRACE) };
    static const struct prog again = PROG(more);
    CHECK(sc0(NONE) == -E_NOSYS && sc3(NR_prctl, PR_SET, 2, &again) == 0);
    CHECK(sc0(NR_getppid) == -E_ACCES && sc0(NONE) == -E_NOSYS && sc3(NR_seccomp, 0, 0, 0) == -E_INVAL);
    /* A child has them too. */
    long c = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (c == 0)
        lx_exit(sc0(NR_getppid) == -E_ACCES ? 5 : 6);
    int st = -1;
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 5 << 8);
    return g_failed;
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

struct sys { int sig, error, code, pad; uint64_t addr; int nr; unsigned arch; };
static volatile int g_hits;
static struct sys g_seen;

static void on_sys(int sig, struct lx_siginfo *raw, void *uc)
{
    (void)sig;
    (void)uc;
    g_seen = *(const struct sys *)(const void *)raw;
    g_hits++;
}

static const struct insn traps[] = { LD(0), SAME(NR_getppid, 1, 0), SAME(NONE, 0, 1), RET(TRAP | 55), RET(ALLOW) };
static const struct prog g_traps = PROG(traps);

static int trap(void)
{
    struct lx_sigaction act = { .handler = (uint64_t)(uintptr_t)on_sys, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                .restorer = (uint64_t)(uintptr_t)lx_restorer };
    CHECK(sc4(LX_rt_sigaction, SIGSYS_, &act, 0, 8) == 0);
    CHECK(sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && filter(&g_traps, 0) == 0);
    /* The call is not made: what is where its answer would be is what was there before it. */
    CHECK(sc1(NR_getppid, 77) == N(NR_getppid, 77) && g_hits == 1);
    CHECK(g_seen.sig == SIGSYS_ && g_seen.code == 1 && g_seen.error == 55 && g_seen.nr == NR_getppid &&
          g_seen.arch == THIS_ARCH && g_seen.addr != 0);
    CHECK(sc1(NONE, 78) == N(NONE, 78) && g_hits == 2 && g_seen.nr == NONE);
    CHECK(sc0(NR_getpid) > 0 && g_hits == 2);
    return g_failed;
}

static int untaken(void)   /* no handler: SIGSYS ends it */
{
    sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0);
    filter(&g_traps, 0);
    sc0(NR_getppid);
    return 1;
}

static int blocked(void)   /* a handler that cannot run does not save it */
{
    struct lx_sigaction act = { .handler = (uint64_t)(uintptr_t)on_sys, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                .restorer = (uint64_t)(uintptr_t)lx_restorer };
    uint64_t mask = 1ull << (SIGSYS_ - 1);
    sc4(LX_rt_sigaction, SIGSYS_, &act, 0, 8);
    sc4(LX_rt_sigprocmask, 0, &mask, 0, 8);
    return untaken();
}

static int killed(void)
{
    static const struct insn code[] = { LD(0), SAME(NR_getppid, 0, 1), RET(KILL_PROCESS), RET(ALLOW) };
    static const struct prog p = PROG(code);
    sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0);
    filter(&p, 0);
    sc0(NR_getppid);
    return 1;
}

static int strict(void)
{
    if (sc2(NR_prctl, PR_SET, 1) != 0)
        return 1;
    sc3(LX_write, 1, "", 0);
    sc0(NR_getpid);
    return 1;
}

static int strict_leaves(void)
{
    sc2(NR_prctl, PR_SET, 1);
    for (;;)
        sc1(NR_exit, 3);
}

/* Threads: one with the filters it was born with, one that TSYNC gives them, one whose own stand in the way, and one
 * that ends by itself while the process goes on. */
#define THREAD_FLAGS 0x3d0f00ul   /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */
static char g_stack[3][8192] __attribute__((aligned(16)));
static char g_tcb[3][256] __attribute__((aligned(16)));
static volatile int g_go, g_said[3];
static int g_gone[3];

static void nap(void) { sc0(NR_sched_yield); }

static int asks(void *arg)
{
    int i = (int)(long)arg;
    while (!g_go)
        nap();
    g_said[i] = (int)sc0(NR_getppid);
    return 0;
}

static int own(void *arg)
{
    static const struct insn code[] = { RET(ALLOW) };
    static const struct prog p = PROG(code);
    (void)arg;
    g_said[1] = filter(&p, 0) == 0 ? 1 : 2;
    while (!g_go)
        nap();
    return 0;
}

static int ends(void *arg)
{
    static const struct insn code[] = { LD(0), SAME(NR_getgid, 0, 1), RET(KILL_THREAD), RET(ALLOW) };
    static const struct prog p = PROG(code);
    (void)arg;
    filter(&p, 0);
    sc0(NR_getgid);
    g_said[2] = 1;
    return 0;
}

static long start(int i, lx_thread_fn fn)
{
    int tid = 0;
    g_gone[i] = 1;
    long c = lx_clone(fn, g_stack[i] + sizeof(g_stack[i]), (void *)(long)i, THREAD_FLAGS, &tid, &g_gone[i], g_tcb[i]);
    CHECK(c > 0);
    return c;
}

static void gone(int i)
{
    while (*(volatile int *)&g_gone[i] != 0)
        nap();
}

static int threads(void)
{
    CHECK(sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
    start(0, asks);
    CHECK(filter(&g_some, TSYNC) == 0);
    start(1, asks);
    g_go = 1;
    gone(0);
    gone(1);
    CHECK(g_said[0] == -E_ACCES && g_said[1] == -E_ACCES);
    g_go = 0;
    g_said[1] = 0;
    long c = start(1, own);
    while (g_said[1] == 0)
        nap();
    CHECK(g_said[1] == 1 && filter(&g_some, TSYNC) == c && filter(&g_some, TSYNC | TSYNC_ESRCH) == -E_SRCH);
    g_go = 1;
    gone(1);
    CHECK(filter(&g_some, TSYNC) == 0);
    start(2, ends);
    gone(2);
    CHECK(g_said[2] == 0 && sc0(NR_getgid) >= 0);
    return g_failed;
}

/* What thread `tid`'s status says of its filters: '2' for some, '0' for none. */
static char mode_of(long tid)
{
    static const char dir[] = "/proc/self/task/", file[] = "/status", key[] = "\nSeccomp:\t";
    static char text[4096];
    char path[64], digits[12];
    int n = 0, k = 0, at = 0;
    for (; dir[at]; at++)
        path[at] = dir[at];
    do
        digits[n++] = (char)('0' + tid % 10);
    while ((tid /= 10) != 0);
    while (n > 0)
        path[at++] = digits[--n];
    for (; k < (int)sizeof(file); k++)
        path[at + k] = file[k];
    long fd = sc4(LX_openat, LX_AT_FDCWD, path, 0, 0), all = 0, got;
    while ((got = sc3(LX_read, fd, text + all, sizeof(text) - 1 - (unsigned long)all)) > 0)
        all += got;
    sc1(LX_close, fd);
    for (at = 0; at < all; at++) {
        for (k = 0; key[k] && text[at + k] == key[k]; k++)
            ;
        if (key[k] == 0)
            return text[at + k];
    }
    return '?';
}

static int each(void)   /* one thread with a filter and one without: each status is its own */
{
    CHECK(sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
    long c = start(1, own);
    while (g_said[1] == 0)
        nap();
    CHECK(g_said[1] == 1 && mode_of(c) == '2' && mode_of(sc0(NR_getpid)) == '0');
    g_go = 1;
    gone(1);
    return g_failed;
}

static int exec(void)
{
    static char self[] = "/proc/self/exe", again[] = "again";
    char *args[] = { self, again, 0 }, *env[] = { 0 };
    CHECK(sc5(NR_prctl, PR_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && filter(&g_some, 0) == 0);
    sc3(LX_execve, self, args, env);
    return 1;
}

static void part(const char *name, int ok)
{
    if (ok)
        lx_part_ok("lxseccomp", name);
    else
        g_failed = 1;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1)
        return sc0(NR_getppid) == -E_ACCES && sc2(NR_prctl, PR_GET, 0) == 2 ? 4 : 1;
    part("refuse", apart(refuse) == 0);
    part("trap", apart(trap) == 0 && (apart(untaken) & 0x7f) == SIGSYS_ && (apart(blocked) & 0x7f) == SIGSYS_);
    part("kill", (apart(killed) & 0x7f) == SIGSYS_);
    part("strict", (apart(strict) & 0x7f) == SIGKILL_ && apart(strict_leaves) == 3 << 8);
    part("threads", apart(threads) == 0);
    part("each", apart(each) == 0);
    part("exec", apart(exec) == 4 << 8);
    lx_puts(g_failed ? "lxseccomp: FAIL\n" : "lxseccomp: ok\n");
    return g_failed;
}
