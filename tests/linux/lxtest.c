/*
 * lxtest - Exercise the Linux personality through the raw Linux ABI
 * (docs/compat/linux/testing.md). Freestanding: no libc, no CosmoOS
 * note, so the kernel runs it as a Linux program. Prints
 * "LINUXTEST: PASS" or "LINUXTEST: FAIL <what>" and exits 0 or 1.
 */

#include "lxabi.h"

static int g_failures;

static void put_num(long v)
{
    char buf[24];
    int i = sizeof(buf);
    int neg = v < 0;
    unsigned long u = neg ? (unsigned long)(-(v + 1)) + 1 : (unsigned long)v;
    buf[--i] = '\0';
    do {
        buf[--i] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (neg)
        buf[--i] = '-';
    lx_puts(buf + i);
}

static void check(int cond, const char *what, long value)
{
    if (cond)
        return;
    g_failures++;
    lx_puts("LINUXTEST: FAIL ");
    lx_puts(what);
    lx_puts(" (");
    put_num(value);
    lx_puts(")\n");
}
#define CHECK(c) check((c), #c, 0)
#define CHECKV(c, v) check((c), #c, (long)(v))

/* --- CPU time (kernel/process/cputime.c) --- */
static uint64_t ts_ns(const struct lx_timespec *t)
{
    return (uint64_t)t->tv_sec * 1000000000ull + (uint64_t)t->tv_nsec;
}

static uint64_t tv_ns(const struct lx_timeval *t)
{
    return (uint64_t)t->tv_sec * 1000000000ull + (uint64_t)t->tv_usec * 1000ull;
}

static uint64_t clock_ns(int clk)
{
    struct lx_timespec t = { 0, 0 };
    lx_syscall6(LX_clock_gettime, clk, (long)&t, 0, 0, 0, 0);
    return ts_ns(&t);
}

/* Burns CPU in user mode until the process's CPU-time clock has advanced
 * by `ns`, or until `pending` (a signal mask) is all pending; at most 10 s
 * of wall time either way. Mostly a plain loop, with a system call only
 * every so often, so nearly all of it is user time. */
static void spin_cpu(uint64_t ns, uint64_t pending)
{
    uint64_t c0 = clock_ns(LX_CLOCK_PROCESS_CPUTIME_ID), m0 = clock_ns(LX_CLOCK_MONOTONIC);
    for (;;) {
        for (volatile unsigned i = 0; i < 200000; i++) {
        }
        if (pending != 0) {
            uint64_t p = 0;
            lx_syscall6(LX_rt_sigpending, (long)&p, 8, 0, 0, 0, 0);
            if ((p & pending) == pending)
                return;
        } else if (clock_ns(LX_CLOCK_PROCESS_CPUTIME_ID) - c0 >= ns) {
            return;
        }
        if (clock_ns(LX_CLOCK_MONOTONIC) - m0 > 10000000000ull)
            return;
    }
}

static int memeq(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}

/* select's fd_set as 16 words of 64 bits (LX_FD_SETSIZE 1024). */
static void lx_fdzero(uint64_t *set)
{
    for (int i = 0; i < 16; i++)
        set[i] = 0;
}
static void lx_fdset(uint64_t *set, long fd) { set[fd / 64] |= 1ull << (fd % 64); }
static int lx_fdisset(const uint64_t *set, long fd) { return (set[fd / 64] >> (fd % 64)) & 1u; }

/* An ARP request for the gateway of pool subnet k (10.0.(3+k).1), the shape
 * the kernel's tap test injects; the tap's stack answers its own. */
static void lx_arp_request(uint8_t *req, unsigned k)
{
    static const uint8_t guest_mac[6] = { 0x52, 0x54, 0x00, 0x00, 0x00, 0x01 };
    for (int i = 0; i < 42; i++)
        req[i] = 0;
    for (int i = 0; i < 6; i++)
        req[i] = 0xff;
    for (int i = 0; i < 6; i++)
        req[6 + i] = guest_mac[i];
    req[12] = 0x08; req[13] = 0x06;
    req[15] = 1;
    req[16] = 0x08;
    req[18] = 6; req[19] = 4;
    req[21] = 1;
    for (int i = 0; i < 6; i++)
        req[22 + i] = guest_mac[i];
    req[28] = 10; req[29] = 0; req[30] = (uint8_t)(3 + k); req[31] = 15;   /* spa */
    req[38] = 10; req[39] = 0; req[40] = (uint8_t)(3 + k); req[41] = 1;    /* tpa */
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* The thread pointer: %fs:0 reads the word at the FS base. */
/* The thread pointer as user code sees it: x86-64 reads through the FS
 * base (the word the TCB starts with), AArch64 reads the register. */
#if defined(__x86_64__)
static unsigned long read_fs0(void)
{
    unsigned long v;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(v));
    return v;
}
static int tls_is(const uint64_t *tcb) { return read_fs0() == tcb[0]; }
#else
static unsigned long read_tpidr(void)
{
    unsigned long v;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(v));
    return v;
}
static void write_tpidr(unsigned long v)
{
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(v) : "memory");
}
static int tls_is(const uint64_t *tcb) { return read_tpidr() == (unsigned long)(uintptr_t)tcb; }
#endif

/* --- signals (milestone 10) --- */
static struct {
    volatile int count, sig, code, pid, ss_flags, ss_now, fpstate_ok;
    volatile unsigned long addr, sp, blocked;
} g_sig;

#if !defined(__x86_64__)
static void lx_clobber_v0(void);
#endif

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

static void sig_handler(int sig, struct lx_siginfo *si, void *ucv)
{
#if defined(__x86_64__)
    struct lx_ucontext_x86 *uc = ucv;
#else
    struct lx_ucontext_a64 *uc = ucv;
#endif
    g_sig.count++;
    g_sig.sig = sig;
    g_sig.code = si->si_code;
    g_sig.pid = si->u.kill.pid;
    g_sig.addr = (unsigned long)si->u.fault.addr;
    g_sig.sp = (unsigned long)(uintptr_t)&uc;   /* a local: on the stack the handler runs on */
    g_sig.ss_flags = uc->uc_stack.ss_flags;   /* the interrupted context's view, as on Linux */
    struct lx_stack_t now;
    g_sig.ss_now = sc2(LX_sigaltstack, 0, &now) == 0 ? now.ss_flags : -1;
    uint64_t cur = 0;
    sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &cur, 8);
    g_sig.blocked = cur;
#if defined(__x86_64__)
    g_sig.fpstate_ok = uc->uc_mcontext.fpstate != 0 && (uc->uc_mcontext.fpstate & 63) == 0 &&
                       *(volatile uint32_t *)(uintptr_t)(uc->uc_mcontext.fpstate + 24) == 0x1f80;   /* MXCSR */
    if (sig == 11)
        uc->uc_mcontext.rip += 3;   /* over the 3-byte store of sig_fault_store */
    if (sig == 10)
        __asm__ volatile("pxor %%xmm0, %%xmm0" ::: "memory");   /* the frame must carry the caller's xmm0 */
#else
    /* The reserved area is a list of records: the FP/SIMD state, then
     * the esr_context, then the terminator. Walk it rather than assume
     * an order, which is what a real libc does. */
    unsigned off = 0, seen_fp = 0, seen_esr = 0;
    for (;;) {
        struct { uint32_t magic, size; } head;
        __builtin_memcpy(&head, uc->uc_mcontext.reserved + off, sizeof(head));
        if (head.magic == 0 || head.size < sizeof(head))
            break;
        if (head.magic == LX_FPSIMD_MAGIC && head.size == 528)
            seen_fp = 1;
        if (head.magic == LX_ESR_MAGIC && head.size == 16)
            seen_esr = 1;
        off += head.size;
        if (off + sizeof(head) > sizeof(uc->uc_mcontext.reserved))
            break;
    }
    g_sig.fpstate_ok = seen_fp && seen_esr && uc->uc_mcontext.pc != 0;
    if (sig == 10)
        lx_clobber_v0();   /* the frame must carry the caller's Q0 */
    if (sig == 11)
        uc->uc_mcontext.pc += 4;    /* over the store of sig_fault_store */
#endif
}

static void sig_install(int sig, unsigned flags)
{
    struct lx_sigaction a = { .handler = (uint64_t)(uintptr_t)sig_handler, .flags = LX_SA_SIGINFO | LX_SA_RESTORER | flags,
                              .restorer = (uint64_t)(uintptr_t)lx_restorer, .mask = 0 };
    CHECKV(sc4(LX_rt_sigaction, sig, &a, 0, 8) == 0, sig);
}

/* One store instruction the SIGSEGV handler steps over: movb $1, (%rax)
 * (c6 00 01, three bytes) or strb (four bytes). */
#if defined(__aarch64__)
/* SEC-4: a handler installed without SA_RESTORER returns through the
 * kernel's trampoline page; its link register on entry says where that is. */
static volatile unsigned long g_tramp_ret;

static void tramp_ret_handler(int sig)
{
    (void)sig;
    g_tramp_ret = (unsigned long)(uintptr_t)__builtin_return_address(0);
}
#endif

static void sig_fault_store(unsigned long addr)
{
#if defined(__x86_64__)
    __asm__ volatile("movb $1, (%0)" : : "a"(addr) : "memory");
#else
    __asm__ volatile("strb %w1, [%0]" : : "r"(addr), "r"(1) : "memory");
#endif
}

#if !defined(__x86_64__)
/* The vector registers are off limits to the compiler here
 * (-mgeneral-regs-only), so the two places this test uses them say so to
 * the assembler and put it back. */
static void lx_clobber_v0(void)
{
    __asm__ volatile(".arch armv8-a+fp+simd\n\t"
                     "movi v0.16b, #0\n\t"
                     ".arch armv8-a" ::: "memory");
}

/* Q0 loaded, kill(pid, SIGUSR1) with the handler clobbering it, Q0 read
 * back: only the handler and the kernel's frame can change it between. */
static unsigned long sig_vreg_roundtrip(long pid)
{
    unsigned long in = 0x0123456789abcdefull, out = 0;
    register long x8 __asm__("x8") = (long)LX_kill;
    register long x0 __asm__("x0") = pid;
    register long x1 __asm__("x1") = 10;
    __asm__ volatile(".arch armv8-a+fp+simd\n\t"
                     "fmov d0, %[in]\n\t"
                     "svc #0\n\t"
                     "fmov %[out], d0\n\t"
                     ".arch armv8-a"
                     : [out] "=r"(out), "+r"(x0)
                     : [in] "r"(in), "r"(x8), "r"(x1)
                     : "memory");
    return out;
}
#endif

#if defined(__x86_64__)
/* xmm0 loaded, kill(pid, SIGUSR1) with the handler clobbering xmm0, xmm0 read back. */
static unsigned long sig_xmm_roundtrip(long pid)
{
    unsigned long in = 0x0123456789abcdefull, out;
    long ret;
    /* The compiler never touches xmm registers here (-mgeneral-regs-only):
     * only the handler and the kernel's frame can change xmm0 in between. */
    __asm__ volatile("movq %[in], %%xmm0\n\t"
                     "syscall\n\t"
                     "movq %%xmm0, %[out]"
                     : [out] "=r"(out), "=a"(ret)
                     : "a"((long)LX_kill), "D"(pid), "S"(10L), [in] "r"(in)
                     : "rcx", "r11", "memory");
    (void)ret;
    return out;
}
#endif

/* --- threads (milestone 10): clone, futex, tgkill, SA_RESTART --- */
#define THREAD_FLAGS                                                                                        \
    (LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_FILES | LX_CLONE_SIGHAND | LX_CLONE_THREAD | LX_CLONE_SYSVSEM |  \
     LX_CLONE_SETTLS | LX_CLONE_PARENT_SETTID | LX_CLONE_CHILD_CLEARTID | LX_CLONE_CHILD_SETTID)
static char g_stacks[4][16384] __attribute__((aligned(16)));
static uint64_t g_tcb[4] = { 0xC0FFEE, 0, 0, 0 };
static int32_t g_tidword[4];   /* CHILD_SETTID / CLEARTID words; read with an atomic load */
static volatile int g_child_tid, g_child_fs_ok, g_handler_tid;
static volatile long g_read_rc[2];
static volatile uint32_t g_futex_a, g_futex_b;
static volatile long g_wait_rc[2];
static volatile int g_waiting;
static int32_t g_pipe[2];

static void nap_ms(long ms)
{
    struct lx_timespec ts = { 0, ms * 1000000 };
    sc2(LX_nanosleep, &ts, 0);
}

static int t_basic(void *arg)
{
    (void)arg;
    g_child_tid = (int)sc0(LX_gettid);
    g_child_fs_ok = tls_is(g_tcb);
    return 0;
}

/* Block in read(pipe); the main thread signals this thread. */
static int t_reader(void *arg)
{
    char c[8];
    g_read_rc[(int)(uintptr_t)arg] = sc3(LX_read, g_pipe[0], c, 4);
    return 0;
}

/* Writes to the pipe after a pause: the main thread's poll must wake. */
static int t_late_writer(void *arg)
{
    (void)arg;
    nap_ms(30);
    sc3(LX_write, g_pipe[1], "z", 1);
    return 0;
}

#ifdef LX_select
/* Half a second later: long enough to outlast a timeout that wrapped to 290 ms. */
static int t_later_writer(void *arg)
{
    (void)arg;
    nap_ms(500);
    sc3(LX_write, g_pipe[1], "w", 1);
    return 0;
}
#endif

/* The calls Linux never restarts after a handler, SA_RESTART or not
 * (signal(7)): call `arg` of them, two seconds at most, on the empty
 * pipe g_pipe[0] (or the epoll set g_nr_ep holding it). */
enum { NR_PPOLL, NR_PSELECT6, NR_EPOLL_PWAIT, NR_NANOSLEEP, NR_CLOCK_NANOSLEEP, NR_SIGSUSPEND,
       NR_POLL, NR_SELECT, NR_EPOLL_WAIT, NR_PAUSE, NR_CALLS };
static volatile long g_nr_rc;
static int g_nr_ep;
static int t_norestart(void *arg)
{
    struct lx_timespec two = { 2, 0 };
    struct lx_pollfd pf = { g_pipe[0], LX_POLLIN, 0 };
    struct lx_epoll_event ev;
    uint64_t rset[16], none = 0;
    lx_fdzero(rset);
    lx_fdset(rset, g_pipe[0]);
    long rc = 99;
    switch ((int)(uintptr_t)arg) {
    case NR_PPOLL: rc = sc4(LX_ppoll, &pf, 1, &two, 0); break;
    case NR_PSELECT6: rc = sc6(LX_pselect6, g_pipe[0] + 1, rset, 0, 0, &two, 0); break;
    case NR_EPOLL_PWAIT: rc = sc6(LX_epoll_pwait, g_nr_ep, &ev, 1, 2000, 0, 0); break;
    case NR_NANOSLEEP: rc = sc2(LX_nanosleep, &two, 0); break;
    case NR_CLOCK_NANOSLEEP: rc = sc4(LX_clock_nanosleep, LX_CLOCK_MONOTONIC, 0, &two, 0); break;
    case NR_SIGSUSPEND: rc = sc2(LX_rt_sigsuspend, &none, 8); break;
#ifdef LX_poll
    case NR_POLL: rc = sc3(LX_poll, &pf, 1, 2000); break;
    case NR_SELECT: {
        struct lx_timeval tv = { 2, 0 };
        rc = sc5(LX_select, g_pipe[0] + 1, rset, 0, 0, &tv);
        break;
    }
    case NR_EPOLL_WAIT: rc = sc4(LX_epoll_wait, g_nr_ep, &ev, 1, 2000); break;
    case NR_PAUSE: rc = sc0(LX_pause); break;
#endif
    }
    g_nr_rc = rc;
    return 0;
}

static int t_waiter(void *arg)
{
    int i = (int)(uintptr_t)arg;
    /* An absolute CLOCK_REALTIME deadline two seconds out: it must not fire. */
    struct lx_timespec dl;
    sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;
    __atomic_fetch_add(&g_waiting, 1, __ATOMIC_SEQ_CST);
    g_wait_rc[i] = sc6(LX_futex, &g_futex_a, LX_FUTEX_WAIT_BITSET | LX_FUTEX_CLOCK_REALTIME, 0, &dl, 0,
                       LX_FUTEX_BITSET_MATCH_ANY);
    return 0;
}

static void thread_handler(int sig, struct lx_siginfo *si, void *uc)
{
    (void)sig; (void)si; (void)uc;
    g_handler_tid = (int)sc0(LX_gettid);
}

/* poll with a millisecond timeout: the poll call where it exists (x86-64),
 * ppoll with a timespec elsewhere (AArch64 has no poll). */
static long lx_poll_ms(struct lx_pollfd *fds, unsigned long n, int ms)
{
#ifdef LX_poll
    return sc3(LX_poll, fds, n, ms);
#else
    struct lx_timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    return sc4(LX_ppoll, fds, n, ms < 0 ? 0 : &ts, 0);
#endif
}

/* FUTEX_WAKE_OP: a word changed in one step, and waiters woken on two words, on the second where its old value says so. */
#define LX_FUTEX_WAKE_OP 5
#define WAKE_OP(op, with, cmp, value) \
    ((unsigned)(op) << 28 | (unsigned)(cmp) << 24 | ((unsigned)(with) & 0xfff) << 12 | ((unsigned)(value) & 0xfff))
enum { OP_SET, OP_ADD, OP_OR, OP_ANDN, OP_XOR, OP_SHIFT = 8, IS_EQ = 0, IS_NE, IS_LT, IS_LE, IS_GT, IS_GE };
static volatile uint32_t g_sum;
static int lx_join(int32_t *word);

static int t_adder(void *arg)
{
    for (int i = 0; i < 5000; i++)
        if (sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, &g_sum, WAKE_OP(OP_ADD, 1, IS_LT, 0)) != 0)
            *(volatile int *)arg += 1;
    return 0;
}

/* Moves whoever sleeps on one of two words to the other, and back. */
static volatile uint32_t g_two[2];
static volatile int g_move;
static volatile long g_moved;

static int t_mover(void *arg)
{
    (void)arg;
    for (int i = 0; g_move; i ^= 1) {
        long n = sc6(LX_futex, &g_two[i], LX_FUTEX_REQUEUE, 0, 1, &g_two[1 - i], 0);
        g_moved += n > 0;
        sc0(LX_sched_yield);
    }
    return 0;
}

static int t_sleeper(void *arg)
{
    (void)arg;
    while (g_two[0] == 0)
        sc6(LX_futex, &g_two[0], LX_FUTEX_WAIT, 0, 0, 0, 0);
    return 0;
}

static void wake_op_tests(void)
{
    static const struct { unsigned code; uint32_t from, to; } made[] = {
        { WAKE_OP(OP_SET, 7, IS_EQ, 1), 3, 7 },          { WAKE_OP(OP_SET, -1, IS_EQ, 1), 3, 0xffffffff },
        { WAKE_OP(OP_ADD, 5, IS_EQ, 1), 0xfffffffe, 3 }, { WAKE_OP(OP_ADD, -2, IS_EQ, 1), 1, 0xffffffff },
        { WAKE_OP(OP_OR, 6, IS_EQ, 1), 3, 7 },           { WAKE_OP(OP_ANDN, 6, IS_EQ, 1), 7, 1 },
        { WAKE_OP(OP_XOR, 6, IS_EQ, 1), 3, 5 },          { WAKE_OP(OP_SHIFT | OP_OR, 31, IS_EQ, 1), 3, 0x80000003 },
    };
    static const struct { int cmp; int value; int asks; } asked[] = {
        { IS_EQ, 0, 1 }, { IS_EQ, 1, 0 }, { IS_NE, 1, 1 },  { IS_NE, 0, 0 }, { IS_LT, 1, 1 }, { IS_LT, 0, 0 },
        { IS_LE, 0, 1 }, { IS_LE, -1, 0 }, { IS_GT, -1, 1 }, { IS_GT, 0, 0 }, { IS_GE, 0, 1 }, { IS_GE, 1, 0 },
    };
    volatile uint32_t word;
    for (unsigned i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
        word = made[i].from;
        CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, &word, made[i].code) == 0 && word == made[i].to, i);
    }
    int wrong = 0, missed = 0, ptid;
    for (unsigned i = 0; i < sizeof(asked) / sizeof(asked[0]); i++) {
        /* One waiter on A, whose word the call leaves as it is: it is woken only where the comparison holds. */
        g_waiting = 0;
        long t = lx_clone(t_waiter, g_stacks[2] + sizeof(g_stacks[2]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb);
        CHECKV(t > 0, t);
        while (g_waiting < 1)
            nap_ms(1);
        while (sc6(LX_futex, &g_futex_a, LX_FUTEX_CMP_REQUEUE, 0, 1, &g_futex_a, 0) != 1)
            nap_ms(1);   /* counted where it is: it is asleep */
        long n = sc6(LX_futex, &word, LX_FUTEX_WAKE_OP, 1, 1, &g_futex_a, WAKE_OP(OP_ADD, 0, asked[i].cmp, asked[i].value));
        wrong += n != asked[i].asks;
        if (n == 0)
            missed += sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, &word, WAKE_OP(OP_SET, 0, IS_EQ, 0)) != 1;
        lx_join(&g_tidword[2]);
    }
    CHECKV(wrong == 0 && missed == 0, wrong * 100 + missed);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, &word, WAKE_OP(5, 0, IS_EQ, 0)) == -38, 0);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, &word, WAKE_OP(OP_ADD, 0, 6, 0)) == -38, 0);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, (long)&word + 1, 0) == -22, 0);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, 4096, 0) == -14, 0);
    long ro = sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    CHECKV(ro > 0 && sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE_OP, 1, 1, ro, 0) == -14 && sc2(LX_munmap, ro, 4096) == 0, ro);
    /* In one step: two threads add to one word, 5000 times each, and none is lost. */
    static int bad[2];
    g_sum = 0;
    long t = lx_clone(t_adder, g_stacks[2] + sizeof(g_stacks[2]), &bad[0], THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb);
    CHECKV(t > 0, t);
    t_adder(&bad[1]);
    CHECKV(lx_join(&g_tidword[2]) == 0 && g_sum == 10000 && bad[0] == 0 && bad[1] == 0, g_sum);
    /* One sleeper that a third thread moves between the two words without end: it is on one of them at every moment, so
     * each call wakes it. */
    int lost = 0;
    g_move = 1;
    CHECKV(lx_clone(t_mover, g_stacks[2] + sizeof(g_stacks[2]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb) > 0, 0);
    CHECKV(lx_clone(t_sleeper, g_stacks[1] + sizeof(g_stacks[1]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[1], g_tcb) > 0, 0);
    for (int i = 0; i < 3000 && !lost; i++) {
        while (sc6(LX_futex, &g_two[i & 1], LX_FUTEX_REQUEUE, 0, 1, &g_two[i & 1], 0) != 1)
            sc0(LX_sched_yield);   /* counted where it is: it is asleep, and nobody else wakes it */
        lost = sc6(LX_futex, &g_two[0], LX_FUTEX_WAKE_OP, 1, 1, &g_two[1], WAKE_OP(OP_ADD, 0, IS_EQ, 0)) != 1;
    }
    CHECKV(lost == 0 && g_moved > 0, g_moved);
    g_move = 0;
    g_two[0] = 1;
    do
        nap_ms(1);
    while (sc6(LX_futex, &g_two[0], LX_FUTEX_WAKE_OP, 1, 1, &g_two[1], WAKE_OP(OP_ADD, 0, IS_EQ, 0)) > 0);
    CHECKV(lx_join(&g_tidword[2]) == 0 && lx_join(&g_tidword[1]) == 0, 0);
    g_futex_a = 0;
}

/* The shared-futex unit's flag test: wait on the word `arg` points at,
 * with FUTEX_PRIVATE_FLAG when the low bit of the argument's second word
 * says so. */
static volatile unsigned *g_flag_word;
static long g_flag_rc[2];
static int t_flag_waiter(void *arg)
{
    int with_flag = (int)(uintptr_t)arg;
    struct lx_timespec to = { 2, 0 };
    g_flag_rc[with_flag] = sc6(LX_futex, g_flag_word, LX_FUTEX_WAIT | (with_flag ? LX_FUTEX_PRIVATE_FLAG : 0), 0,
                               &to, 0, 0);
    return 0;
}

/* Two threads placing pages at once through the Linux door (M46). */
#define LX_PLACE_ROUNDS 300
static long g_place[2][LX_PLACE_ROUNDS];
static int t_place(void *arg)
{
    long *out = g_place[(int)(uintptr_t)arg];
    for (int i = 0; i < LX_PLACE_ROUNDS; i++)
        out[i] = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    return 0;
}

/* Join like a libc: wait while the CHILD_CLEARTID word is nonzero. */
static int lx_join(int32_t *word)
{
    for (int i = 0; i < 400; i++) {
        int32_t v = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        if (v == 0)
            return 0;
        struct lx_timespec to = { 0, 50000000 };
        sc6(LX_futex, word, LX_FUTEX_WAIT, v, &to, 0, 0);
    }
    return -1;
}

/*
 * --- fork, vfork, wait4 (roadmap M3, docs/compat/linux/testing.md) ---
 * A fork child cannot use CHECK (its report would be a second lxtest's):
 * it reports through its exit status, 0 or the number of the first check
 * it failed, and the parent compares the status wait4 returns.
 */
#define CHILD_CHECK(c, n)                                                                                   \
    do {                                                                                                    \
        if (!(c))                                                                                           \
            lx_exit(n);                                                                                     \
    } while (0)

static volatile long g_fork_word;
static int32_t g_fork_ptid, g_fork_ctid;
static volatile int g_vfork_stage;
static char g_vfork_stack[16384] __attribute__((aligned(16)));

/* clone with no new stack: a fork, returning twice like fork(). */
static long fork_raw(unsigned long flags, int32_t *ptid, int32_t *ctid)
{
#if defined(__x86_64__)
    return sc6(LX_clone, flags, 0, ptid, ctid, 0, 0);
#else
    return sc6(LX_clone, flags, 0, ptid, 0, ctid, 0);   /* AArch64: tls before ctid */
#endif
}

/* A fork with a value in a callee-saved FP/SIMD register (AArch64's d8;
 * xmm8 on x86-64) set just before the call and read just after it, in
 * one asm block: the child must see the parent's value, not a reset. */
static long fork_fp(unsigned long v, unsigned long *out)
{
    unsigned long o;
#if defined(__x86_64__)
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = 0;
    long ret;
    __asm__ volatile("movq %[v], %%xmm8\n\tsyscall\n\tmovq %%xmm8, %[o]"
                     : "=a"(ret), [o] "=r"(o)
                     : "0"((long)LX_clone), "D"((long)LX_CLONE_EXIT_SIGCHLD), "S"(0L), "d"(0L), "r"(r10), "r"(r8),
                       [v] "r"(v)
                     : "rcx", "r11", "xmm8", "memory");
#else
    register long x8 __asm__("x8") = LX_clone;
    register long x0 __asm__("x0") = LX_CLONE_EXIT_SIGCHLD;
    register long x1 __asm__("x1") = 0;
    register long x2 __asm__("x2") = 0;
    register long x3 __asm__("x3") = 0;
    register long x4 __asm__("x4") = 0;
    __asm__ volatile("fmov d8, %[v]\n\tsvc #0\n\tfmov %[o], d8"
                     : "+r"(x0), [o] "=r"(o)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), [v] "r"(v)
                     : "v8", "memory");
    long ret = x0;
#endif
    *out = o;
    return ret;
}

static int vfork_child(void *arg)
{
    (void)arg;
    g_vfork_stage = 1;
    struct lx_timespec t = { 0, 20000000 };
    sc2(LX_nanosleep, &t, 0);   /* the caller must still be waiting when this ends */
    g_vfork_stage = 2;
    return 3;
}

/* The thread pointer user mode sees now. */
static unsigned long current_tp(void)
{
#if defined(__x86_64__)
    unsigned long fs = 0;
    sc2(LX_arch_prctl, LX_ARCH_GET_FS, &fs);
    return fs;
#else
    return read_tpidr();
#endif
}

#if !defined(__x86_64__)
static uint64_t g_fork_tcb[4];
#endif

/* What a listing of `dir` says that `name` is, or -1. */
static int listed(const char *dir, const char *name)
{
    static char dents[1024];
    long n, fd = sc4(LX_openat, LX_AT_FDCWD, dir, LX_O_RDONLY | LX_O_DIRECTORY, 0);
    int kind = -1;
    while ((n = sc3(LX_getdents64, fd, dents, sizeof(dents))) > 0)
        for (long off = 0; off < n; off += ((struct lx_dirent64 *)(void *)(dents + off))->d_reclen)
            if (streq(((struct lx_dirent64 *)(void *)(dents + off))->d_name, name))
                kind = ((struct lx_dirent64 *)(void *)(dents + off))->d_type;
    sc1(LX_close, fd);
    return n == 0 ? kind : -1;
}

/* mknodat's devices of bytes: the number says which, stat tells it, and a
 * number no device has can be made but not opened. 0:0 is an overlay's mark
 * for a name that is gone. No disk is made this way. */
static void device_node_tests(void) {
    struct lx_stat st;
    char b[4] = {1, 1, 1, 1};
    uint32_t modes[16];
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0644, (1 << 8) | 5) == 0, 0);
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0644, (1 << 8) | 5) == -17, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxchr", &st, 0) == 0, 0);
    CHECKV((st.st_mode & LX_S_IFMT) == LX_S_IFCHR && st.st_rdev == ((1 << 8) | 5) && st.st_size == 0, (long)st.st_rdev);
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", LX_O_RDWR, 0);
    CHECKV(fd >= 0, fd);
    CHECKV(sc3(LX_read, fd, b, 4) == 4 && b[0] == 0 && b[3] == 0, 0);
    CHECKV(sc1(LX_close, fd) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/dev/null", &st, 0) == 0 && st.st_rdev == ((1 << 8) | 3), (long)st.st_rdev);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxchr", 0) == 0, 0);
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0644, 0) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", 0x200000 | LX_O_NOFOLLOW, 0); /* O_PATH: the same by a descriptor */
    CHECKV(fd >= 0 && sc2(LX_fstat, fd, &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFCHR && st.st_rdev == 0, fd);
    CHECKV(sc4(LX_newfstatat, fd, "", &st, LX_AT_EMPTY_PATH) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFCHR, 0);
    CHECKV(sc1(LX_close, fd) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxchr", &st, LX_AT_SYMLINK_NOFOLLOW) == 0, 0);
    CHECKV((st.st_mode & LX_S_IFMT) == LX_S_IFCHR && st.st_rdev == 0 && st.st_size == 0, (long)st.st_mode);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxchr", &st, 0) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFCHR, 0);
    CHECKV(sc3(LX_symlinkat, "/tmp/lxchr-to-18-by", LX_AT_FDCWD, "/tmp/lxlink") == 0, 0); /* and a listing, which leaves a link one */
    CHECKV(listed("/tmp", "lxchr") == LX_DT_CHR && listed("/tmp", "lxlink") == LX_DT_LNK, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxlink", 0) == 0, 0);
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxchr", 5, 6, 0) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", LX_O_RDONLY, 0);
    CHECKV(fd == -6, fd); /* ENXIO */
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxchr", 0) == 0, 0);
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0644, (1 << 8) | 77) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", LX_O_RDWR, 0);
    CHECKV(fd == -6, fd); /* ENXIO */
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxchr", 0) == 0, 0);
    /* A console is a terminal wherever its node is. A ptmx makes its pairs where its driver put it, so another node
     * leads nowhere: on Linux, to the pts beside it, and there is none. */
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0600, (5 << 8) | 1) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", LX_O_RDWR | LX_O_NOCTTY, 0);
    CHECKV(fd >= 0 && sc3(LX_ioctl, fd, 0x5401, modes) == 0, fd); /* TCGETS */
    CHECKV(sc1(LX_close, fd) == 0 && sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxchr", 0) == 0, 0);
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxchr", LX_S_IFCHR | 0666, (5 << 8) | 2) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxchr", LX_O_RDWR | LX_O_NOCTTY, 0);
    CHECKV(fd < 0, fd);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxchr", 0) == 0, 0);
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxblk", LX_S_IFBLK | 0644, (8 << 8) | 1) == -1, 0); /* EPERM */
}

/* A memfd's seals: what is promised holds for whoever has the file, and is never taken back. */
static void seal_tests(void)
{
    enum { ADD = 1033, GET = 1034, SEAL = 1, SHRINK = 2, GROW = 4, WRITE = 8, FUTURE = 16, EXEC = 32 };
    struct lx_stat st;
    char b[4] = { 0 };
    long fd = sc2(LX_memfd_create, "sealed", LX_MFD_ALLOW_SEALING);
    CHECKV(fd >= 3 && sc2(LX_fcntl, fd, GET) == 0 && sc3(LX_write, fd, "1234", 4) == 4, fd);
    CHECKV(sc2(LX_fstat, fd, &st) == 0 && (st.st_mode & 0777) == 0777, (long)st.st_mode);
    CHECKV(sc3(LX_fcntl, fd, ADD, SHRINK) == 0 && sc2(LX_fcntl, fd, GET) == SHRINK, 0);
    CHECKV(sc2(LX_ftruncate, fd, 3) == -1 && sc2(LX_ftruncate, fd, 8) == 0, 0);
    CHECKV(sc3(LX_fcntl, fd, ADD, GROW) == 0 && sc2(LX_ftruncate, fd, 9) == -1 && sc2(LX_ftruncate, fd, 8) == 0, 0);
    CHECKV(sc4(LX_pwrite64, fd, "xy", 2, 7) == -1 && sc4(LX_pwrite64, fd, "xy", 2, 6) == 2, 0);
    /* No seal on writes while a mapping could write; its successor cannot be made to. */
    long rw = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, fd, 0);
    CHECKV(rw > 0 && sc3(LX_fcntl, fd, ADD, WRITE) == -16 && sc2(LX_munmap, rw, 4096) == 0, rw);
    CHECKV(sc3(LX_fcntl, fd, ADD, WRITE) == 0 && sc2(LX_fcntl, fd, GET) == (SHRINK | GROW | WRITE), 0);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, fd, 0) == -1, 0);
    long ro = sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_SHARED, fd, 0);
    CHECKV(ro > 0 && *(volatile char *)ro == '1' && sc3(LX_mprotect, ro, 4096, LX_PROT_READ | LX_PROT_WRITE) == -13, ro);
    CHECKV(sc2(LX_munmap, ro, 4096) == 0, 0);
    long own = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE, fd, 0);
    CHECKV(own > 0 && (*(volatile char *)own = 'z') == 'z' && sc2(LX_munmap, own, 4096) == 0, own);
    CHECKV(sc4(LX_pwrite64, fd, "x", 1, 0) == -1 && sc4(LX_pread64, fd, b, 4, 0) == 4 && memeq(b, "1234", 4), 0);
    CHECKV(sc3(LX_fcntl, fd, ADD, 64) == -22 && sc3(LX_fcntl, fd, ADD, SEAL) == 0, 0);
    CHECKV(sc3(LX_fcntl, fd, ADD, FUTURE) == -1 && sc1(LX_close, fd) == 0, 0);
    /* One that is no program stays none, and one that is sealed as a program is not written to. */
    fd = sc2(LX_memfd_create, "data", 8);
    CHECKV(fd >= 3 && sc2(LX_fstat, fd, &st) == 0 && (st.st_mode & 0777) == 0666, (long)st.st_mode);
    CHECKV(sc2(LX_fcntl, fd, GET) == EXEC && sc2(LX_fchmod, fd, 0755) == -1 && sc2(LX_fchmod, fd, 0600) == 0, 0);
    CHECKV(sc1(LX_close, fd) == 0, 0);
    fd = sc2(LX_memfd_create, "program", LX_MFD_ALLOW_SEALING | 16);
    CHECKV(sc3(LX_fcntl, fd, ADD, EXEC) == 0 && sc2(LX_fcntl, fd, GET) == (SHRINK | GROW | WRITE | FUTURE | EXEC), 0);
    CHECKV(sc1(LX_close, fd) == 0, 0);
}

#if defined(__x86_64__)
enum { NR_fallocate = 285 };
#else
enum { NR_fallocate = 47 };
#endif

/* What is only in memory takes as much of it as was written, however long the file is, and a hole gives it back: a
 * terminal's 512 MiB of windows, and a file system of 16 pages, where each page counts. */
static void memory_file_tests(void)
{
    enum { PAGE = 4096, HOLE = 3, ZERO = 16, LIMIT = 16 };
    const long size = 512L << 20;
    static char b[PAGE];
    long fd = sc2(LX_memfd_create, "windows", 0);
    CHECKV(fd >= 3 && sc2(LX_ftruncate, fd, size) == 0, fd);
    long at = sc6(LX_mmap, 0, size, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, fd, 0);
    CHECKV(at > 0, at);
    if (at > 0) {
        volatile char *m = (volatile char *)at;
        m[0] = 'a', m[size - 1] = 'z';
        for (long i = 0; i < 80; i++) /* a page in every 4 MiB */
            m[i << 22 | 5] = (char)(i + 1);
        CHECKV(sc4(LX_pread64, fd, b, 1, size - 1) == 1 && b[0] == 'z' && m[79L << 22 | 5] == 80, b[0]);
        /* A hole below a mapping: both see zeros, and what is on either side stays. */
        CHECKV(sc4(NR_fallocate, fd, HOLE, 100, 8L << 20) == 0 && m[0] == 'a' && m[5] == 1 && m[1L << 22 | 5] == 0, 0);
        CHECKV(m[2L << 22 | 5] == 0 && m[3L << 22 | 5] == 4 && sc2(LX_munmap, at, size) == 0, 0);
    }
    CHECKV(sc2(LX_ftruncate, fd, 1L << 48) == -27 && sc1(LX_close, fd) == 0, 0); /* EFBIG: more than can be mapped */

    CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxmem", 0755) == 0, 0);
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmem", "tmpfs", 0, "size=64k") == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmem/f", LX_O_RDWR | LX_O_CREAT, 0600);
    CHECKV(fd >= 0 && sc2(LX_ftruncate, fd, 100L << 20) == 0, fd);
    /* Reading what was never written takes nothing: forty pages of a hole, in a file system with room for sixteen. */
    long zeros = 0;
    for (long i = 0; i < 40; i++) {
        b[7] = 1;
        zeros += sc4(LX_pread64, fd, b, PAGE, i * PAGE) == PAGE && b[7] == 0;
    }
    CHECKV(zeros == 40, zeros);
    long full = 0;
    b[7] = 'x';
    while (full < 2 * LIMIT && sc4(LX_pwrite64, fd, b, PAGE, full * PAGE) == PAGE)
        full++;
    CHECKV(full == LIMIT, full);
    /* A program's own copy of a page stays when the file's goes; the page it only read is the file's. */
    long own = sc6(LX_mmap, 0, 2 * PAGE, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE, fd, 0);
    volatile char *o = (volatile char *)own;
    CHECKV(own > 0 && (o[8] = 'c') == 'c' && o[PAGE + 7] == 'x', own);
    CHECKV(sc4(NR_fallocate, fd, HOLE, 0, 4 * PAGE) == 0 && o[7] == 'x' && o[8] == 'c', 0);
    CHECKV(sc4(LX_pwrite64, fd, b, PAGE, 20 * PAGE) == PAGE && o[PAGE + 7] == 0, 0);
    CHECKV(sc2(LX_munmap, own, 2 * PAGE) == 0, 0);
    /* Parts of a page have zeros written over them, and a range of zeros is a hole that may be past the end. */
    CHECKV(sc4(NR_fallocate, fd, HOLE, 4 * PAGE + 8, 2 * PAGE) == 0, 0);
    CHECKV(sc4(LX_pread64, fd, b, 16, 4 * PAGE) == 16 && b[7] == 'x' && b[8] == 0, 0);
    CHECKV(sc4(LX_pread64, fd, b, 16, 6 * PAGE) == 16 && b[7] == 0, 0);
    CHECKV(sc4(NR_fallocate, fd, ZERO, 7 * PAGE, 100L << 20) == 0, 0);
    CHECKV(sc4(LX_pread64, fd, b, 16, 8 * PAGE) == 16 && b[7] == 0, 0);
    CHECKV(sc3(LX_lseek, fd, 0, 2) == (100L << 20) + 7 * PAGE && sc1(LX_close, fd) == 0, 0);
    CHECKV(sc2(LX_umount2, "/tmp/lxmem", 0) == 0 && sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxmem", 0x200) == 0, 0);
}

#if defined(__x86_64__)
enum { NR_setxattr = 188, NR_getxattr = 191, NR_listxattr = 194, NR_removexattr = 197 };
#else
enum { NR_setxattr = 5, NR_getxattr = 8, NR_listxattr = 11, NR_removexattr = 14 };
#endif

/* The one extended attribute: an overlay's, on a directory that it shows nothing through. */
static void attribute_tests(void)
{
    static const char name[] = "trusted.overlay.opaque", dir[] = "/tmp/lxattr";
    char b[64];
    CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, dir, 0755) == 0, 0);
    CHECKV(sc3(NR_listxattr, dir, b, sizeof(b)) == 0 && sc4(NR_getxattr, dir, name, b, sizeof(b)) == -61, 0);
    CHECKV(sc3(NR_listxattr, "/tmp/lxnothing", b, sizeof(b)) == -2, 0);
    CHECKV(sc5(NR_setxattr, dir, "user.mark", "y", 1, 0) == -95 && sc5(NR_setxattr, dir, name, "n", 1, 0) == -22, 0);
    CHECKV(sc5(NR_setxattr, dir, name, "y", 1, 2) == -61 && sc5(NR_setxattr, dir, name, "y", 1, 1) == 0, 0);
    CHECKV(sc5(NR_setxattr, dir, name, "y", 1, 1) == -17 && sc5(NR_setxattr, dir, name, "y", 1, 0) == 0, 0);
    CHECKV(sc4(NR_getxattr, dir, name, b, 0) == 1 && sc4(NR_getxattr, dir, name, b, 8) == 1 && b[0] == 'y', b[0]);
    CHECKV(sc3(NR_listxattr, dir, b, 0) == 23 && sc3(NR_listxattr, dir, b, 22) == -34, 0);
    CHECKV(sc3(NR_listxattr, dir, b, sizeof(b)) == 23 && memeq(b, name, 23), 0);
    CHECKV(sc2(NR_removexattr, dir, name) == 0 && sc2(NR_removexattr, dir, name) == -61, 0);
    CHECKV(sc5(NR_setxattr, "/dev/null", name, "y", 1, 0) == -95, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, dir, LX_AT_REMOVEDIR) == 0, 0);
}

/* SOCK_SEQPACKET: a stream's connection with a datagram's messages, what a container's monitor is spoken to over. */
static void seqpacket_tests(void)
{
    static uint8_t big[65537];
    uint8_t buf[32];
    int32_t sv[2] = { -1, -1 }, kind = 0, klen = sizeof(kind);
    CHECKV(sc4(LX_socketpair, LX_AF_UNIX, LX_SOCK_SEQPACKET | LX_SOCK_NONBLOCK, 0, sv) == 0, sv[0]);
    CHECKV(sc6(LX_getsockopt, sv[0], LX_SOL_SOCKET, 3, &kind, &klen, 0) == 0 && kind == LX_SOCK_SEQPACKET, kind);
    /* Each send is read alone, and what a short read leaves of one is gone. */
    CHECKV(sc3(LX_write, sv[0], "one", 3) == 3 && sc3(LX_write, sv[0], "second", 6) == 6 &&
               sc3(LX_write, sv[0], "3", 1) == 1, 0);
    CHECKV(sc3(LX_read, sv[1], buf, 16) == 3 && memeq(buf, "one", 3), 0);
    struct lx_iovec iov = { .iov_base = (uint64_t)(uintptr_t)buf, .iov_len = 4 };
    struct lx_msghdr msg = { .msg_iov = (uint64_t)(uintptr_t)&iov, .msg_iovlen = 1 };
    CHECKV(sc3(LX_recvmsg, sv[1], &msg, LX_MSG_DONTWAIT) == 4 && memeq(buf, "seco", 4), 0);
    CHECKV((msg.msg_flags & LX_MSG_TRUNC) != 0, msg.msg_flags);
    CHECKV(sc3(LX_read, sv[1], buf, 16) == 1 && buf[0] == '3', 0);
    CHECKV(sc3(LX_read, sv[1], buf, 16) == -11, 0);                       /* EAGAIN */
    /* All of a send or none: one that cannot fit ever, one that does not fit now, and no more than a queue's count. */
    CHECKV(sc3(LX_write, sv[0], big, sizeof(big)) == -90, 0);             /* EMSGSIZE */
    CHECKV(sc3(LX_write, sv[0], big, 40000) == 40000 && sc3(LX_write, sv[0], big, 40000) == -11, 0);
    CHECKV(sc3(LX_write, sv[0], big, 20000) == 20000, 0);
    CHECKV(sc3(LX_read, sv[1], big, sizeof(big)) == 40000 && sc3(LX_read, sv[1], big, sizeof(big)) == 20000, 0);
    long n = 0;
    while (n < 1000 && sc6(LX_sendto, sv[0], "", 0, 0, 0, 0) == 0)
        n++;
    CHECKV(n > 0 && n < 1000, n);                                         /* messages of no bytes are bounded too */
    struct lx_pollfd can = { sv[0], LX_POLLOUT, 0 };
    struct lx_timespec at_once = { 0, 0 };
    CHECKV(sc5(LX_ppoll, &can, 1, &at_once, 0, 8) == 0, can.revents);         /* and a poll says so */
    while (n > 0 && sc6(LX_recvfrom, sv[1], buf, 1, 0, 0, 0) == 0)
        n--;
    CHECKV(n == 0 && sc6(LX_recvfrom, sv[1], buf, 1, 0, 0, 0) == -11, n);
    CHECKV(sc5(LX_ppoll, &can, 1, &at_once, 0, 8) == 1, can.revents);
    /* The end: what was sent is read, then 0; a write to nobody is EPIPE. */
    CHECKV(sc3(LX_write, sv[0], "bye", 3) == 3 && sc1(LX_close, sv[0]) == 0, 0);
    CHECKV(sc3(LX_read, sv[1], buf, 16) == 3 && sc3(LX_read, sv[1], buf, 16) == 0, 0);
    CHECKV(sc6(LX_sendto, sv[1], "x", 1, LX_MSG_NOSIGNAL, 0, 0) == -32, 0);
    CHECKV(sc1(LX_close, sv[1]) == 0, 0);
    /* A listener by name serves its own kind alone. */
    struct lx_sockaddr_un name;
    __builtin_memset(&name, 0, sizeof(name));
    name.sun_family = LX_AF_UNIX;
    __builtin_memcpy(name.sun_path + 1, "lxseq", 5);
    long l = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_SEQPACKET, 0), c = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_SEQPACKET, 0);
    long odd = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_STREAM, 0);
    CHECKV(l >= 3 && c >= 3 && odd >= 3, l);
    CHECKV(sc3(LX_bind, l, &name, 2 + 1 + 5) == 0 && sc2(LX_listen, l, 2) == 0, 0);
    CHECKV(sc3(LX_connect, odd, &name, 2 + 1 + 5) == -91, 0);             /* EPROTOTYPE */
    CHECKV(sc3(LX_connect, c, &name, 2 + 1 + 5) == 0, 0);
    CHECKV(sc3(LX_write, c, "a", 1) == 1 && sc3(LX_write, c, "bc", 2) == 2, 0);
    long a = sc4(LX_accept4, l, 0, 0, 0);
    CHECKV(a >= 3 && sc3(LX_read, a, buf, 16) == 1 && sc3(LX_read, a, buf, 16) == 2 && memeq(buf, "bc", 2), a);
    sc1(LX_close, a), sc1(LX_close, c), sc1(LX_close, l), sc1(LX_close, odd);
}

static void fork_tests(long pid)
{
    int32_t st;
    int pfd[2], qfd[2];
    CHECKV(sc2(LX_pipe2, pfd, 0) == 0 && sc2(LX_pipe2, qfd, 0) == 0, 0);
    volatile unsigned *priv = (volatile unsigned *)sc6(LX_mmap, 0, 8192, LX_PROT_READ | LX_PROT_WRITE,
                                                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    volatile unsigned *shr = (volatile unsigned *)sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                                                     LX_MAP_SHARED | LX_MAP_ANONYMOUS, -1, 0);
    CHECKV((long)priv > 0 && (long)shr > 0, (long)shr);
    int sid = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 4096, LX_IPC_CREAT | 0600);
    CHECKV(sid >= 0, sid);
    volatile unsigned *seg = (volatile unsigned *)sc3(LX_shmat, sid, 0, 0);
    CHECKV((long)seg > 0, (long)seg);
    priv[0] = 11;
    priv[1024] = 12;   /* the second page */
    shr[0] = 21;
    seg[0] = 31;
    g_fork_word = 1;
    /* A pending signal the child must not inherit: 12, blocked and sent. */
    uint64_t m12 = 1ull << 11, before = 0, pend = 0;
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &m12, &before, 8) == 0, 0);
    CHECKV(sc2(LX_kill, pid, 12) == 0, 0);
    CHECKV(sc2(LX_rt_sigpending, &pend, 8) == 0 && (pend & m12), pend);

    g_fork_ptid = g_fork_ctid = 0;
#if !defined(__x86_64__)
    /* Written without a system call, just before the fork: the kernel
     * learns it only from the register (the thread has not switched out). */
    unsigned long tp_saved = read_tpidr();
    write_tpidr((unsigned long)(uintptr_t)g_fork_tcb);
#endif
    unsigned long tp_parent = current_tp();
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD | LX_CLONE_PARENT_SETTID | LX_CLONE_CHILD_SETTID, &g_fork_ptid,
                      &g_fork_ctid);
    if (c == 0) {
        sc1(LX_close, pfd[0]);   /* each side keeps only the ends it uses, so a */
        sc1(LX_close, qfd[1]);   /* side that fails early is an EOF, not a hang */
        CHILD_CHECK(current_tp() == tp_parent, 12);   /* the caller's thread pointer */
        long me = sc0(LX_getpid);
        CHILD_CHECK(me != pid && sc0(LX_getppid) == pid && sc0(LX_gettid) == me, 2);
        CHILD_CHECK(g_fork_ctid == me, 3);   /* CLONE_CHILD_SETTID, in the child's own copy */
        CHILD_CHECK(g_fork_word == 1 && priv[0] == 11 && priv[1024] == 12 && shr[0] == 21 && seg[0] == 31, 4);
        struct lx_sigaction o;
        CHILD_CHECK(sc4(LX_rt_sigaction, 2, 0, &o, 8) == 0 && o.handler == 0x400000, 5);   /* dispositions */
        uint64_t cm = 0, cp = ~0ull;
        CHILD_CHECK(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &cm, 8) == 0 && cm == (before | m12), 6);   /* the mask */
        CHILD_CHECK(sc2(LX_rt_sigpending, &cp, 8) == 0 && cp == 0, 7);   /* nothing pending */
        g_fork_word = 2;
        priv[0] = 13;   /* copied on write: the parent keeps 11 */
        shr[0] = 22;    /* shared: the parent sees 22 */
        seg[0] = 32;
        CHILD_CHECK(sc3(LX_write, pfd[1], "c", 1) == 1, 8);   /* an inherited handle */
        char b = 0;
        CHILD_CHECK(sc3(LX_read, qfd[0], &b, 1) == 1 && b == 'p', 9);
        CHILD_CHECK(priv[1024] == 12 && priv[0] == 13, 10);   /* the parent's write after the fork is not seen */
        CHILD_CHECK(sc1(LX_shmdt, seg) == 0, 11);              /* the child's own attach record */
        lx_exit(42);
    }
#if !defined(__x86_64__)
    if (c > 0)
        write_tpidr(tp_saved);
#endif
    CHECKV(c > 0 && c != pid, c);
    sc1(LX_close, pfd[1]);
    CHECKV(g_fork_ptid == c, g_fork_ptid);   /* CLONE_PARENT_SETTID */
    CHECKV(g_fork_ctid == 0, g_fork_ctid);   /* the child's write landed in its copy */
    struct lx_shmid_ds ds;
    CHECKV(sc3(LX_shmctl, sid, LX_IPC_STAT, &ds) == 0 && ds.shm_nattch == 2, ds.shm_nattch);   /* the child's attach counts */
    char b = 0;
    CHECKV(sc3(LX_read, pfd[0], &b, 1) == 1 && b == 'c', b);
    CHECKV(g_fork_word == 1 && priv[0] == 11, priv[0]);   /* private: copied */
    CHECKV(shr[0] == 22 && seg[0] == 32, shr[0]);          /* shared: shared */
    priv[1024] = 99;
    CHECKV(sc3(LX_write, qfd[1], "p", 1) == 1, 0);
    st = 0;
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == (42 << 8), st);
    CHECKV(priv[1024] == 99, priv[1024]);
    CHECKV(sc3(LX_shmctl, sid, LX_IPC_STAT, &ds) == 0 && ds.shm_nattch == 1, ds.shm_nattch);
    CHECKV(sc1(LX_shmdt, seg) == 0 && sc3(LX_shmctl, sid, LX_IPC_RMID, 0) == 0, 0);
    /* The parent's signal 12 is still pending: ignore it, unblock, restore. */
    CHECKV(sc2(LX_rt_sigpending, &pend, 8) == 0 && (pend & m12), pend);
    struct lx_sigaction ign = { .handler = 1 }, dfl = { .handler = 0 };
    CHECKV(sc4(LX_rt_sigaction, 12, &ign, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_SETMASK, &before, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigaction, 12, &dfl, 0, 8) == 0, 0);
    CHECKV(sc2(LX_munmap, priv, 8192) == 0 && sc2(LX_munmap, shr, 4096) == 0, 0);

    /* WNOHANG while the child runs, then the reap. */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        char x = 0;
        CHILD_CHECK(sc3(LX_read, qfd[0], &x, 1) == 1, 2);
        lx_exit(0);
    }
    CHECKV(c > 0, c);
    CHECKV(sc4(LX_wait4, c, &st, LX_WNOHANG, 0) == 0, 0);
    CHECKV(sc3(LX_write, qfd[1], "g", 1) == 1, 0);
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);

    /* The FP/SIMD registers come with the child. */
    unsigned long fo = 0, fv = 0x400921fb54442d18ul;
    c = fork_fp(fv, &fo);
    if (c == 0)
        lx_exit(fo == fv ? 0 : 2);
    CHECKV(c > 0 && fo == fv, fo);
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);

    /* vfork: the child runs on the caller's memory, and the caller does
     * not return until the child is gone. */
    g_vfork_stage = 0;
    c = lx_clone(vfork_child, g_vfork_stack + sizeof(g_vfork_stack), 0,
                 LX_CLONE_VM | LX_CLONE_VFORK | LX_CLONE_EXIT_SIGCHLD, 0, 0, 0);
    CHECKV(c > 0, c);
    CHECKV(g_vfork_stage == 2, g_vfork_stage);
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == (3 << 8), st);
#ifdef LX_fork
    c = sc0(LX_fork);
    if (c == 0)
        lx_exit(5);
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == (5 << 8), st);
#endif

    /* Refused: a second process running on this space, an exit signal
     * other than SIGCHLD, and the sharing flags a process does not take. */
    CHECKV(fork_raw(LX_CLONE_VM | LX_CLONE_EXIT_SIGCHLD, 0, 0) == -22, 0);
    CHECKV(fork_raw(0, 0, 0) == -22, 0);
    CHECKV(fork_raw(LX_CLONE_FS | LX_CLONE_EXIT_SIGCHLD, 0, 0) == -22, 0);
    CHECKV(sc4(LX_wait4, -1, &st, 0, 0) == -10, 0);   /* every child reaped */
    sc1(LX_close, pfd[0]);
    sc1(LX_close, qfd[0]);
    sc1(LX_close, qfd[1]);
}

/*
 * --- execve (roadmap M3, docs/compat/linux/testing.md) ---
 * A forked child execs this program again in a checking mode
 * (`lxtest exec-child` and friends, dispatched first thing in main): the
 * new image reports through its exit status, 0 or the number of the first
 * check it failed.
 */
#define LXTEST_PATH "/boot/tests/linux/lxtest"

static long put_file(const char *path, const char *text, unsigned mode)
{
    long fd = sc4(LX_openat, LX_AT_FDCWD, path, LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, mode);
    if (fd < 0)
        return fd;
    long n = sc3(LX_write, fd, text, lx_strlen(text));
    sc1(LX_close, fd);
    return n == (long)lx_strlen(text) ? 0 : -5;
}

/*
 * --- the auxiliary vector (roadmap 1.1 P4; docs/compat/linux/design.md,
 * "The auxiliary vector") ---
 * After envp's NULL. lxtest is static, so AT_BASE is 0; a dynamic
 * program's vector is checked by tests/dyn/dynhello.
 */
extern char _start[] __attribute__((visibility("hidden")));

static uint64_t auxv_get(char **argv, int argc, uint64_t type, int *found)
{
    char **e = argv + argc + 1;
    while (*e)
        e++;
    for (uint64_t *a = (uint64_t *)(e + 1); a[0] != LX_AT_NULL; a += 2) {
        if (a[0] == type) {
            *found = 1;
            return a[1];
        }
    }
    *found = 0;
    return 0;
}

static uint64_t expect_hwcap(void)
{
#if defined(__x86_64__)
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return d;   /* CPUID.1:EDX, which user mode reads as the kernel does */
#else
    return 3;   /* FP and ASIMD: every core this runs on (the rest is the ID registers', EL1's to read) */
#endif
}

/* 0, or the number of the first check that failed; `secure` is what
 * AT_SECURE must be. */
static int auxv_check(int argc, char **argv, uint64_t secure)
{
    int f;
    if (auxv_get(argv, argc, LX_AT_PAGESZ, &f) != 4096 || !f)
        return 30;
    if (auxv_get(argv, argc, LX_AT_BASE, &f) != 0 || !f)
        return 31;   /* no interpreter */
    if (auxv_get(argv, argc, LX_AT_ENTRY, &f) != (uint64_t)(uintptr_t)_start || !f)
        return 32;
    if (auxv_get(argv, argc, LX_AT_PHENT, &f) != 56 || !f || auxv_get(argv, argc, LX_AT_PHNUM, &f) == 0 || !f)
        return 33;
    /* AT_PHDR is this image's header table: an executable PT_LOAD among
     * its AT_PHNUM entries holds _start. */
    const uint8_t *ph = (const uint8_t *)(uintptr_t)auxv_get(argv, argc, LX_AT_PHDR, &f);
    uint64_t phnum = auxv_get(argv, argc, LX_AT_PHNUM, &f), entry = (uint64_t)(uintptr_t)_start;
    int text = 0;
    for (uint64_t i = 0; ph != 0 && i < phnum; i++) {
        const uint8_t *h = ph + i * 56;
        uint64_t vaddr = *(const uint64_t *)(h + 16), memsz = *(const uint64_t *)(h + 40);
        if (*(const uint32_t *)h == 1 && (*(const uint32_t *)(h + 4) & 1) && entry >= vaddr && entry < vaddr + memsz)
            text = 1;   /* PT_LOAD, PF_X */
    }
    if (!text)
        return 34;
    if (auxv_get(argv, argc, LX_AT_RANDOM, &f) == 0 || !f)
        return 35;
    const char *fn = (const char *)(uintptr_t)auxv_get(argv, argc, LX_AT_EXECFN, &f);
    if (!f || fn == 0 || !streq(fn, LXTEST_PATH))
        return 36;
    if (auxv_get(argv, argc, LX_AT_SECURE, &f) != secure || !f)
        return 37;
    uint64_t hw = auxv_get(argv, argc, LX_AT_HWCAP, &f);
#if defined(__x86_64__)
    if (!f || hw != expect_hwcap())
        return 38;
#else
    if (!f || (hw & expect_hwcap()) != expect_hwcap())
        return 38;
#endif
    (void)auxv_get(argv, argc, LX_AT_HWCAP2, &f);
    if (!f)
        return 39;
    if (auxv_get(argv, argc, LX_AT_UID, &f) != (uint64_t)sc0(LX_getuid) ||
        auxv_get(argv, argc, LX_AT_EUID, &f) != (uint64_t)sc0(LX_geteuid))
        return 40;
    return 0;
}

/* The checking modes, in the image an exec started. */
static int exec_mode(int argc, char **argv)
{
    char **envp = argv + argc + 1;
    long pid = sc0(LX_getpid);
    if (sc0(LX_gettid) != pid)
        return 2;   /* the exec'ing thread is the process's first */
    if (streq(argv[1], "exec-child")) {
        if (argc != 2 || envp[0] == 0 || !streq(envp[0], "LXV=1") || envp[1] == 0 || !streq(envp[1], "X=two") ||
            envp[2] != 0)
            return 3;
        if (sc2(LX_fcntl, 20, LX_F_GETFD) != 0)
            return 4;   /* kept, and without the flag */
        if (sc2(LX_fcntl, 21, LX_F_GETFD) != -9 || sc2(LX_fcntl, 22, LX_F_GETFD) != -9)
            return 5;   /* O_CLOEXEC (dup3) and FD_CLOEXEC (fcntl): closed */
        struct lx_sigaction o;
        if (sc4(LX_rt_sigaction, 10, 0, &o, 8) != 0 || o.handler != 0)
            return 6;   /* a caught signal is back to SIG_DFL */
        if (sc4(LX_rt_sigaction, 12, 0, &o, 8) != 0 || o.handler != 1)
            return 7;   /* an ignored one stays ignored */
        uint64_t m = 0;
        if (sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &m, 8) != 0 || (m & (1ull << 1)) == 0)
            return 8;   /* the mask is kept */
#if defined(__x86_64__)
        unsigned long fs = 1;
        if (sc2(LX_arch_prctl, LX_ARCH_GET_FS, &fs) != 0 || fs != 0)
            return 9;   /* no thread pointer from the old image */
#endif
        if (sc3(LX_write, 20, "x", 1) != 1)
            return 10;
        return 0;
    }
    if (streq(argv[1], "exec-auxv"))
        return auxv_check(argc, argv, 1);   /* ruid 1000, euid 0: AT_SECURE */
    if (streq(argv[1], "exec-script")) {
        /* "#! /boot/tests/linux/lxtest  exec-script " run as lx-script a1 */
        if (argc != 4 || !streq(argv[0], LXTEST_PATH) || !streq(argv[2], "/tmp/lx-script") || !streq(argv[3], "a1"))
            return 3;
        return 0;
    }
    if (streq(argv[1], "exec-tid"))
        return 0;   /* reached from a second thread: the tid check above is the test */
    if (streq(argv[1], "exec-wait")) {
        /* The vfork parent must be running already: it writes fd 23. */
        struct lx_pollfd pf = { .fd = 23, .events = LX_POLLIN };
        if (lx_poll_ms(&pf, 1, 3000) != 1)
            return 3;
        char b;
        return sc3(LX_read, 23, &b, 1) == 1 ? 0 : 4;
    }
    return 99;
}

static const char *const g_exec_env[] = { "LXV=1", "X=two", 0 };

static int exec_from_thread(void *arg)
{
    (void)arg;
    const char *const av[] = { LXTEST_PATH, "exec-tid", 0 };
    sc3(LX_execve, LXTEST_PATH, av, g_exec_env);
    return 98;   /* only if the exec failed */
}

static int vfork_exec_child(void *arg)
{
    (void)arg;
    const char *const av[] = { LXTEST_PATH, "exec-wait", 0 };
    sc3(LX_execve, LXTEST_PATH, av, g_exec_env);
    lx_exit(127);
    return 127;
}

/* Linux's own numbers for O_DIRECTORY on this architecture, written out
 * rather than taken from linux_abi.h, which the kernel shares. */
#if defined(__x86_64__)
#define LINUX_O_DIRECTORY 0200000
#else
#define LINUX_O_DIRECTORY 040000
#endif

/*
 * --- what BusyBox needed (roadmap M3 PR 4) ---
 * An interrupted nanosleep reports the time it did not sleep; mkdir of
 * "." is EEXIST; the umask is the process's own and creation applies it;
 * chmod and utimensat change a file's mode and modification time.
 */
static volatile int g_usr1_seen;
static void usr1_handler(int sig) { (void)sig; g_usr1_seen = 1; }

/* "/proc/<pid>/<file>" into `buf`. */
static void proc_path(char *buf, long pid, const char *file)
{
    char digits[24];
    int n = 0;
    do {
        digits[n++] = (char)('0' + pid % 10);
        pid /= 10;
    } while (pid > 0);
    const char *pre = "/proc/";
    char *o = buf;
    while (*pre)
        *o++ = *pre++;
    while (n > 0)
        *o++ = digits[--n];
    *o++ = '/';
    while (*file)
        *o++ = *file++;
    *o = '\0';
}

/* A child that becomes uid and gid 1000 (which clears its privileges and,
 * the effective ids changing, its dumpable flag), sets the flag when
 * `dumpable` is 0 or 1 (-1 leaves it as the change left it), says so on
 * `ready` and waits until every write end of `go` is closed (it closes
 * its own copy, `go_w`, first). */
static long uid1000_target(int dumpable, int ready, int go, int go_w)
{
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        sc1(LX_close, go_w);
        /* The outcome goes on `ready` whatever it is: a target that died
         * silently would leave the parent waiting for its byte forever. */
        char res = 'r';
        if (sc3(LX_setresgid, 1000, 1000, 1000) != 0 || sc3(LX_setresuid, 1000, 1000, 1000) != 0)
            res = '2';
        else if (dumpable < 0 ? sc2(LX_prctl, LX_PR_GET_DUMPABLE, 0) != 0   /* cleared by the change, as Linux's */
                              : sc2(LX_prctl, LX_PR_SET_DUMPABLE, dumpable) != 0)
            res = '3';
        CHILD_CHECK(sc3(LX_write, ready, &res, 1) == 1, 4);
        if (res != 'r')
            lx_exit(res - '0');
        char x;
        sc3(LX_read, go, &x, 1);   /* until the parent closes it */
        lx_exit(0);
    }
    return c;
}

/*
 * Shell completeness S3: who may look inside another process -- its
 * environ, and its cwd, root and exe links (procfs P5, Linux's ptrace read
 * check). A reader of uid 1000 without privileges is refused the
 * environment and cwd of a process that dropped from root to uid 1000
 * (the change cleared its dumpable flag: EACCES), and reads those of one
 * that set the flag again; a root process is not even visible to it (ENOENT, P1).
 * The process itself always may.
 */
static void inspect_tests(long pid)
{
    char path[48], lnk[64];
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/proc/self/environ", 0, 0);
    CHECKV(fd >= 0, fd);
    sc1(LX_close, fd);
    CHECKV(sc4(LX_readlinkat, LX_AT_FDCWD, "/proc/self/exe", lnk, sizeof(lnk)) > 0, 0);
    int ready[2], go[2];
    CHECKV(sc2(LX_pipe2, ready, 0) == 0 && sc2(LX_pipe2, go, 0) == 0, 0);
    long hidden = uid1000_target(-1, ready[1], go[0], go[1]);   /* dropped from root, flag untouched */
    long open_ = uid1000_target(1, ready[1], go[0], go[1]);
    CHECKV(hidden > 0 && open_ > 0, hidden);
    char x[2];
    CHECKV(sc3(LX_read, ready[0], x, 1) == 1 && sc3(LX_read, ready[0], x + 1, 1) == 1, 0);
    CHECKV(x[0] == 'r' && x[1] == 'r', (x[0] << 8) | x[1]);   /* both set up; '3': the flag was not as wanted */
    long r = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (r == 0) {
        sc1(LX_close, go[1]);
        CHILD_CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0, 2);
        proc_path(path, hidden, "environ");
        CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, path, 0, 0) == -13, 3);   /* non-dumpable: EACCES */
        proc_path(path, hidden, "cwd");
        CHILD_CHECK(sc4(LX_readlinkat, LX_AT_FDCWD, path, lnk, sizeof(lnk)) == -13, 4);
        proc_path(path, hidden, "status");
        long sfd = sc4(LX_openat, LX_AT_FDCWD, path, 0, 0);   /* still visible: only looking inside is refused */
        CHILD_CHECK(sfd >= 0, 5);
        sc1(LX_close, sfd);
        proc_path(path, open_, "environ");
        long efd = sc4(LX_openat, LX_AT_FDCWD, path, 0, 0);   /* the control: dumpable, same ids */
        CHILD_CHECK(efd >= 0, 6);
        sc1(LX_close, efd);
        proc_path(path, open_, "cwd");
        CHILD_CHECK(sc4(LX_readlinkat, LX_AT_FDCWD, path, lnk, sizeof(lnk)) > 0, 7);
        proc_path(path, pid, "environ");   /* root's: another user's process does not exist for it */
        CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, path, 0, 0) == -2, 8);
        lx_exit(0);
    }
    CHECKV(r > 0, r);
    int32_t st = -1;
    CHECKV(sc4(LX_wait4, r, &st, 0, 0) == r && st == 0, st);
    /* This process, root with every privilege, may: the rule is the
     * privilege (PRIV_PROC), not the user. */
    proc_path(path, hidden, "environ");
    fd = sc4(LX_openat, LX_AT_FDCWD, path, 0, 0);
    CHECKV(fd >= 0, fd);
    sc1(LX_close, fd);
    sc1(LX_close, go[1]);   /* the targets' reads end */
    CHECKV(sc4(LX_wait4, hidden, &st, 0, 0) == hidden && st == 0, st);
    CHECKV(sc4(LX_wait4, open_, &st, 0, 0) == open_ && st == 0, st);
    sc1(LX_close, go[0]);
    sc1(LX_close, ready[0]);
    sc1(LX_close, ready[1]);
}

/* The owner and group of `path` (following links unless `nofollow`), as
 * owner << 32 | group, or -1. */
static long owner_of(const char *path, int nofollow)
{
    struct lx_stat sb;
    if (sc4(LX_newfstatat, LX_AT_FDCWD, path, &sb, nofollow ? LX_AT_SYMLINK_NOFOLLOW : 0) != 0)
        return -1;
    return ((long)sb.st_uid << 32) | (long)sb.st_gid;
}
#define OWNER(u, g) (((long)(u) << 32) | (long)(g))

/*
 * Shell completeness S5: settimeofday, clock_settime and reboot, in
 * Linux's order of checks; /dev/rtc0's two requests. As root the wall
 * clock moves an hour ahead and back; reboot is only ever called with a
 * bad magic number, a bad command or CAD_OFF, and to uid 1000 -- each of
 * which, if its check were missing, would restart this machine.
 */
static long realtime_s(void)
{
    struct lx_timespec ts;
    sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &ts);
    return (long)ts.tv_sec;
}

static void power_clock_tests(void)
{
    struct lx_timespec ts = { .tv_sec = realtime_s(), .tv_nsec = 0 };
    CHECKV(sc2(LX_clock_settime, LX_CLOCK_MONOTONIC, &ts) == -22, 0);   /* only REALTIME is settable */
    struct lx_timespec bad = { .tv_sec = ts.tv_sec, .tv_nsec = 1000000000 };
    CHECKV(sc2(LX_clock_settime, LX_CLOCK_REALTIME, &bad) == -22, 0);
    bad = (struct lx_timespec){ .tv_sec = -1, .tv_nsec = 0 };
    CHECKV(sc2(LX_clock_settime, LX_CLOCK_REALTIME, &bad) == -22, 0);
    struct lx_timeval tv = { .tv_sec = ts.tv_sec, .tv_usec = 1000000 };
    CHECKV(sc2(LX_settimeofday, &tv, 0) == -22, 0);
    int32_t tz[2] = { 16 * 60, 0 };
    CHECKV(sc2(LX_settimeofday, 0, tz) == -22, 0);   /* beyond 15 hours */
    CHECKV(sc2(LX_settimeofday, 0, 0) == 0, 0);       /* nothing to set: root may */
    /* An hour ahead, read back, and back again. */
    long before = realtime_s();
    struct lx_timespec ahead = { .tv_sec = before + 3600, .tv_nsec = 0 };
    CHECKV(sc2(LX_clock_settime, LX_CLOCK_REALTIME, &ahead) == 0, 0);
    long now = realtime_s();
    tv = (struct lx_timeval){ .tv_sec = now - 3600, .tv_usec = 0 };
    CHECKV(sc2(LX_settimeofday, &tv, 0) == 0, 0);
    CHECKV(now >= before + 3600 && now <= before + 3602, now - before);
    long back = realtime_s() - before;
    CHECKV(back >= 0 && back <= 2, back);
    /* reboot: the magic numbers, then the command. */
    CHECKV(sc4(LX_reboot, 0xfee1deaeL, 672274793L, 0x01234567L, 0) == -22, 0);
    CHECKV(sc4(LX_reboot, 0xfee1deadL, 12345L, 0x01234567L, 0) == -22, 0);
    CHECKV(sc4(LX_reboot, 0xfee1deadL, 672274793L, 0x45584543L, 0) == -22, 0);   /* kexec */
    CHECKV(sc4(LX_reboot, 0xfee1deadL, 672274793L, 0, 0) == 0, 0);               /* CAD_OFF */
    /* /dev/rtc0: a plausible date, refusals of the rest. */
    long rtc = sc4(LX_openat, LX_AT_FDCWD, "/dev/rtc0", LX_O_RDWR, 0);
    CHECKV(rtc >= 0, rtc);
    int32_t tm[9];
    CHECKV(sc3(LX_ioctl, rtc, 0x80247009L, tm) == 0, 0);   /* RTC_RD_TIME */
    CHECKV(tm[5] >= 125 && tm[4] >= 0 && tm[4] <= 11 && tm[3] >= 1 && tm[3] <= 31 && tm[2] <= 23, tm[5]);
    tm[4] = 12;
    CHECKV(sc3(LX_ioctl, rtc, 0x4024700aL, tm) == -22, 0);   /* RTC_SET_TIME of month 13 */
    CHECKV(sc3(LX_ioctl, rtc, 0x7001L, 0) == -25, 0);         /* RTC_AIE_ON: ENOTTY */
    char b;
    CHECKV(sc3(LX_read, rtc, &b, 1) == -22, 0);
    sc1(LX_close, rtc);
    /* uid 1000: every one EPERM. */
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        CHILD_CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0, 2);
        CHILD_CHECK(sc4(LX_reboot, 0xfee1deadL, 672274793L, 0x01234567L, 0) == -1, 3);
        CHILD_CHECK(sc2(LX_clock_settime, LX_CLOCK_REALTIME, &ahead) == -1, 4);
        CHILD_CHECK(sc2(LX_settimeofday, 0, 0) == -1, 5);
        lx_exit(0);
    }
    int32_t st = -1;
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
}

/*
 * Shell completeness S6: mount(2) and umount2(2). A ramfs mounted and
 * written, read-only refusing a create, the flags and options the native
 * mount has not refused, the source path rules; uid 1000 (no PRIV_MOUNT)
 * refused both.
 */
static void mount_tests(void)
{
    sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxmnt", 0755);
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 0, 0) == 0, 0);
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmnt/f", LX_O_WRONLY | LX_O_CREAT, 0644);
    CHECKV(fd >= 0, fd);
    sc1(LX_close, fd);
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 0) == 0, 0);
    CHECKV(sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmnt/f", LX_O_RDONLY, 0) == -2, 0);   /* the ramfs went with it */
    /* Directories 400 deep: a path through all of them, no way to put one
     * into itself, and an unmount that takes them down. */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 0, 0) == 0, 0);
    static char deep[11 + 2 * 400 + 1] = "/tmp/lxmnt";
    int depth = 0;
    for (long at = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmnt", LINUX_O_DIRECTORY, 0); at >= 0 && depth < 400; depth++) {
        deep[10 + 2 * depth] = '/', deep[11 + 2 * depth] = 'd';
        long made = sc3(LX_mkdirat, at, "d", 0755), next = sc4(LX_openat, at, "d", LINUX_O_DIRECTORY, 0);
        sc1(LX_close, at);
        at = next;
        if (made != 0 || next < 0)
            break;
        if (depth == 399)
            sc1(LX_close, next);
    }
    CHECKV(depth == 400, depth);
    struct lx_stat ds;
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, deep, &ds, 0) == 0, sc4(LX_newfstatat, LX_AT_FDCWD, deep, &ds, 0));
    deep[sizeof(deep) - 2] = 'e';
    CHECKV(sc4(LX_renameat, LX_AT_FDCWD, "/tmp/lxmnt/d", LX_AT_FDCWD, deep) == -22, 0);
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 0) == 0, 0);
    /* MS_RDONLY, with BusyBox's MS_SILENT and the old magic. */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 0xc0ed0000L | 32768 | 1, 0) == 0, 0);
    CHECKV(sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmnt/f", LX_O_WRONLY | LX_O_CREAT, 0644) == -30, 0);   /* EROFS */
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 16) == -22, 0);  /* no flag of Linux's */
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 1) == 0, 0);     /* MNT_FORCE */
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 2) == -22, 0);   /* MNT_DETACH: nothing is mounted there */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 32, 0) == -22, 0);           /* MS_REMOUNT */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 2, 0) == 0, 0);              /* MS_NOSUID */
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 2) == 0, 0);     /* MNT_DETACH */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 0, "size=1m") == -22, 0);    /* options */
    CHECKV(sc5(LX_mount, "/dev/nosuch", "/tmp/lxmnt", "cosmofs", 0, 0) == -2, 0);    /* no such device */
    CHECKV(sc5(LX_mount, "/tmp/x", "/tmp/lxmnt", "ramfs", 0, 0) == -2, 0);          /* not under /dev */
    CHECKV(sc5(LX_mount, "none", "/tmp/lxmnt", "nosuchfs", 0, 0) == -19, 0);         /* ENODEV */
    CHECKV(sc5(LX_mount, 0, "/tmp/lxmnt", "proc", 0, "") == 0, 0);                    /* no source; proc */
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmnt/uptime", LX_O_RDONLY, 0);
    CHECKV(fd >= 0, fd);
    sc1(LX_close, fd);
    CHECKV(sc2(LX_umount2, "/tmp/lxmnt", 0) == 0, 0);
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        CHILD_CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0, 2);
        CHILD_CHECK(sc5(LX_mount, "none", "/tmp/lxmnt", "ramfs", 0, 0) == -1, 3);
        CHILD_CHECK(sc2(LX_umount2, "/", 0) == -1, 4);
        lx_exit(0);
    }
    int32_t st = -1;
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
}

/*
 * Shell completeness S4: fchown, fchownat (by path, AT_SYMLINK_NOFOLLOW --
 * lchown -- and AT_EMPTY_PATH) and chroot, as root and refused to a
 * process of uid 1000 (which has no privileges).
 */
static int chroot_sleeper(void *arg)
{
    (void)arg;
    for (;;) {   /* a second thread, until the process ends */
        struct lx_timespec nap = { 1, 0 };
        sc2(LX_nanosleep, &nap, 0);
    }
    return 0;
}

static void ownership_tests(void)
{
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxown.lnk", 0);
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxown", LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC, 0644);
    CHECKV(fd >= 0, fd);
    CHECKV(sc3(LX_fchown, fd, 1000, 1000) == 0, 0);
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(1000, 1000), owner_of("/tmp/lxown", 0));
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown", 2000, -1, 0) == 0, 0);   /* -1: the group stays */
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(2000, 1000), owner_of("/tmp/lxown", 0));
    /* lchown's form: the link changes, its target does not. */
    CHECKV(sc3(LX_symlinkat, "lxown", LX_AT_FDCWD, "/tmp/lxown.lnk") == 0, 0);
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown.lnk", 3000, 3000, LX_AT_SYMLINK_NOFOLLOW) == 0, 0);
    CHECKV(owner_of("/tmp/lxown.lnk", 1) == OWNER(3000, 3000), owner_of("/tmp/lxown.lnk", 1));
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(2000, 1000), owner_of("/tmp/lxown", 0));
    /* Without the flag a link is followed: the target changes. */
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown.lnk", 2500, -1, 0) == 0, 0);
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(2500, 1000) && owner_of("/tmp/lxown.lnk", 1) == OWNER(3000, 3000), 0);
    CHECKV(sc5(LX_fchownat, fd, "", 4000, -1, LX_AT_EMPTY_PATH) == 0, 0);   /* the open file itself */
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(4000, 1000), owner_of("/tmp/lxown", 0));
    CHECKV(sc5(LX_fchownat, fd, "", 4000, -1, 0) == -2, 0);                 /* an empty path needs the flag */
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown", 0, 0, 0x8000) == -22, 0);   /* an unknown flag */
    /* Linux's flags are an int: the register's upper half is not read. */
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown", -1, -1, 1L << 32) == 0, 0);
    /* A chown that changes neither id still clears the set-id bits, as
     * Linux's chown_common; set-group-ID without group execute stays. */
    struct lx_stat ms;
    CHECKV(sc2(LX_fchmod, fd, 06755) == 0 && sc3(LX_fchown, fd, -1, -1) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxown", &ms, 0) == 0 && (ms.st_mode & 07777) == 0755, ms.st_mode);
    CHECKV(sc2(LX_fchmod, fd, 06745) == 0 && sc3(LX_fchown, fd, -1, -1) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxown", &ms, 0) == 0 && (ms.st_mode & 07777) == 02745, ms.st_mode);
    CHECKV(sc2(LX_fchmod, fd, 0644) == 0, 0);
    /* A trailing slash enters the link's directory even with NOFOLLOW. */
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxodir.lnk", 0);
    sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxodir", 0755);
    CHECKV(sc3(LX_symlinkat, "lxodir", LX_AT_FDCWD, "/tmp/lxodir.lnk") == 0, 0);
    CHECKV(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxodir.lnk/", 6000, -1, LX_AT_SYMLINK_NOFOLLOW) == 0, 0);
    CHECKV((owner_of("/tmp/lxodir", 0) >> 32) == 6000 && (owner_of("/tmp/lxodir.lnk", 1) >> 32) == 0,
           owner_of("/tmp/lxodir", 0));

    /* chroot: a child stands at the new root and names only what is under
     * it; the parent's root is unchanged. */
    sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxroot", 0755);
    long mk = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxroot/marker", LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0644);
    CHECKV(mk >= 0, mk);
    sc1(LX_close, mk);
    CHECKV(sc1(LX_chroot, "/tmp/lxown") == -20, 0);   /* ENOTDIR */
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        /* fchownat(AT_FDCWD, "", AT_EMPTY_PATH) is the working directory. */
        CHILD_CHECK(sc1(LX_chdir, "/tmp/lxodir") == 0, 8);
        CHILD_CHECK(sc5(LX_fchownat, LX_AT_FDCWD, "", 7000, -1, LX_AT_EMPTY_PATH) == 0, 9);
        CHILD_CHECK((owner_of("/tmp/lxodir", 0) >> 32) == 7000, 10);
        /* A directory opened before the chroot is not a way back out. */
        long outer = sc4(LX_openat, LX_AT_FDCWD, "/tmp", LINUX_O_DIRECTORY, 0);
        CHILD_CHECK(outer >= 0, 11);
        CHILD_CHECK(sc1(LX_chroot, "/tmp/lxroot") == 0, 2);
        CHILD_CHECK(sc4(LX_openat, outer, "lxown", 0, 0) == -13, 12);   /* EACCES: opened under the old root */
        CHILD_CHECK(sc1(LX_fchdir, outer) == -13, 13);
        long m = sc4(LX_openat, LX_AT_FDCWD, "/marker", 0, 0);
        CHILD_CHECK(m >= 0, 3);
        CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxroot/marker", 0, 0) == -2, 4);   /* outside: gone */
        CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, "../../marker", 0, 0) >= 0, 5);          /* .. stops at it */
        char cwd[16];
        CHILD_CHECK(sc2(LX_getcwd, cwd, sizeof(cwd)) > 0 && cwd[0] == '/' && cwd[1] == '\0', 6);   /* it stands there */
        lx_exit(0);
    }
    int32_t st = -1;
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
    CHECKV(owner_of("/tmp/lxroot/marker", 0) >= 0, 0);   /* the parent's root is its own */

    /* A directory moved out from under the root is not a way out: a child
     * chrooted at /tmp/lxjail opens /in; the parent, outside, renames it to
     * /tmp/lxout; from it `..` would reach /tmp, so the walk is refused. */
    {
        sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxjail", 0755);
        sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxjail/in", 0755);
        long m2 = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxjail/m2", LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0644);
        long lm = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmark", LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0644);
        CHECKV(m2 >= 0 && lm >= 0, m2);
        sc1(LX_close, m2);
        sc1(LX_close, lm);
        int ready[2], moved[2];
        CHECKV(sc2(LX_pipe2, ready, 0) == 0 && sc2(LX_pipe2, moved, 0) == 0, 0);
        c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
        if (c == 0) {
            CHILD_CHECK(sc1(LX_chroot, "/tmp/lxjail") == 0, 2);
            long in = sc4(LX_openat, LX_AT_FDCWD, "/in", LINUX_O_DIRECTORY, 0);
            CHILD_CHECK(in >= 0, 3);
            long ok = sc4(LX_openat, in, "../m2", 0, 0);   /* inside: the control */
            CHILD_CHECK(ok >= 0, 4);
            sc1(LX_close, ok);
            CHILD_CHECK(sc3(LX_write, ready[1], "r", 1) == 1, 5);
            char b;
            CHILD_CHECK(sc3(LX_read, moved[0], &b, 1) == 1, 6);
            CHILD_CHECK(sc4(LX_openat, in, "../lxmark", 0, 0) == -13, 7);   /* EACCES: /tmp is outside */
            CHILD_CHECK(sc1(LX_fchdir, in) == 0, 8);                          /* entering it is not the escape */
            CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, "../lxmark", 0, 0) == -13, 9);   /* walking from it is */
            lx_exit(0);
        }
        char b;
        CHECKV(c > 0 && sc3(LX_read, ready[0], &b, 1) == 1, c);
        CHECKV(sc4(LX_renameat, LX_AT_FDCWD, "/tmp/lxjail/in", LX_AT_FDCWD, "/tmp/lxout") == 0, 0);
        CHECKV(sc3(LX_write, moved[1], "m", 1) == 1, 0);
        CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
        for (int i = 0; i < 2; i++) {
            sc1(LX_close, ready[i]);
            sc1(LX_close, moved[i]);
        }
        /* Nor while a walk is on its way, which stands in /in for 30 steps
         * before it climbs (backlog SEC-3; Linux lets this one out). */
        c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
        if (c == 0) {
            static char slow[3 + 60 + 10 + 1] = "/in";
            for (int i = 0; i < 30; i++)
                slow[3 + 2 * i] = '/', slow[4 + 2 * i] = '.';
            for (int i = 0; i < 10; i++)
                slow[63 + i] = "/../lxmark"[i];
            CHILD_CHECK(sc1(LX_chroot, "/tmp/lxjail") == 0, 2);
            for (int i = 0; i < 5000; i++) {
                long got = sc4(LX_openat, LX_AT_FDCWD, slow, 0, 0);
                CHILD_CHECK(got < 0, 7);
                CHILD_CHECK(got == -2 || got == -13, 8);   /* ENOENT inside, or while /in is away; EACCES */
            }
            lx_exit(0);
        }
        int away = 1;
        while (c > 0 && (st = -1, sc4(LX_wait4, c, &st, LX_WNOHANG, 0)) == 0) {
            CHECKV(sc4(LX_renameat, LX_AT_FDCWD, away ? "/tmp/lxout" : "/tmp/lxjail/in", LX_AT_FDCWD,
                       away ? "/tmp/lxjail/in" : "/tmp/lxout") == 0, away);
            away = !away;
        }
        CHECKV(c > 0 && st == 0, st);
        sc3(LX_unlinkat, LX_AT_FDCWD, away ? "/tmp/lxout" : "/tmp/lxjail/in", LX_AT_REMOVEDIR);
        sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxjail/m2", 0);
        sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxjail", LX_AT_REMOVEDIR);
        sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxmark", 0);
    }

    /* All the threads of a process have the new root. */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        static int32_t ptid, ctid;   /* THREAD_FLAGS writes both words */
        long t = lx_clone(chroot_sleeper, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &ctid, g_tcb);
        CHILD_CHECK(t > 0, 2);
        CHILD_CHECK(sc1(LX_chroot, "/tmp/lxroot") == 0, 3);
        CHILD_CHECK(sc4(LX_openat, LX_AT_FDCWD, "/marker", 0, 0) >= 0, 4);
        lx_exit(0);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);

    /* Refused to uid 1000: another's file, and chroot (PRIV_MOUNT). */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        CHILD_CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0, 2);
        CHILD_CHECK(sc3(LX_fchown, fd, 1000, 1000) == -1, 3);                            /* EPERM */
        CHILD_CHECK(sc5(LX_fchownat, LX_AT_FDCWD, "/tmp/lxown", 1000, -1, 0) == -1, 4);
        CHILD_CHECK(sc1(LX_chroot, "/tmp/lxroot") == -1, 5);
        lx_exit(0);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
    CHECKV(owner_of("/tmp/lxown", 0) == OWNER(4000, 1000), owner_of("/tmp/lxown", 0));
    sc1(LX_close, fd);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxown.lnk", 0);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxown", 0);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxroot/marker", 0);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxroot", LX_AT_REMOVEDIR);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxodir.lnk", 0);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxodir", LX_AT_REMOVEDIR);

    /* -1 keeps an id in the set*id calls (a regression of this unit's
     * first build, found in review: it reached them as 4294967295). */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        uint32_t r = 9, e = 9, sv = 9;
        CHILD_CHECK(sc3(LX_setresuid, -1, -1, -1) == 0, 2);
        CHILD_CHECK(sc3(LX_setresgid, -1, 1000, -1) == 0, 3);
        CHILD_CHECK(sc3(LX_getresgid, &r, &e, &sv) == 0 && r == 0 && e == 1000 && sv == 0, 4);
        CHILD_CHECK(sc2(LX_setregid, -1, 0) == 0, 5);
        CHILD_CHECK(sc3(LX_getresgid, &r, &e, &sv) == 0 && r == 0 && e == 0, 6);
        CHILD_CHECK(sc3(LX_setresuid, -1, 1000, -1) == 0, 7);   /* musl's seteuid */
        CHILD_CHECK(sc3(LX_getresuid, &r, &e, &sv) == 0 && r == 0 && e == 1000 && sv == 0, 8);
        CHILD_CHECK(sc2(LX_setreuid, -1, 0) == 0, 9);
        CHILD_CHECK(sc3(LX_getresuid, &r, &e, &sv) == 0 && r == 0 && e == 0 && sv == 0, 10);
        lx_exit(0);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
}

/*
 * LX-3: a relative sleep that a stop interrupts ends when it would have,
 * not a whole request after the continue (Linux restarts it through
 * restart_syscall with what is left). `how` 0 is nanosleep without a rem,
 * 1 a relative clock_nanosleep with one. The child sleeps 1 s; the parent
 * stops it 200 ms in and continues it 400 ms later, so it ends at 1 s, or
 * at the continue if that came later. The child's status is the sleep's
 * length in 20 ms units. The whole request again would be about 1.6 s.
 */
#if defined(__x86_64__)
#define LX_NR_RESTART_SYSCALL 219
#else
#define LX_NR_RESTART_SYSCALL 128
#endif
static void stop_sleep_test(int how)
{
    int ready[2];
    CHECKV(sc2(LX_pipe2, ready, 0) == 0, 0);
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        struct lx_timespec one = { 1, 0 }, rem = { 0, 0 };
        char x = 'r';
        CHILD_CHECK(sc3(LX_write, ready[1], &x, 1) == 1, 255);
        uint64_t t0 = clock_ns(LX_CLOCK_MONOTONIC);
        long r = how == 0 ? sc2(LX_nanosleep, &one, 0) : sc4(LX_clock_nanosleep, LX_CLOCK_MONOTONIC, 0, &one, &rem);
        uint64_t ms = (clock_ns(LX_CLOCK_MONOTONIC) - t0) / 1000000;
        CHILD_CHECK(r == 0, 254);
        lx_exit((int)(ms / 20 > 250 ? 250 : ms / 20));
    }
    CHECKV(c > 0, c);
    char x;
    CHECKV(sc3(LX_read, ready[0], &x, 1) == 1, 0);
    uint64_t t0 = clock_ns(LX_CLOCK_MONOTONIC);
    struct lx_timespec nap = { 0, 200000000 };
    sc2(LX_nanosleep, &nap, 0);
    CHECKV(sc2(LX_kill, c, 19) == 0, 0);                                /* SIGSTOP */
    nap.tv_nsec = 400000000;
    sc2(LX_nanosleep, &nap, 0);
    CHECKV(sc2(LX_kill, c, 18) == 0, 0);                                /* SIGCONT */
    long cont_ms = (long)((clock_ns(LX_CLOCK_MONOTONIC) - t0) / 1000000);
    int32_t st = -1;
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && (st & 0x7f) == 0, st);
    long ms = ((st >> 8) & 0xff) * 20;
    long due = cont_ms > 1000 ? cont_ms : 1000;
    CHECKV(ms >= 980 && ms <= due + 400, ms);
    sc1(LX_close, ready[0]);
    sc1(LX_close, ready[1]);
}

static void stop_sleep_tests(void)
{
    stop_sleep_test(0);
    stop_sleep_test(1);
    /* Nothing recorded (busybox_needs' handler-interrupted sleep's record
     * went at its rt_sigreturn): EINTR, as Linux's. */
    CHECKV(sc0(LX_NR_RESTART_SYSCALL) == -4, 0);
}

static void busybox_needs(long pid)
{
    struct lx_sigaction h = { .handler = (uint64_t)(uintptr_t)usr1_handler, .flags = LX_SA_RESTORER,
                              .restorer = (uint64_t)(uintptr_t)lx_restorer }, old;
    CHECKV(sc4(LX_rt_sigaction, 10, &h, &old, 8) == 0, 0);
    uint64_t m10 = 1ull << 9, prev = 0;
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_UNBLOCK, &m10, &prev, 8) == 0, 0);
    g_usr1_seen = 0;
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        struct lx_timespec t = { 0, 200000000 };
        sc2(LX_nanosleep, &t, 0);
        sc2(LX_kill, pid, 10);
        lx_exit(0);
    }
    struct lx_timespec want = { 5, 0 }, rem = { 0, 0 };
    long r = sc2(LX_nanosleep, &want, &rem);
    CHECKV(r == -4 && g_usr1_seen, r);                                  /* EINTR, after the handler */
    CHECKV(rem.tv_sec >= 3 && rem.tv_sec <= 5, rem.tv_sec);             /* about 4.8 s were left, not 0 */
    int32_t st = -1;
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c, st);
    CHECKV(sc4(LX_rt_sigaction, 10, &old, 0, 8) == 0 && sc4(LX_rt_sigprocmask, LX_SIG_SETMASK, &prev, 0, 8) == 0, 0);

    CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/.", 0755) == -17, 0);    /* EEXIST, not EINVAL */
    CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/./", 0755) == -17, 0);

    long um = sc1(LX_umask, 027);
    CHECKV(um == 022, um);
    CHECKV(sc1(LX_umask, 027) == 027, 0);
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lx-umask", LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0666);
    CHECKV(fd >= 0, fd);
    sc1(LX_close, fd);
    struct lx_stat sb;
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lx-umask", &sb, 0) == 0 && (sb.st_mode & 0777) == 0640, sb.st_mode);
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0)
        lx_exit((int)sc1(LX_umask, 0));                                 /* the child's, inherited */
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == (027 << 8), st);
    CHECKV(sc1(LX_umask, 022) == 027, 0);

    CHECKV(sc4(LX_fchmodat, LX_AT_FDCWD, "/tmp/lx-umask", 0604, 0) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lx-umask", &sb, 0) == 0 && (sb.st_mode & 07777) == 0604, sb.st_mode);
    struct lx_timespec tv[2] = { { 0, LX_UTIME_OMIT }, { 1577934240, 5 } };   /* 2020-01-02 03:04:00 */
    CHECKV(sc4(LX_utimensat, LX_AT_FDCWD, "/tmp/lx-umask", tv, 0) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lx-umask", &sb, 0) == 0 && sb.st_mtime == 1577934240, sb.st_mtime);
    /* "Now" is the wall clock, the one a new file is stamped with: between
     * a CLOCK_REALTIME reading before the create and one after the stat, so
     * a stall between them cannot fail it (until v1.0.2 it was the time
     * since boot, so a new file was dated 1970). A second each way for the
     * whole-second mtime. */
    struct lx_timespec rt0, rt1;
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &rt0) == 0, 0);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lx-later", LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0644);
    sc1(LX_close, fd);
    struct lx_stat later;
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lx-later", &later, 0) == 0, 0);
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &rt1) == 0, 0);
    CHECKV(later.st_mtime >= rt0.tv_sec - 1 && later.st_mtime <= rt1.tv_sec + 1, later.st_mtime);
    CHECKV(sc4(LX_utimensat, LX_AT_FDCWD, "/tmp/lx-umask", 0, 0) == 0, 0);   /* now */
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lx-umask", &sb, 0) == 0 && sb.st_mtime != 1577934240 &&
           sb.st_mtime >= later.st_mtime, sb.st_mtime);
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-later", 0);
    tv[1].tv_nsec = 1000000000L;
    CHECKV(sc4(LX_utimensat, LX_AT_FDCWD, "/tmp/lx-umask", tv, 0) == -22, 0);   /* EINVAL */
    sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-umask", 0);
}

static void exec_tests(long pid)
{
    long dfd = sc4(LX_openat, LX_AT_FDCWD, "/tmp", LINUX_O_DIRECTORY, 0);
    CHECKV(dfd >= 0, dfd);   /* opendir's flags */
    sc1(LX_close, dfd);
    CHECKV(sc4(LX_openat, LX_AT_FDCWD, "/boot/tests/linux/lxtest", LINUX_O_DIRECTORY, 0) == -20, 0);   /* ENOTDIR */
    int32_t st;
    const char *const none[] = { "x", 0 };
    /* Failures leave the caller as it was. */
    CHECKV(sc3(LX_execve, "/tmp/lx-none", none, g_exec_env) == -2, 0);   /* ENOENT */
    CHECKV(put_file("/tmp/lx-noexec", "#!/bin/sh\n", 0644) == 0, 0);
    CHECKV(sc3(LX_execve, "/tmp/lx-noexec", none, g_exec_env) == -13, 0);   /* EACCES: no x bit */
    CHECKV(put_file("/tmp/lx-text", "just text\n", 0755) == 0, 0);
    CHECKV(sc3(LX_execve, "/tmp/lx-text", none, g_exec_env) == -8, 0);   /* ENOEXEC: a shell's to run */
    CHECKV(put_file("/tmp/lx-empty", "#!\n", 0755) == 0, 0);
    CHECKV(sc3(LX_execve, "/tmp/lx-empty", none, g_exec_env) == -8, 0);
    CHECKV(put_file("/tmp/lx-loop", "#!/tmp/lx-loop\n", 0755) == 0, 0);
    CHECKV(sc3(LX_execve, "/tmp/lx-loop", none, g_exec_env) == -40, 0);   /* ELOOP: four interpreters deep */
    CHECKV(sc0(LX_getpid) == pid, 0);

    /* The image replaced: argv, envp, close-on-exec, dispositions, mask. */
    int pfd[2], cl[2];
    CHECKV(sc2(LX_pipe2, pfd, 0) == 0 && sc2(LX_pipe2, cl, LX_O_CLOEXEC) == 0, 0);
    CHECKV(sc2(LX_fcntl, cl[0], LX_F_GETFD) == LX_FD_CLOEXEC, 0);   /* pipe2's O_CLOEXEC */
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        sc1(LX_close, pfd[0]);
        CHILD_CHECK(sc3(LX_dup3, pfd[1], 20, 0) == 20, 20);
        CHILD_CHECK(sc3(LX_dup3, pfd[1], 21, LX_O_CLOEXEC) == 21, 21);
        CHILD_CHECK(sc3(LX_dup3, pfd[1], 22, 0) == 22 && sc3(LX_fcntl, 22, LX_F_SETFD, LX_FD_CLOEXEC) == 0, 22);
        CHILD_CHECK(sc2(LX_fcntl, 22, LX_F_GETFD) == LX_FD_CLOEXEC, 23);
        sc1(LX_close, pfd[1]);
        struct lx_sigaction h = { .handler = (uint64_t)(uintptr_t)thread_handler, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                                  .restorer = (uint64_t)(uintptr_t)lx_restorer },
                            ign = { .handler = 1 };
        CHILD_CHECK(sc4(LX_rt_sigaction, 10, &h, 0, 8) == 0 && sc4(LX_rt_sigaction, 12, &ign, 0, 8) == 0, 24);
        const char *const av[] = { LXTEST_PATH, "exec-child", 0 };
        sc3(LX_execve, LXTEST_PATH, av, g_exec_env);
        lx_exit(25);
    }
    CHECKV(c > 0, c);
    sc1(LX_close, pfd[1]);
    char b = 0;
    CHECKV(sc3(LX_read, pfd[0], &b, 1) == 1 && b == 'x', b);   /* the new image wrote an inherited handle */
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
    sc1(LX_close, pfd[0]);
    sc1(LX_close, cl[0]);
    sc1(LX_close, cl[1]);

    /* A script: the interpreter, its one argument, the script, the rest. */
    CHECKV(put_file("/tmp/lx-script", "#! " LXTEST_PATH "  exec-script \nnot reached\n", 0755) == 0, 0);
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        const char *const av[] = { "lx-script", "a1", 0 };
        sc3(LX_execve, "/tmp/lx-script", av, g_exec_env);
        lx_exit(25);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);

    /* From a second thread: the first ends, the exec'ing one takes the pid. */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        static int32_t ptid, ctid;   /* THREAD_FLAGS writes both words */
        long t = lx_clone(exec_from_thread, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &ctid, g_tcb);
        CHILD_CHECK(t > 0, 30);
        for (;;) {   /* the first thread waits to be ended by the exec */
            struct lx_timespec nap = { 1, 0 };
            sc2(LX_nanosleep, &nap, 0);
        }
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);

    /* Linux to native: the personality follows the image. */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        const char *const av[] = { "init", "--exec-done", "7", 0 };
        sc3(LX_execve, "/boot/init", av, g_exec_env);
        lx_exit(25);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == (7 << 8), st);

    /* vfork then exec: the caller runs again once the child has exec'd,
     * not when it exits -- the new image waits for the caller's byte. */
    int vp[2];
    CHECKV(sc2(LX_pipe2, vp, 0) == 0 && sc3(LX_dup3, vp[0], 23, 0) == 23, 0);
    c = lx_clone(vfork_exec_child, g_vfork_stack + sizeof(g_vfork_stack), 0,
                 LX_CLONE_VM | LX_CLONE_VFORK | LX_CLONE_EXIT_SIGCHLD, 0, 0, 0);
    CHECKV(c > 0, c);
    CHECKV(sc3(LX_write, vp[1], "v", 1) == 1, 0);
    CHECKV(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0, st);
    sc1(LX_close, 23);
    sc1(LX_close, vp[0]);
    sc1(LX_close, vp[1]);
    for (const char *const *f = (const char *const[]){ "/tmp/lx-noexec", "/tmp/lx-text", "/tmp/lx-empty", "/tmp/lx-loop",
                                                         "/tmp/lx-script", 0 };
         *f; f++)
        sc3(LX_unlinkat, LX_AT_FDCWD, *f, 0);
}

static void auxv_tests(int argc, char **argv)
{
    CHECKV(auxv_check(argc, argv, 0) == 0, auxv_check(argc, argv, 0));
    /* AT_SECURE across an exec whose effective uid is not the real one. */
    int32_t st = -1;
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        CHILD_CHECK(sc3(LX_setresuid, 1000, 0, 0) == 0, 20);
        const char *const av[] = { LXTEST_PATH, "exec-auxv", 0 };
        sc3(LX_execve, LXTEST_PATH, av, g_exec_env);
        lx_exit(25);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c, c);
    CHECKV(st == 0, st);
    /* A program whose PT_INTERP names no file: ENOENT, and the caller,
     * with nothing of the new image, goes on (here: it runs a check and
     * exits with the status the parent reads). */
    c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        const char *const av[] = { "lxnointerp", 0 };
        long r = sc3(LX_execve, "/boot/tests/linux/lxnointerp", av, g_exec_env);
        CHILD_CHECK(r == -2, 21);   /* ENOENT: the interpreter's */
        CHILD_CHECK(auxv_check(argc, argv, 0) == 0, 22);   /* the vector it started with is still there */
        lx_exit(0);
    }
    CHECKV(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c, c);
    CHECKV(st == 0, st);
    lx_puts("lxtest: auxv ok\n");
}

/* /proc/self/stat's utime plus stime (fields 14 and 15), in USER_HZ ticks;
 * -1 when it cannot be read. */
static long proc_self_cpu_ticks(void)
{
    char buf[512];
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/proc/self/stat", 0, 0);
    if (fd < 0)
        return -1;
    long n = sc3(LX_read, fd, buf, sizeof(buf) - 1);
    sc1(LX_close, fd);
    if (n <= 0)
        return -1;
    buf[n] = '\0';
    long i = n - 1;
    while (i >= 0 && buf[i] != ')')   /* the name may hold spaces; the last ')' ends it */
        i--;
    long field = 2, sum = 0, cur = 0;
    for (i++; i < n; i++) {
        if (buf[i] == ' ') {
            if (field == 14 || field == 15)
                sum += cur;
            field++;
            cur = 0;
        } else if (buf[i] >= '0' && buf[i] <= '9') {
            cur = cur * 10 + (buf[i] - '0');
        }
    }
    return field > 15 ? sum : -1;
}

/* A thread that burns 300 ms of wall time in user mode, then exits. */
static int t_spin(void *arg)
{
    (void)arg;
    uint64_t m0 = clock_ns(LX_CLOCK_MONOTONIC);
    while (clock_ns(LX_CLOCK_MONOTONIC) - m0 < 300000000ull)
        for (volatile unsigned i = 0; i < 100000; i++) {
        }
    return 0;
}

/* CPU time (kernel/process/cputime.c, generated from CeeSafe; backlog
 * LX-14): the CPU-time clocks, getrusage and times with the tick's
 * user/system split, a waited-for child's time, and the CPU-time
 * timers ITIMER_VIRTUAL and ITIMER_PROF. */
static void test_cputime(void)
{
    /* Asleep costs no CPU time: 200 ms asleep moves both CPU-time
     * clocks by far less, and a thread's is never above its process's. */
    uint64_t m0 = clock_ns(LX_CLOCK_MONOTONIC), p0 = clock_ns(LX_CLOCK_PROCESS_CPUTIME_ID),
             t0 = clock_ns(LX_CLOCK_THREAD_CPUTIME_ID);
    struct lx_timespec nap = { 0, 200000000 };
    sc2(LX_nanosleep, &nap, 0);
    /* The thread's first: read after the process's, it would count the
     * time between the two reads that the process's did not. */
    uint64_t m1 = clock_ns(LX_CLOCK_MONOTONIC), t1 = clock_ns(LX_CLOCK_THREAD_CPUTIME_ID),
             p1 = clock_ns(LX_CLOCK_PROCESS_CPUTIME_ID);
    CHECKV(m1 - m0 >= 200000000ull, (m1 - m0) / 1000);
    CHECKV(p1 > 0 && p1 - p0 < 50000000ull, (p1 - p0) / 1000);
    CHECKV(t1 > 0 && t1 - t0 < 50000000ull && t1 <= p1, (t1 - t0) / 1000);

    /* 100 ms of CPU in user mode is mostly user time, in getrusage
     * (the process and the thread) and in times alike; neither part
     * goes down. */
    struct lx_rusage r0, r1, rt;
    struct lx_tms tm0, tm1;
    CHECKV(sc2(LX_getrusage, LX_RUSAGE_SELF, &r0) == 0, 0);
    long k0 = sc1(LX_times, &tm0);
    CHECKV(k0 > 0, k0);
    spin_cpu(100000000ull, 0);
    CHECKV(sc2(LX_getrusage, LX_RUSAGE_SELF, &r1) == 0, 0);
    long k1 = sc1(LX_times, &tm1);
    CHECKV(k1 >= k0, k1 - k0);
    uint64_t du = tv_ns(&r1.ru_utime) - tv_ns(&r0.ru_utime);
    CHECKV(tv_ns(&r1.ru_utime) >= tv_ns(&r0.ru_utime) && du >= 50000000ull, du / 1000);
    CHECKV(tv_ns(&r1.ru_stime) >= tv_ns(&r0.ru_stime), tv_ns(&r1.ru_stime) / 1000);
    CHECKV(r1.ru_utime.tv_usec >= 0 && r1.ru_utime.tv_usec < 1000000, r1.ru_utime.tv_usec);
    CHECKV(tm1.tms_utime - tm0.tms_utime >= 5 && tm1.tms_stime >= tm0.tms_stime, tm1.tms_utime - tm0.tms_utime);
    CHECKV(sc2(LX_getrusage, LX_RUSAGE_THREAD, &rt) == 0 && tv_ns(&rt.ru_utime) >= 50000000ull,
           tv_ns(&rt.ru_utime) / 1000);
    CHECKV(sc2(LX_getrusage, 2, &rt) == -22, 0);

    /* A child's CPU time reaches its parent when the parent waits for
     * it: in wait4's rusage, then in RUSAGE_CHILDREN and times. */
    CHECKV(sc2(LX_getrusage, LX_RUSAGE_CHILDREN, &r0) == 0 && sc1(LX_times, &tm0) > 0, 0);
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c == 0) {
        spin_cpu(100000000ull, 0);
        lx_exit(0);
    }
    CHECKV(c > 0, c);
    int st = -1;
    struct lx_rusage cr;
    CHECKV(sc4(LX_wait4, c, &st, 0, &cr) == c && st == 0, st);
    uint64_t ct = tv_ns(&cr.ru_utime) + tv_ns(&cr.ru_stime);
    CHECKV(ct >= 80000000ull, ct / 1000);
    CHECKV(sc2(LX_getrusage, LX_RUSAGE_CHILDREN, &r1) == 0 && sc1(LX_times, &tm1) > 0, 0);
    uint64_t dc = tv_ns(&r1.ru_utime) + tv_ns(&r1.ru_stime) - tv_ns(&r0.ru_utime) - tv_ns(&r0.ru_stime);
    CHECKV(dc + 2000 >= ct && dc <= ct + 2000, dc / 1000);   /* each read truncated to the microsecond */
    CHECKV((tm1.tms_cutime + tm1.tms_cstime) - (tm0.tms_cutime + tm0.tms_cstime) >= 7,
           tm1.tms_cutime + tm1.tms_cstime);

    /* ITIMER_VIRTUAL and ITIMER_PROF: disarmed at first; set, read
     * (the value plus at most a tick, as Linux adds one), and cleared,
     * which reports the old setting. */
    for (int which = LX_ITIMER_VIRTUAL; which <= LX_ITIMER_PROF; which++) {
        struct lx_itimerval cur, nv, old;
        CHECKV(sc2(LX_getitimer, which, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0 &&
               cur.it_interval.tv_sec == 0, which);
        nv = (struct lx_itimerval){ .it_interval = { 1, 0 }, .it_value = { 10, 0 } };
        CHECKV(sc3(LX_setitimer, which, &nv, 0) == 0, which);
        CHECKV(sc2(LX_getitimer, which, &cur) == 0 && tv_ns(&cur.it_value) >= 9900000000ull &&
               tv_ns(&cur.it_value) <= 10100000000ull && cur.it_interval.tv_sec == 1 && cur.it_interval.tv_usec == 0,
               tv_ns(&cur.it_value) / 1000);
        nv = (struct lx_itimerval){ .it_interval = { 0, 0 }, .it_value = { 0, 0 } };
        CHECKV(sc3(LX_setitimer, which, &nv, &old) == 0 && tv_ns(&old.it_value) >= 9800000000ull &&
               tv_ns(&old.it_value) <= 10100000000ull && old.it_interval.tv_sec == 1,
               tv_ns(&old.it_value) / 1000);
        CHECKV(sc2(LX_getitimer, which, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0 &&
               cur.it_interval.tv_sec == 0, which);
    }
    struct lx_itimerval bad = { .it_interval = { 0, 0 }, .it_value = { 1, 0 } };
    CHECKV(sc3(LX_setitimer, 3, &bad, 0) == -22 && sc2(LX_getitimer, 3, &bad) == -22, 0);

    /* Both fire on CPU time: blocked, each set to 20 ms, both pending
     * once the process has burnt enough; one-shots are then disarmed.
     * SIGVTALRM is 26 and SIGPROF 27, Linux's numbers. */
    uint64_t mvp = (1ull << 25) | (1ull << 26), before = 0, pend = 0;
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &mvp, &before, 8) == 0, 0);
    struct lx_itimerval shot = { .it_interval = { 0, 0 }, .it_value = { 0, 20000 } };
    CHECKV(sc3(LX_setitimer, LX_ITIMER_VIRTUAL, &shot, 0) == 0 && sc3(LX_setitimer, LX_ITIMER_PROF, &shot, 0) == 0, 0);
    spin_cpu(0, mvp);
    CHECKV(sc2(LX_rt_sigpending, &pend, 8) == 0 && (pend & mvp) == mvp, pend);
    struct lx_itimerval cur;
    CHECKV(sc2(LX_getitimer, LX_ITIMER_VIRTUAL, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0,
           cur.it_value.tv_usec);
    CHECKV(sc2(LX_getitimer, LX_ITIMER_PROF, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0,
           cur.it_value.tv_usec);
    struct lx_sigaction ign = { .handler = 1 }, dfl = { .handler = 0 };
    CHECKV(sc4(LX_rt_sigaction, 26, &ign, 0, 8) == 0 && sc4(LX_rt_sigaction, 27, &ign, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_SETMASK, &before, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigaction, 26, &dfl, 0, 8) == 0 && sc4(LX_rt_sigaction, 27, &dfl, 0, 8) == 0, 0);

    /* A thread's CPU time stays its process's after the thread is gone:
     * /proc/self/stat counted only live threads' until roadmap 1.2 A5. The
     * spinner runs while this thread sleeps in the join. */
    long s0 = proc_self_cpu_ticks();
    static int32_t ptid, ctid;   /* THREAD_FLAGS writes both words */
    long t = lx_clone(t_spin, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &ctid, g_tcb);
    CHECKV(t > 0 && lx_join(&ctid) == 0, t);
    long s1 = proc_self_cpu_ticks();
    CHECKV(s0 >= 0 && s1 - s0 >= 15, s1 - s0);   /* 300 ms run; at least half of it, in 10 ms ticks */
    lx_puts("lxtest: cputime ok\n");
}

/* /proc/<pid>/stat's fields 18 and 19, the priority and the nice value
 * (signed). 0 on success. */
static int proc_stat_nice(long pid, long *prio, long *nice)
{
    char path[48], buf[512];
    proc_path(path, pid, "stat");
    long fd = sc4(LX_openat, LX_AT_FDCWD, path, 0, 0);
    if (fd < 0)
        return -1;
    long n = sc3(LX_read, fd, buf, sizeof(buf) - 1);
    sc1(LX_close, fd);
    if (n <= 0)
        return -1;
    buf[n] = '\0';
    long i = n - 1;
    while (i >= 0 && buf[i] != ')')   /* the name may hold spaces; the last ')' ends it */
        i--;
    long field = 2, cur = 0, sign = 1;
    for (i++; i < n; i++) {
        if (buf[i] == ' ') {
            if (field == 18)
                *prio = sign * cur;
            if (field == 19) {
                *nice = sign * cur;
                return 0;
            }
            field++;
            cur = 0;
            sign = 1;
        } else if (buf[i] == '-') {
            sign = -1;
        } else if (buf[i] >= '0' && buf[i] <= '9') {
            cur = cur * 10 + (buf[i] - '0');
        }
    }
    return -1;
}

/* A child of uid and gid 4242 (no privileges) for the nice tests: says so
 * on `ready`, then waits until every write end of `go` is closed (it
 * closes its copies of both children's, `wa` and `wb`, first). With
 * `check` it first runs the unprivileged caller's checks against `peer`,
 * a process of the same user, and `root`, the test's own, exiting with
 * the number of the first that fails. */
static long nice_child(int ready, int go, int wa, int wb, long check, long peer, long root)
{
    long c = fork_raw(LX_CLONE_EXIT_SIGCHLD, 0, 0);
    if (c != 0)
        return c;
    sc1(LX_close, wa);
    sc1(LX_close, wb);
    char res = 'r';
    if (sc3(LX_setresgid, 4242, 4242, 4242) != 0 || sc3(LX_setresuid, 4242, 4242, 4242) != 0)
        res = '2';
    CHILD_CHECK(sc3(LX_write, ready, &res, 1) == 1, 3);
    if (res != 'r')
        lx_exit(2);
    char x;
    sc3(LX_read, go, &x, 1);   /* until the parent closes it */
    if (check) {
        /* Its own and its user's processes: raising is free, lowering
         * stops at 20 - RLIMIT_NICE (25 here, from the parent: -5). */
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, peer, 5) == 0, 10);
        CHILD_CHECK(sc2(LX_getpriority, LX_PRIO_PROCESS, peer) == 15, 11);
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, peer, -5) == 0, 12);
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, peer, -6) == -13, 13);   /* EACCES */
        CHILD_CHECK(sc2(LX_getpriority, LX_PRIO_PROCESS, peer) == 25, 14);
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, 19) == 0, 15);
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, -20) == -13, 16);
        CHILD_CHECK(sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 1, 17);
        /* Another user's process: readable, not settable, even upwards. */
        CHILD_CHECK(sc2(LX_getpriority, LX_PRIO_PROCESS, root) == 20, 18);
        CHILD_CHECK(sc3(LX_setpriority, LX_PRIO_PROCESS, root, 10) == -1, 19);   /* EPERM */
        CHILD_CHECK(sc2(LX_getpriority, LX_PRIO_PROCESS, root) == 20, 20);
        /* RLIMIT_NICE reads as set (cur == max) and only privilege raises it. */
        struct lx_rlimit rl = { 0, 0 };
        CHILD_CHECK(sc2(LX_getrlimit, LX_RLIMIT_NICE, &rl) == 0 && rl.rlim_cur == 25 && rl.rlim_max == 25, 21);
        rl.rlim_cur = rl.rlim_max = 40;
        CHILD_CHECK(sc2(LX_setrlimit, LX_RLIMIT_NICE, &rl) == -1, 22);
    }
    lx_exit(0);
    return 0;
}

/* Nice values (backlog LX-13; the rules are CeeSafe's,
 * kernel/process/nice.c): getpriority and setpriority for a process, a
 * process group and a user, with Linux's range, encoding and permission
 * rules; inherited by fork, kept by exec (BusyBox's nice, in ash.sh);
 * shown in /proc/<pid>/stat as priority 20 + nice and nice. */
static void test_nice(void)
{
    long pid = sc0(LX_getpid), prio = -1, nice = -1;
    /* getpriority's result is 20 - nice, 1 to 40, never negative but for
     * an error; libc's wrapper turns it back. */
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 20, sc2(LX_getpriority, LX_PRIO_PROCESS, 0));
    CHECKV(proc_stat_nice(pid, &prio, &nice) == 0 && prio == 20 && nice == 0, prio * 100 + nice);
    struct lx_rlimit rl = { 1, 1 }, zero = { 0, 0 };
    CHECKV(sc2(LX_getrlimit, LX_RLIMIT_NICE, &rl) == 0 && rl.rlim_cur == 0 && rl.rlim_max == 0, rl.rlim_cur);   /* Linux's default */
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, 5) == 0, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, pid) == 15, sc2(LX_getpriority, LX_PRIO_PROCESS, pid));
    CHECKV(proc_stat_nice(pid, &prio, &nice) == 0 && prio == 25 && nice == 5, prio * 100 + nice);
    /* Out of range is clamped, not refused; only the low 32 bits count. */
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, pid, 100) == 0 && sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 1, 0);
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, -100) == 0 && sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 40, 0);
    CHECKV(proc_stat_nice(pid, &prio, &nice) == 0 && prio == 0 && nice == -20, prio * 100 + nice);
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, 0x100000003l) == 0 && sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 17,
           sc2(LX_getpriority, LX_PRIO_PROCESS, 0));
    /* Bad arguments. */
    CHECKV(sc3(LX_setpriority, 3, 0, 0) == -22 && sc2(LX_getpriority, 3, 0) == -22, 0);
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, 0x7ffffff0, 0) == -3 && sc2(LX_getpriority, LX_PRIO_PROCESS, -1) == -3,
           0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_USER, 4243) == -3 && sc3(LX_setpriority, LX_PRIO_PGRP, 0x7ffffff0, 0) == -3, 0);

    /* Inherited by fork: two children of uid 4242 start at this process's
     * nice (3), with its RLIMIT_NICE (25), and form a process group. */
    rl.rlim_cur = rl.rlim_max = 25;
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NICE, &rl) == 0, 0);
    int ready[2], goa[2], gob[2];
    CHECKV(sc2(LX_pipe2, ready, 0) == 0 && sc2(LX_pipe2, goa, 0) == 0 && sc2(LX_pipe2, gob, 0) == 0, 0);
    long a = nice_child(ready[1], goa[0], goa[1], gob[1], 0, 0, 0);
    long b = nice_child(ready[1], gob[0], goa[1], gob[1], 1, a, pid);
    CHECKV(a > 0 && b > 0, a < 0 ? a : b);
    char x[2] = { 0, 0 };
    CHECKV(sc3(LX_read, ready[0], x, 1) == 1 && sc3(LX_read, ready[0], x + 1, 1) == 1, 0);
    CHECKV(x[0] == 'r' && x[1] == 'r', (x[0] << 8) | x[1]);
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NICE, &zero) == 0, 0);   /* privileged: may lower, and raise again */
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, 0, 0) == 0, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, a) == 17 && sc2(LX_getpriority, LX_PRIO_PROCESS, b) == 17, 0);
    CHECKV(sc2(LX_setpgid, a, a) == 0 && sc2(LX_setpgid, b, a) == 0, 0);
    /* A group or a user: the set reaches every member; the get reports the
     * lowest nice among them (the highest 20 - nice). */
    CHECKV(sc3(LX_setpriority, LX_PRIO_PROCESS, a, 8) == 0 && sc3(LX_setpriority, LX_PRIO_PROCESS, b, 2) == 0, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PGRP, a) == 18, sc2(LX_getpriority, LX_PRIO_PGRP, a));
    CHECKV(sc3(LX_setpriority, LX_PRIO_PGRP, a, 6) == 0, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, a) == 14 && sc2(LX_getpriority, LX_PRIO_PROCESS, b) == 14, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_USER, 4242) == 14, sc2(LX_getpriority, LX_PRIO_USER, 4242));
    CHECKV(sc3(LX_setpriority, LX_PRIO_USER, 4242, 1) == 0, 0);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, a) == 19 && sc2(LX_getpriority, LX_PRIO_PROCESS, b) == 19, 0);
    CHECKV(proc_stat_nice(a, &prio, &nice) == 0 && prio == 21 && nice == 1, prio * 100 + nice);
    /* The unprivileged child's checks (nice_child), then its peer's result. */
    int32_t st = -1;
    sc1(LX_close, gob[1]);
    CHECKV(sc4(LX_wait4, b, &st, 0, 0) == b && st == 0, st >> 8);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, a) == 25, sc2(LX_getpriority, LX_PRIO_PROCESS, a));
    CHECKV(proc_stat_nice(a, &prio, &nice) == 0 && prio == 15 && nice == -5, prio * 100 + nice);
    sc1(LX_close, goa[1]);
    CHECKV(sc4(LX_wait4, a, &st, 0, 0) == a && st == 0, st >> 8);
    sc1(LX_close, goa[0]);
    sc1(LX_close, gob[0]);
    sc1(LX_close, ready[0]);
    sc1(LX_close, ready[1]);
    CHECKV(sc2(LX_getpriority, LX_PRIO_PROCESS, 0) == 20, 0);
    lx_puts("lxtest: nice ok\n");
}

/* A reader that did not wait for a writer has nothing to read until one has
 * come: neither the writer's open nor its absence is the end of the file. */
static int fifo_polled(long fd) {
    struct lx_pollfd p = {(int)fd, LX_POLLIN, 0};
    struct lx_timespec now = {0, 0};
    return sc5(LX_ppoll, &p, 1, &now, 0, 0) < 0 ? -1 : p.revents;
}

static void fifo_poll_tests(const char *path) {
    char b[4];
    long r = sc4(LX_openat, LX_AT_FDCWD, path, LX_O_RDONLY | LX_O_NONBLOCK, 0);
    CHECKV(r >= 0, r);
    CHECKV(fifo_polled(r) == 0, fifo_polled(r));
    long w = sc4(LX_openat, LX_AT_FDCWD, path, LX_O_WRONLY, 0);
    CHECKV(w >= 0 && fifo_polled(r) == 0, fifo_polled(r));
    CHECKV(sc3(LX_write, w, "1", 1) == 1 && fifo_polled(r) == LX_POLLIN, fifo_polled(r));
    CHECKV(sc1(LX_close, w) == 0 && (fifo_polled(r) & LX_POLLHUP) != 0, fifo_polled(r));
    CHECKV(sc3(LX_read, r, b, 4) == 1 && sc3(LX_read, r, b, 4) == 0 && b[0] == '1', 0);
    CHECKV((fifo_polled(r) & LX_POLLHUP) != 0, fifo_polled(r));
    CHECKV(sc1(LX_close, r) == 0, 0);
}

/* What a web server does around a file (NET-36): TCP_CORK on, the head, the body, TCP_CORK off. The client gets one
 * segment, a cork forgotten holds for 200 ms, and a close does not wait for one. */
static void cork_test(void)
{
    enum { SOL_TCP = 6, CORK = 3 };
    struct lx_sockaddr_in at = { .sin_family = LX_AF_INET, .sin_addr = 0x0100007f };
    int32_t len = sizeof(at), on = 1, off = 0, v = -1, vlen = 4;
    char b[32];
    long l = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, 0), c = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, 0);
    CHECKV(sc3(LX_bind, l, &at, sizeof(at)) == 0 && sc3(LX_getsockname, l, &at, &len) == 0, 0);
    CHECKV(sc2(LX_listen, l, 1) == 0 && sc3(LX_connect, c, &at, sizeof(at)) == 0, 0);
    long s = sc4(LX_accept4, l, 0, 0, 0);
    CHECKV(s >= 0, s);
    struct lx_pollfd held = { (int)c, LX_POLLIN, 0 };
    struct lx_timespec now = { 0, 0 };
    CHECKV(sc5(LX_setsockopt, s, SOL_TCP, CORK, &on, 4) == 0, 0);
    CHECKV(sc5(LX_getsockopt, s, SOL_TCP, CORK, &v, &vlen) == 0 && v == 1, v);
    CHECKV(sc3(LX_write, s, "head ", 5) == 5 && sc3(LX_write, s, "body", 4) == 4, 0);
    CHECKV(sc5(LX_ppoll, &held, 1, &now, 0, 0) == 0, held.revents);
    CHECKV(sc5(LX_setsockopt, s, SOL_TCP, CORK, &off, 4) == 0, 0);
    CHECKV(sc3(LX_read, c, b, 32) == 9 && memeq(b, "head body", 9), 0);
    uint64_t from = clock_ns(LX_CLOCK_MONOTONIC);
    CHECKV(sc5(LX_setsockopt, s, SOL_TCP, CORK, &on, 4) == 0 && sc3(LX_write, s, "late", 4) == 4, 0);
    CHECKV(sc3(LX_read, c, b, 32) == 4, 0);
    CHECKV(clock_ns(LX_CLOCK_MONOTONIC) - from >= 190000000, (long)(clock_ns(LX_CLOCK_MONOTONIC) - from));
    CHECKV(sc3(LX_write, s, "end", 3) == 3 && sc1(LX_close, s) == 0, 0);
    CHECKV(sc3(LX_read, c, b, 32) == 3 && sc3(LX_read, c, b, 32) == 0, 0);
    sc1(LX_close, c);
    sc1(LX_close, l);
}

int main(int argc, char **argv)
{
    if (argc >= 2)
        return exec_mode(argc, argv);   /* run by an exec of itself; rc.linux passes no argument */
    CHECKV(argc >= 1 && argv[0][0] != '\0', argc);

    /* --- identity, uname, time --- */
    long pid = sc0(LX_getpid);
    CHECKV(pid > 0, pid);
    CHECKV(sc0(LX_gettid) == pid, 0);
    CHECKV(sc0(LX_getppid) > 0, 0);
    CHECKV(sc0(LX_getuid) == 0 && sc0(LX_geteuid) == 0, 0);
    struct lx_utsname u;
    CHECKV(sc1(LX_uname, &u) == 0, 0);
    CHECK(streq(u.sysname, "Linux") && streq(u.machine, LX_MACHINE));
    struct lx_timespec ts0, ts1;
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &ts0) == 0, 0);
    struct lx_timespec nap = { 0, 5000000 };
    CHECKV(sc2(LX_nanosleep, &nap, 0) == 0, 0);
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &ts1) == 0, 0);
    long dt = (ts1.tv_sec - ts0.tv_sec) * 1000000000L + (ts1.tv_nsec - ts0.tv_nsec);
    CHECKV(dt >= 5000000 && dt < 500000000, dt);
    /* The wall clock (milestone 10): a plausible date, the same clock behind
     * time() and gettimeofday(), distinct from the monotonic one. */
    struct lx_timespec rt;
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &rt) == 0, 0);
    CHECKV(rt.tv_sec > 1600000000L && rt.tv_sec < 4000000000L, rt.tv_sec);   /* between 2020 and 2096 */
#ifdef LX_time
    long tsec = sc0(LX_time);
    CHECKV(tsec >= rt.tv_sec && tsec <= rt.tv_sec + 2, tsec);
#endif
    struct lx_timeval tv;
    CHECKV(sc2(LX_gettimeofday, &tv, 0) == 0 && tv.tv_sec >= rt.tv_sec && tv.tv_sec <= rt.tv_sec + 2, tv.tv_sec);
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_REALTIME_COARSE, &ts1) == 0 && ts1.tv_sec >= rt.tv_sec, 0);
    CHECKV(sc2(LX_clock_gettime, LX_CLOCK_BOOTTIME, &ts1) == 0 && ts1.tv_sec < 100000, ts1.tv_sec);   /* monotonic: since boot */
    CHECKV(sc2(LX_clock_gettime, 99, &ts1) == -22, 0);   /* EINVAL */

    /* --- thread pointer: arch_prctl(ARCH_SET_FS) on x86-64, the tpidr_el0
     * register itself on AArch64; either way it survives a context switch --- */
    static uint64_t tcb[4] = { 0x1234567887654321UL, 0, 0, 0 };
#if defined(__x86_64__)
    CHECKV(sc2(LX_arch_prctl, LX_ARCH_SET_FS, tcb) == 0, 0);
    unsigned long fs = 0;
    CHECKV(sc2(LX_arch_prctl, LX_ARCH_GET_FS, &fs) == 0 && fs == (unsigned long)tcb, fs);
    CHECKV(sc2(LX_arch_prctl, LX_ARCH_SET_GS, tcb) == -22, 0);
#else
    write_tpidr((unsigned long)(uintptr_t)tcb);
#endif
    CHECK(tls_is(tcb));
    long tid = sc1(LX_set_tid_address, &tcb[1]);
    CHECKV(tid == pid, tid);
    /* The pointer survives a sleep (a context switch away and back). */
    nap.tv_nsec = 2000000;
    sc2(LX_nanosleep, &nap, 0);
    CHECK(tls_is(tcb));

    /* --- brk and mmap --- */
    long brk0 = sc1(LX_brk, 0);
    CHECKV(brk0 > 0 && (brk0 & 0xfff) == 0, brk0);
    long brk1 = sc1(LX_brk, brk0 + 100000);
    CHECKV(brk1 == brk0 + 100000, brk1);
    volatile unsigned char *heap = (unsigned char *)brk0;
    heap[0] = 1;
    heap[99999] = 2;
    CHECK(heap[0] == 1 && heap[99999] == 2);
    CHECKV(sc1(LX_brk, brk0) == brk0, 0);                     /* shrink back */
    CHECKV(sc1(LX_brk, brk0 - 4096) == brk0, 0);              /* below the start: unchanged */
    long m = sc6(LX_mmap, 0, 8192, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    CHECKV(m > 0 && (m & 0xfff) == 0, m);
    volatile unsigned int *w = (unsigned int *)m;
    CHECK(w[0] == 0 && w[2047] == 0);
    w[0] = 7;
    w[2047] = 9;
    CHECK(w[0] == 7 && w[2047] == 9);
    CHECKV(sc3(LX_mprotect, m, 8192, LX_PROT_READ) == 0, 0);
    CHECK(w[0] == 7);
    CHECKV(sc2(LX_munmap, m, 8192) == 0, 0);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_PRIVATE, 77, 0) == -9, 0);   /* file mapping: bad fd */
    long wx = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE | LX_PROT_EXEC, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    CHECKV(wx > 0 && sc2(LX_munmap, wx, 4096) == 0, wx);   /* granted; lxjit.c uses it */
    long fixed = sc6(LX_mmap, 0x30000000000UL, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
    CHECKV(fixed == 0x30000000000L, fixed);
    if (fixed > 0) {
        *(volatile char *)fixed = 'x';
        /* MAP_FIXED over a live mapping replaces it: fresh zero contents. */
        long again = sc6(LX_mmap, fixed, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(again == fixed, again);
        CHECK(*(volatile char *)fixed == 0);
        CHECKV(sc2(LX_munmap, fixed, 4096) == 0, 0);
    }

    /* --- milestone 5: partial mprotect, PROT_NONE, brk shrink and regrow --- */
    long r8 = sc6(LX_mmap, 0, 8 * 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    CHECKV(r8 > 0 && (r8 & 0xfff) == 0, r8);
    if (r8 > 0) {
        volatile unsigned char *b = (unsigned char *)r8;
        for (int i = 0; i < 8; i++)
            b[i * 4096] = (unsigned char)(i + 1);
        CHECKV(sc3(LX_mprotect, r8 + 2 * 4096, 2 * 4096, LX_PROT_READ) == 0, 0);   /* the middle: a split */
        b[0] = 9;                                                                  /* still writable */
        CHECK(b[2 * 4096] == 3 && b[3 * 4096] == 4);                              /* readable, contents kept */
        CHECKV(sc3(LX_mprotect, r8 + 2 * 4096, 2 * 4096, 0) == 0, 0);             /* PROT_NONE */
        CHECKV(sc3(LX_write, 1, r8 + 2 * 4096, 1) == -14, 0);                     /* the kernel gets EFAULT too */
        CHECKV(sc3(LX_mprotect, r8 + 2 * 4096, 2 * 4096, LX_PROT_READ | LX_PROT_WRITE) == 0, 0);
        CHECK(b[2 * 4096] == 3);                                                   /* the frame survived PROT_NONE */
        b[2 * 4096] = 7;
        CHECKV(sc2(LX_munmap, r8 + 4096, 4096) == 0, 0);                          /* a hole */
        CHECKV(sc3(LX_mprotect, r8, 8 * 4096, LX_PROT_READ) == -12, 0);           /* across the hole: ENOMEM */
        CHECKV(sc2(LX_munmap, r8, 8 * 4096) == 0, 0);                             /* lenient: the hole is skipped */
    }
    long brk2 = sc1(LX_brk, brk0 + 100000);
    CHECKV(brk2 == brk0 + 100000, brk2);
    heap[0] = 1;                                                            /* page 0: kept by the shrink below */
    heap[99999] = 5;                                                        /* page 24: freed by it */
    CHECKV(sc1(LX_brk, brk0 + 4096) == brk0 + 4096, 0);                    /* shrink to one page */
    CHECKV(sc1(LX_brk, brk0 + 200000) == brk0 + 200000, 0);                /* regrow past the old size */
    heap[199999] = 6;
    CHECK(heap[0] == 1 && heap[99999] == 0 && heap[199999] == 6);          /* kept, fresh zero, new */
    CHECKV(sc1(LX_brk, brk0) == brk0, 0);

    /* --- files --- */
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC | LX_O_CLOEXEC, 0644);
    CHECKV(fd >= 3, fd);
    CHECKV(sc3(LX_write, fd, "linux abi\n", 10) == 10, 0);
    struct lx_iovec iov[2] = { { (uint64_t)(uintptr_t) "second ", 7 }, { (uint64_t)(uintptr_t) "line\n", 5 } };
    CHECKV(sc3(LX_writev, fd, iov, 2) == 12, 0);
    struct lx_stat st;
    CHECKV(sc2(LX_fstat, fd, &st) == 0, 0);
    CHECKV((st.st_mode & LX_S_IFMT) == LX_S_IFREG && st.st_size == 22 && st.st_nlink == 1, st.st_mode);
    CHECKV(sizeof(struct lx_stat) == LX_STAT_SIZE, sizeof(struct lx_stat));
    char buf[64];
    CHECKV(sc4(LX_pread64, fd, buf, 4, 6) == 4 && memeq(buf, "abi\n", 4), 0);
    CHECKV(sc3(LX_lseek, fd, 0, 0) == 0, 0);
    char b1[8], b2[16];
    struct lx_iovec riov[2] = { { (uint64_t)(uintptr_t)b1, 6 }, { (uint64_t)(uintptr_t)b2, 16 } };
    CHECKV(sc3(LX_readv, fd, riov, 2) == 22 && memeq(b1, "linux ", 6) && memeq(b2, "abi\nsecond line\n", 16), 0);
    CHECKV(sc3(LX_read, fd, buf, 8) == 0, 0);                  /* EOF */
    CHECKV(sc1(LX_close, fd) == 0, 0);
    CHECKV(sc1(LX_close, fd) == -9, 0);                        /* EBADF */
    /* writev is one write: on a datagram socket the vector is one
     * datagram (on a terminal, no other line lands inside it). */
    int32_t dsv[2] = { -1, -1 };
    CHECKV(sc4(LX_socketpair, LX_AF_UNIX, LX_SOCK_DGRAM, 0, dsv) == 0, 0);
    CHECKV(sc3(LX_writev, dsv[0], iov, 2) == 12, 0);
    long dn = sc3(LX_read, dsv[1], buf, sizeof(buf));
    CHECKV(dn == 12 && memeq(buf, "second line\n", 12), dn);
    CHECKV(sc1(LX_close, dsv[0]) == 0 && sc1(LX_close, dsv[1]) == 0, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxtest.txt", &st, 0) == 0 && st.st_size == 22, 0);
    /* statx returns the same fields as fstat/newfstatat for the file, with a
     * mask that reports exactly what the kernel supplies -- and not atime or
     * btime, which it does not record. */
    struct lx_statx sx;
    CHECKV(sizeof(struct lx_statx) == LX_STATX_BYTES, (long)sizeof(struct lx_statx));
    CHECKV(sc5(LX_statx, LX_AT_FDCWD, "/tmp/lxtest.txt", 0, LX_STATX_BASIC_STATS, &sx) == 0, 0);
    CHECKV(sx.stx_size == (uint64_t)st.st_size && sx.stx_nlink == st.st_nlink
           && sx.stx_mode == (uint16_t)st.st_mode, (long)sx.stx_size);
    CHECKV((sx.stx_mask & LX_STATX_SUPPORTED) == LX_STATX_SUPPORTED
           && (sx.stx_mask & (LX_STATX_ATIME | LX_STATX_BTIME)) == 0, (long)sx.stx_mask);
    /* The AT_EMPTY_PATH form on an open fd matches. */
    long sxfd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxtest.txt", 0, 0);
    CHECKV(sxfd >= 3, sxfd);
    struct lx_statx sxe;
    CHECKV(sc5(LX_statx, sxfd, "", LX_AT_EMPTY_PATH, LX_STATX_BASIC_STATS, &sxe) == 0
           && sxe.stx_size == 22 && sxe.stx_ino == sx.stx_ino, (long)sxe.stx_size);
    CHECKV(sc1(LX_close, sxfd) == 0, 0);
    /* AT_FDCWD + empty path statx the current directory. */
    struct lx_statx sxc;
    CHECKV(sc5(LX_statx, LX_AT_FDCWD, "", LX_AT_EMPTY_PATH, LX_STATX_BASIC_STATS, &sxc) == 0
           && (sxc.stx_mode & LX_S_IFMT) == LX_S_IFDIR, (long)sxc.stx_mode);
    /* Invalid requests are rejected (-EINVAL) before the file is touched. */
    CHECKV(sc5(LX_statx, LX_AT_FDCWD, "/tmp/lxtest.txt", 0x6000, 0, &sxc) == -22, 0);       /* both sync flags */
    CHECKV(sc5(LX_statx, LX_AT_FDCWD, "/tmp/lxtest.txt", 0, 0x80000000L, &sxc) == -22, 0);  /* reserved mask bit */
    /* eventfd: a counter fd, readable while non-zero. */
    {
        uint64_t egot = 0, ev = 5;
        long efd = sc2(LX_eventfd2, 0, 0);
        CHECKV(efd >= 3, efd);
        struct lx_pollfd epf = { (int)efd, LX_POLLIN, 0 };
        CHECKV(sc3(LX_write, efd, &ev, 8) == 8, 0);
        CHECKV(lx_poll_ms(&epf, 1, 1000) == 1 && epf.revents == LX_POLLIN, epf.revents);
        CHECKV(sc3(LX_read, efd, &egot, 8) == 8 && egot == 5, (long)egot);
        epf.revents = 0;
        CHECKV(lx_poll_ms(&epf, 1, 0) == 0, 0);          /* drained: no longer readable */
        CHECKV(sc1(LX_close, efd) == 0, 0);
        /* EFD_SEMAPHORE: three reads of 1, then empty. */
        long sfd = sc2(LX_eventfd2, 3, LX_EFD_SEMAPHORE);
        CHECKV(sfd >= 3, sfd);
        for (int k = 0; k < 3; k++)
            CHECKV(sc3(LX_read, sfd, &egot, 8) == 8 && egot == 1, (long)egot);
        struct lx_pollfd spf = { (int)sfd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&spf, 1, 0) == 0, 0);
        CHECKV(sc1(LX_close, sfd) == 0, 0);
        /* EFD_NONBLOCK: read on empty is EAGAIN; the all-ones write is EINVAL. */
        long nfd = sc2(LX_eventfd2, 0, LX_EFD_NONBLOCK);
        CHECKV(nfd >= 3, nfd);
        CHECKV(sc3(LX_read, nfd, &egot, 8) == -11, 0);   /* -EAGAIN */
        uint64_t emax = (uint64_t)-1;
        CHECKV(sc3(LX_write, nfd, &emax, 8) == -22, 0);  /* -EINVAL */
        CHECKV(sc1(LX_close, nfd) == 0, 0);
        /* Near the ceiling: the counter saturates at UINT64_MAX-1. A write
         * that would carry it past that is refused (-EAGAIN here, a block
         * otherwise); writable readiness tracks the room, and a read makes
         * the refused write fit. */
        long ffd = sc2(LX_eventfd2, 0, LX_EFD_NONBLOCK);
        CHECKV(ffd >= 3, ffd);
        uint64_t near = (uint64_t)-1 - 2;                /* leaves room for exactly 1 */
        CHECKV(sc3(LX_write, ffd, &near, 8) == 8, 0);
        struct lx_pollfd fpf = { (int)ffd, LX_POLLOUT, 0 };
        CHECKV(lx_poll_ms(&fpf, 1, 0) == 1 && (fpf.revents & LX_POLLOUT), fpf.revents);
        uint64_t two = 2, one = 1;
        CHECKV(sc3(LX_write, ffd, &two, 8) == -11, 0);   /* -EAGAIN: no room for 2 */
        CHECKV(sc3(LX_write, ffd, &one, 8) == 8, 0);     /* 1 fits: now at the ceiling */
        fpf.revents = 0;
        CHECKV(lx_poll_ms(&fpf, 1, 0) == 0, 0);          /* full: no longer writable */
        CHECKV(sc3(LX_read, ffd, &egot, 8) == 8 && egot == (uint64_t)-1 - 1, (long)egot);
        CHECKV(sc3(LX_write, ffd, &two, 8) == 8, 0);     /* the read made room: the write proceeds */
        CHECKV(sc1(LX_close, ffd) == 0, 0);
#ifdef LX_eventfd
        /* the older x86-64 number: an initial value, no flags. */
        long ofd = sc1(LX_eventfd, 7);
        CHECKV(ofd >= 3 && sc3(LX_read, ofd, &egot, 8) == 8 && egot == 7, (long)egot);
        CHECKV(sc1(LX_close, ofd) == 0, 0);
#endif
    }
    /* timerfd: a waitable timer fd (docs/audit/next-subsystem-timerfd.md). */
    {
        struct lx_itimerspec its, cur;
        struct lx_pollfd tp;
        uint64_t tc;
        /* one-shot, non-blocking: a ~40 ms relative timer becomes readable,
         * the 8-byte read returns a count >= 1, a second read is -EAGAIN. */
        long tfd = sc2(LX_timerfd_create, LX_CLOCK_MONOTONIC, LX_TFD_NONBLOCK);
        CHECKV(tfd >= 3, tfd);
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_nsec = 40000000;              /* 40 ms */
        CHECKV(sc4(LX_timerfd_settime, tfd, 0, &its, 0) == 0, 0);
        tp = (struct lx_pollfd){ (int)tfd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&tp, 1, 2000) == 1 && tp.revents == LX_POLLIN, tp.revents);
        tc = 0;
        CHECKV(sc3(LX_read, tfd, &tc, 8) == 8 && tc >= 1, (long)tc);
        CHECKV(sc3(LX_read, tfd, &tc, 8) == -11, 0);  /* drained -> -EAGAIN */

        /* gettime on an armed one-shot: remaining in (0, 1 s], the interval as
         * set; then a disarming settime reads 0/0 and is not readable. */
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_sec = 1;                      /* 1 s */
        its.it_interval.tv_nsec = 500000000;          /* 500 ms */
        CHECKV(sc4(LX_timerfd_settime, tfd, 0, &its, 0) == 0, 0);
        __builtin_memset(&cur, 0, sizeof(cur));
        CHECKV(sc2(LX_timerfd_gettime, tfd, &cur) == 0, 0);
        uint64_t rem = (uint64_t)cur.it_value.tv_sec * 1000000000ull + (uint64_t)cur.it_value.tv_nsec;
        uint64_t itv = (uint64_t)cur.it_interval.tv_sec * 1000000000ull + (uint64_t)cur.it_interval.tv_nsec;
        CHECKV(rem > 0 && rem <= 1000000000ull, (long)rem);
        CHECKV(itv == 500000000ull, (long)itv);
        /* disarm with a non-zero it_interval: it_value == 0 disarms, but the
         * interval is kept and gettime still reports it (Linux). */
        __builtin_memset(&its, 0, sizeof(its));
        its.it_interval.tv_nsec = 250000000;          /* 250 ms, kept on disarm */
        CHECKV(sc4(LX_timerfd_settime, tfd, 0, &its, 0) == 0, 0);
        __builtin_memset(&cur, 0, sizeof(cur));
        CHECKV(sc2(LX_timerfd_gettime, tfd, &cur) == 0, 0);
        CHECKV(cur.it_value.tv_sec == 0 && cur.it_value.tv_nsec == 0, 0);
        uint64_t ditv = (uint64_t)cur.it_interval.tv_sec * 1000000000ull + (uint64_t)cur.it_interval.tv_nsec;
        CHECKV(ditv == 250000000ull, (long)ditv);     /* interval kept across the disarm */
        tp = (struct lx_pollfd){ (int)tfd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&tp, 1, 0) == 0, 0);        /* disarmed: not readable */

        /* periodic: accumulate expirations across reads until the count
         * reaches 2 under a generous deadline -- a wait for the count, never
         * N fires after a fixed sleep. */
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_nsec = 20000000;              /* 20 ms */
        its.it_interval.tv_nsec = 20000000;           /* 20 ms */
        CHECKV(sc4(LX_timerfd_settime, tfd, 0, &its, 0) == 0, 0);
        uint64_t total = 0;
        for (int i = 0; i < 40 && total < 2; i++) {   /* up to ~2 s */
            struct lx_pollfd pp = { (int)tfd, LX_POLLIN, 0 };
            if (lx_poll_ms(&pp, 1, 100) == 1) {
                uint64_t c = 0;
                if (sc3(LX_read, tfd, &c, 8) == 8)
                    total += c;
            }
        }
        CHECKV(total >= 2, (long)total);
        CHECKV(sc1(LX_close, tfd) == 0, 0);

        /* absolute: a monotonic deadline ~40 ms ahead becomes readable; then a
         * deadline already in the past fires at once, not disarm. */
        long afd = sc2(LX_timerfd_create, LX_CLOCK_MONOTONIC, LX_TFD_NONBLOCK);
        CHECKV(afd >= 3, afd);
        struct lx_timespec now;
        CHECKV(sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &now) == 0, 0);
        uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
        uint64_t at = now_ns + 40000000;              /* +40 ms */
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_sec = (int64_t)(at / 1000000000ull);
        its.it_value.tv_nsec = (int64_t)(at % 1000000000ull);
        CHECKV(sc4(LX_timerfd_settime, afd, LX_TFD_TIMER_ABSTIME, &its, 0) == 0, 0);
        tp = (struct lx_pollfd){ (int)afd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&tp, 1, 2000) == 1 && tp.revents == LX_POLLIN, tp.revents);
        tc = 0;
        CHECKV(sc3(LX_read, afd, &tc, 8) == 8 && tc >= 1, (long)tc);
        uint64_t past = now_ns - 10000000;            /* 10 ms ago: a past, non-zero deadline */
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_sec = (int64_t)(past / 1000000000ull);
        its.it_value.tv_nsec = (int64_t)(past % 1000000000ull);
        CHECKV(sc4(LX_timerfd_settime, afd, LX_TFD_TIMER_ABSTIME, &its, 0) == 0, 0);
        tp = (struct lx_pollfd){ (int)afd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&tp, 1, 1000) == 1 && tp.revents == LX_POLLIN, tp.revents);
        CHECKV(sc1(LX_close, afd) == 0, 0);

        /* absolute against CLOCK_REALTIME: the wall-clock path converts the
         * deadline against clock_realtime_ns, so a ~40 ms-ahead REALTIME
         * deadline becomes readable within a bound. */
        long rfd = sc2(LX_timerfd_create, LX_CLOCK_REALTIME, LX_TFD_NONBLOCK);
        CHECKV(rfd >= 3, rfd);
        struct lx_timespec rnow;
        CHECKV(sc2(LX_clock_gettime, LX_CLOCK_REALTIME, &rnow) == 0, 0);
        uint64_t rat = (uint64_t)rnow.tv_sec * 1000000000ull + (uint64_t)rnow.tv_nsec + 40000000;
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_sec = (int64_t)(rat / 1000000000ull);
        its.it_value.tv_nsec = (int64_t)(rat % 1000000000ull);
        CHECKV(sc4(LX_timerfd_settime, rfd, LX_TFD_TIMER_ABSTIME, &its, 0) == 0, 0);
        tp = (struct lx_pollfd){ (int)rfd, LX_POLLIN, 0 };
        CHECKV(lx_poll_ms(&tp, 1, 2000) == 1 && tp.revents == LX_POLLIN, tp.revents);
        tc = 0;
        CHECKV(sc3(LX_read, rfd, &tc, 8) == 8 && tc >= 1, (long)tc);
        CHECKV(sc1(LX_close, rfd) == 0, 0);

        /* errors: a bad clockid, and a settime on a non-timerfd fd. */
        CHECKV(sc2(LX_timerfd_create, 99, 0) == -22, 0);   /* -EINVAL */
        long ntf = sc2(LX_eventfd2, 0, 0);
        CHECKV(ntf >= 3, ntf);
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_nsec = 10000000;
        CHECKV(sc4(LX_timerfd_settime, ntf, 0, &its, 0) == -22, 0);   /* not a timerfd */
        CHECKV(sc1(LX_close, ntf) == 0, 0);
    }
    /* memfd: an anonymous memory-backed file (docs/audit/next-subsystem-memfd.md). */
    {
        char mp[64], mb[64];
        for (int i = 0; i < 64; i++)
            mp[i] = (char)(i + 1);
        long mfd = sc2(LX_memfd_create, "lxtest", LX_MFD_CLOEXEC);
        CHECKV(mfd >= 3, mfd);
        /* starts empty; ftruncate sizes it, fstat sees the size */
        CHECKV(sc2(LX_ftruncate, mfd, 4096) == 0, 0);
        struct lx_stat mst;
        CHECKV(sc2(LX_fstat, mfd, &mst) == 0 && mst.st_size == 4096 &&
               (mst.st_mode & LX_S_IFMT) == LX_S_IFREG, (long)mst.st_size);
        /* write a pattern and read it back */
        CHECKV(sc4(LX_pwrite64, mfd, mp, 64, 0) == 64, 0);
        __builtin_memset(mb, 0, sizeof(mb));
        CHECKV(sc4(LX_pread64, mfd, mb, 64, 0) == 64 && memeq(mb, mp, 64), 0);
        /* mmap MAP_SHARED: the pattern is visible through the mapping, a store
         * through the mapping is visible via pread, and a pwrite is visible
         * through the mapping -- memory-backed and shareable */
        long mm = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, mfd, 0);
        CHECKV(mm > 0 && (mm & 0xfff) == 0, mm);
        volatile unsigned char *mv = (unsigned char *)mm;
        CHECK(mv[0] == 1 && mv[63] == 64);
        mv[0] = 0xAA;
        CHECKV(sc4(LX_pread64, mfd, mb, 1, 0) == 1 && (unsigned char)mb[0] == 0xAA, (long)(unsigned char)mb[0]);
        unsigned char one = 0x55;
        CHECKV(sc4(LX_pwrite64, mfd, &one, 1, 100) == 1, 0);
        CHECK(mv[100] == 0x55);
        CHECKV(sc2(LX_munmap, mm, 4096) == 0, 0);
        /* a second memfd is an independent file */
        long mfd2 = sc2(LX_memfd_create, "lxtest2", 0);
        CHECKV(mfd2 >= 3 && mfd2 != mfd, mfd2);
        unsigned char two = 0x11;
        CHECKV(sc4(LX_pwrite64, mfd2, &two, 1, 0) == 1, 0);
        CHECKV(sc4(LX_pread64, mfd, mb, 1, 0) == 1 && (unsigned char)mb[0] == 0xAA, 0);   /* mfd unchanged */
        CHECKV(sc1(LX_close, mfd2) == 0, 0);
        /* errors: unsupported flags, an overlong name, and a negative length */
        CHECKV(sc2(LX_memfd_create, "x", 0x4) == -22, 0);                    /* no huge pages */
        CHECKV(sc2(LX_memfd_create, "x", 0x20) == -22, 0);                   /* unknown flag */
        CHECKV(sc2(LX_memfd_create, "x", 0x18) == -22, 0);                   /* a program and none */
        CHECKV(sc2(LX_fcntl, mfd, 1034) == 1 && sc3(LX_fcntl, mfd, 1033, 2) == -1, 0);   /* cannot be sealed */
        CHECKV(sc2(LX_fcntl, 0, 1034) == -22, 0);
        seal_tests();
        memory_file_tests();
        char longname[300];
        for (int i = 0; i < 299; i++)
            longname[i] = 'a';
        longname[299] = '\0';
        CHECKV(sc2(LX_memfd_create, longname, 0) == -22, 0);                 /* > 249 bytes -> EINVAL */
        CHECKV(sc2(LX_ftruncate, mfd, -1) == -22, 0);                        /* negative length */
        CHECKV(sc1(LX_close, mfd) == 0, 0);
        /* lifetime: create + size + write + close in a loop, far more times
         * than the ramfs page budget (16384 pages), does not run out of
         * memory -- each file and its page is freed on the last close. A leaked
         * pin would exhaust the budget and the pwrite would start to fail. */
        int ok = 1;
        for (int i = 0; i < 20000 && ok; i++) {
            long t = sc2(LX_memfd_create, "loop", 0);
            if (t < 3) { ok = 0; break; }
            unsigned char z = (unsigned char)i;
            ok = sc2(LX_ftruncate, t, 4096) == 0 && sc4(LX_pwrite64, t, &z, 1, 0) == 1;
            sc1(LX_close, t);
        }
        CHECKV(ok, 0);
    }
    /* epoll (docs/audit/next-subsystem-epoll.md): level- and edge-triggered
     * (EPOLLET, docs/audit/next-subsystem-epollet.md). Uses epoll_pwait (wired
     * on both arches) with a NULL sigmask. */
    {
        long ep = sc1(LX_epoll_create1, LX_EPOLL_CLOEXEC);
        CHECKV(ep >= 3, ep);
        long efd = sc2(LX_eventfd2, 0, 0);
        CHECKV(efd >= 3, efd);
        struct lx_epoll_event ee = { .events = LX_EPOLLIN, .data = 0xCAFE };
        struct lx_epoll_event out[4];
        uint64_t one = 1, sink;
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, efd, &ee) == 0, 0);
        /* not ready: a 0-timeout wait returns 0 */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        /* write it -> reported with its data; drain -> not ready again */
        CHECKV(sc3(LX_write, efd, &one, 8) == 8, 0);
        long got = sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0);
        CHECKV(got == 1 && out[0].data == 0xCAFE && (out[0].events & LX_EPOLLIN), (long)got);
        CHECKV(sc3(LX_read, efd, &sink, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);

        /* multi: add a timerfd too; arm only it; the bounded wait returns the
         * timerfd entry */
        long tfd = sc2(LX_timerfd_create, LX_CLOCK_MONOTONIC, LX_TFD_NONBLOCK);
        CHECKV(tfd >= 3, tfd);
        struct lx_epoll_event te = { .events = LX_EPOLLIN, .data = 0x7 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, tfd, &te) == 0, 0);
        struct lx_itimerspec its;
        __builtin_memset(&its, 0, sizeof(its));
        its.it_value.tv_nsec = 40000000;          /* 40 ms */
        CHECKV(sc4(LX_timerfd_settime, tfd, 0, &its, 0) == 0, 0);
        got = sc6(LX_epoll_pwait, ep, out, 4, 2000, 0, 0);
        CHECKV(got == 1 && out[0].data == 0x7, (long)got);
        uint64_t exp;
        CHECKV(sc3(LX_read, tfd, &exp, 8) == 8, 0);   /* drain the timerfd */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, tfd, 0) == 0, 0);
        CHECKV(sc1(LX_close, tfd) == 0, 0);

        /* timeout: a registered-but-not-ready member, finite wait returns 0 */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 50, 0, 0) == 0, 0);

        /* MOD to events 0: not reported even once written; MOD back restores it */
        struct lx_epoll_event z = { .events = 0, .data = 0xCAFE };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, efd, &z) == 0, 0);
        CHECKV(sc3(LX_write, efd, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, efd, &ee) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0) == 1, 0);
        CHECKV(sc3(LX_read, efd, &sink, 8) == 8, 0);

        /* oneshot: reported once, then not until MOD re-arms */
        struct lx_epoll_event os = { .events = LX_EPOLLIN | LX_EPOLLONESHOT, .data = 0x9 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, efd, &os) == 0, 0);
        CHECKV(sc3(LX_write, efd, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0) == 1 && out[0].data == 0x9, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);   /* still readable, but disabled */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, efd, &ee) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1, 0);   /* re-armed, still readable */
        CHECKV(sc3(LX_read, efd, &sink, 8) == 8, 0);

        /* edge-triggered (EPOLLET): reported only on a transition into
         * readiness, not on every wait while it stays ready. efd (above) is
         * drained and not ready, so it does not interfere. Deterministic
         * timeout==0 polls plus one finite-deadline wait -- no timing. */
        long eet = sc2(LX_eventfd2, 0, 0);
        CHECKV(eet >= 3, eet);
        struct lx_epoll_event ete = { .events = LX_EPOLLIN | LX_EPOLLET, .data = 0xED };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, eet, &ete) == 0, 0);   /* accepted; was -EINVAL */
        CHECKV(sc3(LX_write, eet, &one, 8) == 8, 0);
        got = sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0);
        CHECKV(got == 1 && out[0].data == 0xED, (long)got);                  /* one edge */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);            /* still ready, no new edge */
        CHECKV(sc3(LX_read, eet, &sink, 8) == 8, 0);                         /* drain */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);            /* drained: not ready */
        CHECKV(sc3(LX_write, eet, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0) == 1, 0);         /* fresh edge, finite deadline */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);            /* suppressed again */
        /* a drain and refill with NO wait in between: the transient not-ready
         * is never observed by a poll, so the re-arm comes from the member's
         * own wake -- the refill is still a fresh edge */
        CHECKV(sc3(LX_read, eet, &sink, 8) == 8, 0);
        CHECKV(sc3(LX_write, eet, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1, 0);            /* refill edge caught */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);            /* suppressed, still ready */
        /* level contrast: MOD the same fd to level; still ready (not drained)
         * -> reported on every poll, unlike the edge member above */
        struct lx_epoll_event etl = { .events = LX_EPOLLIN, .data = 0xED };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, eet, &etl) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1, 0);            /* level: ready -> reported */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1, 0);            /* level: still reported */
        CHECKV(sc3(LX_read, eet, &sink, 8) == 8, 0);                         /* drain */
        /* EPOLLET | EPOLLONESHOT: reported once, then disabled until MOD even
         * across a fresh edge -- the one-shot suppression is independent */
        struct lx_epoll_event eto = { .events = LX_EPOLLIN | LX_EPOLLET | LX_EPOLLONESHOT, .data = 0xE1 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, eet, &eto) == 0, 0);
        CHECKV(sc3(LX_write, eet, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1 && out[0].data == 0xE1, 0);   /* once */
        CHECKV(sc3(LX_read, eet, &sink, 8) == 8, 0);
        CHECKV(sc3(LX_write, eet, &one, 8) == 8, 0);                         /* a fresh edge ... */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);            /* ... but one-shot still disabled */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, eet, &ete) == 0, 0);  /* MOD re-arms */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1, 0);            /* reported again */
        CHECKV(sc3(LX_read, eet, &sink, 8) == 8, 0);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, eet, 0) == 0, 0);
        CHECKV(sc1(LX_close, eet) == 0, 0);
        /* edge re-arms on a blocking wake: a periodic timerfd is reported and
         * drained (disarming the edge), then a later period fires -- its wake
         * re-arms the edge so epoll_wait returns it within the deadline. The
         * deadline is far longer than the period, so a slow host does not flake. */
        long etf = sc2(LX_timerfd_create, LX_CLOCK_MONOTONIC, LX_TFD_NONBLOCK);
        CHECKV(etf >= 3, etf);
        struct lx_epoll_event etfe = { .events = LX_EPOLLIN | LX_EPOLLET, .data = 0x7F };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, etf, &etfe) == 0, 0);
        struct lx_itimerspec pits;
        __builtin_memset(&pits, 0, sizeof(pits));
        pits.it_value.tv_nsec = 30000000;       /* 30 ms, then every 30 ms */
        pits.it_interval.tv_nsec = 30000000;
        CHECKV(sc4(LX_timerfd_settime, etf, 0, &pits, 0) == 0, 0);
        got = sc6(LX_epoll_pwait, ep, out, 4, 2000, 0, 0);                   /* first fire */
        CHECKV(got == 1 && out[0].data == 0x7F, (long)got);
        uint64_t ticks;
        CHECKV(sc3(LX_read, etf, &ticks, 8) == 8, 0);                        /* drain -> disarmed */
        got = sc6(LX_epoll_pwait, ep, out, 4, 2000, 0, 0);                   /* a later period re-arms + reports */
        CHECKV(got == 1 && out[0].data == 0x7F, (long)got);
        CHECKV(sc3(LX_read, etf, &ticks, 8) == 8, 0);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, etf, 0) == 0, 0);
        CHECKV(sc1(LX_close, etf) == 0, 0);
        /* a dual-queue member: an O_RDWR FIFO wakes rd_wq on a write (data for
         * readers) and wr_wq on a read (space for writers). An edge watch for
         * both directions must track both queues, or a writable edge produced
         * by a read -- which wakes only wr_wq -- is lost. Isolate that: capture
         * the generation after the FIFO is full (its rd_wq wakes accounted),
         * then a read wakes only wr_wq and the writable edge must still fire. */
        CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxepfifo", LX_S_IFIFO | 0644, 0) == 0, 0);
        long ff = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxepfifo", LX_O_RDWR | LX_O_NONBLOCK, 0);
        CHECKV(ff >= 3, ff);
        struct lx_epoll_event ffe = { .events = LX_EPOLLIN | LX_EPOLLOUT | LX_EPOLLET, .data = 0xF1 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, ff, &ffe) == 0, 0);
        /* empty FIFO is writable: the initial edge reports EPOLLOUT */
        got = sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0);
        CHECKV(got == 1 && (out[0].events & LX_EPOLLOUT), (long)out[0].events);
        /* fill it (writes wake rd_wq); now readable, not writable. The read
         * edge re-arms and reports, capturing the generation past those wakes.
         * The bytes written are irrelevant, so an uninitialised buffer is fine. */
        static char ffbig[256];
        while (sc3(LX_write, ff, ffbig, sizeof(ffbig)) > 0) { }   /* until EAGAIN (full) */
        got = sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0);
        CHECKV(got == 1 && (out[0].events & LX_EPOLLIN), (long)out[0].events);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);   /* no new edge yet */
        /* draining frees space past the writable threshold -> writable again,
         * waking ONLY wr_wq (reads wake writers, not readers): the writable edge
         * must be reported, which needs the write queue tracked, not just read */
        while (sc3(LX_read, ff, ffbig, sizeof(ffbig)) > 0) { }
        got = sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0);
        CHECKV(got == 1 && (out[0].events & LX_EPOLLOUT), (long)out[0].events);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, ff, 0) == 0, 0);
        CHECKV(sc1(LX_close, ff) == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxepfifo", 0) == 0, 0);
        lx_puts("LXEPOLLET: edge once + re-arm on member wake (drain/refill, oneshot+ET, blocked timerfd, O_RDWR FIFO writable edge); level repeats\n");

        /* errors */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, efd, &ee) == -17, 0);   /* EEXIST */
        long efd2 = sc2(LX_eventfd2, 0, 0);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_MOD, efd2, &ee) == -2, 0);   /* ENOENT */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, efd2, 0) == -2, 0);     /* ENOENT */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, ep, &ee) == -22, 0);    /* nesting -> EINVAL */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 0, 0, 0, 0) == -22, 0);            /* maxevents 0 -> EINVAL */
        CHECKV(sc1(LX_close, efd2) == 0, 0);

        /* DEL: no longer reported */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, efd, 0) == 0, 0);
        CHECKV(sc3(LX_write, efd, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        CHECKV(sc1(LX_close, efd) == 0, 0);

        /* Removal on the final close, without DEL (the epoll-close unit,
         * docs/kernel/io/design.md "epoll"): what an event loop written for
         * Linux relies on. A readable eventfd closed while registered is no
         * longer reported; a dup keeps it registered until the last close;
         * one end of a socket pair closed while registered really closes --
         * the other end reads end-of-file where it read EAGAIN before, when
         * the registration kept the closed end alive. */
        long ce = sc2(LX_eventfd2, 1, 0);
        CHECKV(ce >= 3, ce);
        struct lx_epoll_event cee = { .events = LX_EPOLLIN, .data = 0xC10 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, ce, &cee) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1 && out[0].data == 0xC10, 0);
        long cd = sc1(LX_dup, ce);
        CHECKV(cd >= 3, cd);
        CHECKV(sc1(LX_close, ce) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 1 && out[0].data == 0xC10, 0);   /* the dup keeps it */
        CHECKV(sc1(LX_close, cd) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);                            /* the last close removes it */
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_DEL, ce, 0) == -2, 0);                     /* ENOENT: already gone */
        int32_t csv[2] = { -1, -1 };
        CHECKV(sc4(LX_socketpair, LX_AF_UNIX, LX_SOCK_STREAM | LX_SOCK_NONBLOCK, 0, csv) == 0, 0);
        struct lx_epoll_event cse = { .events = LX_EPOLLIN, .data = 0xC11 };
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, csv[0], &cse) == 0, 0);
        CHECKV(sc3(LX_read, csv[1], buf, 4) == -11, 0);                                       /* EAGAIN: the peer is open */
        CHECKV(sc1(LX_close, csv[0]) == 0, 0);
        CHECKV(sc3(LX_read, csv[1], buf, 4) == 0, 0);                                         /* end of file: the peer is closed */
        CHECKV(sc1(LX_close, csv[1]) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        /* An epoll closed while it holds a member, then the member's last
         * close: both plain closes. */
        long ep3 = sc1(LX_epoll_create1, 0);
        long ce3 = sc2(LX_eventfd2, 1, 0);
        CHECKV(ep3 >= 3 && ce3 >= 3 && sc4(LX_epoll_ctl, ep3, LX_EPOLL_CTL_ADD, ce3, &cee) == 0, 0);
        CHECKV(sc1(LX_close, ep3) == 0 && sc1(LX_close, ce3) == 0, 0);
        lx_puts("LXEPOLLCLOSE: a registered fd's last close removes it (eventfd, dup, socketpair; the set closed first)\n");

        /* A set in a set (the epoll-callback unit): the inner's event reaches
         * the outer, drained neither reports; a loop is ELOOP, the set itself
         * EINVAL (checked above), a chain of six sets ELOOP (the bound is
         * five, Linux's). */
        long nin = sc1(LX_epoll_create1, 0), nev = sc2(LX_eventfd2, 0, 0);
        CHECKV(nin >= 3 && nev >= 3, nin);
        struct lx_epoll_event nee = { .events = LX_EPOLLIN, .data = 0xC20 };
        struct lx_epoll_event nie = { .events = LX_EPOLLIN, .data = 0xC21 };
        CHECKV(sc4(LX_epoll_ctl, nin, LX_EPOLL_CTL_ADD, nev, &nee) == 0, 0);
        CHECKV(sc4(LX_epoll_ctl, ep, LX_EPOLL_CTL_ADD, nin, &nie) == 0, 0);          /* nested: accepted */
        CHECKV(sc4(LX_epoll_ctl, nin, LX_EPOLL_CTL_ADD, ep, &nie) == -40, 0);        /* ELOOP: ep holds nin */
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        CHECKV(sc3(LX_write, nev, &one, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 1000, 0, 0) == 1 && out[0].data == 0xC21, 0);   /* the outer sees it */
        CHECKV(sc6(LX_epoll_pwait, nin, out, 4, 0, 0, 0) == 1 && out[0].data == 0xC20, 0);
        CHECKV(sc3(LX_read, nev, &sink, 8) == 8, 0);
        CHECKV(sc6(LX_epoll_pwait, nin, out, 4, 0, 0, 0) == 0, 0);
        CHECKV(sc6(LX_epoll_pwait, ep, out, 4, 0, 0, 0) == 0, 0);
        long chain[6];
        for (int i = 0; i < 6; i++) {
            chain[i] = sc1(LX_epoll_create1, 0);
            CHECKV(chain[i] >= 3, chain[i]);
        }
        for (int i = 1; i < 5; i++)
            CHECKV(sc4(LX_epoll_ctl, chain[i - 1], LX_EPOLL_CTL_ADD, chain[i], &nie) == 0, i);   /* five sets */
        CHECKV(sc4(LX_epoll_ctl, chain[4], LX_EPOLL_CTL_ADD, chain[5], &nie) == -40, 0);        /* the sixth: ELOOP */
        for (int i = 0; i < 6; i++)
            CHECKV(sc1(LX_close, chain[i]) == 0, i);
        CHECKV(sc1(LX_close, nev) == 0 && sc1(LX_close, nin) == 0, 0);
        lx_puts("LXEPOLLNEST: a set in a set forwards its member's event; a loop and a sixth level are ELOOP\n");
        CHECKV(sc1(LX_close, ep) == 0, 0);
#ifdef LX_epoll_create
        /* x86-64 legacy epoll_create + epoll_wait */
        long lep = sc1(LX_epoll_create, 1);
        CHECKV(lep >= 3, lep);
        long lfd = sc2(LX_eventfd2, 0, 0);
        struct lx_epoll_event le = { .events = LX_EPOLLIN, .data = 0x5 };
        CHECKV(sc4(LX_epoll_ctl, lep, LX_EPOLL_CTL_ADD, lfd, &le) == 0, 0);
        CHECKV(sc3(LX_write, lfd, &one, 8) == 8, 0);
        CHECKV(sc4(LX_epoll_wait, lep, out, 4, 1000) == 1 && out[0].data == 0x5, 0);
        CHECKV(sc1(LX_epoll_create, 0) == -22, 0);   /* size <= 0 -> EINVAL */
        CHECKV(sc1(LX_close, lfd) == 0 && sc1(LX_close, lep) == 0, 0);
#endif
    }
    /* setitimer/getitimer/alarm: ITIMER_REAL only (kernel/process/itimer.c;
     * the ping unit -- BusyBox ping sends each echo after the first from
     * SIGALRM, and stopped after one reply while these were ENOSYS). */
    {
        struct lx_itimerval cur, nv, old;
        CHECKV(sc2(LX_getitimer, LX_ITIMER_REAL, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0,
               cur.it_value.tv_sec);
        nv = (struct lx_itimerval){ .it_interval = { 2, 0 }, .it_value = { 10, 0 } };
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, 0) == 0, 0);
        CHECKV(sc2(LX_getitimer, LX_ITIMER_REAL, &cur) == 0 && cur.it_value.tv_sec >= 9 && cur.it_value.tv_sec <= 10 &&
               cur.it_interval.tv_sec == 2 && cur.it_interval.tv_usec == 0, cur.it_value.tv_sec);
        nv = (struct lx_itimerval){ .it_interval = { 0, 0 }, .it_value = { 0, 0 } };
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, &old) == 0 && old.it_value.tv_sec >= 9 && old.it_interval.tv_sec == 2,
               old.it_value.tv_sec);
        CHECKV(sc2(LX_getitimer, LX_ITIMER_REAL, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0 &&
               cur.it_interval.tv_sec == 0, cur.it_value.tv_sec);
        nv.it_value.tv_usec = 1000000;
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, 0) == -22, 0);
        /* "Never" is accepted, as Linux accepts it (clamped), then cleared. */
        nv = (struct lx_itimerval){ .it_interval = { 0, 0 }, .it_value = { 0x7fffffffffffffffll, 0 } };
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, 0) == 0, 0);
        CHECKV(sc2(LX_getitimer, LX_ITIMER_REAL, &cur) == 0 && cur.it_value.tv_sec > 1000000000ll, cur.it_value.tv_sec);
        nv = (struct lx_itimerval){ .it_interval = { 0, 0 }, .it_value = { 0, 0 } };
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, 0) == 0, 0);
        /* It fires: SIGALRM blocked, a 20 ms timer, pending within 2 s, and
         * a one-shot is disarmed after. */
        uint64_t m14 = 1ull << 13, before = 0, pend = 0;
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &m14, &before, 8) == 0, 0);
        nv = (struct lx_itimerval){ .it_interval = { 0, 0 }, .it_value = { 0, 20000 } };
        CHECKV(sc3(LX_setitimer, LX_ITIMER_REAL, &nv, 0) == 0, 0);
        for (int i = 0; i < 200 && !(pend & m14); i++) {
            struct lx_timespec t = { 0, 10000000 };
            sc2(LX_nanosleep, &t, 0);
            sc2(LX_rt_sigpending, &pend, 8);
        }
        CHECKV(pend & m14, pend);
        CHECKV(sc2(LX_getitimer, LX_ITIMER_REAL, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_usec == 0,
               cur.it_value.tv_usec);
#ifdef LX_alarm
        CHECKV(sc1(LX_alarm, 5) == 0, 0);
        CHECKV(sc1(LX_alarm, 0) == 5, 0);   /* 4.99... s left rounds to 5, as Linux rounds */
#endif
        /* Drop the pending SIGALRM: ignored while unblocked, then default again. */
        struct lx_sigaction ign = { .handler = 1 }, dfl = { .handler = 0 };
        CHECKV(sc4(LX_rt_sigaction, 14, &ign, 0, 8) == 0, 0);
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_SETMASK, &before, 0, 8) == 0, 0);
        CHECKV(sc4(LX_rt_sigaction, 14, &dfl, 0, 8) == 0, 0);
    }
    test_cputime();
    test_nice();
    /* prctl: the dumpable flag (the scp-sftp unit: OpenSSH's sftp-server
     * clears it and refuses to run when it cannot); every other option is
     * -EINVAL. */
    CHECKV(sc2(LX_prctl, LX_PR_GET_DUMPABLE, 0) == 1, 0);
    CHECKV(sc2(LX_prctl, LX_PR_SET_DUMPABLE, 0) == 0, 0);
    CHECKV(sc2(LX_prctl, LX_PR_GET_DUMPABLE, 0) == 0, 0);
    CHECKV(sc2(LX_prctl, LX_PR_SET_DUMPABLE, 2) == -22, 0);
    CHECKV(sc2(LX_prctl, LX_PR_SET_DUMPABLE, 1) == 0, 0);
    CHECKV(sc2(LX_prctl, 9999, 0) == -22, 0);
    /* sysinfo (docs/audit/next-subsystem-sysinfo.md) */
    {
        struct lx_sysinfo si;
        __builtin_memset(&si, 0xAB, sizeof(si));   /* poison, so a non-write is caught */
        CHECKV(sc1(LX_sysinfo, &si) == 0, 0);
        CHECKV(sizeof(struct lx_sysinfo) == 112, (long)sizeof(struct lx_sysinfo));   /* LP64 layout */
        CHECKV(si.mem_unit == 1, (long)si.mem_unit);
        CHECKV(si.uptime >= 0 && si.uptime < 86400, (long)si.uptime);   /* plausible seconds, not poison */
        CHECKV(si.totalram > 0 && si.freeram < si.totalram, (long)(si.totalram >> 20));   /* some RAM is always in use */
        CHECKV(si.procs >= 1, (long)si.procs);
        /* The load averages (v1.0.2), fixed point with 16 fraction bits:
         * written, not the poison, and under 1024 -- whether one is nonzero
         * at this moment is not deterministic. */
        CHECKV(si.loads[0] < (1024ul << 16) && si.loads[1] < (1024ul << 16) && si.loads[2] < (1024ul << 16),
               (long)(si.loads[0] >> 16));
        /* every field with no backing reads zero (the struct was poisoned) */
        CHECKV(si.sharedram == 0 && si.bufferram == 0, 0);
        CHECKV(si.totalswap == 0 && si.freeswap == 0, 0);
        CHECKV(si.totalhigh == 0 && si.freehigh == 0 && si.pad == 0, 0);
    }
    /* mremap (docs/audit/next-subsystem-mremap.md): in-place anon resize.
     * FIXED placement keeps the gaps deterministic. */
    {
        /* grow in place: the sentinel survives and the new page is usable */
        long gp = sc6(LX_mmap, 0x32000000000UL, 4096, LX_PROT_READ | LX_PROT_WRITE,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(gp == 0x32000000000L, gp);
        volatile unsigned int *gw = (unsigned int *)gp;
        gw[0] = 0xA5A5;
        CHECKV(sc5(LX_mremap, gp, 4096, 8192, 0, 0) == gp, 0);   /* same address */
        CHECK(gw[0] == 0xA5A5);                                  /* sentinel survived */
        volatile unsigned int *gw2 = (unsigned int *)(gp + 4096);
        gw2[0] = 0x1234;
        CHECK(gw2[0] == 0x1234);                                 /* new page usable */
        /* shrink: the freed page is really unmapped (mprotect -> -ENOMEM) */
        CHECKV(sc5(LX_mremap, gp, 8192, 4096, 0, 0) == gp, 0);
        CHECK(gw[0] == 0xA5A5);                                  /* first page intact */
        CHECKV(sc3(LX_mprotect, gp + 4096, 4096, LX_PROT_READ) == -12, 0);   /* -ENOMEM: unmapped */
        CHECKV(sc2(LX_munmap, gp, 4096) == 0, 0);
        /* blocked grow: a different-prot mapping right after -> -ENOMEM, and with MAYMOVE another place */
        long ba = sc6(LX_mmap, 0x31000000000UL, 4096, LX_PROT_READ | LX_PROT_WRITE,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(ba == 0x31000000000L, ba);
        long bb = sc6(LX_mmap, ba + 4096, 4096, LX_PROT_READ,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(bb == ba + 4096, bb);
        CHECKV(sc5(LX_mremap, ba, 4096, 8192, 0, 0) == -12, 0);                    /* -ENOMEM */
        *(volatile unsigned int *)ba = 0x5A5A;
        long mv = sc5(LX_mremap, ba, 4096, 8192, LX_MREMAP_MAYMOVE, 0);
        CHECKV(mv > 0 && mv != ba && (mv & 4095) == 0, mv);
        volatile unsigned int *mw = (unsigned int *)mv;
        CHECKV(mw[0] == 0x5A5A && mw[1024] == 0, mw[0]);                   /* what it held, and zeros after it */
        mw[1024] = 7;
        CHECKV(sc3(LX_mprotect, ba, 4096, LX_PROT_READ) == -12, 0);        /* nothing is left at the old place */
        CHECKV(sc2(LX_munmap, mv, 8192) == 0 && sc2(LX_munmap, ba + 4096, 4096) == 0, 0);
        /* a large one of which little was touched, that may only be read: its pages come along, and its protection */
        long la = sc6(LX_mmap, 0x31000000000UL, 512ul << 20, LX_PROT_READ | LX_PROT_WRITE,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(la == 0x31000000000L, la);
        long lb = sc6(LX_mmap, la + (512l << 20), 4096, 0, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(lb == la + (512l << 20), lb);
        static const long touched[] = { 0, 3 << 20, (200l << 20) + 4096, (512l << 20) - 4096 };
        for (int i = 0; i < 4; i++)
            *(volatile long *)(la + touched[i]) = touched[i] + 1;
        CHECKV(sc3(LX_mprotect, la, 512ul << 20, LX_PROT_READ) == 0, 0);
        mv = sc5(LX_mremap, la, 512ul << 20, 600ul << 20, LX_MREMAP_MAYMOVE, 0);
        CHECKV(mv > 0 && mv != la, mv);
        for (int i = 0; i < 4; i++)
            CHECKV(*(volatile long *)(mv + touched[i]) == touched[i] + 1, i);
        CHECKV(sc2(LX_pipe2, mv, 0) == -14, 0);                     /* it may still not be written */
        CHECKV(sc2(LX_munmap, mv, 600ul << 20) == 0 && sc2(LX_munmap, lb, 4096) == 0, 0);
        /* a mapping with a neighbour like it on either side, of which the kernel may make one: it is resized as if alone */
        long pa = sc6(LX_mmap, 0x31000000000UL, 6 * 4096, LX_PROT_READ | LX_PROT_WRITE,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(pa == 0x31000000000L, pa);
        volatile unsigned int *pw = (unsigned int *)pa;
        for (int i = 0; i < 6; i++)
            pw[i * 1024] = 100 + i;
        CHECKV(sc5(LX_mremap, pa + 4096, 2 * 4096, 3 * 4096, 0, 0) == -12, 0);
        CHECKV(sc5(LX_mremap, pa + 4096, 2 * 4096, 2 * 4096, 0, 0) == pa + 4096, 0);
        mv = sc5(LX_mremap, pa + 4096, 2 * 4096, 3 * 4096, LX_MREMAP_MAYMOVE, 0);
        mw = (unsigned int *)mv;
        CHECKV(mv > 0 && mw[0] == 101 && mw[1024] == 102 && mw[2048] == 0, mv);
        CHECKV(pw[0] == 100 && pw[3 * 1024] == 103 && pw[5 * 1024] == 105, pw[0]);                 /* the neighbours stay */
        CHECKV(sc3(LX_mprotect, pa + 2 * 4096, 4096, LX_PROT_READ) == -12, 0);
        CHECKV(sc5(LX_mremap, pa + 3 * 4096, 2 * 4096, 4096, 0, 0) == pa + 3 * 4096, 0);           /* smaller */
        CHECKV(sc3(LX_mprotect, pa + 4 * 4096, 4096, LX_PROT_READ) == -12 && pw[5 * 1024] == 105, 0);
        CHECKV(sc5(LX_mremap, pa + 3 * 4096, 4096, 2 * 4096, 0, 0) == pa + 3 * 4096 && pw[4 * 1024] == 0, 0);   /* and back */
        CHECKV(sc2(LX_munmap, mv, 3 * 4096) == 0 && sc2(LX_munmap, pa, 6 * 4096) == 0, 0);
        /* memory that is written and run by turns grows and moves as such */
        pa = sc6(LX_mmap, 0x31000000000UL, 4 * 4096, LX_PROT_READ | LX_PROT_WRITE | LX_PROT_EXEC,
                 LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(pa == 0x31000000000L && sc2(LX_munmap, pa + 3 * 4096, 4096) == 0, pa);
#if defined(__x86_64__)
        static const unsigned int seven[2] = { 0x000007B8, 0x0000C300 };   /* mov eax, 7; ret */
#else
        static const unsigned int seven[2] = { 0x528000E0, 0xD65F03C0 };   /* mov w0, #7; ret */
#endif
        pw[1024] = seven[0];
        pw[1025] = seven[1];
        CHECKV(sc5(LX_mremap, pa + 2 * 4096, 4096, 2 * 4096, 0, 0) == pa + 2 * 4096, 0);           /* where it is */
        pw[3 * 1024] = 1;
        mv = sc5(LX_mremap, pa + 4096, 4096, 2 * 4096, LX_MREMAP_MAYMOVE, 0);
        CHECKV(mv > 0 && mv != pa + 4096, mv);
        if (mv > 0) {
            CHECKV(((int (*)(void))mv)() == 7, 0);
            *(volatile int *)(mv + 4096) = 7;                              /* and it may still be written */
            CHECKV(sc2(LX_munmap, mv, 2 * 4096) == 0, 0);
        }
        CHECKV(sc2(LX_munmap, pa, 4 * 4096) == 0, 0);
        /* the last page that a program may have: there is no address behind it, and it moves down */
        long last = sc6(LX_mmap, 0x7FFFFFFFE000UL, 4096, LX_PROT_READ | LX_PROT_WRITE,
                        LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(last == 0x7FFFFFFFE000L, last);
        if (last > 0) {
            *(volatile int *)last = 5;
            CHECKV(sc5(LX_mremap, last, 4096, 2 * 4096, 0, 0) == -12, 0);
            mv = sc5(LX_mremap, last, 4096, 2 * 4096, LX_MREMAP_MAYMOVE, 0);
            CHECKV(mv > 0 && mv < last && *(volatile int *)mv == 5, mv);
            CHECKV(sc2(LX_munmap, mv, 2 * 4096) == 0, 0);
        }
        /* errors: FIXED, a non-page-aligned old_addr, and an unmapped address */
        CHECKV(sc5(LX_mremap, 0x31000000000UL, 4096, 8192, LX_MREMAP_FIXED, 0x33000000000UL) == -22, 0);
        CHECKV(sc5(LX_mremap, 0x32000000001UL, 4096, 8192, 0, 0) == -22, 0);   /* unaligned */
        CHECKV(sc5(LX_mremap, 0x40000000000UL, 4096, 8192, 0, 0) == -14, 0);   /* unmapped -> -EFAULT */
        /* an equal-size request still validates the mapping: unmapped is
         * -EFAULT, not a bogus success */
        CHECKV(sc5(LX_mremap, 0x40000000000UL, 4096, 4096, 0, 0) == -14, 0);   /* equal size, unmapped */
        long eq = sc6(LX_mmap, 0x34000000000UL, 4096, LX_PROT_READ | LX_PROT_WRITE,
                      LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(eq == 0x34000000000L, eq);
        CHECKV(sc5(LX_mremap, eq, 4096, 4096, 0, 0) == eq, 0);   /* equal size, live -> same address */
        CHECKV(sc2(LX_munmap, eq, 4096) == 0, 0);
    }
    /* System V shared memory (docs/audit/next-subsystem-shm.md): shmget makes
     * an anonymous segment, shmat maps it MAP_SHARED, shmdt/IPC_RMID tear it
     * down with the "freed on the last detach" lifecycle. */
    {
        int sid = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 8192, LX_IPC_CREAT | 0600);
        CHECKV(sid >= 0, sid);
        /* attach; a write is visible through a SECOND attach of the same id */
        long s1 = sc3(LX_shmat, sid, 0, 0);
        CHECKV(s1 > 0, s1);
        volatile unsigned int *q1 = (unsigned int *)s1;
        q1[0] = 0x5151;
        long s2 = sc3(LX_shmat, sid, 0, 0);
        CHECKV(s2 > 0, s2);
        CHECK(s2 != s1);                         /* two distinct mappings */
        volatile unsigned int *q2 = (unsigned int *)s2;
        CHECK(q2[0] == 0x5151);                  /* shared: the second sees it */
        q2[1] = 0x6262;
        CHECK(q1[1] == 0x6262);                  /* and the write goes both ways */
        /* IPC_STAT: the size and the live attach count (2) */
        struct lx_shmid_ds ds;
        CHECKV(sc3(LX_shmctl, sid, LX_IPC_STAT, &ds) == 0, 0);
        CHECK(ds.shm_segsz == 8192);
        CHECK(ds.shm_nattch == 2);
        /* attach at an exact address: lands there, reads the sentinel */
        long sf = sc3(LX_shmat, sid, 0x35000000000UL, 0);
        CHECKV(sf == 0x35000000000L, sf);
        CHECK(((volatile unsigned int *)sf)[0] == 0x5151);
        CHECKV(sc3(LX_shmat, sid, 0x35000000000UL, 0) == -12, 0);   /* occupied -> -ENOMEM */
        CHECKV(sc3(LX_shmat, sid, 0x35000000001UL, 0) == -22, 0);   /* unaligned -> -EINVAL */
        CHECKV(sc1(LX_shmdt, sf) == 0, 0);
        /* shmdt really unmaps; a second detach of the same address is -EINVAL */
        CHECKV(sc1(LX_shmdt, s2) == 0, 0);
        CHECKV(sc3(LX_mprotect, s2, 4096, LX_PROT_READ) == -12, 0);   /* -ENOMEM: unmapped */
        CHECKV(sc1(LX_shmdt, s2) == -22, 0);
        /* IPC_RMID with s1 still attached: the live mapping still reads its
         * sentinel (not freed at removal), but the id is gone for new ops */
        CHECKV(sc3(LX_shmctl, sid, LX_IPC_RMID, 0) == 0, 0);
        CHECK(q1[0] == 0x5151);
        CHECKV(sc3(LX_shmat, sid, 0, 0) == -22, 0);               /* no new attach */
        CHECKV(sc3(LX_shmctl, sid, LX_IPC_STAT, &ds) == -22, 0);  /* id gone */
        CHECKV(sc1(LX_shmdt, s1) == 0, 0);                        /* last detach frees it */
        CHECKV(sc3(LX_shmat, sid, 0, 0) == -22, 0);               /* still gone */
        /* errors: a bad id, and IPC_CREAT|IPC_EXCL of an existing key */
        CHECKV(sc3(LX_shmat, 999999, 0, 0) == -22, 0);
        int kid = (int)sc3(LX_shmget, 0x5109, 4096, LX_IPC_CREAT | 0600);
        CHECKV(kid >= 0, kid);
        CHECKV(sc3(LX_shmget, 0x5109, 4096, LX_IPC_CREAT | LX_IPC_EXCL | 0600) == -17, 0);   /* -EEXIST */
        CHECKV(sc3(LX_shmctl, kid, LX_IPC_RMID, 0) == 0, 0);
        /* SHM_RDONLY: a read-only attach's ceiling bars mprotect from adding write */
        int rid = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 4096, LX_IPC_CREAT | 0600);
        CHECKV(rid >= 0, rid);
        long ro = sc3(LX_shmat, rid, 0, LX_SHM_RDONLY);
        CHECKV(ro > 0, ro);
        CHECKV(sc3(LX_mprotect, ro, 4096, LX_PROT_READ | LX_PROT_WRITE) == -13, 0);   /* -EACCES */
        CHECKV(sc1(LX_shmdt, ro) == 0, 0);
        CHECKV(sc3(LX_shmctl, rid, LX_IPC_RMID, 0) == 0, 0);
        /* IPC_STAT reports the REQUESTED size, not the page-rounded one */
        int bid = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 100, LX_IPC_CREAT | 0600);
        CHECKV(bid >= 0, bid);
        CHECKV(sc3(LX_shmctl, bid, LX_IPC_STAT, &ds) == 0, 0);
        CHECK(ds.shm_segsz == 100);
        CHECKV(sc3(LX_shmctl, bid, LX_IPC_RMID, 0) == 0, 0);
        /* an unsupported flag (SHM_HUGETLB) is rejected, not silently honoured */
        CHECKV(sc3(LX_shmget, LX_IPC_PRIVATE, 4096, LX_IPC_CREAT | 04000 | 0600) == -22, 0);
        /* shmdt detaches only the segment's own pages: a mapping the program
         * put over a detached attach is left alone */
        int xid = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 4096, LX_IPC_CREAT | 0600);
        CHECKV(xid >= 0, xid);
        long xa = sc3(LX_shmat, xid, 0, 0);
        CHECKV(xa > 0, xa);
        CHECKV(sc2(LX_munmap, xa, 4096) == 0, 0);   /* drop the attach's mapping by hand */
        long rep = sc6(LX_mmap, xa, 4096, LX_PROT_READ | LX_PROT_WRITE,
                       LX_MAP_PRIVATE | LX_MAP_ANONYMOUS | LX_MAP_FIXED, -1, 0);
        CHECKV(rep == xa, rep);                     /* foreign anon at the same address */
        ((volatile unsigned int *)rep)[0] = 0x7777;
        CHECKV(sc1(LX_shmdt, xa) == 0, 0);          /* must NOT tear the foreign mapping down */
        CHECK(((volatile unsigned int *)rep)[0] == 0x7777);
        CHECKV(sc2(LX_munmap, rep, 4096) == 0, 0);
        CHECKV(sc3(LX_shmctl, xid, LX_IPC_RMID, 0) == 0, 0);
        /* a partial self-unmap of the MIDDLE page still lets shmdt free the
         * attach's remaining pieces (both the first and third page) */
        int pid2 = (int)sc3(LX_shmget, LX_IPC_PRIVATE, 12288, LX_IPC_CREAT | 0600);
        CHECKV(pid2 >= 0, pid2);
        long pa = sc3(LX_shmat, pid2, 0, 0);
        CHECKV(pa > 0, pa);
        CHECKV(sc2(LX_munmap, pa + 4096, 4096) == 0, 0);   /* drop the middle page by hand */
        CHECKV(sc1(LX_shmdt, pa) == 0, 0);                 /* detaches the first AND third pages */
        CHECKV(sc3(LX_mprotect, pa, 4096, LX_PROT_READ) == -12, 0);          /* page 1 unmapped */
        CHECKV(sc3(LX_mprotect, pa + 8192, 4096, LX_PROT_READ) == -12, 0);   /* page 3 unmapped */
        CHECKV(sc3(LX_shmctl, pid2, LX_IPC_RMID, 0) == 0, 0);
        lx_puts("LXSHM: shmget/at/dt/ctl: shared, fixed, stat, rmid, perms, rdonly, partial-dt\n");
    }
    /* signalfd (docs/audit/next-subsystem-signalfd.md): block signals, read
     * them as a file. */
    {
        /* block SIGUSR1 (10) and SIGCHLD (17) so they queue for the fd;
         * save the prior mask to restore before the later signal tests run */
        unsigned long blk = (1UL << (10 - 1)) | (1UL << (17 - 1));
        unsigned long saved_mask = 0;
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &blk, &saved_mask, 8) == 0, 0);
        /* a signalfd for SIGUSR1; a raised SIGUSR1 reads back */
        unsigned long m1 = 1UL << (10 - 1);
        long sfd = sc4(LX_signalfd4, -1, &m1, 8, 0);
        CHECKV(sfd >= 0, sfd);
        CHECKV(sc2(LX_kill, sc0(LX_getpid), 10) == 0, 0);
        struct lx_signalfd_siginfo ssi;
        CHECKV(sc3(LX_read, sfd, &ssi, sizeof(ssi)) == (long)sizeof(ssi), 0);
        CHECK(ssi.ssi_signo == 10);
        /* nonblock: nothing pending now -> -EAGAIN */
        long sfn = sc4(LX_signalfd4, -1, &m1, 8, LX_SFD_NONBLOCK);
        CHECKV(sfn >= 0, sfn);
        CHECKV(sc3(LX_read, sfn, &ssi, sizeof(ssi)) == -11, 0);   /* -EAGAIN */
        /* blocked SIGCHLD (default-ignore) still reaches the fd; nonblock so a
         * regression that discards it fails cleanly (the signal is pending the
         * moment kill returns) rather than blocking */
        unsigned long mc = 1UL << (17 - 1);
        long sfc = sc4(LX_signalfd4, -1, &mc, 8, LX_SFD_NONBLOCK);
        CHECKV(sfc >= 0, sfc);
        CHECKV(sc2(LX_kill, sc0(LX_getpid), 17) == 0, 0);
        CHECKV(sc3(LX_read, sfc, &ssi, sizeof(ssi)) == (long)sizeof(ssi), 0);
        CHECK(ssi.ssi_signo == 17);
        /* a signal NOT in the fd's mask is not reported (sfc watches only
         * SIGCHLD): raise SIGUSR1, the SIGCHLD fd stays empty (-EAGAIN) */
        CHECKV(sc2(LX_kill, sc0(LX_getpid), 10) == 0, 0);
        long sfc2 = sc4(LX_signalfd4, -1, &mc, 8, LX_SFD_NONBLOCK);
        CHECKV(sfc2 >= 0, sfc2);
        CHECKV(sc3(LX_read, sfc2, &ssi, sizeof(ssi)) == -11, 0);   /* -EAGAIN: SIGUSR1 not in mask */
        /* drain the pending SIGUSR1 via its own fd so it does not leak */
        CHECKV(sc3(LX_read, sfd, &ssi, sizeof(ssi)) == (long)sizeof(ssi), 0);
        CHECK(ssi.ssi_signo == 10);
        /* mask update: a pending signal newly added to the mask becomes
         * readable (sfu watches only SIGCHLD, then is widened to SIGUSR1) */
        long sfu = sc4(LX_signalfd4, -1, &mc, 8, LX_SFD_NONBLOCK);
        CHECKV(sfu >= 0, sfu);
        CHECKV(sc2(LX_kill, sc0(LX_getpid), 10) == 0, 0);          /* SIGUSR1: not in sfu's mask yet */
        CHECKV(sc3(LX_read, sfu, &ssi, sizeof(ssi)) == -11, 0);    /* -EAGAIN */
        unsigned long both = (1UL << (10 - 1)) | (1UL << (17 - 1));
        CHECKV(sc4(LX_signalfd4, sfu, &both, 8, 0) == sfu, 0);     /* widen the mask */
        CHECKV(sc3(LX_read, sfu, &ssi, sizeof(ssi)) == (long)sizeof(ssi), 0);
        CHECK(ssi.ssi_signo == 10);                                /* now readable */
        /* a read whose destination faults must not lose the signal: the fd
         * drains it, then the copy to user faults and read_undo puts it back.
         * An in-range page made PROT_NONE passes user_range_ok but faults the
         * copy; a raised SIGUSR1 survives the -EFAULT read and the next read
         * still returns it. */
        long pg = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
        CHECKV(pg > 0 && (pg & 0xfff) == 0, pg);
        CHECKV(sc3(LX_mprotect, pg, 4096, 0) == 0, 0);             /* PROT_NONE */
        long sff = sc4(LX_signalfd4, -1, &m1, 8, LX_SFD_NONBLOCK);
        CHECKV(sff >= 0, sff);
        CHECKV(sc2(LX_kill, sc0(LX_getpid), 10) == 0, 0);          /* SIGUSR1 pending */
        CHECKV(sc3(LX_read, sff, pg, sizeof(ssi)) == -14, 0);      /* -EFAULT: copy faults */
        CHECKV(sc3(LX_read, sff, &ssi, sizeof(ssi)) == (long)sizeof(ssi), 0);   /* not lost */
        CHECK(ssi.ssi_signo == 10);
        CHECKV(sc2(LX_munmap, pg, 4096) == 0, 0);
        CHECKV(sc1(LX_close, sff) == 0, 0);
        /* errors */
        CHECKV(sc4(LX_signalfd4, -1, &m1, 4, 0) == -22, 0);         /* bad sizemask */
        CHECKV(sc4(LX_signalfd4, -1, &m1, 8, 0x9999) == -22, 0);    /* bad flags */
        CHECKV(sc4(LX_signalfd4, -2, &m1, 8, 0) == -9, 0);          /* only -1 creates: -EBADF */
        /* close the fds and restore the signal mask so the later tests see a
         * clean descriptor table and signal state */
        CHECKV(sc1(LX_close, sfd) == 0, 0);
        CHECKV(sc1(LX_close, sfn) == 0, 0);
        CHECKV(sc1(LX_close, sfc) == 0, 0);
        CHECKV(sc1(LX_close, sfc2) == 0, 0);
        CHECKV(sc1(LX_close, sfu) == 0, 0);
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_SETMASK, &saved_mask, 0, 8) == 0, 0);
        lx_puts("LXSIGFD: signalfd read/nonblock/mask-scope/blocked-SIGCHLD/fault-keeps\n");
    }
#ifdef LX_stat
    CHECKV(sc2(LX_stat, "/tmp/nope", &st) == -2, 0);           /* ENOENT */
    CHECKV(sc2(LX_stat, "/tmp", &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFDIR, 0);
#endif
    /* Symbolic links through the Linux calls: readlink does not
     * terminate, lstat is the link and stat is the target, and
     * AT_SYMLINK_NOFOLLOW is honoured rather than read and dropped. */
    {
        char lb[32];
        for (unsigned i = 0; i < sizeof(lb); i++)
            lb[i] = 'Z';
#ifdef LX_symlink
        CHECKV(sc2(LX_symlink, "/tmp/lxtest.txt", "/tmp/lxlink") == 0, 0);
#else
        CHECKV(sc3(LX_symlinkat, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxlink") == 0, 0);
#endif
        CHECKV(sc4(LX_readlinkat, LX_AT_FDCWD, "/tmp/lxlink", lb, 32) == 15, 0);
        CHECKV(memeq(lb, "/tmp/lxtest.txt", 15) && lb[15] == 'Z', 0);
        struct lx_stat ls;
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxlink", &ls, 0) == 0, 0);
        CHECKV((ls.st_mode & LX_S_IFMT) == LX_S_IFREG && ls.st_size == 22, ls.st_mode);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxlink", &ls, LX_AT_SYMLINK_NOFOLLOW) == 0, 0);
        CHECKV((ls.st_mode & LX_S_IFMT) == LX_S_IFLNK && ls.st_size == 15, ls.st_mode);
        /* statx follows the link by default and stats the link itself with
         * AT_SYMLINK_NOFOLLOW, like newfstatat. */
        struct lx_statx lsx;
        CHECKV(sc5(LX_statx, LX_AT_FDCWD, "/tmp/lxlink", 0, LX_STATX_BASIC_STATS, &lsx) == 0
               && (lsx.stx_mode & LX_S_IFMT) == LX_S_IFREG && lsx.stx_size == 22, (long)lsx.stx_mode);
        CHECKV(sc5(LX_statx, LX_AT_FDCWD, "/tmp/lxlink", LX_AT_SYMLINK_NOFOLLOW, LX_STATX_BASIC_STATS, &lsx) == 0
               && (lsx.stx_mode & LX_S_IFMT) == LX_S_IFLNK && lsx.stx_size == 15, (long)lsx.stx_mode);
#ifdef LX_lstat
        CHECKV(sc2(LX_lstat, "/tmp/lxlink", &ls) == 0, 0);
        CHECKV((ls.st_mode & LX_S_IFMT) == LX_S_IFLNK, ls.st_mode);
#endif
#ifdef LX_readlink
        for (unsigned i = 0; i < sizeof(lb); i++)
            lb[i] = 'Z';
        CHECKV(sc3(LX_readlink, "/tmp/lxlink", lb, 32) == 15 && lb[15] == 'Z', 0);
        CHECKV(sc3(LX_readlink, "/tmp/lxtest.txt", lb, 32) == -22, 0);   /* EINVAL: not a link */
#endif
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxlink", 0) == 0, 0);
    }
    /* Hard links (VFS-4): linkat and, on x86-64, link. A final symbolic
     * link is linked itself unless AT_SYMLINK_FOLLOW; a directory is
     * EPERM, an existing name EEXIST, a second mount EXDEV, and an
     * unknown flag EINVAL. Both names are one file until one goes. */
    {
        struct lx_stat a, b;
#ifdef LX_link
        CHECKV(sc2(LX_link, "/tmp/lxtest.txt", "/tmp/lxhard") == 0, 0);
#else
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxhard", 0) == 0, 0);
#endif
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxtest.txt", &a, 0) == 0
               && sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxhard", &b, 0) == 0, 0);
        CHECKV(a.st_ino == b.st_ino && a.st_nlink == 2 && b.st_size == 22, (long)a.st_nlink);
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxhard", 0) == -17, 0);
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp", LX_AT_FDCWD, "/tmp/lxhdir", 0) == -1, 0);   /* EPERM */
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxh2", 0x8000) == -22, 0);
        CHECKV(sc3(LX_symlinkat, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxhs") == 0, 0);
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxhs", LX_AT_FDCWD, "/tmp/lxhs1", 0) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxhs1", &b, LX_AT_SYMLINK_NOFOLLOW) == 0
               && (b.st_mode & LX_S_IFMT) == LX_S_IFLNK, b.st_mode);
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxhs", LX_AT_FDCWD, "/tmp/lxhs2", LX_AT_SYMLINK_FOLLOW) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxhs2", &b, LX_AT_SYMLINK_NOFOLLOW) == 0
               && (b.st_mode & LX_S_IFMT) == LX_S_IFREG && b.st_ino == a.st_ino && b.st_nlink == 3, b.st_mode);
        CHECKV(sc5(LX_linkat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_AT_FDCWD, "/proc/lxhard", 0) == -18, 0);   /* procfs: EXDEV before any permission */
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxhs2", 0) == 0 && sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxhs1", 0) == 0
               && sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxhs", 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxhard", 0) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxtest.txt", &a, 0) == 0 && a.st_nlink == 1, (long)a.st_nlink);
    }
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/nope", &st, 0) == -2, 0);
    CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp", &st, 0) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFDIR, 0);
    CHECKV(sc2(LX_fstat, 0, &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFCHR, st.st_mode);
    /*
     * TCGETS on the console: it answered -ENOTTY until the terminal-modes
     * unit, and a libc told that fully buffers its output. It now
     * succeeds and reports a canonical terminal with echo, which is what
     * a libc reads to decide to line-buffer. `fd` is a plain file here
     * and is still not a terminal.
     */
    {
        struct {
            uint32_t iflag, oflag, cflag, lflag;
            uint8_t line, cc[19];
        } tio;
        CHECKV(sc3(LX_ioctl, 1, 0x5401, &tio) == 0, 0);        /* TCGETS on the console */
        CHECKV((tio.lflag & 0000002) != 0, tio.lflag);         /* ICANON */
        CHECKV((tio.lflag & 0000010) != 0, tio.lflag);         /* ECHO */
        struct {
            uint16_t row, col, xp, yp;
        } ws;
        CHECKV(sc3(LX_ioctl, 1, 0x5413, &ws) == 0, 0);         /* TIOCGWINSZ */
        int tmp = (int)sc3(LX_openat, LX_AT_FDCWD, "/tmp/lxtest.txt", 0);
        CHECKV(tmp >= 0, tmp);
        CHECKV(sc3(LX_ioctl, tmp, 0x5401, &tio) == -25, 0);    /* a file is not a terminal */
        sc1(LX_close, tmp);
        /* And a terminal opened by name, not inherited as a handle: the
         * two ABIs resolve a handle to a terminal through one function,
         * so this answers exactly as handle 1 did. */
        int con = (int)sc3(LX_openat, LX_AT_FDCWD, "/dev/console", 0);
        CHECKV(con >= 0, con);
        CHECKV(sc3(LX_ioctl, con, 0x5401, &tio) == 0, 0);
        sc1(LX_close, con);
    }
#ifdef LX_access
    CHECKV(sc2(LX_access, "/tmp/lxtest.txt", 0) == 0, 0);
#endif
    CHECKV(sc3(LX_faccessat, LX_AT_FDCWD, "/tmp/lxtest.txt", 0) == 0, 0);
    CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxdir", 0755) == 0, 0);
#ifdef LX_rename
    CHECKV(sc2(LX_rename, "/tmp/lxtest.txt", "/tmp/lxdir/moved") == 0, 0);
#else
    CHECKV(sc4(LX_renameat, LX_AT_FDCWD, "/tmp/lxtest.txt", LX_AT_FDCWD, "/tmp/lxdir/moved") == 0, 0);
#endif
    /* getdents64 on the directory: ".", "..", "moved" */
    long dfd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxdir", LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECKV(dfd >= 3, dfd);
    static char dents[1024];
    long n = sc3(LX_getdents64, dfd, dents, sizeof(dents));
    CHECKV(n > 0, n);
    int seen = 0;
    for (long off = 0; off < n;) {
        struct lx_dirent64 *d = (struct lx_dirent64 *)(dents + off);
        if (streq(d->d_name, "moved") && d->d_type == LX_DT_REG)
            seen |= 1;
        if (streq(d->d_name, "."))
            seen |= 2;
        if (streq(d->d_name, ".."))
            seen |= 4;
        CHECKV(d->d_reclen >= 24 && (d->d_reclen & 7) == 0, d->d_reclen);
        off += d->d_reclen;
    }
    CHECKV(seen == 7, seen);
    CHECKV(sc3(LX_getdents64, dfd, dents, sizeof(dents)) == 0, 0);
    /*
     * A directory descriptor names a directory (P31,
     * docs/audit/next-subsystem-dirfd.md). Every *at call resolves a
     * relative path from `dfd`, and every effect is cross-checked by
     * ABSOLUTE path: an *at call that quietly resolved from the working
     * directory ("/") instead would still succeed, and only the absolute
     * check says which directory it acted in.
     */
    {
        static char sb[256], lb[64];
        long o = sc4(LX_openat, dfd, "moved", LX_O_RDONLY, 0);
        CHECKV(o >= 3, o);
        if (o >= 0)
            sc1(LX_close, o);
        CHECKV(sc4(LX_newfstatat, dfd, "moved", sb, 0) == 0, 0);
        CHECKV(sc3(LX_faccessat, dfd, "moved", 0) == 0, 0);
        CHECKV(sc3(LX_mkdirat, dfd, "sub", 0755) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/sub", sb, 0) == 0, 0);
        CHECKV(sc3(LX_symlinkat, "moved", dfd, "lnk") == 0, 0);
        long rl = sc4(LX_readlinkat, dfd, "lnk", lb, sizeof(lb));
        CHECKV(rl == 5 && lb[0] == 'm' && lb[4] == 'd', rl);
        CHECKV(sc4(LX_readlinkat, LX_AT_FDCWD, "/tmp/lxdir/lnk", lb, sizeof(lb)) == 5, 0);
        CHECKV(sc4(LX_readlinkat, dfd, "absent", lb, sizeof(lb)) == -2, 0);   /* ENOENT, not ENOSYS */
        CHECKV(sc4(LX_mknodat, dfd, "fifo", LX_S_IFIFO | 0644, 0) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/fifo", sb, 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, dfd, "fifo", 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, dfd, "lnk", 0) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/lnk", sb, LX_AT_SYMLINK_NOFOLLOW) == -2, 0);
        /* renameat across two descriptors: moved -> sub/m2 -> back */
        long dfd2 = sc4(LX_openat, dfd, "sub", LX_O_RDONLY | LX_O_DIRECTORY, 0);
        CHECKV(dfd2 >= 3, dfd2);
        CHECKV(sc4(LX_renameat, dfd, "moved", dfd2, "m2") == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/sub/m2", sb, 0) == 0, 0);
        CHECKV(sc4(LX_renameat, dfd2, "m2", dfd, "moved") == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/moved", sb, 0) == 0, 0);
        if (dfd2 >= 0)
            sc1(LX_close, dfd2);
        CHECKV(sc3(LX_unlinkat, dfd, "sub", LX_AT_REMOVEDIR) == 0, 0);
        CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, "/tmp/lxdir/sub", sb, 0) == -2, 0);
        /* Refusals: a regular file is not a directory, a closed one is nothing. */
        long rf = sc4(LX_openat, dfd, "moved", LX_O_RDONLY, 0);
        CHECKV(sc4(LX_openat, rf, "x", LX_O_RDONLY, 0) == -20, 0);             /* ENOTDIR */
        sc1(LX_close, rf);
        CHECKV(sc4(LX_openat, rf, "x", LX_O_RDONLY, 0) == -9, 0);              /* EBADF */
        /* fchdir: the name comes with the directory, and the next relative
         * chdir normalises against it. */
        CHECKV(sc1(LX_fchdir, dfd) == 0, 0);
        static char cw[64];
        long gl = sc2(LX_getcwd, cw, sizeof(cw));
        CHECKV(gl == 11 && streq(cw, "/tmp/lxdir"), gl);
        long rel = sc4(LX_openat, LX_AT_FDCWD, "moved", LX_O_RDONLY, 0);
        CHECKV(rel >= 3, rel);
        if (rel >= 0)
            sc1(LX_close, rel);
        CHECKV(sc1(LX_chdir, "..") == 0, 0);
        CHECKV(sc2(LX_getcwd, cw, sizeof(cw)) == 5 && streq(cw, "/tmp"), 0);
        CHECKV(sc1(LX_chdir, "/") == 0, 0);
        long rf2 = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxdir/moved", LX_O_RDONLY, 0);
        CHECKV(sc1(LX_fchdir, rf2) == -20, 0);                                  /* not a directory */
        sc1(LX_close, rf2);
        /* A directory reached through a symbolic link: its name is the one
         * the walk took (P32), so fchdir publishes the directory's own
         * path, not the link's spelling. The dirfd unit refused this
         * (-ENOENT, no coherent name); the cwd-name unit gave it one. */
        CHECKV(sc3(LX_symlinkat, "/tmp/lxdir", LX_AT_FDCWD, "/tmp/lxdlink") == 0, 0);
        long dl = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxdlink", LX_O_RDONLY | LX_O_DIRECTORY, 0);
        CHECKV(dl >= 3, dl);
        CHECKV(sc4(LX_newfstatat, dl, "moved", sb, 0) == 0, 0);
        CHECKV(sc1(LX_fchdir, dl) == 0, 0);
        CHECKV(sc2(LX_getcwd, cw, sizeof(cw)) == 11 && streq(cw, "/tmp/lxdir"), 0);   /* the directory, not the link */
        CHECKV(sc1(LX_chdir, "/") == 0, 0);
        if (dl >= 0)
            sc1(LX_close, dl);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxdlink", 0) == 0, 0);
        /* The same through a relative link: an absolute target restarts
         * the name at `/`, which would hide a link's spelling left in it;
         * a relative one continues from the name as it stands. */
        CHECKV(sc3(LX_symlinkat, "lxdir", LX_AT_FDCWD, "/tmp/lxdrel") == 0, 0);
        long dr = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxdrel", LX_O_RDONLY | LX_O_DIRECTORY, 0);
        CHECKV(dr >= 3, dr);
        CHECKV(sc1(LX_fchdir, dr) == 0, 0);
        CHECKV(sc2(LX_getcwd, cw, sizeof(cw)) == 11 && streq(cw, "/tmp/lxdir"), 0);
        CHECKV(sc1(LX_chdir, "/") == 0, 0);
        if (dr >= 0)
            sc1(LX_close, dr);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxdrel", 0) == 0, 0);
        /* `..` after a link: /tmp/lxdeep -> /tmp/lxdir/deep, so opening
         * "/tmp/lxdeep/.." reaches /tmp/lxdir, and that is its name; a
         * lexical normalisation said "/tmp", a different directory. */
        CHECKV(sc3(LX_mkdirat, dfd, "deep", 0755) == 0, 0);
        CHECKV(sc3(LX_symlinkat, "/tmp/lxdir/deep", LX_AT_FDCWD, "/tmp/lxdeep") == 0, 0);
        long dd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxdeep/..", LX_O_RDONLY | LX_O_DIRECTORY, 0);
        CHECKV(dd >= 3, dd);
        CHECKV(sc4(LX_newfstatat, dd, "moved", sb, 0) == 0, 0);             /* it IS /tmp/lxdir */
        CHECKV(sc1(LX_fchdir, dd) == 0, 0);
        CHECKV(sc2(LX_getcwd, cw, sizeof(cw)) == 11 && streq(cw, "/tmp/lxdir"), 0);   /* not "/tmp" */
        CHECKV(sc1(LX_chdir, "/") == 0, 0);
        if (dd >= 0)
            sc1(LX_close, dd);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxdeep", 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, dfd, "deep", LX_AT_REMOVEDIR) == 0, 0);
    }
    CHECKV(sc1(LX_close, dfd) == 0, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxdir/moved", 0) == 0, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxdir", LX_AT_REMOVEDIR) == 0, 0);

    /* --- named pipes (the named-pipes unit): mknodat makes a FIFO; the open rules; bytes; fstat; O_NONBLOCK by fcntl --- */
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxfifo", LX_S_IFIFO | 0644, 0) == 0, 0);
    fifo_poll_tests("/tmp/lxfifo");
    device_node_tests();
    attribute_tests();
    CHECKV(sc4(LX_mknodat, LX_AT_FDCWD, "/tmp/lxsockn", LX_S_IFSOCK | 0644, 0) == -22, 0);   /* EINVAL: bind makes those */
#ifdef LX_mknod
    CHECKV(sc3(LX_mknod, "/tmp/lxfifo", LX_S_IFIFO | 0644, 0) == -17, 0);   /* the legacy form, x86-64: EEXIST */
#endif
    CHECKV(sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxfifo", LX_O_WRONLY | LX_O_NONBLOCK, 0) == -6, 0);   /* ENXIO: no reader */
    long fr = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxfifo", LX_O_RDONLY | LX_O_NONBLOCK, 0);
    CHECKV(fr >= 3, fr);
    long fw = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxfifo", LX_O_WRONLY | LX_O_NONBLOCK, 0);
    CHECKV(fw >= 3, fw);
    char fbuf[16];
    CHECKV(sc3(LX_read, fr, fbuf, 4) == -11, 0);   /* EAGAIN: empty, a writer present */
    CHECKV(sc3(LX_write, fw, "fifo", 4) == 4, 0);
    CHECKV(sc3(LX_read, fr, fbuf, 16) == 4 && memeq(fbuf, "fifo", 4), 0);
    CHECKV(sc2(LX_fstat, fr, &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFIFO, st.st_mode);
    CHECKV(sc3(LX_fcntl, fr, LX_F_GETFL, 0) & LX_O_NONBLOCK, 0);
    CHECKV(sc3(LX_fcntl, fr, LX_F_SETFL, 0) == 0 && !(sc3(LX_fcntl, fr, LX_F_GETFL, 0) & LX_O_NONBLOCK), 0);
    CHECKV(sc3(LX_fcntl, fr, LX_F_SETFL, LX_O_NONBLOCK) == 0 && sc3(LX_read, fr, fbuf, 4) == -11, 0);
    sc1(LX_close, fw);
    CHECKV(sc3(LX_read, fr, fbuf, 4) == 0, 0);   /* the last writer closed: end of file */
    sc1(LX_close, fr);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxfifo", 0) == 0, 0);
    CHECKV(sc1(LX_chdir, "/tmp") == 0, 0);
    CHECKV(sc2(LX_getcwd, buf, sizeof(buf)) == 5 && streq(buf, "/tmp"), 0);   /* length includes the NUL */
    /* The name chdir publishes is the path the walk took (P32,
     * docs/audit/next-subsystem-cwd-name.md): through a link it is the
     * directory's own path, and `..` after it is that directory's parent.
     * A lexical name said /tmp/lxcnl, then /tmp -- while the process
     * stood in /tmp/lxcn. Each name is checked against where the process
     * is, by inode. */
    {
        static struct lx_stat here, named;
        static char cn[64];
        CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxcn", 0755) == 0, 0);
        CHECKV(sc3(LX_mkdirat, LX_AT_FDCWD, "/tmp/lxcn/deep", 0755) == 0, 0);
        CHECKV(sc3(LX_symlinkat, "/tmp/lxcn/deep", LX_AT_FDCWD, "/tmp/lxcnl") == 0, 0);   /* absolute target */
        CHECKV(sc3(LX_symlinkat, "lxcn/deep", LX_AT_FDCWD, "/tmp/lxcnr") == 0, 0);        /* relative target */
        static const struct {
            const char *to;
            const char *name;
        } steps[] = {
            { "/tmp/lxcnl", "/tmp/lxcn/deep" },   /* through an absolute link */
            { "..", "/tmp/lxcn" },                /* the directory's parent, not the link's */
            { "/tmp", "/tmp" },
            { "lxcnr", "/tmp/lxcn/deep" },        /* a relative link, from a relative chdir */
            { "/tmp/lxcnl/..", "/tmp/lxcn" },     /* `..` after a link in one path */
            { "deep/../../lxcnl", "/tmp/lxcn/deep" },
        };
        for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            CHECKV(sc1(LX_chdir, steps[i].to) == 0, i);
            CHECKV(sc2(LX_getcwd, cn, sizeof(cn)) > 0 && streq(cn, steps[i].name), i);
            CHECKV(sc4(LX_newfstatat, LX_AT_FDCWD, ".", &here, 0) == 0 &&
                       sc4(LX_newfstatat, LX_AT_FDCWD, cn, &named, 0) == 0 && here.st_ino == named.st_ino,
                   i);
        }
        CHECKV(sc1(LX_chdir, "/") == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxcnr", 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxcnl", 0) == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxcn/deep", LX_AT_REMOVEDIR) == 0, 0);
        CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxcn", LX_AT_REMOVEDIR) == 0, 0);
    }
    CHECKV(sc1(LX_chdir, "/") == 0, 0);
    CHECKV(sc1(LX_umask, 022) == 022, 0);   /* sets what it reads: the umask is real since M3 */

    /* --- file-backed mmap (milestone 10): a private snapshot --- */
    long mfd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmap", LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC, 0644);
    CHECKV(mfd >= 3, mfd);
    static unsigned char pattern[6000];
    for (int i = 0; i < 6000; i++)
        pattern[i] = (unsigned char)(i * 7 + 3);
    CHECKV(sc3(LX_write, mfd, pattern, 6000) == 6000, 0);
    long fm = sc6(LX_mmap, 0, 8192, LX_PROT_READ, LX_MAP_PRIVATE, mfd, 0);
    CHECKV(fm > 0 && (fm & 0xfff) == 0, fm);
    if (fm > 0) {
        const unsigned char *fb = (const unsigned char *)fm;
        CHECK(memeq(fb, pattern, 6000));
        int tail_zero = 1;
        for (int i = 6000; i < 8192; i++)
            if (fb[i])
                tail_zero = 0;
        CHECK(tail_zero);                                                     /* past the end: zero */
        CHECKV(sc3(LX_write, 1, fm + 8192 - 8, 0) == 0, 0);
        CHECKV(sc2(LX_munmap, fm, 8192) == 0, 0);
    }
    long fm2 = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_PRIVATE, mfd, 4096);   /* offset one page */
    CHECKV(fm2 > 0, fm2);
    if (fm2 > 0) {
        unsigned char *fb = (unsigned char *)fm2;
        CHECK(memeq(fb, pattern + 4096, 6000 - 4096));
        fb[0] = 0xEE;                                                         /* private: the file is untouched */
        unsigned char one;
        CHECKV(sc4(LX_pread64, mfd, &one, 1, 4096) == 1 && one == pattern[4096], one);
        CHECKV(sc2(LX_munmap, fm2, 4096) == 0, 0);
    }
    /* MAP_SHARED|PROT_WRITE: the file's own pages (the file-regions unit;
     * this used to be -EOPNOTSUPP). A write through the mapping is in the
     * file at once, a write() is in the mapping at once: one frame. */
    long fsm = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, mfd, 0);
    CHECKV(fsm > 0, fsm);
    if (fsm > 0) {
        unsigned char *sb = (unsigned char *)fsm;
        CHECK(memeq(sb, pattern, 4096));
        sb[10] = 0xAB;
        unsigned char one = 0;
        CHECKV(sc4(LX_pread64, mfd, &one, 1, 10) == 1 && one == 0xAB, one);
        unsigned char wc = 0xCD;
        CHECKV(sc4(LX_pwrite64, mfd, &wc, 1, 20) == 1, 0);
        CHECKV(sb[20] == 0xCD, sb[20]);
        CHECKV(sc3(LX_msync, fsm, 4096, LX_MS_SYNC) == 0, 0);
        CHECKV(sc3(LX_msync, fsm, 4096, LX_MS_SYNC | LX_MS_ASYNC) == -22, 0);   /* one or the other */
        CHECKV(sc3(LX_msync, fsm, 4096, 8) == -22, 0);                          /* an undefined bit */
        CHECKV(sc2(LX_munmap, fsm, 4096) == 0, 0);
        CHECKV(sc4(LX_pwrite64, mfd, pattern + 10, 1, 10) == 1, 0);           /* the pattern back, for the checks below */
        CHECKV(sc4(LX_pwrite64, mfd, pattern + 20, 1, 20) == 1, 0);
    }
    long fm3 = sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_SHARED, mfd, 0);   /* read-only shared: coherent, not a snapshot */
    CHECKV(fm3 > 0 && memeq((const void *)fm3, pattern, 4096), fm3);
    if (fm3 > 0) {
        unsigned char wz = 0x5A;
        CHECKV(sc4(LX_pwrite64, mfd, &wz, 1, 30) == 1, 0);
        CHECKV(((const unsigned char *)fm3)[30] == 0x5A, 0);                  /* a later write() is seen */
        CHECKV(sc4(LX_pwrite64, mfd, pattern + 30, 1, 30) == 1, 0);
        sc2(LX_munmap, fm3, 4096);
    }
    /* The mapping type: none, or a value past MAP_SHARED_VALIDATE, is
     * EINVAL, anonymous or not; 3 (SHARED_VALIDATE) is shared. */
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_ANONYMOUS, -1, 0) == -22, 0);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ, 0, mfd, 0) == -22, 0);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ, 4, mfd, 0) == -22, 0);
    long sv = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED | LX_MAP_PRIVATE, mfd, 0);
    CHECKV(sv > 0, sv);
    if (sv > 0) {
        ((unsigned char *)sv)[40] = 0x77;
        unsigned char got = 0;
        CHECKV(sc4(LX_pread64, mfd, &got, 1, 40) == 1 && got == 0x77, got);   /* shared, as VALIDATE means */
        CHECKV(sc4(LX_pwrite64, mfd, pattern + 40, 1, 40) == 1, 0);
        sc2(LX_munmap, sv, 4096);
    }
    /* The futex flag on a shared page (the shared-futex unit): with
     * FUTEX_PRIVATE_FLAG the key is this process's, without it the key is
     * the file's -- the flag used to be masked out. A waiter with the flag
     * is not woken by a wake without it and is by one with it; the reverse
     * pair for a waiter without. The sleeper count through a self
     * CMP_REQUEUE says when each is asleep. */
    long fsm2 = sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, mfd, 0);
    CHECKV(fsm2 > 0, fsm2);
    if (fsm2 > 0) {
        g_flag_word = (volatile unsigned *)(fsm2 + 256);
        *g_flag_word = 0;
        for (int with_flag = 1; with_flag >= 0; with_flag--) {
            unsigned f = with_flag ? LX_FUTEX_PRIVATE_FLAG : 0, other = with_flag ? 0 : LX_FUTEX_PRIVATE_FLAG;
            int32_t ptid = 0;
            g_tidword[2] = 1;
            g_flag_rc[with_flag] = 99;
            long ct = lx_clone(t_flag_waiter, g_stacks[2] + sizeof(g_stacks[2]), (void *)(uintptr_t)with_flag,
                               THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb);
            CHECKV(ct > 0, ct);
            long asleep = 0;
            for (int i = 0; i < 4000 && asleep != 1; i++) {
                asleep = sc6(LX_futex, g_flag_word, LX_FUTEX_CMP_REQUEUE | f, 0, 1000, g_flag_word, 0);
                if (asleep != 1)
                    sc0(LX_sched_yield);
            }
            CHECKV(asleep == 1, asleep);
            CHECKV(sc6(LX_futex, g_flag_word, LX_FUTEX_WAKE | other, 1, 0, 0, 0) == 0, with_flag);   /* the other key */
            CHECKV(sc6(LX_futex, g_flag_word, LX_FUTEX_WAKE | f, 1, 0, 0, 0) == 1, with_flag);       /* its own */
            CHECKV(lx_join(&g_tidword[2]) == 0, with_flag);
            CHECKV(g_flag_rc[with_flag] == 0, g_flag_rc[with_flag]);
        }
        sc2(LX_munmap, fsm2, 4096);
    }
    /* A shared writable mapping of a file opened read-only: EACCES. */
    long rofd = sc4(LX_openat, LX_AT_FDCWD, "/tmp/lxmap", LX_O_RDONLY, 0);
    CHECKV(rofd >= 3, rofd);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, LX_MAP_SHARED, rofd, 0) == -13, 0);
    long ros = sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_SHARED, rofd, 0);
    CHECKV(ros > 0, ros);
    if (ros > 0) {
        CHECKV(sc3(LX_mprotect, ros, 4096, LX_PROT_READ | LX_PROT_WRITE) == -13, 0);   /* maxprot */
        sc2(LX_munmap, ros, 4096);
    }
    CHECKV(sc1(LX_close, rofd) == 0, 0);
    CHECKV(sc6(LX_mmap, 0, 4096, LX_PROT_READ, LX_MAP_PRIVATE, mfd, 100) == -22, 0);               /* unaligned offset */
    CHECKV(sc1(LX_close, mfd) == 0, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lxmap", 0) == 0, 0);

    /* --- pipes, dup, fcntl --- */
    int32_t p[2];
    CHECKV(sc2(LX_pipe2, p, LX_O_CLOEXEC) == 0, 0);
    CHECKV(sc3(LX_write, p[1], "xyz", 3) == 3, 0);
    CHECKV(sc3(LX_read, p[0], buf, 8) == 3 && memeq(buf, "xyz", 3), 0);
    long d = sc1(LX_dup, p[1]);
    CHECKV(d >= 3 && d != p[1], d);
    CHECKV(sc3(LX_dup3, p[0], 40, 0) == 40, 0);
    CHECKV(sc3(LX_dup3, p[0], p[0], 0) == -22, 0);
    CHECKV(sc3(LX_fcntl, p[1], LX_F_GETFL, 0) == LX_O_WRONLY, 0);
    CHECKV(sc3(LX_fcntl, p[0], LX_F_DUPFD, 50) >= 50, 0);
    CHECKV(sc1(LX_close, p[1]) == 0 && sc1(LX_close, d) == 0, 0);
    CHECKV(sc3(LX_read, 40, buf, 8) == 0, 0);                  /* every writer closed: EOF */
    CHECKV(sc2(LX_fstat, 40, &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFIFO, 0);
    sc1(LX_close, 40);
    sc1(LX_close, p[0]);

    /* --- non-blocking pipes: pipe2(O_NONBLOCK), fcntl(F_SETFL) --- */
    CHECKV(sc2(LX_pipe2, p, LX_O_NONBLOCK) == 0, 0);
    CHECKV(sc3(LX_read, p[0], buf, 8) == -11, 0);                              /* EAGAIN: empty, writer alive */
    CHECKV(sc3(LX_fcntl, p[0], LX_F_GETFL, 0) == (LX_O_RDONLY | LX_O_NONBLOCK), 0);
    CHECKV(sc3(LX_fcntl, p[0], LX_F_SETFL, 0) == 0, 0);                        /* clear it */
    CHECKV(sc3(LX_fcntl, p[0], LX_F_GETFL, 0) == LX_O_RDONLY, 0);
    CHECKV(sc3(LX_fcntl, p[1], LX_F_SETFL, LX_O_NONBLOCK) == 0, 0);
    static char page[4096];
    long filled = 0;
    for (int i = 0; i < 64; i++) {
        long wn = sc3(LX_write, p[1], page, sizeof(page));
        if (wn < 0) {
            CHECKV(wn == -11, wn);   /* EAGAIN once the ring is full */
            break;
        }
        filled += wn;
    }
    CHECKV(filled == 16384, filled);                                           /* the ring, then EAGAIN */
    CHECKV(sc3(LX_read, p[0], buf, 8) == 8, 0);
    sc1(LX_close, p[0]);
    sc1(LX_close, p[1]);

    /* --- signals (milestone 10): handlers, masks, siginfo, the alternate
     * stack, faults, the FPU image; wait, kill --- */
    struct lx_sigaction act = { .handler = 0x400000, .flags = LX_SA_RESTORER, .restorer = 0x400000 }, old;
    CHECKV(sc4(LX_rt_sigaction, 2, &act, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigaction, 2, 0, &old, 8) == 0 && old.handler == 0x400000, 0);
    CHECKV(sc4(LX_rt_sigaction, 9, &act, 0, 8) == -22, 0);    /* SIGKILL */
    CHECKV(sc4(LX_rt_sigaction, 0, &act, 0, 8) == -22 && sc4(LX_rt_sigaction, 64, &act, 0, 8) == -22, 0);
    CHECKV(sc4(LX_rt_sigaction, 2, &act, 0, 4) == -22, 0);    /* sigsetsize */
    uint64_t set = 1ull << 1, oset = 0;
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &set, &oset, 8) == 0 && oset == 0, 0);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && oset == set, 0);
    int32_t status;
    CHECKV(sc4(LX_wait4, -1, &status, 0, 0) == -10, 0);       /* ECHILD: no children */
    CHECKV(sc2(LX_kill, 999999, 15) == -3, 0);                 /* ESRCH */
    CHECKV(sc2(LX_kill, pid, 0) == 0, 0);                       /* existence probe */
    CHECKV(sc2(LX_kill, pid, 65) == -22, 0);
    CHECKV(sc2(LX_kill, pid, 17) == 0, 0);                      /* SIGCHLD: the default ignores it */
    fork_tests(pid);
    inspect_tests(pid);
    ownership_tests();
    power_clock_tests();
    mount_tests();
    exec_tests(pid);
    auxv_tests(argc, argv);
    busybox_needs(pid);
    stop_sleep_tests();
    CHECKV(sc0(LX_sched_yield) == 0, 0);

    /* A handler through kill: siginfo names the sender, the signal is
     * blocked while it runs, the mask is back afterwards. */
    sig_install(10, 0);
    g_sig.count = 0;
    CHECKV(sc2(LX_kill, pid, 10) == 0, 0);
    CHECKV(g_sig.count == 1 && g_sig.sig == 10 && g_sig.code == LX_SI_USER && g_sig.pid == pid, g_sig.code);
    CHECKV((g_sig.blocked & (1ull << 9)) != 0 && (g_sig.blocked & (1ull << 1)) != 0, g_sig.blocked);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && oset == set, oset);
    CHECKV(g_sig.fpstate_ok, 0);
    CHECKV(g_sig.ss_flags == LX_SS_DISABLE && g_sig.ss_now == LX_SS_DISABLE, g_sig.ss_flags);   /* no alternate stack */
    /* tgkill: SI_TKILL. */
    sig_install(12, 0);
    CHECKV(sc3(LX_tgkill, pid, pid, 12) == 0, 0);
    CHECKV(g_sig.count == 2 && g_sig.sig == 12 && g_sig.code == LX_SI_TKILL, g_sig.code);
    CHECKV(sc3(LX_tgkill, pid, 424242, 12) == -3, 0);          /* no such thread */
    CHECKV(sc2(LX_tkill, pid, 0) == 0, 0);
    /* Blocked: pending, not delivered; delivered by the unblock. */
    uint64_t usr1 = 1ull << 9, pend = 0;
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &usr1, 0, 8) == 0, 0);
    CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == 2, g_sig.count);
    CHECKV(sc2(LX_rt_sigpending, &pend, 8) == 0 && (pend & usr1) != 0, pend);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_UNBLOCK, &usr1, 0, 8) == 0, 0);
    CHECKV(g_sig.count == 3 && g_sig.sig == 10, g_sig.count);
    CHECKV(sc2(LX_rt_sigpending, &pend, 8) == 0 && (pend & usr1) == 0, pend);
    /* rt_sigsuspend: the temporary mask lets the pending signal in, the
     * handler runs, the call is EINTR, the old mask is back. */
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &usr1, 0, 8) == 0, 0);
    CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == 3, g_sig.count);
    uint64_t during = 1ull << 1;
    CHECKV(sc2(LX_rt_sigsuspend, &during, 8) == -4, 0);
    CHECKV(g_sig.count == 4 && (g_sig.blocked & usr1) != 0, g_sig.count);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && oset == (set | usr1), oset);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_UNBLOCK, &usr1, 0, 8) == 0, 0);
    /* SA_RESETHAND: one shot. */
    sig_install(10, LX_SA_RESETHAND);
    CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == 5, g_sig.count);
    CHECKV(sc4(LX_rt_sigaction, 10, 0, &old, 8) == 0 && old.handler == 0, old.handler);
    /* The alternate stack. */
    static char altstk[16384];
    struct lx_stack_t ss = { .ss_sp = (uint64_t)(uintptr_t)altstk, .ss_size = sizeof(altstk) }, oss;
    CHECKV(sc2(LX_sigaltstack, &ss, 0) == 0, 0);
    struct lx_stack_t tiny = { .ss_sp = (uint64_t)(uintptr_t)altstk, .ss_size = 100 };
    CHECKV(sc2(LX_sigaltstack, &tiny, 0) == -12, 0);          /* ENOMEM: below MINSIGSTKSZ */
    sig_install(10, LX_SA_ONSTACK);
    CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == 6, g_sig.count);
    CHECKV(g_sig.sp >= (unsigned long)(uintptr_t)altstk && g_sig.sp < (unsigned long)(uintptr_t)altstk + sizeof(altstk), g_sig.sp);
    CHECKV(g_sig.ss_flags == 0 && g_sig.ss_now == LX_SS_ONSTACK, g_sig.ss_now);   /* interrupted off it, running on it */
    CHECKV(sc2(LX_sigaltstack, 0, &oss) == 0 && oss.ss_flags == 0 && oss.ss_size == sizeof(altstk), oss.ss_flags);
    struct lx_stack_t dis = { .ss_flags = LX_SS_DISABLE };
    CHECKV(sc2(LX_sigaltstack, &dis, &oss) == 0 && oss.ss_sp == (uint64_t)(uintptr_t)altstk, 0);
    CHECKV(sc2(LX_sigaltstack, 0, &oss) == 0 && oss.ss_flags == LX_SS_DISABLE, oss.ss_flags);
    /* Faults: SEGV_MAPERR on an unmapped page; the handler steps over the
     * store. Then the trampoline (SEC-4): no executable page at a fixed
     * address. x86-64 has no trampoline at all (a frame needs SA_RESTORER,
     * as on Linux), so the old fixed page is unmapped. AArch64's -- the
     * return of a handler installed without SA_RESTORER, which is where a
     * Linux arm64 process's vDSO sigreturn would be -- is at a random page,
     * read-only and executable, holding the sigreturn call. */
    sig_install(11, 0);
    sig_fault_store(0x7000);
    CHECKV(g_sig.count == 7 && g_sig.sig == 11 && g_sig.code == LX_SEGV_MAPERR && g_sig.addr == 0x7000, g_sig.code);
#if defined(__x86_64__)
    sig_fault_store(LX_SIGTRAMP);
    CHECKV(g_sig.count == 8 && g_sig.code == LX_SEGV_MAPERR && g_sig.addr == LX_SIGTRAMP, g_sig.code);
#else
    static const unsigned char tramp[] = { 0x68, 0x11, 0x80, 0xd2, 0x01, 0x00, 0x00, 0xd4 };   /* mov x8,#139; svc #0 */
    struct lx_sigaction tra = { .handler = (uint64_t)(uintptr_t)tramp_ret_handler };   /* no SA_RESTORER */
    CHECKV(sc4(LX_rt_sigaction, 12, &tra, 0, 8) == 0, 0);
    g_tramp_ret = 0;
    CHECKV(sc2(LX_kill, pid, 12) == 0 && g_tramp_ret != 0, g_tramp_ret);   /* ran, and returned through it */
    unsigned long tpage = g_tramp_ret & ~0xFFFul;
    CHECKV(tpage != LX_SIGTRAMP, tpage);
    CHECK(memeq((const void *)(uintptr_t)g_tramp_ret, tramp, sizeof(tramp)));
    sig_fault_store(tpage);
    CHECKV(g_sig.count == 8 && g_sig.code == LX_SEGV_ACCERR && g_sig.addr == tpage, g_sig.code);
    struct lx_sigaction dfl12 = { .handler = 0 };
    CHECKV(sc4(LX_rt_sigaction, 12, &dfl12, 0, 8) == 0, 0);
#endif
    /* The vector registers survive a handler (the frame's FXSAVE image). */
    sig_install(10, 0);
#if defined(__x86_64__)
    CHECKV(sig_xmm_roundtrip(pid) == 0x0123456789abcdefull, 0);
#else
    CHECKV(sig_vreg_roundtrip(pid) == 0x0123456789abcdefull, 0);
#endif
    CHECKV(g_sig.count == 9, g_sig.count);
    /* Back to defaults for the rest. */
    struct lx_sigaction dfl = { 0 };
    CHECKV(sc4(LX_rt_sigaction, 10, &dfl, 0, 8) == 0 && sc4(LX_rt_sigaction, 11, &dfl, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigaction, 12, &dfl, 0, 8) == 0, 0);

    /* --- threads: clone(CLONE_THREAD), tid words, TLS, join through CHILD_CLEARTID --- */
    int32_t ptid = 0;
    long ctid = lx_clone(t_basic, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &g_tidword[0], g_tcb);
    CHECKV(ctid >= 0x10000 && ctid != pid && ptid == ctid, ctid);
    CHECKV(lx_join(&g_tidword[0]) == 0, g_tidword[0]);
    CHECKV(g_child_tid == ctid && g_child_fs_ok, g_child_tid);
    CHECK(tls_is(tcb));                                                   /* the parent's TLS untouched */
    CHECKV(sc0(LX_gettid) == pid, 0);
    /*
     * "Gone" is EVENTUAL, not immediate, and asserting it once was
     * wrong. The kernel wakes the joiner from `thread_clear_tid`,
     * which `process_thread_exit` calls immediately before
     * `thread_exit` -- deliberately, so a caller whose join returned
     * may create another thread at once (kernel/process/process.c).
     * Between that wake and `thread_exit` completing, the exiting
     * thread still resolves by tid, so `tgkill` can legitimately
     * return 0. Linux promises nothing stronger: "my join returned,
     * therefore that tid is unresolvable" was never true.
     *
     * The single-shot version failed twice on CI -- once on x86-64
     * and once on aarch64, both on commits that could not have
     * caused it -- and took eleven markers with it each time,
     * because `/etc/rc.linux` is `lxtest || exit 1`
     * (docs/testing/flakes.md). Wait for the condition the check
     * actually means instead of inferring it from the join.
     */
    long gone = 0;
    for (unsigned i = 0; i < 2000; i++) {
        gone = sc3(LX_tgkill, pid, ctid, 0);
        if (gone == -3)
            break;
        sc0(LX_sched_yield);   /* the exiting thread needs the CPU this loop is on */
    }
    CHECKV(gone == -3, gone);                                             /* gone */
    CHECKV(lx_clone(t_basic, g_stacks[0] + sizeof(g_stacks[0]), 0, LX_CLONE_VM | LX_CLONE_THREAD, 0, 0, 0) == -22, 0);   /* no SIGHAND: EINVAL */
    CHECKV(lx_clone(t_basic, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, 0, &g_tidword[0], g_tcb) == -14, 0);   /* PARENT_SETTID to NULL */
    CHECKV(sc6(LX_clone, THREAD_FLAGS | 0x2000, 0, 0, 0, 0, 0) == -22, 0); /* CLONE_PTRACE: EINVAL */
#if defined(__x86_64__)
    /* A thread pointer that is no address: the kernel loads it into the CPU, which stopped it (EPERM, as arch_prctl). */
    CHECKV(lx_clone(t_basic, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &g_tidword[0], (void *)(1ul << 63)) == -1, 0);
    long no_tp = sc6(LX_clone, LX_CLONE_EXIT_SIGCHLD | LX_CLONE_SETTLS, 0, 0, 0, 1ul << 63, 0);
    if (no_tp == 0)
        lx_exit(0);
    CHECK(no_tp == -1);
#endif
    /* A signal to one thread interrupts its read (EINTR); with SA_RESTART
     * the read restarts and completes with the data written afterwards. */
    CHECKV(sc2(LX_pipe2, g_pipe, 0) == 0, 0);
    struct lx_sigaction ta = { .handler = (uint64_t)(uintptr_t)thread_handler, .flags = LX_SA_SIGINFO | LX_SA_RESTORER,
                               .restorer = (uint64_t)(uintptr_t)lx_restorer };
    CHECKV(sc4(LX_rt_sigaction, 10, &ta, 0, 8) == 0, 0);
    g_read_rc[0] = g_read_rc[1] = 99;
    long tr0 = lx_clone(t_reader, g_stacks[1] + sizeof(g_stacks[1]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[1], g_tcb);
    CHECKV(tr0 > 0, tr0);
    nap_ms(30);
    CHECKV(sc3(LX_tgkill, pid, tr0, 10) == 0, 0);
    CHECKV(lx_join(&g_tidword[1]) == 0, 0);
    CHECKV(g_read_rc[0] == -4 && g_handler_tid == tr0, g_read_rc[0]);   /* EINTR, in that thread */
    ta.flags |= LX_SA_RESTART;
    CHECKV(sc4(LX_rt_sigaction, 10, &ta, 0, 8) == 0, 0);
    g_handler_tid = 0;
    long tr1 = lx_clone(t_reader, g_stacks[1] + sizeof(g_stacks[1]), (void *)1, THREAD_FLAGS, &ptid, &g_tidword[1], g_tcb);
    CHECKV(tr1 > 0, tr1);
    nap_ms(30);
    CHECKV(sc3(LX_tgkill, pid, tr1, 10) == 0, 0);
    nap_ms(30);
    CHECKV(g_read_rc[1] == 99 && g_handler_tid == tr1, g_read_rc[1]);   /* still reading, handler ran */
    CHECKV(sc3(LX_write, g_pipe[1], "abcd", 4) == 4, 0);
    CHECKV(lx_join(&g_tidword[1]) == 0, 0);
    CHECKV(g_read_rc[1] == 4, g_read_rc[1]);                              /* restarted, completed */
    sc1(LX_close, g_pipe[0]);
    sc1(LX_close, g_pipe[1]);
    /* Placement is one operation (M46): two threads mmap(NULL) at once and
     * none is told EEXIST, which Linux never answers and which a find then
     * a map under two holds of the space lock answered about half the
     * time (docs/audit/next-subsystem-mmap-place.md). */
    {
        long p0 = lx_clone(t_place, g_stacks[2] + sizeof(g_stacks[2]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb);
        long p1 = lx_clone(t_place, g_stacks[3] + sizeof(g_stacks[3]), (void *)1, THREAD_FLAGS, &ptid, &g_tidword[3], g_tcb);
        CHECKV(p0 > 0 && p1 > 0, p0 > 0 ? p1 : p0);
        if (p0 > 0)
            CHECKV(lx_join(&g_tidword[2]) == 0, 0);
        if (p1 > 0)
            CHECKV(lx_join(&g_tidword[3]) == 0, 0);
        long eexist = 0, other = 0;
        for (int t = 0; t < 2; t++)
            for (int i = 0; i < LX_PLACE_ROUNDS; i++) {
                long v = g_place[t][i];
                if (v == -17)
                    eexist++;
                else if (v < 0 && v > -4096)
                    other++;
                else
                    sc2(LX_munmap, v, 4096);
            }
        CHECKV(eexist == 0, eexist);
        CHECKV(other == 0, other);
    }
    /* Requeue: two waiters on A (WAIT_BITSET, absolute realtime deadline)
     * move to B; only a wake on B releases them. */
    g_wait_rc[0] = g_wait_rc[1] = 99;
    g_waiting = 0;
    long tw0 = lx_clone(t_waiter, g_stacks[2] + sizeof(g_stacks[2]), (void *)0, THREAD_FLAGS, &ptid, &g_tidword[2], g_tcb);
    long tw1 = lx_clone(t_waiter, g_stacks[3] + sizeof(g_stacks[3]), (void *)1, THREAD_FLAGS, &ptid, &g_tidword[3], g_tcb);
    CHECKV(tw0 > 0 && tw1 > 0 && tw0 != tw1, tw1);
    for (int i = 0; i < 200 && g_waiting < 2; i++)
        nap_ms(5);
    nap_ms(30);                                                           /* both parked in the kernel */
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_CMP_REQUEUE, 0, 2, &g_futex_b, 1) == -11, 0);   /* value mismatch */
    long rq = sc6(LX_futex, &g_futex_a, LX_FUTEX_CMP_REQUEUE, 0, 2, &g_futex_b, 0);
    CHECKV(rq == 2, rq);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAKE, 2, 0, 0, 0) == 0, 0);   /* nobody left on A */
    nap_ms(20);
    CHECKV(g_wait_rc[0] == 99 && g_wait_rc[1] == 99, g_wait_rc[0]);      /* still waiting, now on B */
    CHECKV(sc6(LX_futex, &g_futex_b, LX_FUTEX_WAKE_BITSET, 2, 0, 0, LX_FUTEX_BITSET_MATCH_ANY) == 2, 0);
    CHECKV(lx_join(&g_tidword[2]) == 0 && lx_join(&g_tidword[3]) == 0, 0);
    CHECKV(g_wait_rc[0] == 0 && g_wait_rc[1] == 0, g_wait_rc[1]);
    wake_op_tests();
    /* An absolute deadline already past: ETIMEDOUT at once. */
    struct lx_timespec past = { 1, 0 };
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAIT_BITSET | LX_FUTEX_CLOCK_REALTIME, 0, &past, 0, LX_FUTEX_BITSET_MATCH_ANY) == -110, 0);
    CHECKV(sc6(LX_futex, &g_futex_a, LX_FUTEX_WAIT_BITSET, 0, &past, 0, 0x1) == -38, 0);   /* a real bitset: ENOSYS */
    /* sched_getaffinity: the online CPUs, 8 bytes. */
    uint64_t cpus = 0;
    CHECKV(sc3(LX_sched_getaffinity, 0, 8, &cpus) == 8 && cpus != 0 && (cpus & 1), cpus);
    CHECKV(sc3(LX_sched_getaffinity, 0, 4, &cpus) == -22, 0);
    CHECKV(sc3(LX_sched_getaffinity, 999999, 8, &cpus) == -3, 0);
    CHECKV(sc3(LX_sched_setaffinity, 0, 8, &cpus) == 0, 0);                /* accepted, ignored */
    CHECKV(sc3(LX_sched_setaffinity, 0, 4, &cpus) == -22, 0);
    CHECKV(sc4(LX_rt_sigaction, 10, &dfl, 0, 8) == 0, 0);

    /* --- poll and ppoll (milestone 10) --- */
    CHECKV(sc2(LX_pipe2, g_pipe, 0) == 0, 0);
    struct lx_pollfd pf[3] = { { g_pipe[0], LX_POLLIN, 0 }, { g_pipe[1], LX_POLLOUT, 0 }, { 77, LX_POLLIN, 0 } };
    CHECKV(lx_poll_ms(pf, 2, 0) == 1 && pf[0].revents == 0 && pf[1].revents == LX_POLLOUT, pf[1].revents);
    CHECKV(lx_poll_ms(pf, 3, 0) == 2 && pf[2].revents == LX_POLLNVAL, pf[2].revents);   /* a bad fd: POLLNVAL, at once */
    pf[2].fd = -1;
    CHECKV(lx_poll_ms(pf, 3, 0) == 1 && pf[2].revents == 0, pf[2].revents);              /* negative: ignored */
    struct lx_timespec pt0, pt1;
    sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &pt0);
    CHECKV(lx_poll_ms(pf, 1, 20) == 0, 0);                                                /* 20 ms, nothing */
    sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &pt1);
    long pdt = (pt1.tv_sec - pt0.tv_sec) * 1000000000L + (pt1.tv_nsec - pt0.tv_nsec);
    CHECKV(pdt >= 15000000 && pdt < 1000000000, pdt);
    long tlw = lx_clone(t_late_writer, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &g_tidword[0], g_tcb);
    CHECKV(tlw > 0, tlw);
    CHECKV(lx_poll_ms(pf, 1, -1) == 1 && pf[0].revents == LX_POLLIN, pf[0].revents);    /* woken by the write */
    CHECKV(lx_join(&g_tidword[0]) == 0, 0);
    char pc;
    CHECKV(sc3(LX_read, g_pipe[0], &pc, 1) == 1 && pc == 'z', pc);
    struct lx_timespec pzero = { 0, 0 };
    CHECKV(sc4(LX_ppoll, pf, 1, &pzero, 0) == 0, 0);
    CHECKV(lx_poll_ms(pf, 2000, 0) == -22, 0);                                            /* more than RLIMIT_NOFILE */
    /* ppoll with a mask: the pending, unblocked-for-the-wait SIGUSR1 runs
     * its handler, the call is EINTR, the old mask is back. */
    sig_install(10, 0);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &usr1, 0, 8) == 0, 0);
    int before = g_sig.count;
    CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == before, g_sig.count);
    uint64_t none = 0;
    CHECKV(sc6(LX_ppoll, pf, 1, 0, &none, 8, 0) == -4, 0);
    CHECKV(g_sig.count == before + 1, g_sig.count);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && (oset & usr1) != 0, oset);
    /* And when no signal ends the wait: the old mask is back at the return, not at some later signal's, whose frame
     * would record it (OpenSSH's sshd then blocked SIGTERM for good, and `svc stop sshd` left it running). */
    CHECKV(sc6(LX_ppoll, pf, 1, &pzero, &none, 8, 0) == 0, 0);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && (oset & usr1) != 0, oset);
    CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_UNBLOCK, &usr1, 0, 8) == 0, 0);
    CHECKV(sc4(LX_rt_sigaction, 10, &dfl, 0, 8) == 0, 0);
    CHECKV(sc1(LX_close, g_pipe[1]) == 0, 0);
    CHECKV(lx_poll_ms(pf, 1, 0) == 1 && (pf[0].revents & LX_POLLHUP) && (pf[0].revents & LX_POLLIN), pf[0].revents);   /* writer gone */
    sc1(LX_close, g_pipe[0]);

    /* --- select and pselect6 (the device-readiness unit): fd_sets over io_poll --- */
    {
        CHECKV(sc2(LX_pipe2, g_pipe, 0) == 0, 0);
        uint64_t rset[16], wset[16], xset[16];
        /* the write end ready, the read end not, with a zero timeout */
        lx_fdzero(rset); lx_fdzero(wset); lx_fdzero(xset);
        lx_fdset(rset, g_pipe[0]); lx_fdset(wset, g_pipe[1]); lx_fdset(xset, g_pipe[0]);
        struct lx_timespec szero = { 0, 0 };
        long sn = sc6(LX_pselect6, g_pipe[1] + 1, rset, wset, xset, &szero, 0);
        CHECKV(sn == 1 && !lx_fdisset(rset, g_pipe[0]) && lx_fdisset(wset, g_pipe[1]) && !lx_fdisset(xset, g_pipe[0]), sn);
        CHECKV(sc6(LX_pselect6, 1025, rset, 0, 0, &szero, 0) == -22, 0);           /* nfds > FD_SETSIZE */
        /* the fault paths: an unreadable set, an unwritable one, an unreadable
         * sigmask pair, a sigmask of the wrong size */
        CHECKV(sc6(LX_pselect6, 8, 1, 0, 0, &szero, 0) == -14, 0);
        CHECKV(sc6(LX_pselect6, 8, 0, 0, 0, &szero, 1) == -14, 0);
        {
            struct { uint64_t ss; uint64_t ss_len; } sbadlen = { (uint64_t)(uintptr_t)&szero, 4 };
            CHECKV(sc6(LX_pselect6, g_pipe[1] + 1, 0, wset, 0, &szero, &sbadlen) == -22, 0);
            struct { uint64_t ss; uint64_t ss_len; } sbadptr = { 1, 8 };
            CHECKV(sc6(LX_pselect6, g_pipe[1] + 1, 0, wset, 0, &szero, &sbadptr) == -14, 0);
        }
        lx_fdzero(rset); lx_fdset(rset, 60);                                        /* a closed fd's bit */
        CHECKV(sc6(LX_pselect6, 61, rset, 0, 0, &szero, 0) == -9, 0);               /* EBADF */
        CHECKV(sc6(LX_pselect6, 5, rset, 0, 0, &szero, 0) == 0, 0);                 /* the same bit above nfds: not looked at */
        /* an error condition is not an exceptional one: a pipe's write end
         * with its reader gone is WRITABLE|ERROR, and select's except set
         * (POLLPRI) never carries it */
        {
            int ep[2];
            CHECKV(sc2(LX_pipe2, ep, 0) == 0, 0);
            sc1(LX_close, ep[0]);
            lx_fdzero(xset); lx_fdset(xset, ep[1]);
            CHECKV(sc6(LX_pselect6, ep[1] + 1, 0, 0, xset, &szero, 0) == 0 && !lx_fdisset(xset, ep[1]), 0);
            /* and an except-only fd with an error condition does not end the
             * wait early: a 20 ms timeout still takes at least 15 ms */
            struct lx_timespec x20 = { 0, 20000000 }, xt0, xt1;
            lx_fdzero(xset); lx_fdset(xset, ep[1]);
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &xt0);
            CHECKV(sc6(LX_pselect6, ep[1] + 1, 0, 0, xset, &x20, 0) == 0, 0);
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &xt1);
            long xdt = (xt1.tv_sec - xt0.tv_sec) * 1000000000L + (xt1.tv_nsec - xt0.tv_nsec);
            CHECKV(xdt >= 15000000 && xdt < 1000000000, xdt);
            lx_fdzero(wset); lx_fdset(wset, ep[1]);
            CHECKV(sc6(LX_pselect6, ep[1] + 1, 0, wset, 0, &szero, 0) == 1 && lx_fdisset(wset, ep[1]), 0);   /* writable (POLLERR is in the writable set) */
            sc1(LX_close, ep[1]);
        }
        /* a 20 ms timeout with nothing ready returns 0 after at least 15 ms */
        lx_fdzero(rset); lx_fdset(rset, g_pipe[0]);
        struct lx_timespec s20 = { 0, 20000000 }, st0, st1;
        sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &st0);
        CHECKV(sc6(LX_pselect6, g_pipe[0] + 1, rset, 0, 0, &s20, 0) == 0, 0);
        sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &st1);
        long sdt = (st1.tv_sec - st0.tv_sec) * 1000000000L + (st1.tv_nsec - st0.tv_nsec);
        CHECKV(sdt >= 15000000 && sdt < 1000000000, sdt);
        /* a byte written: readable */
        CHECKV(sc3(LX_write, g_pipe[1], "s", 1) == 1, 0);
        lx_fdzero(rset); lx_fdset(rset, g_pipe[0]);
        CHECKV(sc6(LX_pselect6, g_pipe[0] + 1, rset, 0, 0, 0, 0) == 1 && lx_fdisset(rset, g_pipe[0]), 0);
        char sc;
        CHECKV(sc3(LX_read, g_pipe[0], &sc, 1) == 1 && sc == 's', sc);
        /* a mask admitting a pending SIGUSR1: the handler runs, -EINTR, the old mask back */
        sig_install(10, 0);
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, &usr1, 0, 8) == 0, 0);
        int sbefore = g_sig.count;
        CHECKV(sc2(LX_kill, pid, 10) == 0 && g_sig.count == sbefore, g_sig.count);
        uint64_t snone = 0;
        struct { uint64_t ss; uint64_t ss_len; } sarg = { (uint64_t)(uintptr_t)&snone, 8 };
        lx_fdzero(rset); lx_fdset(rset, g_pipe[0]);
        CHECKV(sc6(LX_pselect6, g_pipe[0] + 1, rset, 0, 0, 0, &sarg) == -4, 0);
        CHECKV(g_sig.count == sbefore + 1, g_sig.count);
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_BLOCK, 0, &oset, 8) == 0 && (oset & usr1) != 0, oset);
        CHECKV(sc4(LX_rt_sigprocmask, LX_SIG_UNBLOCK, &usr1, 0, 8) == 0, 0);
        CHECKV(sc4(LX_rt_sigaction, 10, &dfl, 0, 8) == 0, 0);
#ifdef LX_select
        /* the legacy select, x86-64: a timeval */
        struct lx_timeval stv = { 0, 0 };
        lx_fdzero(rset); lx_fdzero(wset);
        lx_fdset(rset, g_pipe[0]); lx_fdset(wset, g_pipe[1]);
        CHECKV(sc6(LX_select, g_pipe[1] + 1, rset, wset, 0, &stv, 0) == 1 && lx_fdisset(wset, g_pipe[1]), 0);
        struct lx_timeval sbad = { 0, 2000000 };
        CHECKV(sc6(LX_select, g_pipe[1] + 1, rset, 0, 0, &sbad, 0) == -22, 0);
        /* a timeval whose seconds times 1e9 wraps 64 bits to 290 ms must not
         * become a 290 ms wait: a writer 500 ms out still ends it with 1 */
        {
            struct lx_timeval shuge = { 18446744074LL, 0 };
            long tlw2 = lx_clone(t_later_writer, g_stacks[0] + sizeof(g_stacks[0]), 0, THREAD_FLAGS, &ptid, &g_tidword[0], g_tcb);
            CHECKV(tlw2 > 0, tlw2);
            lx_fdzero(rset); lx_fdset(rset, g_pipe[0]);
            CHECKV(sc6(LX_select, g_pipe[0] + 1, rset, 0, 0, &shuge, 0) == 1 && lx_fdisset(rset, g_pipe[0]), 0);
            CHECKV(lx_join(&g_tidword[0]) == 0, 0);
            char wc;
            CHECKV(sc3(LX_read, g_pipe[0], &wc, 1) == 1 && wc == 'w', wc);
        }
#endif
        /* the writer closed: readable (Linux's readable set includes POLLHUP) */
        sc1(LX_close, g_pipe[1]);
        lx_fdzero(rset); lx_fdset(rset, g_pipe[0]);
        CHECKV(sc6(LX_pselect6, g_pipe[0] + 1, rset, 0, 0, &szero, 0) == 1 && lx_fdisset(rset, g_pipe[0]), 0);
        sc1(LX_close, g_pipe[0]);
        /* a select over the tap and a socket: neither ready; an ARP request
         * written to the tap, and the tap's read bit comes back set alone */
        long tapfd = sc4(LX_openat, LX_AT_FDCWD, "/dev/net/tap", LX_O_RDWR | LX_O_NONBLOCK, 0);
        CHECKV(tapfd >= 3, tapfd);
        long us = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM, 0);
        CHECKV(us >= 3, us);
        lx_fdzero(rset); lx_fdset(rset, tapfd); lx_fdset(rset, us);
        long mx = tapfd > us ? tapfd : us;
        CHECKV(sc6(LX_pselect6, mx + 1, rset, 0, 0, &szero, 0) == 0, 0);
        for (unsigned k = 0; k < 8; k++) {
            uint8_t req[42];
            lx_arp_request(req, k);
            CHECKV(sc3(LX_write, tapfd, req, 42) == 42, k);
        }
        struct lx_timespec s2 = { 2, 0 };
        lx_fdzero(rset); lx_fdset(rset, tapfd); lx_fdset(rset, us);
        long tn = sc6(LX_pselect6, mx + 1, rset, 0, 0, &s2, 0);
        CHECKV(tn == 1 && lx_fdisset(rset, tapfd) && !lx_fdisset(rset, us), tn);
        uint8_t tfr[2048];
        long tl = sc3(LX_read, tapfd, tfr, sizeof(tfr));
        CHECKV(tl >= 42 && tfr[12] == 0x08 && tfr[13] == 0x06 && tfr[21] == 2, tl);
        /* the bench: pselect6 against ppoll, one descriptor and sixty-four bits' worth, per call */
        {
            struct lx_pollfd bp[1] = { { us, LX_POLLIN, 0 } };
            struct lx_timespec bt0, bt1;
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &bt0);
            for (int i = 0; i < 2000; i++)
                sc4(LX_ppoll, bp, 1, &szero, 0);
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &bt1);
            long ppoll_ns = ((bt1.tv_sec - bt0.tv_sec) * 1000000000L + (bt1.tv_nsec - bt0.tv_nsec)) / 2000;
            lx_fdzero(rset); lx_fdset(rset, us);
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &bt0);
            for (int i = 0; i < 2000; i++)
                sc6(LX_pselect6, us + 1, rset, 0, 0, &szero, 0);
            sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &bt1);
            long psel_ns = ((bt1.tv_sec - bt0.tv_sec) * 1000000000L + (bt1.tv_nsec - bt0.tv_nsec)) / 2000;
            lx_puts("LINUXBENCH: pselect6 ");
            put_num(psel_ns);
            lx_puts(" ns per call on one descriptor, ppoll ");
            put_num(ppoll_ns);
            lx_puts("\n");
        }
        sc1(LX_close, us);
        sc1(LX_close, tapfd);
    }

    /* --- the calls Linux never restarts (signal(7)): a handler with
     * SA_RESTART ends each with EINTR. dropbear's select did not end, so
     * `svc stop dropbear` left it serving (v1.1.2-rc1). Each call blocks in
     * a thread for up to two seconds; 100 ms after the restarting signal it
     * must have returned -EINTR. If not, a second signal without SA_RESTART
     * ends it, so a restarted call cannot hang the test. --- */
    {
        CHECKV(sc2(LX_pipe2, g_pipe, 0) == 0, 0);
        g_nr_ep = (int)sc1(LX_epoll_create1, LX_EPOLL_CLOEXEC);
        struct lx_epoll_event nee = { .events = LX_EPOLLIN, .data = 1 };
        CHECKV(g_nr_ep >= 0 && sc4(LX_epoll_ctl, g_nr_ep, LX_EPOLL_CTL_ADD, g_pipe[0], &nee) == 0, g_nr_ep);
        struct lx_sigaction ra = { .handler = (uint64_t)(uintptr_t)thread_handler,
                                   .flags = LX_SA_SIGINFO | LX_SA_RESTORER | LX_SA_RESTART,
                                   .restorer = (uint64_t)(uintptr_t)lx_restorer };
        struct lx_sigaction na = ra;
        na.flags &= ~LX_SA_RESTART;
        CHECKV(sc4(LX_rt_sigaction, 10, &ra, 0, 8) == 0 && sc4(LX_rt_sigaction, 12, &na, 0, 8) == 0, 0);
#ifdef LX_poll
        int calls = NR_CALLS;
#else
        int calls = NR_POLL;   /* AArch64 has no poll, select, epoll_wait or pause */
#endif
        for (int c = 0; c < calls; c++) {
            g_nr_rc = 99;
            long tn = lx_clone(t_norestart, g_stacks[0] + sizeof(g_stacks[0]), (void *)(uintptr_t)c, THREAD_FLAGS,
                               &ptid, &g_tidword[0], g_tcb);
            CHECKV(tn > 0, tn);
            nap_ms(30);
            CHECKV(sc3(LX_tgkill, pid, tn, 10) == 0, c);
            nap_ms(100);
            long nr_seen = g_nr_rc;
            if (nr_seen == 99)
                sc3(LX_tgkill, pid, tn, 12);   /* restarted: end it */
            CHECKV(lx_join(&g_tidword[0]) == 0, c);
            CHECKV(nr_seen == -4, c * 1000 + nr_seen);   /* EINTR, from the restarting signal */
        }
        CHECKV(sc4(LX_rt_sigaction, 10, &dfl, 0, 8) == 0 && sc4(LX_rt_sigaction, 12, &dfl, 0, 8) == 0, 0);
        sc1(LX_close, g_nr_ep);
        sc1(LX_close, g_pipe[0]);
        sc1(LX_close, g_pipe[1]);
    }

    /* --- rlimits (milestone 6): one value, reported as cur == max, and two for the open files --- */
    struct lx_rlimit rl;
    CHECKV(sc2(LX_getrlimit, LX_RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 1024 && rl.rlim_max >= 1024 && rl.rlim_max <= 65536, rl.rlim_max);
    uint64_t most = rl.rlim_max;
    CHECKV(sc4(LX_prlimit64, 0, LX_RLIMIT_AS, 0, &rl) == 0 && rl.rlim_cur == LX_RLIM_INFINITY, rl.rlim_cur);
    CHECKV(sc2(LX_getrlimit, LX_RLIMIT_STACK, &rl) == 0 && rl.rlim_cur == LX_RLIM_INFINITY, 0);   /* not bounded here */
    struct lx_rlimit few = { 8, 8 };
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &few) == 0, 0);
    long opened[8];
    int nopen = 0, emfile = 0;
    for (int i = 0; i < 8; i++) {
        long ofd = sc4(LX_openat, LX_AT_FDCWD, "/etc/rc", LX_O_RDONLY, 0);
        if (ofd >= 0)
            opened[nopen++] = ofd;
        else if (ofd == -24)
            emfile++;
    }
    CHECKV(nopen >= 1 && emfile >= 1, nopen);   /* EMFILE at the eighth handle */
    for (int i = 0; i < nopen; i++)
        sc1(LX_close, opened[i]);
    /* LX-4: handle numbers are bounded by the limit too, as Linux's: dup3 to a slot at or above it is EBADF, F_DUPFD
     * from one EINVAL, and F_DUPFD below it finds a slot below it. */
    long lfd = sc4(LX_openat, LX_AT_FDCWD, "/etc/rc", LX_O_RDONLY, 0);
    CHECKV(lfd >= 0 && lfd < 8, lfd);
    CHECKV(sc3(LX_dup3, lfd, 8, 0) == -9, 8);
    CHECKV(sc3(LX_dup3, lfd, 1000, 0) == -9, 1000);
    CHECKV(sc3(LX_fcntl, lfd, LX_F_DUPFD, 8) == -22, 8);
    CHECKV(sc3(LX_fcntl, lfd, LX_F_DUPFD, -1) == -22, 0);
    long nfd = sc3(LX_fcntl, lfd, LX_F_DUPFD, 0);
    CHECKV(nfd >= 0 && nfd < 8, nfd);
    sc1(LX_close, nfd);
    sc1(LX_close, lfd);
    struct lx_rlimit many = { 1024, most };
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &many) == 0, 0);   /* root raises it back */
    /* The limit goes up to the maximum and down again, and the maximum stays; past the table's size is EPERM. */
    struct lx_rlimit all = { most, most };
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &all) == 0, 0);
    if (most > 1500) {
        CHECKV(sc3(LX_dup3, 1, 1500, 0) == 1500, 0);
        long up = sc3(LX_fcntl, 1500, LX_F_DUPFD, 1400);
        CHECKV(up == 1400, up);
        sc1(LX_close, 1400);
        sc1(LX_close, 1500);
    }
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &many) == 0, 0);
    CHECKV(sc2(LX_getrlimit, LX_RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 1024 && rl.rlim_max == most, rl.rlim_max);
    struct lx_rlimit toomany = { 1024, 65537 };
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &toomany) == -1, 0);
    struct lx_rlimit bad = { 10, 5 };
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_NOFILE, &bad) == -22, 0);
    CHECKV(sc4(LX_prlimit64, 99999, LX_RLIMIT_NOFILE, 0, &rl) == -1, 0);   /* EPERM: not ours */
    CHECKV(sc2(LX_setrlimit, LX_RLIMIT_STACK, &few) == 0, 0);   /* accepted and ignored */

    /* --- futex --- */
    static uint32_t word = 5;
    CHECKV(sc6(LX_futex, &word, LX_FUTEX_WAIT | LX_FUTEX_PRIVATE_FLAG, 6, 0, 0, 0) == -11, 0);   /* EAGAIN */
    struct lx_timespec to = { 0, 20000000 };
    CHECKV(sc6(LX_futex, &word, LX_FUTEX_WAIT, 5, &to, 0, 0) == -110, 0);   /* ETIMEDOUT */
    CHECKV(sc6(LX_futex, &word, LX_FUTEX_WAKE, 1, 0, 0, 0) == 0, 0);
    CHECKV(sc6(LX_futex, &word, 99, 0, 0, 0, 0) == -38, 0);
    /* A misaligned word is EINVAL on every path, the past-deadline
     * WAIT_BITSET one included (it used to read the word and answer
     * EAGAIN or ETIMEDOUT there; the shared-futex unit's review). */
    {
        struct lx_timespec gone_by;
        sc2(LX_clock_gettime, LX_CLOCK_MONOTONIC, &gone_by);
        if (gone_by.tv_sec > 0)
            gone_by.tv_sec -= 1;
        CHECKV(sc6(LX_futex, (char *)&word + 1, LX_FUTEX_WAIT_BITSET, 5, &gone_by, 0, LX_FUTEX_BITSET_MATCH_ANY) == -22, 0);
        CHECKV(sc6(LX_futex, (char *)&word + 1, LX_FUTEX_WAKE, 1, 0, 0, 0) == -22, 0);
    }

    /* --- random, sockets --- */
    /* getrandom's flags (docs/kernel/security/design.md §6). The boot
     * harness requires the line naming which kind of pool this boot
     * has: NONBLOCK asks without waiting, and only a seeded pool may be
     * asked with the default flags, which would otherwise block. */
    unsigned char rnd[32] = { 0 };
    long grnd = sc3(LX_getrandom, rnd, 32, 1 /* GRND_NONBLOCK */);
    CHECKV(grnd == 32 || grnd == -11 /* EAGAIN */, grnd);
    CHECKV(sc3(LX_getrandom, rnd, 32, 2 | 4 /* RANDOM|INSECURE */) == -22, 0);
    CHECKV(sc3(LX_getrandom, rnd, 32, 8 /* undefined */) == -22, 0);
    CHECKV(sc3(LX_getrandom, rnd, 32, 4 /* GRND_INSECURE */) == 32, 0);
    CHECKV(sc3(LX_getrandom, rnd, 32, 4 | 1) == 32, 0);
    if (grnd == 32) {
        CHECKV(sc3(LX_getrandom, rnd, 32, 2 /* GRND_RANDOM */) == 32, 0);
        CHECKV(sc3(LX_getrandom, rnd, 32, 0) == 32, 0);
        lx_puts("lxtest: getrandom: seeded\n");
    } else {
        CHECKV(sc3(LX_getrandom, rnd, 32, 2 | 1) == -11, 0);
        CHECKV(sc3(LX_getrandom, rnd, 0, 1) == -11, 0);
        lx_puts("lxtest: getrandom: unseeded\n");
    }
    int zero = 1;
    for (int i = 0; i < 32; i++)
        if (rnd[i])
            zero = 0;
    CHECK(!zero);
    long s = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM | LX_SOCK_CLOEXEC, 0);
    CHECKV(s >= 3, s);
    struct lx_sockaddr_in me = { .sin_family = LX_AF_INET, .sin_port = (uint16_t)((40100 >> 8) | (40100 << 8)),
                                 .sin_addr = 0x0100007f };
    CHECKV(sc3(LX_bind, s, &me, sizeof(me)) == 0, 0);
    CHECKV(sc6(LX_sendto, s, "ping", 4, 0, &me, sizeof(me)) == 4, 0);
    struct lx_sockaddr_in from;
    int32_t flen = sizeof(from);
    CHECKV(sc6(LX_recvfrom, s, buf, 16, 0, &from, &flen) == 4 && memeq(buf, "ping", 4), 0);
    CHECKV(flen == 16 && from.sin_family == LX_AF_INET && from.sin_port == me.sin_port && from.sin_addr == 0x0100007f, flen);
    int32_t short_len = 4;
    struct { struct lx_sockaddr_in a; uint32_t canary; } box = { .canary = 0xdeadbeef };
    CHECKV(sc3(LX_getsockname, s, &box.a, &short_len) == 0 && short_len == 16 && box.canary == 0xdeadbeef, short_len);
    CHECKV(sc2(LX_fstat, s, &st) == 0 && (st.st_mode & LX_S_IFMT) == LX_S_IFSOCK, 0);
    int one = 1;
    /* setsockopt used to return 0 for every SOL_SOCKET option while doing
     * nothing, and this line asserted it. A program that set SO_RCVTIMEO
     * was told it worked and then blocked forever
     * (docs/audit/next-subsystem-socket-verdict.md, Design 4). An option
     * is set or refused, as Linux refuses one a protocol does not
     * implement; lxmsg.c has those that are set. */
    CHECKV(sc6(LX_setsockopt, s, LX_SOL_SOCKET, 2, &one, 4, 0) == 0, 0);   /* SO_REUSEADDR */
    CHECKV(sc6(LX_setsockopt, s, LX_SOL_SOCKET, 10, &one, 4, 0) == -92, 0);   /* SO_OOBINLINE: ENOPROTOOPT */
    CHECKV(sc6(LX_setsockopt, s, 6 /* SOL_TCP */, 1, &one, 4, 0) == -92, 0);
    /* getsockopt answers one question, through the same kernel path the
     * native SYS_getsockopt takes: the pending error, positive as POSIX
     * asks, and cleared by the read. This socket has none. */
    int err = 0x5a5a5a;
    int32_t elen = sizeof(err);
    CHECKV(sc6(LX_getsockopt, s, LX_SOL_SOCKET, LX_SO_ERROR, &err, &elen, 0) == 0, 0);
    CHECKV(err == 0 && elen == 4, err);
    CHECKV(sc6(LX_getsockopt, s, LX_SOL_SOCKET, 2, &err, &elen, 0) == 0 && err == 1, err);
    CHECKV(sc6(LX_getsockopt, s, LX_SOL_SOCKET, 10, &err, &elen, 0) == -92, 0);
    int32_t narrow = 2;
    CHECKV(sc6(LX_getsockopt, s, LX_SOL_SOCKET, LX_SO_ERROR, &err, &narrow, 0) == -22, 0);   /* EINVAL, not a truncated verdict */
    CHECKV(sc1(LX_close, s) == 0, 0);
    /* connect gives a datagram socket a port, and getsockname then says the address it sends from: programs learn their
     * own address so, and getaddrinfo puts a name's addresses in order by it. It said 0.0.0.0:0 before. */
    s = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM | LX_SOCK_CLOEXEC, 0);
    flen = sizeof(from);
    CHECKV(sc3(LX_connect, s, &me, sizeof(me)) == 0 && sc3(LX_getsockname, s, &from, &flen) == 0, flen);
    CHECKV(from.sin_addr == 0x0100007f && from.sin_port != 0, from.sin_addr);
    CHECKV(sc1(LX_close, s) == 0, 0);

    /* A connect to a closed loopback port fails, and the socket can be
     * asked which way afterwards rather than only that it did. */
    long ce = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, 0);
    CHECKV(ce >= 3, ce);
    struct lx_sockaddr_in shut = { .sin_family = LX_AF_INET,
                                   .sin_port = (uint16_t)((40199 >> 8) | (40199 << 8)),
                                   .sin_addr = 0x0100007f };
    CHECKV(sc3(LX_connect, ce, &shut, sizeof(shut)) == -111, 0);   /* ECONNREFUSED */
    err = 0x5a5a5a;
    elen = sizeof(err);
    CHECKV(sc6(LX_getsockopt, ce, LX_SOL_SOCKET, LX_SO_ERROR, &err, &elen, 0) == 0, 0);
    CHECKV(err == 111, err);                                        /* positive, as POSIX asks */
    CHECKV(sc1(LX_close, ce) == 0, 0);
    /* A socket call on a descriptor that is open but no socket is ENOTSOCK, not EBADF: a runtime that sends first and
     * writes when told so (CeeSafe's File.write) could write to no file. */
    {
        long nf = sc4(LX_openat, LX_AT_FDCWD, "/", LX_O_RDONLY, 0);
        char nfb[16] = { LX_AF_INET };
        CHECKV(nf >= 3, nf);
        CHECKV(sc6(LX_sendto, nf, nfb, 1, 0, 0, 0) == -88, 0);
        CHECKV(sc6(LX_recvfrom, nf, nfb, 1, 0, 0, 0) == -88, 0);
        CHECKV(sc3(LX_bind, nf, nfb, 16) == -88, 0);
        CHECKV(sc3(LX_listen, nf, 1, 0) == -88, 0);
        CHECKV(sc1(LX_close, nf) == 0, 0);
        CHECKV(sc6(LX_sendto, nf, nfb, 1, 0, 0, 0) == -9, 0);      /* EBADF: closed */
    }
    /* --- socket()'s protocol: 0 or the type's own, and raw ICMP over IPv4
     * (the ping unit; docs/kernel-services/network/design.md, "Raw ICMP
     * sockets"). A ping socket (DGRAM, ICMP) is for the groups that may have
     * one, which are none until somebody says (lxmsg.c's pings). */
    long ping_sock = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM, LX_IPPROTO_ICMP);
    CHECKV(ping_sock == -13, ping_sock);   /* EACCES; the value is the descriptor if one was made */
    CHECKV(sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, LX_IPPROTO_UDP) == -93, 0);
    {
        long pu = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM, LX_IPPROTO_UDP);
        CHECKV(pu >= 3, pu);
        sc1(LX_close, pu);
        long pt = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, LX_IPPROTO_TCP);
        CHECKV(pt >= 3, pt);
        sc1(LX_close, pt);
    }
    cork_test();
    CHECKV(sc3(LX_socket, LX_AF_INET, LX_SOCK_RAW, LX_IPPROTO_TCP) == -93, 0);
    CHECKV(sc3(LX_socket, LX_AF_INET6, LX_SOCK_RAW, LX_IPPROTO_TCP) == -93, 0);
    {
        long rs = sc3(LX_socket, LX_AF_INET, LX_SOCK_RAW, LX_IPPROTO_ICMP);   /* lxtest holds PRIV_NET */
        CHECKV(rs >= 3, rs);
        sc1(LX_close, rs);
        rs = sc3(LX_socket, LX_AF_INET6, LX_SOCK_RAW, 58);   /* ICMPv6 (lxraw.c) */
        CHECKV(rs >= 3, rs);
        sc1(LX_close, rs);
    }
    /* --- unix domain sockets: a name, a pair, a handle in a message --- */
    CHECKV(sc3(LX_socket, LX_AF_INET, LX_SOCK_SEQPACKET, 0) == -94, 0);   /* ESOCKTNOSUPPORT */
    CHECKV(sc3(LX_socket, LX_AF_UNIX, 4, 0) == -94, 0);                   /* SOCK_RDM */
    seqpacket_tests();
    (void)sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-ux", 0);
    long uls = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_STREAM | LX_SOCK_CLOEXEC, 0);
    CHECKV(uls >= 3, uls);
    struct lx_sockaddr_un uname;
    __builtin_memset(&uname, 0, sizeof(uname));
    uname.sun_family = LX_AF_UNIX;
    __builtin_memcpy(uname.sun_path, "/tmp/lx-ux", 11);
    CHECKV(sc3(LX_bind, uls, &uname, 2 + 11) == 0, 0);
    CHECKV(sc2(LX_listen, uls, 2) == 0, 0);
    CHECKV(sc4(LX_openat, LX_AT_FDCWD, "/tmp/lx-ux", LX_O_RDONLY, 0) == -6, 0);   /* ENXIO */
    long ucs = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_STREAM, 0);
    CHECKV(ucs >= 3, ucs);
    CHECKV(sc3(LX_connect, ucs, &uname, 2 + 10) == 0, 0);   /* unterminated: as long as the length says */
    CHECKV(sc3(LX_write, ucs, "hi", 2) == 2, 0);            /* before anyone accepts */
    struct lx_sockaddr_un upeer;
    int32_t uplen = sizeof(upeer);
    long uas = sc4(LX_accept4, uls, &upeer, &uplen, 0);
    CHECKV(uas >= 3 && uplen == 2, uplen);                   /* the client has no name */
    CHECKV(sc3(LX_read, uas, buf, 16) == 2 && memeq(buf, "hi", 2), 0);
    uplen = sizeof(upeer);
    CHECKV(sc3(LX_getpeername, ucs, &upeer, &uplen) == 0 && uplen == 2 + 11 && upeer.sun_family == LX_AF_UNIX &&
               memeq(upeer.sun_path, "/tmp/lx-ux", 11), uplen);
    struct lx_ucred ucr = { 0 };
    int32_t ucl = sizeof(ucr);
    CHECKV(sc6(LX_getsockopt, uas, LX_SOL_SOCKET, LX_SO_PEERCRED, &ucr, &ucl, 0) == 0 && ucr.pid == sc0(LX_getpid), ucr.pid);
    /* A pipe's write end rides in a message; what arrives writes into the pipe. */
    int32_t upipe[2];
    CHECKV(sc2(LX_pipe2, upipe, 0) == 0, 0);
    struct { struct lx_cmsghdr h; int32_t fd; uint8_t pad[4]; } ctl = {
        .h = { .cmsg_len = 20, .cmsg_level = LX_SOL_SOCKET, .cmsg_type = LX_SCM_RIGHTS }, .fd = upipe[1] };
    struct lx_iovec uiov = { .iov_base = (uint64_t)(uintptr_t)"m", .iov_len = 1 };
    struct lx_msghdr umsg = { .msg_iov = (uint64_t)(uintptr_t)&uiov, .msg_iovlen = 1,
                              .msg_control = (uint64_t)(uintptr_t)&ctl, .msg_controllen = sizeof(ctl) };
    long smrc = sc3(LX_sendmsg, ucs, &umsg, 0);
    CHECKV(smrc == 1, smrc);
    struct { struct lx_cmsghdr h; int32_t fd; uint8_t pad[4]; } rctl;
    __builtin_memset(&rctl, 0, sizeof(rctl));
    struct lx_iovec uriov = { .iov_base = (uint64_t)(uintptr_t)buf, .iov_len = 16 };
    struct lx_msghdr rmsg = { .msg_iov = (uint64_t)(uintptr_t)&uriov, .msg_iovlen = 1,
                              .msg_control = (uint64_t)(uintptr_t)&rctl, .msg_controllen = sizeof(rctl) };
    long rm1 = sc3(LX_recvmsg, uas, &rmsg, LX_MSG_DONTWAIT);   /* the message is there, or the test says why not */
    CHECKV(rm1 == 1 && buf[0] == 'm', rm1);
    CHECKV(rmsg.msg_controllen == 24 && rctl.h.cmsg_type == LX_SCM_RIGHTS && rctl.h.cmsg_len == 20 && rctl.fd >= 3, rctl.fd);
    CHECKV(rmsg.msg_flags == 0, rmsg.msg_flags);
    CHECKV(sc3(LX_write, rctl.fd, "z", 1) == 1 && sc3(LX_read, upipe[0], buf, 4) == 1 && buf[0] == 'z', 0);
    CHECKV(sc1(LX_close, rctl.fd) == 0, 0);
    /* Too little control room: the bytes arrive, the handle is closed, MSG_CTRUNC says so. */
    ctl.fd = upipe[1];
    smrc = sc3(LX_sendmsg, ucs, &umsg, 0);
    CHECKV(smrc == 1, smrc);
    rmsg.msg_controllen = 8;
    long rmrc = sc3(LX_recvmsg, uas, &rmsg, LX_MSG_DONTWAIT);
    CHECKV(rmrc == 1, rmrc);
    CHECKV((rmsg.msg_flags & LX_MSG_CTRUNC) && rmsg.msg_controllen == 0, rmsg.msg_flags);
    CHECKV(sc1(LX_close, upipe[0]) == 0 && sc1(LX_close, upipe[1]) == 0, 0);
    CHECKV(sc1(LX_close, ucs) == 0, 0);
    CHECKV(sc3(LX_read, uas, buf, 16) == 0, 0);             /* end of stream */
    CHECKV(sc1(LX_close, uas) == 0 && sc1(LX_close, uls) == 0, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-ux", 0) == 0, 0);
    /* An abstract name, and a pair. */
    long als = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_STREAM, 0), acs = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_STREAM, 0);
    CHECKV(als >= 3 && acs >= 3, als);
    __builtin_memset(&uname, 0, sizeof(uname));
    uname.sun_family = LX_AF_UNIX;
    __builtin_memcpy(uname.sun_path + 1, "lxabs", 5);
    CHECKV(sc3(LX_bind, als, &uname, 2 + 1 + 5) == 0 && sc2(LX_listen, als, 1) == 0, 0);
    CHECKV(sc3(LX_connect, acs, &uname, 2 + 1 + 5) == 0, 0);
    uplen = sizeof(upeer);
    long aas = sc4(LX_accept4, als, &upeer, &uplen, LX_SOCK_NONBLOCK);
    CHECKV(aas >= 3, aas);
    uplen = sizeof(upeer);
    CHECKV(sc3(LX_getpeername, acs, &upeer, &uplen) == 0 && uplen == 2 + 1 + 5 && upeer.sun_path[0] == 0 &&
               memeq(upeer.sun_path + 1, "lxabs", 5), uplen);
    CHECKV(sc3(LX_read, aas, buf, 4) == -11, 0);            /* EAGAIN: the accepted end is non-blocking */
    CHECKV(sc1(LX_close, aas) == 0 && sc1(LX_close, acs) == 0 && sc1(LX_close, als) == 0, 0);
    int32_t usv[2] = { -1, -1 };
    CHECKV(sc4(LX_socketpair, LX_AF_UNIX, LX_SOCK_STREAM, 0, usv) == 0 && usv[0] >= 3 && usv[1] >= 3, usv[0]);
    CHECKV(sc3(LX_write, usv[0], "pair", 4) == 4 && sc3(LX_read, usv[1], buf, 16) == 4 && memeq(buf, "pair", 4), 0);
    CHECKV(sc1(LX_close, usv[0]) == 0 && sc1(LX_close, usv[1]) == 0, 0);
    /* A datagram by name. */
    (void)sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-dg", 0);
    long ud1 = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_DGRAM, 0), ud2 = sc3(LX_socket, LX_AF_UNIX, LX_SOCK_DGRAM, 0);
    __builtin_memset(&uname, 0, sizeof(uname));
    uname.sun_family = LX_AF_UNIX;
    __builtin_memcpy(uname.sun_path, "/tmp/lx-dg", 10);
    CHECKV(ud1 >= 3 && ud2 >= 3 && sc3(LX_bind, ud1, &uname, 2 + 11) == 0, 0);
    CHECKV(sc6(LX_sendto, ud2, "dg", 2, 0, &uname, 2 + 11) == 2, 0);
    uplen = sizeof(upeer);
    CHECKV(sc6(LX_recvfrom, ud1, buf, 16, 0, &upeer, &uplen) == 2 && uplen == 2 && memeq(buf, "dg", 2), uplen);
    CHECKV(sc1(LX_close, ud1) == 0 && sc1(LX_close, ud2) == 0, 0);
    CHECKV(sc3(LX_unlinkat, LX_AT_FDCWD, "/tmp/lx-dg", 0) == 0, 0);

    /* --- non-blocking sockets: SOCK_NONBLOCK, accept4, EINPROGRESS --- */
    long nb = sc3(LX_socket, LX_AF_INET, LX_SOCK_DGRAM | LX_SOCK_NONBLOCK, 0);
    CHECKV(nb >= 3, nb);
    me.sin_port = (uint16_t)((40101 >> 8) | (40101 << 8));
    CHECKV(sc3(LX_bind, nb, &me, sizeof(me)) == 0, 0);
    CHECKV(sc6(LX_recvfrom, nb, buf, 16, 0, 0, 0) == -11, 0);                 /* EAGAIN */
    CHECKV((sc3(LX_fcntl, nb, LX_F_GETFL, 0) & LX_O_NONBLOCK) != 0, 0);
    CHECKV(sc1(LX_close, nb) == 0, 0);
    long ls = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM, 0);
    me.sin_port = (uint16_t)((40102 >> 8) | (40102 << 8));
    CHECKV(ls >= 3 && sc3(LX_bind, ls, &me, sizeof(me)) == 0 && sc2(LX_listen, ls, 2) == 0, 0);
    CHECKV(sc3(LX_fcntl, ls, LX_F_SETFL, LX_O_NONBLOCK) == 0, 0);
    CHECKV(sc4(LX_accept4, ls, 0, 0, LX_SOCK_NONBLOCK) == -11, 0);            /* EAGAIN: nobody yet */
    long cs = sc3(LX_socket, LX_AF_INET, LX_SOCK_STREAM | LX_SOCK_NONBLOCK, 0);
    long crc = sc3(LX_connect, cs, &me, sizeof(me));
    CHECKV(crc == 0 || crc == -115, crc);                                      /* EINPROGRESS */
    long as = -11;
    for (int i = 0; i < 200 && as == -11; i++) {
        as = sc4(LX_accept4, ls, 0, 0, LX_SOCK_NONBLOCK);
        if (as == -11)
            sc2(LX_nanosleep, &nap, 0);
    }
    CHECKV(as >= 3, as);
    CHECKV(sc3(LX_connect, cs, &me, sizeof(me)) == -106, 0);                   /* EISCONN */
    CHECKV(sc6(LX_recvfrom, as, buf, 16, 0, 0, 0) == -11, 0);                  /* the accepted end inherited NONBLOCK */
    CHECKV(sc6(LX_sendto, cs, "hey", 3, 0, 0, 0) == 3, 0);
    long got = -11;
    for (int i = 0; i < 200 && got == -11; i++) {
        got = sc6(LX_recvfrom, as, buf, 16, 0, 0, 0);
        if (got == -11)
            sc2(LX_nanosleep, &nap, 0);
    }
    CHECKV(got == 3 && memeq(buf, "hey", 3), got);
    sc1(LX_close, as);
    sc1(LX_close, cs);
    sc1(LX_close, ls);

    /* --- unknown numbers --- */
    CHECKV(sc0(510) == -38, 0);
    CHECKV(sc0(9999) == -38, 0);

    if (g_failures == 0) {
        lx_puts("LINUXTEST: PASS\n");
        return 0;
    }
    lx_puts("LINUXTEST: FAIL (");
    put_num(g_failures);
    lx_puts(" checks)\n");
    return 1;
}
