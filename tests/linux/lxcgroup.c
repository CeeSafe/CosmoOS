/*
 * lxcgroup.c - What a set of processes may use: control groups (docs/kernel/process/cgroups.md, docs/compat/linux/testing.md).
 *   tree       groups are directories: made, given controllers, listed, refused removal while something is in them
 *   number     pids.max: one more process than that is refused
 *   memory     memory.max: a program that wants more is ended, and a file in memory counts and is given back
 *   time       cpu.max: a program that never rests gets its part of a processor, and cpu.weight divides one
 *   stop       cgroup.freeze: nothing in the group runs until it is told to go on, and cgroup.kill ends it all
 *   watch      whoever watches cgroup.events hears that the group is empty
 *   devices    a program that says which devices the group may open and make (bpf), and what no such program is
 *   view       a cgroup namespace: the group is the top of the tree, and its own limits cannot be changed from inside
 */

#include "lxabi.h"

enum { AT = -100, RDONLY = 0, RDWR = 2, CREAT = 0100, CHLD = 17, SIGKILL_ = 9 };
enum { E_PERM = 1, E_NOENT = 2, E_AGAIN = 11, E_BUSY = 16, E_EXIST = 17, E_NODEV = 19, E_INVAL = 22, E_RANGE = 34 };
enum { NEWCGROUP = 0x2000000, NEWNS = 0x20000 };
#define TOP "/tmp/cg"
#ifdef __x86_64__
enum { NR_inotify_init1 = 294, NR_inotify_add_watch = 254 };
#else
enum { NR_inotify_init1 = 26, NR_inotify_add_watch = 27 };
#endif

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxcgroup: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxcgroup", name);
    g_failed |= before;
}

static int starts(const char *a, const char *b)
{
    while (*b && *a == *b)
        a++, b++;
    return *b == 0;
}

static const char *find(const char *text, const char *word)
{
    for (; *text; text++)
        if (starts(text, word))
            return text;
    return 0;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static long put(const char *path, const char *text)
{
    long fd = sc4(LX_openat, AT, path, RDWR, 0);
    if (fd < 0)
        fd = sc4(LX_openat, AT, path, 1, 0);
    if (fd < 0)
        return fd;
    long n = sc3(LX_write, fd, text, lx_strlen(text));
    sc1(LX_close, fd);
    return n < 0 ? n : 0;
}

static char g_text[8192];
static const char *get(const char *path)
{
    long fd = sc4(LX_openat, AT, path, RDONLY, 0), n = 0, r = fd;
    if (fd >= 0) {
        while ((r = sc3(LX_read, fd, g_text + n, 1000)) > 0)
            n += r;
        sc1(LX_close, fd);
    }
    g_text[n] = 0;
    return r < 0 ? "?" : g_text;
}

/* The number after `word` in the file, or its first. */
static long value(const char *path, const char *word)
{
    const char *s = get(path);
    if (word && (s = find(s, word)) != 0)
        s += lx_strlen(word);
    if (s == 0)
        return -1;
    long v = 0;
    while (*s == ' ')
        s++;
    if (*s < '0' || *s > '9')
        return -1;
    for (; *s >= '0' && *s <= '9'; s++)
        v = v * 10 + (*s - '0');
    return v;
}

static const char *text_of(long n)
{
    static char digits[24];
    char *p = digits + 23;
    *p = 0;
    do {
        *--p = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    return p;
}

static long made(const char *path) { return sc3(LX_mkdirat, AT, path, 0755); }
static long rmdir_(const char *path) { return sc3(LX_unlinkat, AT, path, 0x200); }
static long look(const char *path)
{
    long fd = sc4(LX_openat, AT, path, RDONLY, 0);
    if (fd >= 0)
        sc1(LX_close, fd);
    return fd < 0 ? fd : 0;
}

static void rest_ms(long ms)
{
    struct { long s, ns; } t = { ms / 1000, ms % 1000 * 1000000 };
    sc2(LX_nanosleep, &t, 0);
}

static long now_ms(void)
{
    struct { long s, ns; } t = { 0, 0 };
    sc2(LX_clock_gettime, 1, &t);
    return t.s * 1000 + t.ns / 1000000;
}

/* What a child and its parent both see. */
struct shared {
    volatile unsigned long count;
    volatile long seen;
};
static struct shared *g_shared;

/* fn in a child that is in `group` (or stays where it is); its number. */
static long start(const char *group, long flags, int (*fn)(void))
{
    long pid = sc5(LX_clone, flags | CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        g_failed = 0;
        if (group && put(group, "0") != 0)
            lx_exit(99);
        lx_exit(fn() | g_failed);
    }
    return pid;
}
static int g_status;
static int ended(long pid)
{
    g_status = -1;
    return pid > 0 && sc4(LX_wait4, pid, &g_status, 0, 0) == pid;
}
static int well(long pid) { return ended(pid) && g_status == 0; }

/* ---- */

static int idle(void)
{
    rest_ms(100000);
    return 0;
}

static void tree(void)
{
    const char *all = get(TOP "/cgroup.controllers");
    CHECK(same(all, "cpu memory pids\n"));
    CHECK(made(TOP "/a") == 0 && made(TOP "/a") == -E_EXIST && look(TOP "/a/memory.max") == -E_NOENT);
    CHECK(same(get(TOP "/a/cgroup.controllers"), "\n") && same(get(TOP "/a/cgroup.type"), "domain\n"));
    CHECK(put(TOP "/cgroup.subtree_control", "+nothing") == -E_INVAL);
    CHECK(put(TOP "/a/cgroup.subtree_control", "+cpu") == -E_NOENT); /* not its own to hand on */
    CHECK(put(TOP "/cgroup.subtree_control", "+cpu +memory +pids") == 0 && look(TOP "/a/memory.max") == 0);
    CHECK(same(get(TOP "/cgroup.subtree_control"), "cpu memory pids\n"));
    CHECK(same(get(TOP "/a/memory.max"), "max\n") && same(get(TOP "/a/cpu.max"), "max 100000\n"));
    CHECK(same(get(TOP "/a/cpu.weight"), "100\n") && same(get(TOP "/a/cgroup.procs"), ""));
    CHECK(same(get(TOP "/a/cgroup.events"), "populated 0\nfrozen 0\n"));
    CHECK(made(TOP "/a/b") == 0 && look(TOP "/a/b/pids.max") == -E_NOENT && rmdir_(TOP "/a") == -E_BUSY);
    CHECK(value(TOP "/cgroup.stat", "nr_descendants ") == value(TOP "/a/cgroup.stat", "nr_descendants ") + 1);
    long pid = start(TOP "/a/cgroup.procs", 0, idle);
    for (int i = 0; i < 500 && value(TOP "/a/cgroup.events", "populated ") != 1; i++)
        rest_ms(10);
    CHECK(value(TOP "/a/cgroup.procs", 0) == pid && value(TOP "/a/pids.current", 0) == 1);
    CHECK(put(TOP "/a/cgroup.subtree_control", "+pids") == -E_BUSY); /* a process would stand beside groups */
    CHECK(put(TOP "/a/b/cgroup.procs", text_of(pid)) == 0 && same(get(TOP "/a/cgroup.procs"), ""));
    CHECK(value(TOP "/a/cgroup.events", "populated ") == 1 && rmdir_(TOP "/a/b") == -E_BUSY);
    CHECK(put(TOP "/a/cgroup.subtree_control", "+pids") == 0 && put(TOP "/a/cgroup.procs", text_of(pid)) == -E_BUSY);
    CHECK(put(TOP "/cgroup.subtree_control", "-pids") == -E_BUSY && value(TOP "/a/b/pids.current", 0) == 1);
    CHECK(sc2(LX_kill, pid, SIGKILL_) == 0 && ended(pid));
    CHECK(value(TOP "/a/pids.current", 0) == 0 && value(TOP "/a/pids.peak", 0) == 1);
    /* Who may open every file for writing may still not write what is only told. */
    CHECK(put(TOP "/a/pids.peak", "0") == -E_INVAL && put(TOP "/a/cgroup.events", "0") == -E_INVAL);
    /* A file that was open when its controller was taken away sets nothing any more. */
    long max = sc4(LX_openat, AT, TOP "/a/b/pids.max", RDWR, 0);
    CHECK(max >= 0 && sc3(LX_write, max, "7", 1) == 1 && put(TOP "/a/cgroup.subtree_control", "-pids") == 0);
    CHECK(sc3(LX_write, max, "8", 1) == -E_NODEV && sc3(LX_read, max, g_text, 8) == -E_NODEV);
    sc1(LX_close, max);
    /* No more groups, and no deeper, than it may have. */
    CHECK(same(get(TOP "/a/cgroup.max.descendants"), "max\n") && same(get(TOP "/a/cgroup.max.depth"), "max\n"));
    CHECK(put(TOP "/a/cgroup.max.descendants", "1") == 0 && made(TOP "/a/c") == -E_AGAIN);
    CHECK(put(TOP "/a/cgroup.max.descendants", "max") == 0 && put(TOP "/a/cgroup.max.depth", "1") == 0);
    CHECK(made(TOP "/a/b/c") == -E_AGAIN && made(TOP "/a/c") == 0 && rmdir_(TOP "/a/c") == 0);
    CHECK(rmdir_(TOP "/a/b") == 0 && look(TOP "/a/b") == -E_NOENT && rmdir_(TOP "/a") == 0);
}

/* ---- */

static int forks(void)
{
    long pid[4];
    for (int i = 0; i < 4; i++) {
        pid[i] = sc5(LX_clone, CHLD, 0, 0, 0, 0);
        if (pid[i] == 0)
            idle();
    }
    CHECK(pid[0] > 0 && pid[1] > 0 && pid[2] == -E_AGAIN && pid[3] == -E_AGAIN);
    for (int i = 0; i < 2; i++)
        CHECK(sc2(LX_kill, pid[i], SIGKILL_) == 0 && ended(pid[i]));
    CHECK(well(start(0, 0, (int (*)(void))g_shared->seen)));
    return g_failed;
}

static int nothing(void) { return 0; }

static void number(void)
{
    g_shared->seen = (long)nothing;
    CHECK(made(TOP "/n") == 0 && put(TOP "/n/pids.max", "3") == 0 && put(TOP "/n/pids.max", "x") == -E_INVAL);
    CHECK(well(start(TOP "/n/cgroup.procs", 0, forks)));
    CHECK(value(TOP "/n/pids.events", "max ") == 2 && value(TOP "/n/pids.peak", 0) == 3);
    CHECK(value(TOP "/n/pids.current", 0) == 0 && rmdir_(TOP "/n") == 0);
}

/* ---- */

enum { MIB = 1 << 20 };

static int hungry(void)
{
    volatile char *m = (volatile char *)sc6(LX_mmap, 0, 32 * MIB, 3, 0x22, -1, 0);
    for (long i = 0; i < 32 * MIB; i += 4096) {
        m[i] = 1;
        g_shared->count = (unsigned long)i;
    }
    return 0;
}

static int modest(void)
{
    volatile char *m = (volatile char *)sc6(LX_mmap, 0, 4 * MIB, 3, 0x22, -1, 0);
    for (long i = 0; i < 4 * MIB; i += 4096)
        m[i] = 1;
    g_shared->seen = value(TOP "/m/memory.current", 0);
    static char page[4096];
    long fd = sc4(LX_openat, AT, "/tmp/lxcgroup", RDWR | CREAT, 0600);
    for (int i = 0; i < 512; i++)
        CHECK(sc3(LX_write, fd, page, sizeof(page)) == sizeof(page));
    sc1(LX_close, fd);
    return g_failed;
}

static int comes_and_goes(void)
{
    for (int round = 0; round < 40; round++) {
        volatile char *m = (volatile char *)sc6(LX_mmap, 0, 4 * MIB, 3, 0x22, -1, 0);
        for (long i = 0; i < 4 * MIB; i += 4096)
            m[i] = 1;
        CHECK(sc2(LX_munmap, m, 4 * MIB) == 0);
    }
    return g_failed;
}

static void memory(void)
{
    CHECK(made(TOP "/m") == 0 && put(TOP "/m/memory.max", "8M") == 0);
    CHECK(value(TOP "/m/memory.max", 0) == 8 * MIB && put(TOP "/m/memory.max", "8Q") == -E_INVAL);
    CHECK(put(TOP "/m/memory.swap.max", "0") == 0 && same(get(TOP "/m/memory.swap.max"), "0\n"));
    long pid = start(TOP "/m/cgroup.procs", 0, hungry);
    CHECK(ended(pid) && g_status == SIGKILL_ && g_shared->count > 4 * MIB && g_shared->count < 9 * MIB);
    CHECK(value(TOP "/m/memory.events", "oom_kill ") == 1 && value(TOP "/m/memory.events", "max ") >= 1);
    CHECK(value(TOP "/m/memory.current", 0) == 0 && value(TOP "/m/memory.peak", 0) > 7 * MIB);
    /* Without a limit it lives; with one, so does what stays below it. */
    CHECK(put(TOP "/m/memory.max", "max") == 0 && well(start(TOP "/m/cgroup.procs", 0, hungry)));
    CHECK(put(TOP "/m/memory.max", "8388608") == 0 && well(start(TOP "/m/cgroup.procs", 0, modest)));
    CHECK(g_shared->seen >= 4 * MIB && g_shared->seen < 6 * MIB);
    /* What it left in a file that is only in memory is still the group's. */
    CHECK(value(TOP "/m/memory.current", 0) == 2 * MIB && value(TOP "/m/memory.stat", "file ") == 2 * MIB);
    CHECK(sc3(LX_unlinkat, AT, "/tmp/lxcgroup", 0) == 0 && value(TOP "/m/memory.current", 0) == 0);
    /* Two in it want more than it has, over and over: one that is ended is ended for memory, and none for a fault. */
    CHECK(put(TOP "/m/memory.max", "12M") == 0);
    long pid2[4];
    for (int i = 0; i < 4; i++)
        pid2[i] = start(TOP "/m/cgroup.procs", 0, comes_and_goes);
    for (int i = 0; i < 4; i++)
        CHECK(ended(pid2[i]) && (g_status == 0 || g_status == SIGKILL_));
    /* All of a group that says so, though the limit is that of the one above it, and it counts them. */
    CHECK(put(TOP "/m/cgroup.subtree_control", "+memory") == 0 && made(TOP "/m/in") == 0);
    CHECK(put(TOP "/m/in/memory.oom.group", "1") == 0 && put(TOP "/m/memory.max", "8M") == 0);
    pid = start(TOP "/m/in/cgroup.procs", 0, idle);
    long pid3 = start(TOP "/m/in/cgroup.procs", 0, hungry);
    CHECK(ended(pid3) && g_status == SIGKILL_ && ended(pid) && g_status == SIGKILL_);
    CHECK(value(TOP "/m/in/memory.events", "oom_kill ") == 2 && value(TOP "/m/in/memory.events", "max ") == 0);
    CHECK(rmdir_(TOP "/m/in") == 0 && rmdir_(TOP "/m") == 0);
}

/* ---- */

static int spins(void)
{
    long until = now_ms() + 1500;
    while (now_ms() < until)
        g_shared->count++;
    return 0;
}

static void put_number(long n)
{
    char at[24], *p = at + sizeof(at) - 1;
    *p = 0;
    do
        *--p = (char)('0' + n % 10);
    while ((n /= 10) > 0);
    lx_puts(p);
}

static int spins_until_told(void)
{
    while (g_shared->seen == 0)
        (void)now_ms();
    return 0;
}

static void time_(void)
{
    CHECK(made(TOP "/t") == 0 && made(TOP "/u") == 0);
    CHECK(put(TOP "/t/cpu.max", "20000 100000") == 0 && same(get(TOP "/t/cpu.max"), "20000 100000\n"));
    CHECK(put(TOP "/t/cpu.max", "1") == -E_INVAL && put(TOP "/t/cpu.max", "max 1") == -E_INVAL);
    CHECK(well(start(TOP "/t/cgroup.procs", 0, spins)));
    long used = value(TOP "/t/cpu.stat", "usage_usec ");
    CHECK(used > 150000 && used < 600000); /* a fifth of 1.5 s, and what a slow machine adds */
    CHECK(value(TOP "/t/cpu.stat", "nr_throttled ") >= 5);
    CHECK(put(TOP "/t/cpu.max", "max") == 0 && put(TOP "/t/cpu.weight", "0") == -E_RANGE);
    CHECK(put(TOP "/t/cpu.weight", "100") == 0 && put(TOP "/u/cpu.weight", "300") == 0);
    /* Weights decide where both groups run, so each processor of 2, 4 or 8 has to get about as many of the one as of
     * the other. They are placed in turn, and the number of ones in `i` is odd for just one of i and i + 8; but
     * `test-chaos` moves threads about, and then it is only their number that evens it out. */
    enum { ALL = 64 };
    long pid[ALL];
    g_shared->seen = 0;
    for (int i = 0; i < ALL; i++)
        pid[i] = start(__builtin_parity((unsigned)i) ? TOP "/u/cgroup.procs" : TOP "/t/cgroup.procs", 0, spins_until_told);
    rest_ms(300);
    long t = value(TOP "/t/cpu.stat", "usage_usec "), u = value(TOP "/u/cpu.stat", "usage_usec ");
    rest_ms(1500);
    t = value(TOP "/t/cpu.stat", "usage_usec ") - t;
    u = value(TOP "/u/cpu.stat", "usage_usec ") - u;
    g_shared->seen = 1;
    for (int i = 0; i < ALL; i++)
        CHECK(well(pid[i]));
    if (!(u > t * 3 / 2 && u < t * 6)) { /* 3 to 1, and what the processors' queues differ by */
        lx_puts("lxcgroup: weights 100 and 300 got ");
        put_number(t);
        lx_puts(" and ");
        put_number(u);
        lx_puts(" us\n");
        CHECK(!"the weights");
    }
    CHECK(rmdir_(TOP "/t") == 0 && rmdir_(TOP "/u") == 0);
}

/* ---- */

static int counts(void)
{
    if (sc5(LX_clone, CHLD, 0, 0, 0, 0) == 0)
        idle();
    for (;;)
        g_shared->count++;
}

/* A process whose child goes on in its place, and so on, while it waits. */
static int makes_more(void)
{
    for (int first = 1;; first = 0) {
        g_shared->count++;
        if (sc5(LX_clone, CHLD, 0, 0, 0, 0) != 0)
            return first ? idle() : 0;
    }
}

static void stop(void)
{
    g_shared->count = 0;
    CHECK(made(TOP "/s") == 0);
    long pid = start(TOP "/s/cgroup.procs", 0, counts);
    while (g_shared->count == 0)
        rest_ms(5);
    CHECK(put(TOP "/s/cgroup.freeze", "2") == -E_RANGE && put(TOP "/s/cgroup.freeze", "1") == 0);
    for (int i = 0; i < 500 && value(TOP "/s/cgroup.events", "frozen ") != 1; i++)
        rest_ms(10);
    CHECK(value(TOP "/s/cgroup.events", "frozen ") == 1);
    unsigned long was = g_shared->count;
    rest_ms(200);
    CHECK(g_shared->count == was);
    CHECK(put(TOP "/s/cgroup.freeze", "0") == 0 && value(TOP "/s/cgroup.events", "frozen ") == 0);
    for (int i = 0; i < 500 && g_shared->count == was; i++)
        rest_ms(10);
    CHECK(g_shared->count != was && put(TOP "/s/cgroup.freeze", "1") == 0);
    CHECK(put(TOP "/s/cgroup.kill", "1") == 0 && ended(pid) && g_status == SIGKILL_); /* also while it stands still */
    for (int i = 0; i < 500 && value(TOP "/s/cgroup.events", "populated ") != 0; i++)
        rest_ms(10);
    /* One that makes others all the time is ended with all it has made, at the first try. */
    CHECK(put(TOP "/s/cgroup.freeze", "0") == 0);
    for (int round = 0; round < 20; round++) {
        g_shared->count = 0;
        pid = start(TOP "/s/cgroup.procs", 0, makes_more);
        for (int i = 0; i < 20000 && g_shared->count < 20; i++)
            rest_ms(1);
        CHECK(g_shared->count >= 20);
        CHECK(put(TOP "/s/cgroup.kill", "1") == 0 && ended(pid) && g_status == SIGKILL_);
        int i = 0;
        for (; i < 500 && value(TOP "/s/cgroup.events", "populated ") != 0; i++)
            rest_ms(10);
        CHECK(i < 500);
    }
    CHECK(rmdir_(TOP "/s") == 0);
}

/* ---- */

/* Always in the kernel, for a while at a time. */
static int rests_soon(void)
{
    g_shared->seen = 1;
    for (;;)
        rest_ms(20);
}

/* Writes 4 MiB to a file in memory, of which its group may have 1. */
static int too_much(void)
{
    static char block[65536];
    long fd = sc4(LX_openat, AT, "/tmp/lxmet", CREAT | RDWR, 0600), n = 1;
    for (int i = 0; i < 64 && n > 0; i++)
        n = sc3(LX_write, fd, block, sizeof(block));
    return sc3(LX_unlinkat, AT, "/tmp/lxmet", 0) != 0 || n > 0;
}

/* That a group has met its limit is told, though nothing of it has to end. */
static void met(void)
{
    CHECK(made(TOP "/w") == 0 && put(TOP "/w/memory.max", "1M") == 0);
    CHECK(made(TOP "/w/s") == 0 && made(TOP "/w/s/pids.max") == -E_EXIST);   /* a file's name, when that is there */
    CHECK(rmdir_(TOP "/w/s") == 0);
    long fd = sc1(NR_inotify_init1, 0);
    CHECK(fd >= 0 && sc3(NR_inotify_add_watch, fd, TOP "/w/memory.events", 2) > 0);
    long pid = start(TOP "/w/cgroup.procs", 0, too_much);
    int event[64] = { 0 };
    CHECK(sc3(LX_read, fd, event, sizeof(event)) >= 16 && event[1] == 2 && value(TOP "/w/memory.events", "max ") > 0);
    CHECK(ended(pid));
    sc1(LX_close, fd);
    CHECK(rmdir_(TOP "/w") == 0);
}

static void watch(void)
{
    met();
    CHECK(made(TOP "/w") == 0);
    long pid = start(TOP "/w/cgroup.procs", 0, idle);
    for (int i = 0; i < 500 && value(TOP "/w/cgroup.events", "populated ") != 1; i++)
        rest_ms(10);
    long fd = sc1(NR_inotify_init1, 0);
    CHECK(fd >= 0 && sc3(NR_inotify_add_watch, fd, TOP "/w/cgroup.events", 2) > 0);
    CHECK(sc2(LX_kill, pid, SIGKILL_) == 0);
    int event[64] = { 0 };
    CHECK(sc3(LX_read, fd, event, sizeof(event)) >= 16 && event[1] == 2);
    CHECK(value(TOP "/w/cgroup.events", "populated ") == 0 && ended(pid));
    /* And that it stands still, when the last of it that ran stops for something else than the group's sake. */
    g_shared->seen = 0;
    pid = start(TOP "/w/cgroup.procs", 0, rests_soon);
    while (g_shared->seen == 0)
        rest_ms(1);
    while (value(TOP "/w/cgroup.events", "populated ") != 1)
        rest_ms(1);
    event[1] = 0;
    CHECK(put(TOP "/w/cgroup.freeze", "1") == 0);
    while (value(TOP "/w/cgroup.events", "frozen ") != 1 && sc3(LX_read, fd, event, sizeof(event)) >= 16)
        ;
    CHECK(value(TOP "/w/cgroup.events", "frozen ") == 1);
    CHECK(put(TOP "/w/cgroup.kill", "1") == 0 && ended(pid) && g_status == SIGKILL_);
    sc1(LX_close, fd);
    CHECK(rmdir_(TOP "/w") == 0);
}

/* ---- */

static int at_top(void) { return !same(get("/proc/self/cgroup"), "0::/\n"); }

static int inside(void)
{
    CHECK(well(start(0, NEWCGROUP, at_top)) && at_top());
    CHECK(sc1(LX_unshare, NEWCGROUP | NEWNS) == 0 && same(get("/proc/self/cgroup"), "0::/\n"));
    CHECK(starts(get("/proc/1/cgroup"), "0::/.."));
    CHECK(sc5(LX_mount, "none", "/tmp/cg2", "cgroup2", 0, 0) == 0 && look("/tmp/cg2/v") == -E_NOENT);
    CHECK(value("/tmp/cg2/cgroup.procs", 0) == sc0(LX_getpid) && look("/tmp/cg2/in") == -E_NOENT);
    CHECK(put("/tmp/cg2/memory.max", "max") == -E_PERM && put("/tmp/cg2/cgroup.freeze", "1") == -E_PERM);
    CHECK(put("/tmp/cg2/cgroup.procs", "1") == -E_NOENT); /* not one of its own */
    /* Nor does it leave its own by a mount that shows more. */
    CHECK(put(TOP "/out/cgroup.procs", "0") == -E_NOENT && put(TOP "/cgroup.procs", "0") == -E_NOENT);
    CHECK(put(TOP "/out/cgroup.procs", text_of(sc0(LX_getpid))) == -E_NOENT);
    /* Nor does it change what holds outside, and so in it. */
    CHECK(put(TOP "/cgroup.subtree_control", "-memory") == -E_PERM && put(TOP "/out/memory.max", "1M") == -E_PERM);
    CHECK(made("/tmp/cg2/in") == 0 && put("/tmp/cg2/in/cgroup.procs", "0") == 0);
    CHECK(same(get("/proc/self/cgroup"), "0::/in\n") && put("/tmp/cg2/cgroup.subtree_control", "+pids") == 0);
    CHECK(put("/tmp/cg2/in/pids.max", "5") == 0);
    g_shared->seen = 1;
    while (g_shared->seen == 1)
        rest_ms(5);
    CHECK(put("/tmp/cg2/cgroup.subtree_control", "-pids") == 0 && put("/tmp/cg2/cgroup.procs", "0") == 0);
    CHECK(rmdir_("/tmp/cg2/in") == 0);
    return g_failed;
}

static void view(void)
{
    g_shared->seen = 0;
    CHECK(made(TOP "/out") == 0 && made(TOP "/v") == 0 && made("/tmp/cg2") == 0 && put(TOP "/v/memory.max", "16M") == 0);
    long pid = start(TOP "/v/cgroup.procs", 0, inside);
    for (int i = 0; i < 1000 && g_shared->seen == 0; i++)
        rest_ms(10);
    static char path[64];
    char *p = path;
    for (const char *s = "/proc/"; *s; s++)
        *p++ = *s;
    for (const char *s = text_of(pid); *s; s++)
        *p++ = *s;
    for (const char *s = "/cgroup"; (*p++ = *s) != 0; s++) {}
    const char *seen = get(path);
    CHECK(starts(seen, "0::/") && find(seen, "/v/in\n") != 0);
    CHECK(value(TOP "/v/in/pids.max", 0) == 5 && value(TOP "/v/in/cgroup.procs", 0) == pid);
    g_shared->seen = 2;
    CHECK(well(pid) && rmdir_(TOP "/out") == 0 && rmdir_(TOP "/v") == 0 && rmdir_("/tmp/cg2") == 0);
}

/* ---- */

#ifdef __x86_64__
enum { NR_bpf = 321, NR_swapon = 167 };
#else
enum { NR_bpf = 280, NR_swapon = 224 };
#endif
enum { PROG_LOAD = 5, PROG_ATTACH = 8, PROG_DETACH = 9, PROG_BY_ID = 13, PROG_QUERY = 16, GROUP_DEVICE = 6, SEVERAL = 2, INSTEAD = 4 };
enum { CHR = 0020000, NULL_ = 1 << 8 | 3, ZERO = 1 << 8 | 5 };
#define DEV "/tmp/cgdev"

struct insn {
    uint8_t code, regs;
    int16_t off;
    int32_t imm;
};

static long bpf(int cmd, const uint32_t *words, unsigned n)
{
    static uint32_t attr[32];
    for (unsigned i = 0; i < 32; i++)
        attr[i] = i < n ? words[i] : 0;
    long rc = sc3(NR_bpf, cmd, attr, sizeof(attr));
    g_shared->count = attr[6]; /* what a query says */
    return rc;
}

/* A program that says no to one device of bytes, by its minor number, and to any disk, and yes to the rest. */
static long no_to(int minor)
{
    static struct insn p[7];
    p[0] = (struct insn){ 0x69, 0x12, 0, 0 };             /* r2 = the kind */
    p[1] = (struct insn){ 0x61, 0x13, 8, 0 };             /* r3 = the minor number */
    p[2] = (struct insn){ 0xb7, 0, 0, 1 };                /* r0 = 1 */
    p[3] = (struct insn){ 0x55, 0x02, 1, 2 };             /* a disk: no */
    p[4] = (struct insn){ 0x55, 0x03, 1, minor };
    p[5] = (struct insn){ 0xb7, 0, 0, 0 };
    p[6] = (struct insn){ 0x95, 0, 0, 0 };
    uint64_t at = (uint64_t)(uintptr_t)p, name = (uint64_t)(uintptr_t) "GPL";
    uint32_t w[] = { 15, 7, (uint32_t)at, (uint32_t)(at >> 32), (uint32_t)name, (uint32_t)(name >> 32) };
    return bpf(PROG_LOAD, w, 6);
}

/* What a process of the group is let have, a bit each: /dev/null, /dev/zero, a node made for each, and a disk, to swap
 * on and to mount. Neither would work with this one: it holds the system, and there is no such file system. */
static int lets(void)
{
    int got = (look("/dev/null") == 0) | (look("/dev/zero") == 0) << 1;
    got |= (sc4(LX_mknodat, AT, DEV, CHR | 0600, NULL_) == 0 && sc3(LX_unlinkat, AT, DEV, 0) == 0) << 2;
    got |= (sc4(LX_mknodat, AT, DEV, CHR | 0600, ZERO) == 0 && sc3(LX_unlinkat, AT, DEV, 0) == 0) << 3;
    got |= (sc2(NR_swapon, "/dev/vda", 0) != -E_PERM) << 4;
    got |= (sc5(LX_mount, "/dev/vda", "/tmp", "nofs", 0, 0) != -E_PERM) << 5;
    CHECK((got & 2) || look("/dev/zero") == -E_PERM);
    return got + 1;
}
static int may(const char *group)
{
    return ended(start(group, 0, lets)) && (g_status & 0x7f) == 0 ? (g_status >> 8) - 1 : -1;
}

static int nobody(void)
{
    CHECK(sc3(LX_setresuid, 1000, 1000, 1000) == 0 && no_to(3) == -E_PERM);
    return 0;
}

static void devices(void)
{
    CHECK(made(TOP "/d") == 0 && made(TOP "/d/in") == 0);
    uint32_t dir = (uint32_t)sc4(LX_openat, AT, TOP "/d", RDONLY, 0), in = (uint32_t)sc4(LX_openat, AT, TOP "/d/in", RDONLY, 0);
    uint32_t zero = (uint32_t)no_to(5), null = (uint32_t)no_to(3), ids[2] = { 0, 0 };
    CHECK((int)dir >= 0 && (int)in >= 0 && (int)zero >= 0 && (int)null >= 0);
    CHECK(may(TOP "/d/cgroup.procs") == 63);
    /* A group's program is asked for the groups in it too, and each group's own has to say yes as well. */
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, zero, GROUP_DEVICE, SEVERAL }, 4) == 0);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, zero, GROUP_DEVICE, SEVERAL }, 4) == -E_INVAL);
    CHECK(may(TOP "/d/cgroup.procs") == 5 && may(TOP "/d/in/cgroup.procs") == 5);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ in, null, GROUP_DEVICE, SEVERAL }, 4) == 0);
    CHECK(may(TOP "/d/in/cgroup.procs") == 0 && may(TOP "/d/cgroup.procs") == 5 && may(0) == 63);
    /* What it has, by number, and a descriptor from that. */
    uint64_t at = (uint64_t)(uintptr_t)ids;
    CHECK(bpf(PROG_QUERY, (uint32_t[]){ dir, GROUP_DEVICE, 0, 0, (uint32_t)at, (uint32_t)(at >> 32), 2 }, 7) == 0);
    CHECK(g_shared->count == 1 && ids[0] != 0 && ids[1] == 0);
    long again = bpf(PROG_BY_ID, ids, 1);
    CHECK(again >= 0 && bpf(PROG_BY_ID, (uint32_t[]){ 0xfffffff0u }, 1) == -E_NOENT);
    /* One in the place of another, and off. */
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, null, GROUP_DEVICE, SEVERAL | INSTEAD, (uint32_t)again }, 5) == 0);
    CHECK(may(TOP "/d/cgroup.procs") == 10);
    CHECK(bpf(PROG_DETACH, (uint32_t[]){ dir, zero, GROUP_DEVICE }, 3) == -E_NOENT);
    CHECK(bpf(PROG_DETACH, (uint32_t[]){ dir, null, GROUP_DEVICE }, 3) == 0 && may(TOP "/d/cgroup.procs") == 63);
    /* None is taken off unnamed where there are several, whether by a descriptor of nothing or by none. */
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, zero, GROUP_DEVICE, SEVERAL }, 4) == 0);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, null, GROUP_DEVICE, SEVERAL }, 4) == 0);
    CHECK(bpf(PROG_DETACH, (uint32_t[]){ dir, 999, GROUP_DEVICE }, 3) == -E_INVAL && may(TOP "/d/cgroup.procs") == 0);
    CHECK(bpf(PROG_DETACH, (uint32_t[]){ dir, zero, GROUP_DEVICE }, 3) == 0 && bpf(PROG_DETACH, (uint32_t[]){ dir, null, GROUP_DEVICE }, 3) == 0);
    /* What is no group, no program, and no program of this kind; and who may not. */
    long plain = sc4(LX_openat, AT, "/dev/null", RDONLY, 0);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ (uint32_t)plain, zero, GROUP_DEVICE, SEVERAL }, 4) == -9);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ dir, (uint32_t)plain, GROUP_DEVICE, SEVERAL }, 4) == -9);
    static struct insn runs_off = { 0xb7, 0, 0, 1 };
    at = (uint64_t)(uintptr_t)&runs_off;
    CHECK(bpf(PROG_LOAD, (uint32_t[]){ 15, 1, (uint32_t)at, (uint32_t)(at >> 32) }, 4) == -E_INVAL);
    CHECK(bpf(PROG_LOAD, (uint32_t[]){ 1, 1, (uint32_t)at, (uint32_t)(at >> 32) }, 4) == -E_INVAL && bpf(0, ids, 0) == -E_INVAL);
    CHECK(well(start(0, 0, nobody)));
    /* A group that goes takes its programs with it. */
    CHECK(rmdir_(TOP "/d/in") == 0 && rmdir_(TOP "/d") == 0);
    CHECK(bpf(PROG_ATTACH, (uint32_t[]){ in, zero, GROUP_DEVICE, SEVERAL }, 4) == -E_NOENT);
    sc1(LX_close, plain), sc1(LX_close, again), sc1(LX_close, zero), sc1(LX_close, null), sc1(LX_close, dir), sc1(LX_close, in);
}

int main(int argc, char **argv)
{
    (void)argc, (void)argv;
    g_shared = (struct shared *)sc6(LX_mmap, 0, 4096, 3, 0x21, -1, 0);
    if (made(TOP) != 0 || sc5(LX_mount, "none", TOP, "cgroup2", 0, 0) != 0) {
        lx_puts("lxcgroup: FAIL no cgroup2\n");
        return 1;
    }
    part("tree", tree);
    part("number", number);
    part("memory", memory);
    part("time", time_);
    part("stop", stop);
    part("watch", watch);
    part("devices", devices);
    part("view", view);
    CHECK(put(TOP "/cgroup.subtree_control", "-cpu -memory -pids") == 0);
    CHECK(sc2(LX_umount2, TOP, 0) == 0 && rmdir_(TOP) == 0);
    lx_puts(g_failed ? "lxcgroup: FAIL\n" : "lxcgroup: ok\n");
    return g_failed;
}
