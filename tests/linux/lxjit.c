/*
 * lxjit.c - Memory asked to be writable and executable at once, as V8 and
 * Java ask it (docs/compat/linux/testing.md). Freestanding, and passes on
 * Linux too, where such a page is both; here it is each by turns, which
 * only the last part can tell.
 *   turns    code written, run, written over and run, by mmap and mprotect
 *   beside   code that writes the page next to its own
 *   threads  one thread runs a page's code while another writes more into it
 *   fork     each process has its own code
 *   file     a file's private mapping runs, and a write to it stays private
 *   shared   shared memory: one process writes, the other runs
 *   read     the kernel writes the code, by read()
 *   self     code that writes its own page ends or finishes, and never hangs
 */

#include "lxabi.h"

enum { RWX = LX_PROT_READ | LX_PROT_WRITE | LX_PROT_EXEC, RW = LX_PROT_READ | LX_PROT_WRITE,
       PRIVATE = 0x02, SHARED = 0x01, ANON = 0x20, CHLD = 17, KILLED_BY_SEGV = 11 };
#define CLONE_THREAD_FLAGS 0x3d0f00ul   /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxjit: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static long fork_(void) { return sc5(LX_clone, CHLD, 0, 0, 0, 0); }
static char *map(long prot, long flags, long fd)
{
    long at = sc6(LX_mmap, 0, 16384, prot, flags, fd, 0);
    return at < 0 && at > -4096 ? 0 : (char *)at;
}

/* As a compiler does after writing code: nothing on x86-64. */
static void clean(const volatile char *p, long n)
{
#if defined(__aarch64__)
    for (long i = 0; i < n; i += 4)
        __asm__ volatile("dc cvau, %0" ::"r"(p + i));
    __asm__ volatile("dsb ish");
    for (long i = 0; i < n; i += 4)
        __asm__ volatile("ic ivau, %0" ::"r"(p + i));
    __asm__ volatile("dsb ish\n isb");
#else
    (void)p;
    (void)n;
#endif
}

/* int f(void) { return value; } at `p`, 8 bytes. */
static void put_return(volatile char *p, int value)
{
#if defined(__x86_64__)
    p[0] = (char)0xb8;   /* mov eax, value; ret */
    for (int i = 0; i < 4; i++)
        p[1 + i] = (char)(value >> (8 * i));
    p[5] = (char)0xc3;
#else
    ((volatile unsigned *)p)[0] = 0x52800000u | (unsigned)value << 5;   /* mov w0, value; ret */
    ((volatile unsigned *)p)[1] = 0xd65f03c0u;
#endif
    clean(p, 8);
}

/* void f(int *at, int value) { *at = value; } at `p`. */
static void put_store(volatile char *p)
{
#if defined(__x86_64__)
    static const char code[] = { (char)0x89, 0x37, (char)0xc3 };   /* mov [rdi], esi; ret */
#else
    static const unsigned code[] = { 0xb9000001u, 0xd65f03c0u };   /* str w1, [x0]; ret */
#endif
    for (unsigned i = 0; i < sizeof(code); i++)
        p[i] = ((const char *)code)[i];
    clean(p, 8);
}

static int run(const volatile char *p) { return ((int (*)(void))(uintptr_t)p)(); }
static void store(const volatile char *p, volatile int *at, int v) { ((void (*)(volatile int *, int))(uintptr_t)p)(at, v); }

/* The child's end: its exit code, or 256 and the signal. */
static int ended(long pid)
{
    int st = 0;
    if (sc4(LX_wait4, pid, &st, 0, 0) != pid)
        return -1;
    return (st & 0x7f) ? 256 + (st & 0x7f) : (st >> 8) & 0xff;
}

static void turns(void)
{
    char *p = map(RWX, PRIVATE | ANON, -1);
    CHECK(p != 0);
    if (p == 0)
        return;
    int right = 0;
    for (int i = 1; i <= 200; i++) {
        put_return(p + (i % 3) * 4096, i);
        right += run(p + (i % 3) * 4096) == i;
    }
    CHECK(right == 200);
    /* Written, then asked to be executable and still writable. */
    char *q = map(RW, PRIVATE | ANON, -1);
    CHECK(q != 0);
    if (q == 0)
        return;
    put_return(q, 7);
    CHECK(sc3(LX_mprotect, q, 16384, RWX) == 0);
    CHECK(run(q) == 7);
    put_return(q, 8);
    CHECK(run(q) == 8 && q[8] == 0);
    /* And back to each of the two alone. */
    CHECK(sc3(LX_mprotect, q, 16384, LX_PROT_READ | LX_PROT_EXEC) == 0 && run(q) == 8);
    CHECK(sc3(LX_mprotect, q, 16384, RW) == 0);
    q[0] = q[0];
    CHECK(sc3(LX_mprotect, q, 16384, RWX) == 0 && run(q) == 8);
    CHECK(sc2(LX_munmap, p, 16384) == 0 && sc2(LX_munmap, q, 16384) == 0);
    if (!g_failed)
        lx_part_ok("lxjit", "turns");
}

static void beside(void)
{
    char *p = map(RWX, PRIVATE | ANON, -1);
    int before = g_failed, right = 0;
    put_store(p);
    volatile int *at = (volatile int *)(p + 4096);
    for (int i = 0; i < 100; i++) {
        store(p, at, i);
        right += *at == i;
    }
    CHECK(right == 100);
    sc2(LX_munmap, p, 16384);
    if (g_failed == before)
        lx_part_ok("lxjit", "beside");
}

static char g_stack[16384] __attribute__((aligned(16)));
static uint64_t g_tcb[8] __attribute__((aligned(64)));
static char *g_page;
static volatile int g_stop;
static int g_ran, g_wrong;

/* Runs what is at the page's start until told to stop. */
static int runner(void *arg)
{
    (void)arg;
    while (!g_stop) {
        g_wrong += run(g_page) != 1234;
        __atomic_store_n(&g_ran, g_ran + 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static void threads(void)
{
    int before = g_failed, right = 0;
    int32_t ptid = 0, ctid = 1;
    volatile int32_t *gone = &ctid;
    g_page = map(RWX, PRIVATE | ANON, -1);
    put_return(g_page, 1234);
    g_tcb[0] = (uint64_t)(uintptr_t)g_tcb;
    CHECK(lx_clone(runner, g_stack + sizeof(g_stack), 0, CLONE_THREAD_FLAGS, &ptid, &ctid, g_tcb) > 0);
    while (__atomic_load_n(&g_ran, __ATOMIC_ACQUIRE) == 0)
        sc0(LX_sched_yield);
    for (int i = 0; i < 200; i++) {   /* a function more in the page, each time, and it runs at once */
        put_return(g_page + 64 + i * 16, i);
        right += run(g_page + 64 + i * 16) == i;
    }
    int ran = __atomic_load_n(&g_ran, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&g_ran, __ATOMIC_ACQUIRE) == ran)   /* it still gets its turns */
        sc0(LX_sched_yield);
    g_stop = 1;
    while (*gone != 0)
        sc0(LX_sched_yield);
    CHECK(right == 200 && g_wrong == 0);
    sc2(LX_munmap, g_page, 16384);
    if (g_failed == before)
        lx_part_ok("lxjit", "threads");
}

static void forked(void)
{
    int before = g_failed;
    char *p = map(RWX, PRIVATE | ANON, -1);
    put_return(p, 10);
    put_return(p + 4096, 11);
    CHECK(run(p) == 10);   /* one page in each of its turns at the fork */
    long pid = fork_();
    if (pid == 0) {
        int ok = run(p) == 10 && run(p + 4096) == 11;
        put_return(p, 20);
        put_return(p + 4096, 21);
        put_return(p + 8192, 22);
        lx_exit(ok && run(p) == 20 && run(p + 4096) == 21 && run(p + 8192) == 22 ? 0 : 1);
    }
    CHECK(ended(pid) == 0);
    CHECK(run(p) == 10 && run(p + 4096) == 11 && p[8192] == 0);
    put_return(p, 12);
    CHECK(run(p) == 12);
    sc2(LX_munmap, p, 16384);
    if (g_failed == before)
        lx_part_ok("lxjit", "fork");
}

static void file(void)
{
    static char page[4096], back[8];
    int before = g_failed;
    int f = (int)sc4(LX_openat, -100, "/tmp/lxjit.code", 0x242 /* RDWR CREAT TRUNC */, 0600);
    put_return(page, 30);
    CHECK(f >= 0 && sc3(LX_write, f, page, 4096) == 4096);
    char *p = map(RWX, PRIVATE, f);
    CHECK(p != 0);
    if (p != 0) {
        CHECK(run(p) == 30);
        put_return(p, 31);
        CHECK(run(p) == 31);
        put_return(p + 64, 32);
        CHECK(run(p + 64) == 32 && run(p) == 31);
        CHECK(sc4(LX_pread64, f, back, 8, 0) == 8);
        for (int i = 0; i < 6; i++)
            CHECK(back[i] == page[i]);   /* the file's own bytes are as they were */
        sc2(LX_munmap, p, 16384);
    }
    sc1(LX_close, f);
    sc3(LX_unlinkat, -100, "/tmp/lxjit.code", 0);
    if (g_failed == before)
        lx_part_ok("lxjit", "file");
}

static void shared(void)
{
    int before = g_failed;
    char *p = map(RWX, SHARED | ANON, -1);
    CHECK(p != 0);
    if (p == 0)
        return;
    put_return(p, 40);
    CHECK(run(p) == 40);
    long pid = fork_();
    if (pid == 0) {
        int ok = run(p) == 40;
        put_return(p, 41);
        lx_exit(ok && run(p) == 41 ? 0 : 1);
    }
    CHECK(ended(pid) == 0);
    clean(p, 8);
    CHECK(run(p) == 41);
    sc2(LX_munmap, p, 16384);
    if (g_failed == before)
        lx_part_ok("lxjit", "shared");
}

static void readin(void)
{
    static char code[8];
    int before = g_failed, fds[2], right = 0;
    char *p = map(RWX, PRIVATE | ANON, -1);
    CHECK(sc2(LX_pipe2, fds, 0) == 0);
    for (int i = 0; i < 20; i++) {
        put_return(code, 100 + i);
        CHECK(sc3(LX_write, fds[1], code, 8) == 8);
        CHECK(sc3(LX_read, fds[0], p, 8) == 8);   /* into a page that is executable now, but for the first */
        clean(p, 8);
        right += run(p) == 100 + i;
    }
    CHECK(right == 20);
    sc1(LX_close, fds[0]);
    sc1(LX_close, fds[1]);
    sc2(LX_munmap, p, 16384);
    if (g_failed == before)
        lx_part_ok("lxjit", "read");
}

/* The one thing that differs: Linux lets it, turns cannot, and says so with
 * a signal at once. Not an endless loop, which the timer would end. */
static void self(void)
{
    char *p = map(RWX, PRIVATE | ANON, -1);
    put_store(p);
    long pid = fork_();
    if (pid == 0) {
        long timer[4] = { 0, 0, 20, 0 };
        sc3(LX_setitimer, 0, timer, 0);
        store(p, (volatile int *)(p + 64), 50);
        lx_exit(*(volatile int *)(p + 64) == 50 ? 0 : 1);
    }
    int end = ended(pid);
    CHECK(end == 0 || end == 256 + KILLED_BY_SEGV);
    sc2(LX_munmap, p, 16384);
    if (end == 256 + KILLED_BY_SEGV)
        lx_puts("lxjit: no page is both at once\n");   /* the boot test asks for this line */
    if (end == 0 || end == 256 + KILLED_BY_SEGV)
        lx_part_ok("lxjit", "self");
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    turns();
    beside();
    threads();
    forked();
    file();
    shared();
    readin();
    self();
    if (!g_failed)
        lx_puts("lxjit: ok\n");
    return g_failed;
}
