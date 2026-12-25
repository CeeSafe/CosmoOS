/*
 * lxtask.c - A program's threads and memory by name, as debuggers, `top -H`
 * and pthread_setname_np look for them (docs/compat/linux/testing.md).
 * Freestanding, and passes on Linux too, as root.
 *   threads   /proc/<pid>/task: who is there, whose stat is whose, names
 *   memory    /proc/<pid>/mem: the program's own, and a traced one's
 *   layout    personality(ADDR_NO_RANDOMIZE): the same addresses each run
 *   crowd     /proc lists more than 256 processes, each once, as some end
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_ptrace N(101, 117)
#define NR_personality N(135, 92)

enum { CHLD = 17, SIGSTOP_ = 19, SIGKILL_ = 9, E_IO = 5, E_NOENT = 2, E_INVAL = 22, NO_RANDOMIZE = 0x40000 };
#define CLONE_THREAD_FLAGS 0x3d0f00ul   /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxtask: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static int open_at(const char *path, int flags) { return (int)sc4(LX_openat, -100, path, flags, 0644); }
static long fork_(void) { return sc5(LX_clone, CHLD, 0, 0, 0, 0); }

static char text[8192], path[128];

/* `parts` joined, a number for each "#": "/proc/#/task/#". */
static const char *name(const char *form, long a, long b)
{
    char *w = path;
    for (; *form; form++) {
        if (*form != '#') {
            *w++ = *form;
            continue;
        }
        char digits[24];
        int n = 0;
        long v = a;
        do
            digits[n++] = (char)('0' + v % 10);
        while ((v /= 10) != 0);
        while (n > 0)
            *w++ = digits[--n];
        a = b;
    }
    *w = 0;
    return path;
}

static long slurp(const char *p)
{
    int f = open_at(p, 0);
    long got = 0, r;
    if (f < 0)
        return f;
    while (got < (long)sizeof(text) - 1 && (r = sc3(LX_read, f, text + got, (long)sizeof(text) - 1 - got)) > 0)
        got += r;
    sc1(LX_close, f);
    text[got] = 0;
    return got;
}

static int starts(const char *s, const char *with)
{
    while (*with)
        if (*s++ != *with++)
            return 0;
    return 1;
}

static int holds(const char *s, const char *what)
{
    for (; *s; s++)
        if (starts(s, what))
            return 1;
    return 0;
}

static long number(const char *s)
{
    long v = 0;
    if (*s < '0' || *s > '9')
        return -1;
    for (; *s >= '0' && *s <= '9'; s++)
        v = v * 10 + (*s - '0');
    return *s ? -1 : v;
}

/* ---- threads ---- */

static char g_stacks[2][16384] __attribute__((aligned(16)));
static uint64_t g_tcbs[2][64] __attribute__((aligned(64)));
static int g_hold[2];                  /* a thread waits to read a byte here */
static char g_own[2][64], g_named[2][16];
static volatile int g_ready[2];

static int waiter(void *arg)
{
    long k = (long)arg;
    char c;
    g_own[k][0] = 0;
    long n = sc4(LX_readlinkat, -100, "/proc/thread-self", g_own[k], 63);
    g_own[k][n > 0 ? n : 0] = 0;
    g_ready[k] = 1;
    sc3(LX_read, g_hold[0], &c, 1);
    sc2(LX_prctl, 16 /* PR_GET_NAME */, g_named[k]);
    return 0;
}

static int put(const char *p, const char *what)
{
    int f = open_at(p, 1);
    if (f < 0)
        return f;
    long n = sc3(LX_write, f, what, lx_strlen(what));
    sc1(LX_close, f);
    return (int)n;
}

static void threads(void)
{
    long pid = sc0(LX_getpid), tids[2];
    int32_t ptid[2], ctid[2];
    CHECK(sc2(LX_pipe2, g_hold, 0) == 0);
    for (long k = 0; k < 2; k++) {
        g_tcbs[k][0] = (uint64_t)(uintptr_t)g_tcbs[k];
        ctid[k] = 1;
        tids[k] = lx_clone(waiter, g_stacks[k] + sizeof(g_stacks[k]), (void *)k, CLONE_THREAD_FLAGS, &ptid[k], &ctid[k],
                           g_tcbs[k]);
        CHECK(tids[k] > 0);
        while (!g_ready[k])
            sc0(LX_sched_yield);
        CHECK(starts(g_own[k], name("#/task/#", pid, tids[k])));
    }
    /* The directory has the three of them, and nobody else. */
    int d = open_at("/proc/self/task", 0), seen = 0, more = 0;
    long n;
    CHECK(d >= 0);
    while ((n = sc3(LX_getdents64, d, text, 64)) > 0)   /* one or two at a time */
        for (long at = 0; at < n; at += *(uint16_t *)(void *)(text + at + 16)) {
            long id = number(text + at + 19);
            seen |= id == pid ? 1 : id == tids[0] ? 2 : id == tids[1] ? 4 : 0;
            more += id >= 0;
        }
    sc1(LX_close, d);
    CHECK(n == 0 && seen == 7 && more == 3);

    /* Each one's own: its number, its name, its state. */
    CHECK(put(name("/proc/self/task/#/comm", tids[0], 0), "alpha") == 5);
    CHECK(put(name("/proc/#/task/#/comm", pid, tids[1]), "a-long-name-is-cut") == 18);
    for (int k = 0, tries = 0; k < 2; k++) {   /* it may be on its way to the read still */
        while (slurp(name("/proc/self/task/#/stat", tids[k], 0)) > 0 && !holds(text, ") S ") && tries++ < 1000)
            sc0(LX_sched_yield);
        CHECK(starts(text, name(k == 0 ? "# (alpha) S " : "# (a-long-name-is-) S ", tids[k], 0)));
    }
    CHECK(slurp(name("/proc/self/task/#/status", tids[0], 0)) > 0 && starts(text, "Name:\talpha\n"));
    CHECK(holds(text, name("\nTgid:\t#\nPid:\t#\n", pid, tids[0])) || holds(text, name("\nPid:\t#\n", tids[0], 0)));
    CHECK(slurp(name("/proc/self/task/#/comm", pid, 0)) == 7 && starts(text, "lxtask\n"));
    CHECK(slurp("/proc/self/comm") == 7 && starts(text, "lxtask\n"));
    CHECK(slurp(name("/proc/self/task/#/stat", pid, 0)) > 0 && starts(text, name("# (lxtask) R ", pid, 0)));
    CHECK(open_at(name("/proc/self/task/#", tids[1] + 100000, 0), 0) == -E_NOENT);
    CHECK(open_at("/proc/1/task/x", 0) == -E_NOENT && open_at(name("/proc/1/task/#", tids[0], 0), 0) == -E_NOENT);
    /* The process's name is its first thread's. */
    CHECK(put("/proc/self/comm", "renamed") == 7 && slurp(name("/proc/self/task/#/comm", pid, 0)) == 8);
    CHECK(starts(text, "renamed\n") && put("/proc/self/comm", "lxtask") == 6);
    /* Another process's is its own to say. */
    CHECK(put("/proc/1/comm", "mine") == -E_INVAL);

    CHECK(sc3(LX_write, g_hold[1], "xx", 2) == 2);
    for (int k = 0; k < 2; k++) {
        int still, tries = 0;
        while ((still = open_at(name("/proc/self/task/#", tids[k], 0), 0)) >= 0 && tries++ < 100000) {
            sc1(LX_close, still);
            sc0(LX_sched_yield);
        }
        CHECK(still == -E_NOENT);
    }
    CHECK(starts(g_named[0], "alpha") && starts(g_named[1], "a-long-name-is-"));
    sc1(LX_close, g_hold[0]);
    sc1(LX_close, g_hold[1]);
}

/* ---- memory ---- */

static volatile int g_word = 41;
static char g_wide[3 * 4096];

static long at(long nr, int f, void *buf, long n, const volatile void *where)
{
    return sc4(nr, f, buf, n, (long)(uintptr_t)where);
}

static void memory(void)
{
    int f = open_at("/proc/self/mem", LX_O_RDWR), v = 0, st = 0;
    CHECK(f >= 0 && at(LX_pread64, f, &v, 4, &g_word) == 4 && v == 41);
    v = 43;
    CHECK(at(LX_pwrite64, f, &v, 4, &g_word) == 4 && g_word == 43);
    for (int i = 0; i < (int)sizeof(g_wide); i++)
        g_wide[i] = (char)(i * 7);
    CHECK(at(LX_pread64, f, text, 8000, g_wide + 100) == 8000 && text[0] == (char)700 && text[7999] == (char)(8099 * 7));
    CHECK(sc3(LX_lseek, f, (long)(uintptr_t)&g_word, 0) == (long)(uintptr_t)&g_word);
    CHECK(sc3(LX_read, f, &v, 4) == 4 && v == 43);
    CHECK(sc3(LX_lseek, f, 0, 1) == (long)(uintptr_t)&g_word + 4);
    CHECK(at(LX_pread64, f, &v, 4, (void *)8) == -E_IO);
    sc1(LX_close, f);

    long c = fork_();
    if (c == 0) {
        g_word = 77;
        sc4(NR_ptrace, 0 /* TRACEME */, 0, 0, 0);
        sc2(LX_kill, sc0(LX_getpid), SIGSTOP_);
        lx_exit(g_word);
    }
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == (SIGSTOP_ << 8 | 0x7f));
    f = open_at(name("/proc/#/task/#/mem", c, c), LX_O_RDWR);
    CHECK(f >= 0 && at(LX_pread64, f, &v, 4, &g_word) == 4 && v == 77 && g_word == 43);
    v = 99;
    CHECK(at(LX_pwrite64, f, &v, 4, &g_word) == 4 && g_word == 43);
    CHECK(sc4(NR_ptrace, 17 /* DETACH */, c, 0, 0) == 0);
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 99 << 8);
    CHECK(at(LX_pread64, f, &v, 4, &g_word) <= 0);   /* nobody's now */
    sc1(LX_close, f);
}

/* ---- layout ---- */

struct places {
    uint64_t stack, brk, map;
};

static struct places places(void)
{
    struct places p;
    char here;
    p.stack = (uint64_t)(uintptr_t)&here;
    p.brk = (uint64_t)sc1(LX_brk, 0);
    p.map = (uint64_t)sc6(LX_mmap, 0, 4096, 3, 0x22, -1, 0);
    return p;
}

/* The program run again, with these flags, telling its addresses. */
static struct places run(const char *self, unsigned long persona)
{
    struct places p = { 0, 0, 0 };
    int fds[2], st = -1;
    CHECK(sc2(LX_pipe2, fds, 0) == 0);
    long c = fork_();
    if (c == 0) {
        const char *const argv[] = { self, "places", 0 };
        const char *const envp[] = { 0 };
        sc1(NR_personality, persona);
        sc3(LX_dup3, fds[1], 9, 0);
        sc3(LX_execve, self, argv, envp);
        lx_exit(1);
    }
    CHECK(sc3(LX_read, fds[0], &p, sizeof(p)) == (long)sizeof(p));
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0);
    sc1(LX_close, fds[0]);
    sc1(LX_close, fds[1]);
    return p;
}

static void layout(const char *self)
{
    CHECK(sc1(NR_personality, 0xffffffff) == 0);
    struct places a = run(self, NO_RANDOMIZE), b = run(self, NO_RANDOMIZE);
    CHECK(a.stack == b.stack && a.brk == b.brk && a.map == b.map && a.map != 0);
    a = run(self, 0);
    b = run(self, 0);
    CHECK(a.stack != b.stack && a.map != b.map);
    CHECK(sc1(NR_personality, 0xffffffff) == 0);   /* each child's own */
    CHECK(sc1(NR_personality, NO_RANDOMIZE) == 0 && sc1(NR_personality, 0) == NO_RANDOMIZE);
}

/* ---- crowd ---- */

enum { CROWD = 300 };

static void crowd(void)
{
    static long pids[CROWD];
    static unsigned char told[CROWD], ended[CROWD];
    int gate[2], made = 0, st;
    CHECK(sc2(LX_pipe2, gate, 0) == 0);
    for (; made < CROWD; made++) {
        long c = fork_();
        if (c == 0) {
            char b;
            sc1(LX_close, gate[1]);
            sc3(LX_read, gate[0], &b, 1);
            lx_exit(0);
        }
        if (c < 0)
            break;
        pids[made] = c;
    }
    CHECK(made == CROWD);
    int d = open_at("/proc", 0), next = 0, missed = 0, twice = 0;
    long n;
    while ((n = sc3(LX_getdents64, d, text, 512)) > 0) {
        for (long at = 0; at < n; at += *(uint16_t *)(void *)(text + at + 16)) {
            long id = number(text + at + 19);
            for (int i = 0; i < made; i++)
                told[i] += pids[i] == id;
        }
        /* One of those told already ends between two reads. */
        if (next < made && told[next]) {
            sc2(LX_kill, pids[next], SIGKILL_);
            CHECK(sc4(LX_wait4, pids[next], &st, 0, 0) == pids[next]);
            ended[next++] = 1;
        }
    }
    CHECK(n == 0 && next > 3);
    sc1(LX_close, d);
    sc1(LX_close, gate[1]);
    for (int i = 0; i < made; i++) {
        missed += !told[i];
        twice += told[i] > 1;
        if (!ended[i])
            CHECK(sc4(LX_wait4, pids[i], &st, 0, 0) == pids[i] && st == 0);
    }
    CHECK(missed == 0 && twice == 0);
    sc1(LX_close, gate[0]);
}

static void part(const char *what, int before)
{
    if (!g_failed)
        lx_part_ok("lxtask", what);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        struct places p = places();
        return sc3(LX_write, 9, &p, sizeof(p)) != (long)sizeof(p);
    }
    int bad = 0;
    threads();
    part("threads", bad);
    bad = g_failed, g_failed = 0;
    memory();
    part("memory", bad);
    bad = g_failed, g_failed = 0;
    layout(argv[0]);
    part("layout", bad);
    bad = g_failed, g_failed = 0;
    crowd();
    part("crowd", bad);
    lx_puts(g_failed ? "lxtask: FAIL\n" : "lxtask: ok\n");
    return g_failed;
}
