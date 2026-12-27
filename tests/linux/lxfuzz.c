/*
 * lxfuzz.c - Random Linux system calls, to find what stops the kernel (tools/call-fuzz-probe.py,
 * docs/compat/linux/testing.md). For a virtual machine alone: as root it does damage there, and on
 * another Linux too.
 *
 *     lxfuzz [FIRST [CHILDREN [CALLS [UID [THREADS [v]]]]]]
 *
 * Each seed from FIRST on is a child of its own with descriptors of every kind, memory full of words
 * that mean something to one call or another, and the user UID (1000 when none is given). It makes CALLS calls
 * with numbers, addresses, descriptors and odd values, and is killed when it takes longer than half
 * a second. With THREADS above 1, that many threads of it do so at once, on the same memory and
 * descriptors. The same seed makes the same calls, but threads meet in another way each time. With
 * `v` each call and its answer are printed.
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif

/* Not called: they end the child or what watches it, make children nobody kills, or wait for a signal. */
static const short g_never[] = {
    N(60, 93), N(231, 94), N(56, 220), N(57, -1), N(58, -1), 435 /* clone3 */, N(62, 129), N(200, 130),
    N(234, 131), N(297, 240), N(129, 138), 424 /* pidfd_send_signal */, N(109, 154), N(112, 157),
    N(15, 139), N(34, -1), N(169, 142) /* reboot */,
};

enum { MEMORY = 1 << 18, PATHS = 64, DESCRIPTORS = 28, THREADS = 8 };

static uint8_t *g_memory;
static uint64_t g_seed, g_calls;
static int g_out = 1, g_loud;

/* The numbers of one thread. */
static uint64_t next(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static void put(const char *s) { sc3(LX_write, g_out, s, lx_strlen(s)); }

static void number(uint64_t v, unsigned base)
{
    char b[24];
    int i = sizeof(b) - 1;
    b[i] = '\0';
    do
        b[--i] = "0123456789abcdef"[v % base];
    while ((v /= base) != 0);
    put(b + i);
}

static uint64_t parse(const char *s)
{
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (uint64_t)(*s++ - '0');
    return v;
}

static const uint64_t g_odd[] = {
    0, 1, 2, 3, 4, 7, 8, 16, 24, 31, 32, 33, 63, 64, 65, 100, 127, 128, 255, 256, 1000, 1023, 1024, 4095, 4096, 4097,
    8192, 65535, 65536, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000, 0x7fffffffffffffff, 0x8000000000000000,
    ~0ull, ~0ull - 1, ~0ull - 4095, -100ull /* AT_FDCWD */, 0x7ffffffff000, 0xffff800000000000,
};

static uint64_t odd(uint64_t *s) { return g_odd[next(s) % (sizeof(g_odd) / sizeof(g_odd[0]))]; }

static uint64_t value(uint64_t *s)
{
    uint64_t kind = next(s) % 100;
    if (kind < 30)
        return next(s) % DESCRIPTORS;
    if (kind < 65)
        return (uint64_t)(uintptr_t)g_memory + (next(s) % 4 ? next(s) % PATHS * 1024 : next(s) % MEMORY);
    if (kind < 85)
        return odd(s);
    if (kind < 93)
        return 1ull << next(s) % 64;
    return kind < 97 ? next(s) & next(s) & next(s) : next(s);
}

/* Words of structures everywhere, and names of files at the start of some of the pieces that value(s) points to. */
static void fill(uint64_t *s)
{
    static const char *const names[] = {
        "/tmp/lxfuzz/a", "/tmp/lxfuzz/b", "/tmp/lxfuzz", "/tmp/lxfuzz/d/e", "a", "b/c", "..", "", "/", "/proc",
        "/proc/self", "/proc/self/status", "/proc/self/maps", "/proc/self/fd/3", "/proc/1/stat", "/sys",
        "/sys/class/net", "/etc/passwd", "/dev/null", "/dev/zero", "/dev/ptmx", "/dev/tty", "/dev/random", "/dev/shm/x",
    };
    uint64_t *words = (uint64_t *)(void *)g_memory;
    for (int i = 0; i < MEMORY / 8; i++) {
        uint64_t kind = next(s) % 8;
        words[i] = kind < 3 ? 0 : kind < 5 ? next(s) % 16 : kind < 6 ? value(s)
                 : kind < 7 ? next(s) % 64 | next(s) % 64 << 32 : (uint32_t)odd(s) | odd(s) << 32;
    }
    for (int i = 0; i < PATHS; i += 1 + (int)(next(s) % 4)) {
        const char *from = names[next(s) % (sizeof(names) / sizeof(names[0]))];
        for (uint8_t *to = g_memory + i * 1024; (*to++ = (uint8_t)*from++) != 0;)
            ;
    }
}

static void descriptors(void)
{
    enum { UNIX = 1, INET = 2, INET6 = 10, NETLINK = 16, STREAM = 1, DGRAM = 2, RAW = 3, PACKETS = 5, LATER = 0x800 };
    static const short sockets[][2] = { { INET, STREAM }, { INET, DGRAM }, { INET6, DGRAM }, { INET6, STREAM },
                                        { UNIX, STREAM }, { NETLINK, RAW } };
    static const char *const files[] = { "/tmp/lxfuzz/a", "/proc/self/mem", "/dev/ptmx", "/proc/self/status" };
    int p[2];
    uint64_t every = ~0ull;
    if (g_loud)
        g_out = (int)sc3(LX_fcntl, 1, 0 /* F_DUPFD */, 100);
    sc2(N(293, 59) /* pipe2 */, p, LATER);
    sc2(N(293, 59), p, 0);
    sc2(N(290, 19) /* eventfd2 */, 1, LATER);
    sc2(N(283, 85) /* timerfd_create */, 1, LATER);
    sc4(N(289, 74) /* signalfd4 */, -1, &every, 8, LATER);
    long set = sc1(N(291, 20) /* epoll_create1 */, 0);
    for (unsigned i = 0; i < sizeof(sockets) / sizeof(sockets[0]); i++)
        sc3(LX_socket, sockets[i][0], sockets[i][1] | LATER, 0);
    sc4(N(53, 199) /* socketpair */, UNIX, STREAM | LATER, 0, p);
    sc4(N(53, 199), UNIX, PACKETS | LATER, 0, p);
    sc2(N(319, 279) /* memfd_create */, "m", 3);
    sc1(N(294, 26) /* inotify_init1 */, LATER);
    for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        sc4(LX_openat, -100, files[i], i == 3 ? 0 : 0102 /* O_RDWR | O_CREAT */, 0600);
    sc4(LX_openat, -100, "/tmp/lxfuzz", N(0200000, 040000) /* O_DIRECTORY */, 0);
    sc4(LX_openat, -100, "/tmp/lxfuzz", 010000000 /* O_PATH */, 0);
    for (int i = 3; i < 20; i++) {
        uint32_t event[4] = { 5, (uint32_t)i, (uint32_t)i, 0 };
        sc4(N(233, 21) /* epoll_ctl */, set, 1, i, event);
    }
}

static int calls(void *arg)
{
    uint64_t state = (g_seed + (uint64_t)(uintptr_t)arg * 1000003) * 0x9e3779b97f4a7c15ull + 1, *s = &state;
    for (int i = 0; i < 8; i++)
        next(s);
    fill(s);
    for (uint64_t k = 0; k < g_calls; k++) {
        uint64_t a[6];
        long nr = (long)(next(s) % 8 ? next(s) % N(336, 292) : 424 + next(s) % 45);
        int never = 0;
        for (unsigned i = 0; i < sizeof(g_never) / sizeof(g_never[0]); i++)
            never |= g_never[i] == nr;
        if (never)
            continue;
        if (next(s) % 16 == 0)
            fill(s);
        for (int i = 0; i < 6; i++)
            a[i] = value(s);
        if (g_loud) {
            number(k, 10);
            put(": call ");
            number((uint64_t)nr, 10);
            for (int i = 0; i < 6; i++) {
                put(" ");
                number(a[i], 16);
            }
            put("\n");
        }
        long rc = lx_syscall6(nr, (long)a[0], (long)a[1], (long)a[2], (long)a[3], (long)a[4], (long)a[5]);
        if (g_loud) {
            put("  = ");
            number((uint64_t)rc, 16);
            put("\n");
        }
    }
    return 0;
}

static void child(uint64_t uid, uint64_t threads)
{
    static uint8_t stacks[THREADS][16384] __attribute__((aligned(16)));
    sc0(N(112, 157) /* setsid */);
    sc1(N(80, 49) /* chdir */, "/tmp/lxfuzz");
    descriptors();
    if (uid != 0) {
        sc2(N(116, 159) /* setgroups */, 0, 0);
        sc1(N(106, 144) /* setgid */, uid);
        sc1(N(105, 146) /* setuid */, uid);
    }
    for (uint64_t i = 1; i < threads && i < THREADS; i++)
        lx_clone(calls, stacks[i] + sizeof(stacks[i]), (void *)(uintptr_t)i,
                 0x10f00 /* CLONE_VM | FS | FILES | SIGHAND | THREAD */, 0, 0, 0);
    calls(0);
    lx_exit(0);
}

int main(int argc, char **argv)
{
    uint64_t first = argc > 1 ? parse(argv[1]) : 1, children = argc > 2 ? parse(argv[2]) : 50;
    uint64_t uid = argc > 4 ? parse(argv[4]) : 1000, threads = argc > 5 ? parse(argv[5]) : 1;
    g_calls = argc > 3 ? parse(argv[3]) : 1000;
    g_loud = argc > 6;
    g_memory = (uint8_t *)sc6(LX_mmap, 0, MEMORY, 3, 0x22, -1, 0);
    sc3(N(258, 34) /* mkdirat */, -100, "/tmp/lxfuzz", 0777);
    sc3(N(268, 53) /* fchmodat */, -100, "/tmp/lxfuzz", 01777);
    uint64_t ended = 0, faulted = 0, killed = 0;
    for (uint64_t s = first; s < first + children; s++) {
        if ((s - first) % 10 == 0) {
            put("lxfuzz: seed ");
            number(s, 10);
            put("\n");
        }
        long pid = sc5(LX_clone, 17 /* SIGCHLD */, 0, 0, 0, 0), got = 0;
        int status = 0;
        if (pid == 0) {
            g_seed = s;
            child(uid, threads);
        }
        for (int i = 0; i < 45 && got == 0; i++) {
            struct { long sec, nsec; } t = { 0, i < 20 ? 2000000 : 20000000 };
            sc2(LX_nanosleep, &t, 0);
            got = sc4(LX_wait4, pid, &status, 1 /* WNOHANG */, 0);
        }
        if (got == 0) {
            sc2(LX_kill, pid, 9);
            sc4(LX_wait4, pid, &status, 0, 0);
            killed++;
        } else if ((status & 0x7f) != 0) {
            faulted++;
        } else {
            ended++;
        }
    }
    put("lxfuzz: ended ");
    number(ended, 10);
    put(", faulted ");
    number(faulted, 10);
    put(", killed ");
    number(killed, 10);
    put("\nlxfuzz: done\n");
    return 0;
}
