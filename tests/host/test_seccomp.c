/*
 * test_seccomp.c - the filters a Linux program puts on its calls
 * (kernel/syscall/seccomp.cee; docs/compat/linux/design.md, "Filters a
 * program puts on itself") on the host: which programs are taken, what they
 * answer, how several count together, what a new thread and TSYNC do, what
 * each answer does to the call, and that every filter's memory comes back.
 */
#include <kernel/elf64.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/percpu.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/thread.h>

#include <arch/user.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"

bool seccomp_try(const uint64_t *code, size_t n, uint16_t *ways, const uint32_t *data, uint32_t *out);
int64_t seccomp_call(uint32_t operation, uint32_t flags, uint64_t argument);
int64_t seccomp_mode(void);
bool seccomp_enter(struct thread *me, uint64_t *nr, uint64_t *args, const void *frame, int64_t *rc);

/* struct sock_filter, as the word the kernel reads. */
#define I(code, jt, jf, k) ((uint64_t)(uint16_t)(code) | (uint64_t)(jt) << 16 | (uint64_t)(jf) << 24 | (uint64_t)(uint32_t)(k) << 32)
#define S(code, k) I(code, 0, 0, k)
#define LD_NR S(0x20, 0)
#define JEQ(k, t, f) I(0x15, t, f, k)
#define RET(k) S(0x06, k)
#define RET_A S(0x16, 0)
#define ALLOW 0x7fff0000u
#define LOGGED 0x7ffc0000u
#define TRACE 0x7ff00000u
#define ERRNO 0x00050000u
#define TRAP 0x00030000u
#define KILL_PROCESS 0x80000000u
#define KILL_THREAD 0u
#define N(a) (sizeof(a) / sizeof((a)[0]))

static struct process g_proc;
static struct thread g_threads[4];
static struct percpu g_cpu;
#define g_cur (g_cpu.current)
static struct sigaction_k g_actions[SIG_MAX];
static long g_live;                 /* blocks of memory */
static int g_refuse = -1;           /* the allocation to refuse, counted down */
static int g_kill, g_thread_exit, g_sent;
static struct signal_info g_info;

struct percpu *arch_percpu_get(void) { return &g_cpu; }
struct process *process_current(void) { return &g_proc; }
void *kmalloc(size_t size, unsigned flags)
{
    if (g_refuse >= 0 && g_refuse-- == 0)
        return NULL;
    g_live++;
    return (flags & KMEM_ZERO) != 0 ? calloc(1, size) : malloc(size);
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}
/* ptrace.cee's: whether a tracer that asked for it saw the call, and what it made of it. */
static int g_tracer;                /* 0 for none, 1 lets the call go, 2 answers it itself */
static uint32_t g_traced;
bool trace_seccomp(struct thread *me, uint32_t message, uint64_t *nr, uint64_t *args, int64_t *answer, bool *goes)
{
    (void)me, (void)nr, (void)args;
    g_traced = message;
    *goes = g_tracer == 1;
    if (g_tracer == 2)
        *answer = 77;
    return g_tracer != 0;
}
int copy_from_user(void *dst, uint64_t src, size_t len)
{
    if (src == 0)
        return -EFAULT;
    memcpy(dst, (const void *)(uintptr_t)src, len);
    return 0;
}
void process_kill(struct process *p, int sig) { EXPECT(p == &g_proc); g_kill = sig; }
void process_check_kill(void) {}
static jmp_buf g_gone;
void process_thread_exit(int status)
{
    g_thread_exit = status;
    longjmp(g_gone, 1);
}
void arch_user_regs_from_syscall(const void *frame, struct arch_user_regs *r) { *r = *(const struct arch_user_regs *)frame; }
uintptr_t arch_user_regs_pc(const struct arch_user_regs *r) { return *(const uintptr_t *)r; }
int signal_send_thread(struct thread *t, int sig, const struct signal_info *info)
{
    EXPECT(t == g_cur && sig == 31);
    g_info = *info;
    g_sent++;
    return 0;
}

static void world(unsigned threads)
{
    memset(&g_proc, 0, sizeof(g_proc));
    memset(g_threads, 0, sizeof(g_threads));
    memset(g_actions, 0, sizeof(g_actions));
    spinlock_init(&g_proc.lock, "process");
    list_init(&g_proc.threads);
    g_proc.pid = 7;
    g_proc.sigactions = g_actions;
    g_proc.nr_live = threads;
    for (unsigned i = 0; i < threads; i++) {
        g_threads[i].user_tid = i == 0 ? 7 : 0x10000 + i;
        list_push_back(&g_proc.threads, &g_threads[i].proc_link);
    }
    g_cur = &g_threads[0];
    g_kill = g_thread_exit = g_sent = 0;
}

static void ended(void)
{
    for (unsigned i = 0; i < N(g_threads); i++) {
        seccomp_free(&g_threads[i]);
        g_threads[i].seccomp = 0;
    }
    EXPECT(g_live == 0);
}

struct prog { uint16_t len; uint64_t *code; };

static int64_t give(uint64_t *code, size_t n, uint32_t flags)
{
    struct prog p = { (uint16_t)n, code };
    return seccomp_call(1, flags, (uintptr_t)&p);
}

/* A call of the current thread's: 0 for one that goes ahead, 1 with its answer in g_rc, 2 when the thread ends. */
static int64_t g_rc;
static uint64_t g_args[6] = { 0x1111222233334444ull, 5, 6, 7, 8, 9 };
static int call(uint64_t nr)
{
    struct arch_user_regs regs;
    memset(&regs, 0, sizeof(regs));
    *(uintptr_t *)&regs = 0x123456789abcull;
    g_rc = 0;
    if (setjmp(g_gone) != 0)
        return 2;
    return !seccomp_enter(g_cur, &nr, g_args, &regs, &g_rc);
}

/* -1 when the program is refused, else what it answers. */
static int64_t tried(const uint64_t *code, size_t n)
{
    static const uint32_t data[16] = { 39, 0xC000003E, 2, 3, 0x33334444, 0x11112222, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    uint16_t *ways = malloc(2 * n + 2);
    uint64_t *copy = malloc(8 * n + 8);   /* exactly as long as it says, for the sanitizer */
    memcpy(copy, code, 8 * n);
    uint32_t out = 0;
    bool ok = seccomp_try(copy, n, ways, data, &out);
    free(ways);
    free(copy);
    return ok ? (int64_t)out : -1;
}
#define TRY(...) tried((const uint64_t[]){ __VA_ARGS__ }, sizeof((const uint64_t[]){ __VA_ARGS__ }) / 8)

static void test_answers(void)
{
    EXPECT(TRY(RET(5)) == 5);
    EXPECT(TRY(LD_NR, RET_A) == 39);
    EXPECT(TRY(S(0x20, 4), RET_A) == 0xC000003E && TRY(S(0x20, 60), RET_A) == 15);
    EXPECT(TRY(S(0x80, 0), RET_A) == 64 && TRY(S(0x81, 0), S(0x87, 0), RET_A) == 64);
    EXPECT(TRY(S(0x00, 7), S(0x07, 0), S(0x00, 1), S(0x0c, 0), RET_A) == 8);
    EXPECT(TRY(S(0x00, 7), S(0x14, 9), RET_A) == 0xfffffffe && TRY(S(0x00, 1), S(0x84, 0), RET_A) == 0xffffffff);
    EXPECT(TRY(S(0x00, 0x10001), S(0x24, 0x10001), RET_A) == 0x20001);
    EXPECT(TRY(S(0x00, 100), S(0x34, 7), RET_A) == 14);
    EXPECT(TRY(S(0x01, 0), S(0x00, 100), S(0x3c, 0), RET(9)) == 0);   /* by an X of zero: the end, with nothing */
    EXPECT(TRY(S(0x00, 0xf0), S(0x44, 0x0f), S(0x54, 0x3c), S(0xa4, 0xff), RET_A) == 0xc3);
    EXPECT(TRY(S(0x00, 3), S(0x64, 4), RET_A) == 48 && TRY(S(0x00, 0x80000000u), S(0x74, 31), RET_A) == 1);
    EXPECT(TRY(S(0x00, 5), S(0x02, 15), S(0x00, 0), S(0x60, 15), RET_A) == 5);
    EXPECT(TRY(S(0x01, 6), S(0x03, 0), S(0x61, 0), S(0x87, 0), RET_A) == 6);
    EXPECT(TRY(LD_NR, JEQ(39, 0, 1), RET(1), RET(2)) == 1 && TRY(LD_NR, JEQ(40, 0, 1), RET(1), RET(2)) == 2);
    EXPECT(TRY(LD_NR, I(0x25, 0, 1, 39), RET(1), RET(2)) == 2 && TRY(LD_NR, I(0x35, 0, 1, 39), RET(1), RET(2)) == 1);
    EXPECT(TRY(LD_NR, I(0x45, 0, 1, 0x20), RET(1), RET(2)) == 1 && TRY(LD_NR, I(0x45, 0, 1, 0x40), RET(1), RET(2)) == 2);
    EXPECT(TRY(LD_NR, S(0x07, 0), I(0x1d, 0, 1, 0), RET(1), RET(2)) == 1);
    EXPECT(TRY(S(0x05, 1), RET(1), RET(2)) == 2);
}

static const uint64_t g_none[1];

static void test_refusals(void)
{
    EXPECT(tried(g_none, 0) == -1);
    EXPECT(TRY(LD_NR) == -1);                                              /* no return at the end */
    EXPECT(TRY(S(0x20, 64), RET_A) == -1 && TRY(S(0x20, 2), RET_A) == -1); /* outside the data, or across a word */
    EXPECT(TRY(S(0x28, 0), RET_A) == -1 && TRY(S(0x30, 0), RET_A) == -1);  /* halves and bytes */
    EXPECT(TRY(S(0x40, 0), RET_A) == -1 && TRY(S(0x94, 3), RET_A) == -1);  /* indirect; the remainder */
    EXPECT(TRY(S(0x120, 0), RET_A) == -1 && TRY(S(0xffff, 0), RET(0)) == -1);
    EXPECT(TRY(S(0x34, 0), RET_A) == -1 && TRY(S(0x64, 32), RET_A) == -1 && TRY(S(0x74, 32), RET_A) == -1);
    EXPECT(TRY(S(0x05, 0), RET(0)) == 0 && TRY(S(0x05, 1), RET(0)) == -1 && TRY(S(0x05, 0xffffffffu), RET(0)) == -1);
    EXPECT(TRY(JEQ(0, 1, 0), RET(0)) == -1 && TRY(JEQ(0, 0, 1), RET(0)) == -1);
    EXPECT(TRY(S(0x02, 16), RET(0)) == -1 && TRY(S(0x60, 16), RET(0)) == -1);
    /* A scratch word read where only one of the two ways wrote it, and where both did. */
    EXPECT(TRY(S(0x60, 0), RET_A) == -1);
    EXPECT(TRY(JEQ(0, 0, 1), S(0x02, 3), S(0x60, 3), RET_A) == -1);
    EXPECT(TRY(JEQ(0, 0, 2), S(0x02, 3), S(0x05, 1), S(0x02, 3), S(0x60, 3), RET_A) == 0);
    uint64_t *most = malloc(4097 * 8);
    for (unsigned i = 0; i < 4097; i++)
        most[i] = i >= 4095 ? RET(3) : LD_NR;
    EXPECT(tried(most, 4096) == 3 && tried(most, 4097) == -1);
    world(1);
    EXPECT(give(most, 4097, 0) == -EINVAL && give(most, 0, 0) == -EINVAL);
    /* Eight of the longest fit a thread, and what is left is less than another (each counts four more). */
    for (unsigned i = 0; i < 7; i++)
        EXPECT(give(most, 4096, 0) == 0);
    EXPECT(give(most, 4096, 0) == -ENOMEM && give(most + 4095 - 4063, 4064, 0) == 0);
    EXPECT(give(most + 4095, 1, 0) == -ENOMEM);
    free(most);
    ended();
}

static uint64_t g_deny[] = { LD_NR, JEQ(39, 0, 1), RET(ERRNO | 13), RET(ALLOW) };

static int g_lines;
static void count_line(int level, const char *line)
{
    (void)level;
    g_lines += strncmp(line, "seccomp: ", 9) == 0;
}

static void test_calls(void)
{
    world(1);
    EXPECT(seccomp_mode() == 0);
    EXPECT(give(g_deny, N(g_deny), 0) == 0 && seccomp_mode() == 2);
    EXPECT(call(40) == 0 && call(39) == 1 && g_rc == -13);
    /* What a filter sees. */
    uint64_t see[] = { S(0x20, 4), JEQ(0xC0000000u | ELF_MACHINE_NATIVE, 0, 8), S(0x20, 8), JEQ(0x56789abc, 0, 6), S(0x20, 12),
                       JEQ(0x1234, 0, 4), S(0x20, 16), JEQ(0x33334444, 0, 2), S(0x20, 20), JEQ(0x11112222, 1, 0),
                       RET(ERRNO | 1), RET(ALLOW) };
    EXPECT(give(see, N(see), 0) == 0 && call(40) == 0);
    /* The strictest of several, whichever came first; of two alike, the later one's data. */
    uint64_t later[] = { RET(ERRNO | 2) }, trace[] = { RET(TRACE) }, big[] = { RET(ERRNO | 0xffff) };
    EXPECT(give(trace, 1, 0) == 0 && call(40) == 1 && g_rc == -ENOSYS && call(39) == 1 && g_rc == -13);
    uint64_t traced[] = { RET(TRACE | 0x1234) };
    EXPECT(give(traced, 1, 0) == 0);
    g_tracer = 1;
    EXPECT(call(40) == 0 && g_traced == 0x1234 && call(39) == 1 && g_rc == -13);
    g_tracer = 2;
    EXPECT(call(40) == 1 && g_rc == 77);
    g_tracer = 0;
    EXPECT(give(later, 1, 0) == 0 && call(39) == 1 && g_rc == -2);
    EXPECT(give(big, 1, 0) == 0 && call(39) == 1 && g_rc == -4095);
    EXPECT(g_kill == 0 && g_thread_exit == 0 && g_sent == 0);
    ended();

    static const struct { uint32_t answer; unsigned threads; int kill, exit; } ends[] = {
        { KILL_PROCESS, 1, 31, 0 }, { KILL_PROCESS, 2, 31, 0 }, { KILL_THREAD, 1, 31, 0 }, { KILL_THREAD, 2, 0, 159 },
        { 0x12340000u, 2, 31, 0 },   /* no action Linux has */
    };
    for (unsigned i = 0; i < N(ends); i++) {
        uint64_t code[] = { RET(ends[i].answer) };
        world(ends[i].threads);
        EXPECT(give(code, 1, 0) == 0 && call(1) == (ends[i].exit != 0 ? 2 : 1));
        EXPECT(g_thread_exit == ends[i].exit && g_kill == ends[i].kill);
        ended();
    }
    uint64_t logged[] = { RET(LOGGED) };
    world(1);
    harness_klog_hook = count_line;
    EXPECT(give(logged, 1, 0) == 0 && call(1) == 0 && g_kill == 0 && g_lines == 1);
    for (int i = 0; i < 1000; i++)
        EXPECT(call(1) == 0);
    EXPECT(g_lines == 32);   /* one filter fills no log */
    ended();
    /* A refusal is said only where the filter was given with SECCOMP_FILTER_FLAG_LOG. */
    uint64_t refused[] = { RET(ERRNO | 13) };
    for (uint32_t flag = 0; flag <= 2; flag += 2) {
        world(1);
        g_lines = 0;
        EXPECT(give(refused, 1, flag) == 0 && call(1) == 1 && g_rc == -13 && g_lines == (int)(flag / 2));
        ended();
    }
    harness_klog_hook = NULL;
}

static void test_trap(void)
{
    uint64_t code[] = { RET(TRAP | 77) };
    world(1);
    EXPECT(give(code, 1, 0) == 0);
    g_actions[30].handler = 0x400000;
    EXPECT(call(1000) == 1 && g_kill == 0 && g_sent == 1);
    EXPECT(g_rc == (ELF_MACHINE_NATIVE == EM_X86_64 ? 1000 : (int64_t)g_args[0]));
    EXPECT(g_info.sig == 31 && g_info.source == SIGSRC_SECCOMP && g_info.fault_addr == 0x123456789abcull &&
           g_info.code == 1 && g_info.sender_pid == 1000 && g_info.sender_uid == (0xC0000000u | ELF_MACHINE_NATIVE) &&
           g_info.status == 77);
    /* Blocked, ignored or at its default it ends the process, as a fault's signal does. */
    g_cur->sig_blocked = 1ull << 30;
    EXPECT(call(1) == 1 && g_kill == 31 && g_sent == 1);
    g_cur->sig_blocked = 0;
    for (uint64_t handler = 0; handler <= 1; handler++) {
        g_kill = 0;
        g_actions[30].handler = handler;
        EXPECT(call(1) == 1 && g_kill == 31 && g_sent == 1);
    }
    ended();
}

static void test_threads(void)
{
    world(3);
    EXPECT(give(g_deny, N(g_deny), 0) == 0);
    seccomp_inherit(&g_threads[1], &g_threads[0]);
    /* The third has none, which is behind any; the second has the first's. */
    uint64_t more[] = { LD_NR, JEQ(50, 0, 1), RET(ERRNO | 9), RET(ALLOW) };
    EXPECT(give(more, N(more), 1) == 0);
    for (unsigned i = 0; i < 3; i++) {
        g_cur = &g_threads[i];
        EXPECT(call(39) == 1 && g_rc == -13 && call(50) == 1 && g_rc == -9 && call(51) == 0);
    }
    /* The second takes one of its own: the first cannot speak for it any more, and nothing changes. */
    g_cur = &g_threads[1];
    EXPECT(give(more, N(more), 0) == 0);
    g_cur = &g_threads[0];
    uint64_t had = g_threads[0].seccomp;
    EXPECT(give(more, N(more), 1) == 0x10001 && give(more, N(more), 1 | 16) == -ESRCH);
    EXPECT(g_threads[0].seccomp == had && g_threads[2].seccomp == had);
    /* Once the second has left the program its own is no obstacle, though it is in the list still. */
    seccomp_free(&g_threads[1]);
    EXPECT(give(more, N(more), 1) == 0 && g_threads[1].seccomp == g_threads[0].seccomp);
    /* The first goes; what it gave stays while anyone has it. */
    seccomp_free(&g_threads[0]);
    EXPECT(g_threads[0].seccomp == 0);
    g_cur = &g_threads[2];
    EXPECT(call(39) == 1 && g_rc == -13);
    ended();
}

static void test_strict(void)
{
    static const uint64_t x86[] = { 0, 1, 60, 15 }, arm[] = { 63, 64, 93, 139 };
    const uint64_t *fine = ELF_MACHINE_NATIVE == EM_X86_64 ? x86 : arm;
    world(2);
    EXPECT(seccomp_call(0, 1, 0) == -EINVAL && seccomp_call(0, 0, 1) == -EINVAL && seccomp_call(0, 0, 0) == 0);
    for (unsigned i = 0; i < 4; i++)
        EXPECT(call(fine[i]) == 0);
    EXPECT(g_thread_exit == 0 && g_kill == 0);
    seccomp_inherit(&g_threads[1], &g_threads[0]);
    EXPECT(call(2) == 2 && g_thread_exit == 128 + 9);
    ended();
    world(1);
    EXPECT(give(g_deny, N(g_deny), 0) == 0 && seccomp_call(0, 0, 0) == -EINVAL);
    ended();
}

static void test_questions(void)
{
    static const uint32_t known[] = { KILL_PROCESS, KILL_THREAD, TRAP, ERRNO, TRACE, LOGGED, ALLOW };
    world(1);
    for (unsigned i = 0; i < N(known); i++)
        EXPECT(seccomp_call(2, 0, (uintptr_t)&known[i]) == 0);
    uint32_t supervisor = 0x7fc00000u;   /* USER_NOTIF: there is no supervisor to ask */
    EXPECT(seccomp_call(2, 0, (uintptr_t)&supervisor) == -EOPNOTSUPP && seccomp_call(2, 1, (uintptr_t)known) == -EINVAL);
    EXPECT(seccomp_call(2, 0, 0) == -EFAULT && seccomp_call(3, 0, (uintptr_t)known) == -EINVAL);
    EXPECT(give(g_deny, N(g_deny), 8) == -EINVAL && give(g_deny, N(g_deny), 0x80) == -EINVAL && give(g_deny, N(g_deny), 4) == 0);
    EXPECT(seccomp_call(1, 0, 0) == -EFAULT && give(NULL, 4, 0) == -EFAULT);
    uint64_t wrong[] = { LD_NR };
    EXPECT(give(wrong, 1, 0) == -EINVAL);
    for (int i = 0; i < 2; i++) {
        g_refuse = i;
        EXPECT(give(g_deny, N(g_deny), 0) == -ENOMEM);
        g_refuse = -1;
    }
    ended();
}

int main(void)
{
    static const struct host_test tests[] = {
        { "seccomp answers", test_answers },   { "seccomp refusals", test_refusals },
        { "seccomp calls", test_calls },       { "seccomp trap", test_trap },
        { "seccomp threads", test_threads },   { "seccomp strict", test_strict },
        { "seccomp questions", test_questions },
    };
    return harness_run(tests, N(tests));
}
