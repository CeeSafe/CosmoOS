/*
 * lxtrace.c - ptrace(2) and process_vm_readv (docs/compat/linux/design.md, "Tracing another program"): a child that asks
 * to be traced and an exec's stop, system calls seen, changed and refused, registers and memory read and written, a
 * breakpoint in code the program may not write, one instruction at a time, a signal shown, changed and dropped, the
 * events of fork, clone, exec and exit, a stranger seized, interrupted and let go, a group's stop, a filter that asks
 * the tracer, and what a tracer's end leaves. Freestanding, and it passes on Linux: what it asserts is Linux's behaviour.
 */
#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#define THIS_ARCH 0xC000003Eu
#define BREAKPOINT 1
#else
#define N(x86, generic) generic
#define THIS_ARCH 0xC00000B7u
#define BREAKPOINT 4
#endif
#define NR_ptrace N(101, 117)
#define NR_process_vm_readv N(310, 270)
#define NR_process_vm_writev N(311, 271)
#define NR_getpid N(39, 172)
#define NR_getppid N(110, 173)
#define NR_kill N(62, 129)
#define NR_tgkill N(234, 131)
#define NR_sched_yield N(24, 124)
#define NR_nanosleep N(35, 101)
#define NR_exit N(60, 93)
#define NR_pipe2 N(293, 59)
#define NR_prctl N(157, 167)
#define NR_seccomp N(317, 277)

enum { TRACEME, PEEK = 2, PEEKUSER, POKE = 5, POKEUSER, CONT, KILL, STEP, ATTACH = 16, DETACH, SYSCALL = 24,
       SETOPTIONS = 0x4200, GETEVENTMSG, GETSIGINFO, SETSIGINFO, GETREGSET, SETREGSET, SEIZE, INTERRUPT, LISTEN,
       SYSCALL_INFO = 0x420e };
enum { E_PERM = 1, E_SRCH = 3, E_CHILD = 10, E_INVAL = 22, E_IO = 5, E_FAULT = 14 };
enum { KILLSIG = 9, USR1 = 10, USR2 = 12, CHLD = 17, CONTSIG = 18, STOPSIG = 19, TSTP = 20, TRAPSIG = 5, NOHANG = 1,
       WALL = 0x40000000 };
enum { SYSGOOD = 1, TRACEFORK = 2, TRACECLONE = 8, TRACEEXEC = 16, TRACEEXIT = 64, TRACESECCOMP = 128,
       EXITKILL = 1 << 20 };
#define STOPPED(sig) ((sig) << 8 | 0x7f)
#define EVENT(e, sig) ((e) << 16 | STOPPED(sig))

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxtrace: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static long pt(long request, long pid, unsigned long addr, unsigned long data)
{
    return sc4(NR_ptrace, request, pid, addr, data);
}

static long fork_(void) { return sc5(LX_clone, CHLD, 0, 0, 0, 0); }

/* The next change of `pid`, as its status; -1 with an error. */
static int next(long pid)
{
    int st = -1;
    long rc = sc4(LX_wait4, pid, &st, WALL, 0);
    return rc == pid ? st : -1;
}

static void nap(long ms)
{
    long ts[2] = { ms / 1000, ms % 1000 * 1000000 };
    sc2(NR_nanosleep, ts, 0);
}

/* The general registers: x86-64's user_regs_struct, AArch64's user_pt_regs. */
struct regs { uint64_t r[34]; };
#if defined(__x86_64__)
enum { R_RESULT = 10, R_ARG0 = 14, R_NR = 15, R_PC = 16, R_SP = 19, R_FS_BASE = 21, R_BYTES = 27 * 8 };
#else
enum { R_RESULT = 0, R_ARG0 = 0, R_NR = 8, R_PC = 32, R_SP = 31, R_BYTES = 34 * 8 };
#endif

static long regs(long pid, struct regs *r, int write)
{
    uint64_t iov[2] = { (uint64_t)(uintptr_t)r, sizeof(*r) };
    long rc = pt(write ? SETREGSET : GETREGSET, pid, 1, (unsigned long)iov);
    return rc ? rc : iov[1] == R_BYTES ? 0 : 1;
}

/* Another number for the call a thread is about to make; ~0 for none. */
static long set_nr(long pid, long nr)
{
#if defined(__x86_64__)
    return pt(POKEUSER, pid, R_NR * 8, (unsigned long)nr);
#else
    int n = (int)nr;
    uint64_t iov[2] = { (uint64_t)(uintptr_t)&n, 4 };
    return pt(SETREGSET, pid, 0x404, (unsigned long)iov);
#endif
}

struct call_info { uint8_t op, pad[3]; uint32_t arch; uint64_t ip, sp, w[7]; };

static volatile long g_word = 0x1122334455667788;
static volatile int g_ran;
static int g_pipe[2];

/* A child that is traced from its first own instruction: it stops itself, and the parent takes that stop. */
static long traced(int (*fn)(void))
{
    long c = fork_();
    if (c == 0) {
        if (pt(TRACEME, 0, 0, 0) != 0)
            lx_exit(99);
        sc2(NR_kill, sc0(NR_getpid), STOPSIG);
        lx_exit(fn());
    }
    CHECK(c > 0 && next(c) == STOPPED(STOPSIG));
    return c;
}

static int ends(long c, int code) { return next(c) == code << 8; }

/* --- calls --- */

static int three_calls(void)
{
    long a = sc1(NR_getppid, 11), b = sc1(NR_getpid, 22), c = sc1(NR_getppid, 33);
    return a == 77 && b > 0 && c == -38 ? 7 : 1;
}

static void calls(void)
{
    long c = traced(three_calls);
    struct call_info i;
    struct regs r;
    CHECK(pt(SETOPTIONS, c, 0, SYSGOOD) == 0 && pt(SETOPTIONS, c, 0, 1u << 30) == -E_INVAL);
    /* The first: seen going in and coming out, its answer changed. */
    CHECK(pt(SYSCALL, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG | 0x80));
    CHECK(pt(SYSCALL_INFO, c, sizeof(i), (unsigned long)&i) == 80 && i.op == 1 && i.arch == THIS_ARCH &&
          i.w[0] == NR_getppid && i.w[1] == 11 && i.ip != 0 && i.sp != 0);
    CHECK(regs(c, &r, 0) == 0 && r.r[R_NR] == NR_getppid && r.r[R_ARG0] == 11 && r.r[R_PC] == i.ip && r.r[R_SP] == i.sp);
    CHECK(pt(SYSCALL, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG | 0x80));
    CHECK(pt(SYSCALL_INFO, c, sizeof(i), (unsigned long)&i) == 33 && i.op == 2 && (long)i.w[0] == sc0(NR_getpid) &&
          (i.w[1] & 0xff) == 0);
    CHECK(regs(c, &r, 0) == 0);
    r.r[R_RESULT] = 77;
    CHECK(regs(c, &r, 1) == 0);
    /* The second goes by unseen. */
    CHECK(pt(SYSCALL, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG | 0x80));
    CHECK(pt(SYSCALL, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG | 0x80));
    /* The third is not made at all. */
    CHECK(pt(SYSCALL, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG | 0x80));
    CHECK(set_nr(c, -1) == 0);
#if !defined(__x86_64__)
    CHECK(regs(c, &r, 0) == 0);   /* x0 is the first argument still, and would be the answer */
    r.r[R_RESULT] = (uint64_t)-38;
    CHECK(regs(c, &r, 1) == 0);
#endif
    CHECK(pt(CONT, c, 0, 0) == 0 && ends(c, 7));
    CHECK(pt(CONT, c, 0, 0) == -E_SRCH && next(c) == -1);
}

/* --- memory --- */

static __attribute__((noinline)) int bump(int x)
{
    __asm__ volatile("" ::: "memory");
    return x + 1;
}

static int uses_word(void)
{
    static char two[8192] __attribute__((aligned(4096)));
    if (g_word != 5)
        return 1;
    *(volatile long *)(void *)(two + 4092) = 9;
    g_ran = bump(1);
    __asm__ volatile("" ::: "memory");
    return g_ran == 2 ? 8 : 2;
}

static int stray(void) { *(volatile int *)8 = 1; return 1; }

static void memory(void)
{
    long c = traced(uses_word), v = 0, w[3] = { 0, 0, 0 };
    struct regs r;
    char info[128];
    unsigned long word = (unsigned long)&g_word, code = (unsigned long)(uintptr_t)bump;
    CHECK(pt(PEEK, c, word, (unsigned long)&v) == 0 && v == 0x1122334455667788);
    CHECK(pt(PEEK, c, word, 8) == -E_FAULT && pt(PEEK, c, 8, (unsigned long)&v) == -E_IO);
    CHECK(pt(POKE, c, word, 5) == 0 && g_word == 0x1122334455667788);
    uint64_t near[2][2] = { { (uint64_t)(uintptr_t)w, 3 }, { (uint64_t)(uintptr_t)w + 3, 21 } };
    uint64_t far[2][2] = { { word, 8 }, { code, 8 } };
    CHECK(sc6(NR_process_vm_readv, c, near, 2, far, 2, 0) == 16 && w[0] == 5 && w[1] == *(long *)code && w[2] == 0);
    CHECK(sc6(NR_process_vm_readv, c, near, 2, far, 2, 1) == -E_INVAL);
    far[1][0] = 8;
    CHECK(sc6(NR_process_vm_readv, c, near, 2, far, 2, 0) == 8);
    far[0][0] = 8;
    CHECK(sc6(NR_process_vm_readv, c, near, 2, far, 2, 0) == -E_FAULT);
    /* A breakpoint in its code, which stays ours alone; then the instruction back, and on. */
    long was = 0, put;
    CHECK(pt(PEEK, c, code, (unsigned long)&was) == 0 && was == *(long *)code);
#if defined(__x86_64__)
    put = (was & ~0xffL) | 0xcc;
#else
    put = (was & ~0xffffffffL) | 0xd4200000;
#endif
    CHECK(pt(POKE, c, code, (unsigned long)put) == 0 && *(long *)code == was);
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG));
    /* Its code tells a debugger a breakpoint from any other SIGTRAP: SI_KERNEL on x86-64, TRAP_BRKPT elsewhere. */
    CHECK(pt(GETSIGINFO, c, 0, (unsigned long)info) == 0 && ((int *)(void *)info)[0] == TRAPSIG &&
          ((int *)(void *)info)[2] == N(0x80, 1));
    CHECK(regs(c, &r, 0) == 0 && r.r[R_PC] == code + N(1, 0));
    r.r[R_PC] = code;
    CHECK(pt(POKE, c, code, (unsigned long)was) == 0 && regs(c, &r, 1) == 0);
    /* One instruction, twice. */
    CHECK(pt(STEP, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG) && regs(c, &r, 0) == 0 && r.r[R_PC] != code);
    uint64_t at = r.r[R_PC];
    CHECK(pt(GETSIGINFO, c, 0, (unsigned long)info) == 0 && ((int *)(void *)info)[2] == 2);   /* TRAP_TRACE */
    CHECK(pt(STEP, c, 0, 0) == 0 && next(c) == STOPPED(TRAPSIG) && regs(c, &r, 0) == 0 && r.r[R_PC] != at);
    CHECK(pt(CONT, c, 0, 0) == 0 && ends(c, 8));
#if defined(__x86_64__)
    /* An FS base that is no address is refused, by either call, and the program goes on with its own: the kernel stopped
     * as it went on with such a one. */
    c = traced(uses_word);
    CHECK(regs(c, &r, 0) == 0);
    r.r[R_FS_BASE] = 1ul << 63;
    CHECK(regs(c, &r, 1) == -E_IO && pt(POKEUSER, c, R_FS_BASE * 8, 1ul << 63) == -E_IO);
    CHECK(pt(CONT, c, 0, 0) == 0 && ends(c, 1));   /* its word is not 5 */
#endif
    /* A stop at a fault is a place like any other to write from. */
    c = traced(stray);
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == STOPPED(11));
    CHECK(pt(POKE, c, code, (unsigned long)put) == 0 && pt(PEEK, c, code, (unsigned long)&v) == 0 && v == put);
    CHECK(pt(CONT, c, 0, 11) == 0 && next(c) == 11);
    far[0][0] = word;
    CHECK(sc6(NR_process_vm_readv, sc0(NR_getpid), near, 1, far, 1, 0) == 3);   /* its own */
    /* What a debugger finds a position-independent program's place from: the vector this one was started with. */
    extern const char _start[];
    static uint64_t vec[128];
    long f = sc4(LX_openat, LX_AT_FDCWD, "/proc/self/auxv", 0, 0), n = sc3(LX_read, f, vec, sizeof(vec)) / 8, entry = 0;
    for (long i = 0; i + 1 < n; i += 2)
        entry += vec[i] == 9 && vec[i + 1] == (uint64_t)(uintptr_t)_start;
    CHECK(f >= 0 && n >= 8 && n % 2 == 0 && vec[n - 2] == 0 && entry == 1 && sc1(LX_close, f) == 0);
}

/* --- signals --- */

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

static volatile int g_got[65], g_from;

static void on_signal(int sig, struct lx_siginfo *info, void *uc)
{
    (void)uc;
    g_got[sig]++;
    g_from = info->u.kill.pid;
}

static void handle(int sig)
{
    struct lx_sigaction act = { .handler = (uint64_t)(uintptr_t)on_signal, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                .restorer = (uint64_t)(uintptr_t)lx_restorer };
    CHECK(sc4(LX_rt_sigaction, sig, &act, 0, 8) == 0);
}

static int signals_itself(void)
{
    char byte = 0;
    handle(USR1);
    handle(USR2);
    long me = sc0(NR_getpid);
    sc2(NR_kill, me, USR1);   /* dropped */
    sc2(NR_kill, me, USR1);   /* made another */
    sc2(NR_kill, me, USR1);   /* let through */
    sc2(NR_kill, me, 28);     /* ignored by default, and shown all the same */
    if (g_got[USR1] != 1 || g_got[USR2] != 1 || g_from != me)
        return 1;
    /* A call that a dropped signal cut short goes on. */
    return sc3(LX_read, g_pipe[0], &byte, 1) == 1 && byte == 'x' ? 9 : 3;
}

static void signals(void)
{
    CHECK(sc2(NR_pipe2, g_pipe, 0) == 0);
    long c = traced(signals_itself);
    int info[32];
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == STOPPED(USR1));
    CHECK(pt(GETSIGINFO, c, 0, (unsigned long)info) == 0 && info[0] == USR1 && info[2] == 0 && info[4] == c);
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == STOPPED(USR1));
    CHECK(pt(CONT, c, 0, USR2) == 0 && next(c) == STOPPED(USR1));
    CHECK(pt(CONT, c, 0, USR1) == 0 && next(c) == STOPPED(28));
    CHECK(pt(CONT, c, 0, 28) == 0);
    nap(50);
    CHECK(sc2(NR_kill, c, USR1) == 0 && next(c) == STOPPED(USR1) && pt(CONT, c, 0, 0) == 0);
    nap(20);
    CHECK(sc3(LX_write, g_pipe[1], "x", 1) == 1);
    CHECK(ends(c, 9));
    sc1(LX_close, g_pipe[0]);
    sc1(LX_close, g_pipe[1]);
}

/* --- events --- */

#define THREAD_FLAGS 0x3d0f00ul   /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */
static char g_stack[8192] __attribute__((aligned(16)));
static char g_tcb[256] __attribute__((aligned(16)));

static int thread_main(void *arg)
{
    (void)arg;
    g_ran = 1;
    return 0;
}

static int makes_things(void)
{
    static char self[] = "/proc/self/exe", again[] = "again";
    char *args[] = { self, again, 0 }, *env[] = { 0 };
    int tid, gone = 1, st = -1;
    long c = fork_();
    if (c == 0)
        lx_exit(3);
    if (sc4(LX_wait4, c, &st, 0, 0) != c || st != 3 << 8)
        return 1;
    if (lx_clone(thread_main, g_stack + sizeof(g_stack), 0, THREAD_FLAGS, &tid, &gone, g_tcb) <= 0)
        return 2;
    while (*(volatile int *)&gone)
        sc0(NR_sched_yield);
    sc3(LX_execve, self, args, env);
    return 4;
}

static void events(void)
{
    long c = traced(makes_things), kid = 0, thread = 0, was = 0;
    CHECK(pt(SETOPTIONS, c, 0, TRACEFORK | TRACECLONE | TRACEEXEC | TRACEEXIT) == 0 && pt(CONT, c, 0, 0) == 0);
    /* The two stops of a fork, its maker's and the new one's, in whichever order. */
    CHECK(next(c) == EVENT(1, TRAPSIG) && pt(GETEVENTMSG, c, 0, (unsigned long)&kid) == 0 && kid > 0 && kid != c);
    CHECK(next(kid) == STOPPED(STOPSIG) && pt(CONT, kid, 0, 0) == 0 && pt(CONT, c, 0, 0) == 0);
    CHECK(next(kid) == EVENT(6, TRAPSIG) && pt(GETEVENTMSG, kid, 0, (unsigned long)&was) == 0 && was == 3 << 8);
    CHECK(pt(CONT, kid, 0, 0) == 0 && next(kid) == 3 << 8);
    int st = next(c);
    CHECK(st == STOPPED(CHLD) && pt(CONT, c, 0, CHLD) == 0);
    CHECK(next(c) == EVENT(3, TRAPSIG) && pt(GETEVENTMSG, c, 0, (unsigned long)&thread) == 0 && thread > 0);
    CHECK(next(thread) == STOPPED(STOPSIG) && pt(CONT, thread, 0, 0) == 0 && pt(CONT, c, 0, 0) == 0);
    CHECK(next(thread) == EVENT(6, TRAPSIG) && pt(CONT, thread, 0, 0) == 0 && next(thread) == 0);
    CHECK(next(c) == EVENT(4, TRAPSIG) && pt(GETEVENTMSG, c, 0, (unsigned long)&was) == 0 && was == c);
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == EVENT(6, TRAPSIG) && pt(CONT, c, 0, 0) == 0 && ends(c, 44));
    /* Without an option an exec is told by a SIGTRAP. */
    c = traced(makes_things);
    CHECK(pt(CONT, c, 0, 0) == 0 && next(c) == STOPPED(CHLD) && pt(CONT, c, 0, 0) == 0);
    CHECK(next(c) == STOPPED(TRAPSIG) && pt(DETACH, c, 0, 0) == 0 && ends(c, 44));
}

/* --- a stranger --- */

static int counts(void)
{
    for (;;) {
        g_ran++;
        sc0(NR_getppid);
    }
}

static void stranger(void)
{
    int st = -1;
    /* One that is found before it has run goes on; only one that is born traced stops there. */
    for (int i = 0; i < 20; i++) {
        long c = fork_();
        if (c == 0)
            counts();
        CHECK(pt(SEIZE, c, 0, 0) == 0);
        nap(2);
        CHECK(sc4(LX_wait4, c, &st, WALL | NOHANG, 0) == 0);
        CHECK(sc2(NR_kill, c, 9) == 0 && next(c) == 9);
    }
    long c = fork_(), v = 0, w = 0;
    if (c == 0)
        counts();
    unsigned long ran = (unsigned long)&g_ran;
    CHECK(pt(PEEK, c, ran, (unsigned long)&v) == -E_SRCH && pt(SEIZE, c, 1, 0) == -E_IO);
    CHECK(pt(SEIZE, c, 0, SYSGOOD) == 0 && pt(SEIZE, c, 0, 0) == -E_PERM && pt(ATTACH, c, 0, 0) == -E_PERM);
    CHECK(pt(ATTACH, sc0(NR_getpid), 0, 0) == -E_PERM && pt(ATTACH, 999999, 0, 0) == -E_SRCH);
    nap(20);
    CHECK(sc4(LX_wait4, c, &st, WALL | NOHANG, 0) == 0 && pt(PEEK, c, ran, (unsigned long)&v) == -E_SRCH);
    CHECK(pt(INTERRUPT, c, 0, 0) == 0 && next(c) == EVENT(128, TRAPSIG));
    CHECK(pt(PEEK, c, ran, (unsigned long)&v) == 0 && (int)v > 0);
    nap(20);
    CHECK(pt(PEEK, c, ran, (unsigned long)&w) == 0 && w == v);   /* it stands still */
    /* A group's stop, listened to; it ends with SIGCONT. */
    CHECK(pt(CONT, c, 0, 0) == 0 && sc2(NR_kill, c, STOPSIG) == 0 && next(c) == STOPPED(STOPSIG));
    CHECK(pt(CONT, c, 0, STOPSIG) == 0 && next(c) == EVENT(128, STOPSIG) && pt(LISTEN, c, 0, 0) == 0);
    CHECK(sc4(LX_wait4, c, &st, WALL | NOHANG, 0) == 0 && sc2(NR_kill, c, CONTSIG) == 0);
    CHECK(next(c) == EVENT(128, TRAPSIG) && pt(CONT, c, 0, 0) == 0);
    CHECK(next(c) == STOPPED(CONTSIG) && pt(CONT, c, 0, CONTSIG) == 0);
    /* Let go, taken again the old way, killed. */
    CHECK(pt(DETACH, c, 0, 0) == -E_SRCH && pt(INTERRUPT, c, 0, 0) == 0 && next(c) == EVENT(128, TRAPSIG));
    CHECK(pt(DETACH, c, 0, 0) == 0 && pt(CONT, c, 0, 0) == -E_SRCH);
    CHECK(pt(ATTACH, c, 0, 0) == 0 && next(c) == STOPPED(STOPSIG) && pt(CONT, c, 0, 0) == 0);
    CHECK(sc2(NR_kill, c, KILLSIG) == 0 && next(c) == KILLSIG && next(c) == -1);
}

/* --- a grandchild, and a tracer that ends --- */

static void orphan(int options, int lives)
{
    /* The one in the middle traces its sibling and ends. */
    long c = fork_();
    int st = -1;
    char byte = 0;
    if (c == 0) {
        sc3(LX_read, g_pipe[0], &byte, 1);
        lx_exit(21);
    }
    long middle = fork_();
    if (middle == 0)
        lx_exit(pt(SEIZE, c, 0, (unsigned long)options) == 0 ? 5 : 6);
    CHECK(ends(middle, 5));
    nap(30);
    if (lives) {
        CHECK(sc4(LX_wait4, c, &st, NOHANG, 0) == 0 && sc3(LX_write, g_pipe[1], "x", 1) == 1 && ends(c, 21));
    } else {
        CHECK(next(c) == KILLSIG);
    }
}

static void tracer_ends(void)
{
    CHECK(sc2(NR_pipe2, g_pipe, 0) == 0);
    orphan(0, 1);
    orphan(EXITKILL, 0);
    /* One that is no child of its tracer's: the tracer hears of its end, and so does its parent. */
    long c = fork_();
    char byte = 0;
    if (c == 0) {
        sc3(LX_read, g_pipe[0], &byte, 1);
        lx_exit(22);
    }
    long tracer = fork_();
    if (tracer == 0) {
        int ok = pt(SEIZE, c, 0, 0) == 0 && sc3(LX_write, g_pipe[1], "x", 1) == 1 && next(c) == 22 << 8 && next(c) == -1;
        lx_exit(ok ? 6 : 7);
    }
    CHECK(ends(tracer, 6) && ends(c, 22));
}

/* --- a filter that asks the tracer --- */

struct insn { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct prog { uint16_t len; const struct insn *insns; };

static int asks_filter(void)
{
    static const struct insn code[] = { { 0x20, 0, 0, 0 }, { 0x15, 0, 1, NR_getppid }, { 0x06, 0, 0, 0x7ff00000u | 42 },
                                        { 0x06, 0, 0, 0x7fff0000u } };
    static const struct prog p = { 4, code };
    sc5(NR_prctl, 38, 1, 0, 0, 0);
    if (sc3(NR_seccomp, 1, 0, &p) != 0)
        return 1;
    return sc0(NR_getppid) == sc0(NR_getpid) ? 10 : 2;
}

static void filter(void)
{
    long c = traced(asks_filter), m = 0;
    struct call_info i;
    CHECK(pt(SETOPTIONS, c, 0, TRACESECCOMP) == 0 && pt(CONT, c, 0, 0) == 0);
    CHECK(next(c) == EVENT(7, TRAPSIG) && pt(GETEVENTMSG, c, 0, (unsigned long)&m) == 0 && m == 42);
    CHECK(pt(SYSCALL_INFO, c, sizeof(i), (unsigned long)&i) >= 84 && i.op == 3 && i.w[0] == NR_getppid);
    CHECK(set_nr(c, NR_getpid) == 0 && pt(CONT, c, 0, 0) == 0 && ends(c, 10));
}

/* --- a stop signal that was blocked when it came --- */

static void late_stop(void)
{
    long c = fork_();
    uint64_t mask = 1ull << (TSTP - 1);
    int st = -1;
    if (c == 0) {
        sc4(LX_rt_sigprocmask, 0, &mask, 0, 8);
        sc2(NR_kill, sc0(NR_getpid), TSTP);
        sc4(LX_rt_sigprocmask, 1, &mask, 0, 8);
        lx_exit(13);
    }
    CHECK(sc4(LX_wait4, c, &st, 2, 0) == c && st == STOPPED(TSTP));
    CHECK(sc2(NR_kill, c, CONTSIG) == 0 && ends(c, 13));
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxtrace", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1)
        return 44;
    part("calls", calls);
    part("memory", memory);
    part("signals", signals);
    part("events", events);
    part("stranger", stranger);
    part("end", tracer_ends);
    part("filter", filter);
    part("late", late_stop);
    lx_puts(g_failed ? "lxtrace: FAIL\n" : "lxtrace: ok\n");
    return g_failed;
}
