/*
 * lxdev.c - The files programs open in /dev and /proc before they do
 * anything else (docs/compat/linux/testing.md). Freestanding, and passes on
 * Linux too, as root.
 *   devices   /dev/random, /dev/urandom, /dev/full, /dev/zero, and a seek in each
 *   shm       /dev/shm: shm_open's files, shared between processes
 *   names     /dev/fd, /dev/stdin, /proc/self/fd: a descriptor opened again
 *   maps      /proc/self/maps, statm, comm, mounts
 *   settings  /proc/sys
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_socketpair N(53, 199)
#define NR_memfd_create N(319, 279)

enum { E_NOENT = 2, E_BADF = 9 };

static const char one[] = "/tmp/lxdev.1";
static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxdev: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")


static int open_at(const char *path, int flags) { return (int)sc4(LX_openat, -100, path, flags, 0644); }

/* A small file whole, zero-terminated: its length, or an errno. */
static long slurp(const char *path, char *buf, long n)
{
    int f = open_at(path, 0);
    long got = 0, r;
    if (f < 0)
        return f;
    while (got < n - 1 && (r = sc3(LX_read, f, buf + got, n - 1 - got)) > 0)
        got += r;
    sc1(LX_close, f);
    buf[got] = 0;
    return got;
}

static int starts(const char *s, const char *with)
{
    while (*with)
        if (*s++ != *with++)
            return 0;
    return 1;
}

static const char *find(const char *s, const char *what)
{
    for (; *s; s++)
        if (starts(s, what))
            return s;
    return 0;
}

static unsigned long hex(const char **s)
{
    unsigned long v = 0;
    for (;; (*s)++) {
        char c = **s;
        if (c >= '0' && c <= '9')
            v = v * 16 + (unsigned long)(c - '0');
        else if (c >= 'a' && c <= 'f')
            v = v * 16 + (unsigned long)(c - 'a') + 10;
        else
            return v;
    }
}

static char text[32768], other[4096];

static void devices(void)
{
    static const char *const random[] = { "/dev/urandom", "/dev/random" };
    /* A machine with nothing to seed the generator from (make test-entropy): /dev/random would be waited for for ever. */
    long seeded = sc3(LX_getrandom, other, 1, 1 /* GRND_NONBLOCK */) == 1;
    int nb = open_at(random[1], LX_O_RDONLY | LX_O_NONBLOCK);
    CHECK(nb >= 0 && sc3(LX_read, nb, other, 16) == (seeded ? 16 : -11));
    sc1(LX_close, nb);
    for (int d = 0; d < 1 + seeded; d++) {
        int f = open_at(random[d], LX_O_RDWR), kinds = 0;
        uint64_t seen[4] = { 0, 0, 0, 0 };
        CHECK(f >= 0 && sc3(LX_read, f, text, 4096) == 4096);
        for (int i = 0; i < 4096; i++) {
            unsigned char b = (unsigned char)text[i];
            kinds += (seen[b / 64] >> (b % 64) & 1) == 0;
            seen[b / 64] |= 1ull << (b % 64);
        }
        CHECK(kinds > 200);
        CHECK(sc3(LX_read, f, other, 16) == 16 && sc3(LX_read, f, other + 16, 16) == 16);
        int same = 1;
        for (int i = 0; i < 16; i++)
            same &= other[i] == other[i + 16];
        CHECK(!same && sc3(LX_write, f, "stir", 4) == 4);
        sc1(LX_close, f);
    }
    int f = open_at("/dev/full", LX_O_RDWR);
    text[0] = text[99] = 1;
    CHECK(f >= 0 && sc3(LX_read, f, text, 100) == 100 && text[0] == 0 && text[99] == 0);
    CHECK(sc3(LX_write, f, "x", 1) == -28);
    sc1(LX_close, f);
    /* A program that has one of these for a file may seek in it, and is always at 0 (LX-48). */
    static const char *const flat[] = { "/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom" };
    for (int d = 0; d < 5; d++) {
        f = open_at(flat[d], LX_O_RDWR | LX_O_NONBLOCK);
        CHECK(f >= 0 && sc3(LX_lseek, f, -1, 2) == 0 && sc3(LX_lseek, f, 100, 0) == 0 && sc3(LX_lseek, f, 0, 1) == 0);
        CHECK(sc3(LX_lseek, f, 0, -1) == -22 && sc3(LX_lseek, f, 0, 5) == -22);   /* from nowhere */
        sc1(LX_close, f);
    }
    int ends[2];
    CHECK(sc2(LX_pipe2, ends, 0) == 0 && sc3(LX_lseek, ends[0], 0, 1) == -29);
    sc1(LX_close, ends[0]);
    sc1(LX_close, ends[1]);
}

static void shm(void)
{
    static const char path[] = "/dev/shm/lxdev.test";
    int f = open_at(path, LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC), st = -1;
    CHECK(f >= 0 && sc2(LX_ftruncate, f, 8192) == 0);
    volatile char *p = (volatile char *)sc6(LX_mmap, 0, 8192, 3, 1, f, 0);
    CHECK((long)p > 0);
    long c = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (c == 0) {
        int g = open_at(path, LX_O_RDWR);
        volatile char *q = (volatile char *)sc6(LX_mmap, 0, 8192, 3, 1, g, 0);
        q[5000] = 42;
        sc1(LX_exit_group, 0);
    }
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0 && p[5000] == 42);
    CHECK(sc3(LX_unlinkat, -100, path, 0) == 0 && open_at(path, 0) == -E_NOENT && p[5000] == 42);
    sc1(LX_close, f);
}

/* "/dev/fd/N" for a descriptor below 100. */
static const char *name_of(const char *dir, int fd)
{
    static char buf[32];
    char *b = buf;
    while (*dir)
        *b++ = *dir++;
    if (fd >= 10)
        *b++ = (char)('0' + fd / 10);
    *b++ = (char)('0' + fd % 10);
    *b = 0;
    return buf;
}

static void names(void)
{
    char c = 0;
    int f = open_at(one, LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC), p[2], s[2], g, m;
    CHECK(sc3(LX_write, f, "hello", 5) == 5);
    /* A file opened again starts at its beginning, and keeps nothing of the first. */
    g = open_at(name_of("/dev/fd/", f), 0);
    CHECK(g >= 0 && sc3(LX_read, g, &c, 1) == 1 && c == 'h' && sc3(LX_lseek, f, 0, 1) == 5);
    CHECK(sc3(LX_write, g, "x", 1) == -E_BADF);
    sc1(LX_close, g);
    /* As it does when its name is gone, and emptied when that is asked. */
    CHECK(sc3(LX_unlinkat, -100, one, 0) == 0);
    g = open_at(name_of("/proc/self/fd/", f), LX_O_RDWR);
    CHECK(g >= 0 && sc3(LX_read, g, &c, 1) == 1 && c == 'h');
    sc1(LX_close, g);
    g = open_at(name_of("/dev/fd/", f), LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC);
    CHECK(g >= 0 && sc3(LX_lseek, f, 0, 2) == 0);
    sc1(LX_close, g);
    m = (int)sc2(NR_memfd_create, "lxdev", 0);
    CHECK(m >= 0 && sc3(LX_write, m, "mem", 3) == 3);
    g = open_at(name_of("/proc/self/fd/", m), 0);
    CHECK(g >= 0 && sc3(LX_read, g, other, 9) == 3 && other[0] == 'm');
    sc1(LX_close, g);
    sc1(LX_close, m);
    /* A pipe by its reading end: how a shell hands a program <(command). */
    CHECK(sc2(LX_pipe2, p, 0) == 0 && sc3(LX_write, p[1], "pipe", 4) == 4);
    g = open_at(name_of("/dev/fd/", p[0]), 0);
    CHECK(g >= 0 && g != p[0] && sc3(LX_read, g, other, 9) == 4 && other[0] == 'p');
    sc1(LX_close, g);
    /* Standard output is a pipe or a file in every test there is. */
    int keep = (int)sc3(LX_fcntl, 1, LX_F_DUPFD, 50);
    CHECK(sc3(LX_dup3, p[1], 1, 0) == 1);
    g = open_at("/dev/stdout", 1 | LX_O_CREAT | LX_O_TRUNC);
    CHECK(g >= 0 && sc3(LX_write, g, "out", 3) == 3 && sc3(LX_read, p[0], other, 9) == 3 && other[0] == 'o');
    CHECK(sc3(LX_dup3, keep, 1, 0) == 1);
    sc1(LX_close, g);
    sc1(LX_close, keep);
    CHECK(sc4(NR_socketpair, 1, 1, 0, s) == 0 && open_at(name_of("/dev/fd/", s[0]), 0) == -6);
    for (int i = 0; i < 2; i++) {
        sc1(LX_close, p[i]);
        sc1(LX_close, s[i]);
    }
    CHECK(open_at(name_of("/dev/fd/", 77), 0) == -E_NOENT && open_at("/dev/fd/x", 0) == -E_NOENT);
    sc1(LX_close, f);
}

static int g_word = 1;

static void maps(void)
{
    char *q = (char *)sc6(LX_mmap, 0, 0x3000, 3, 0x22, -1, 0), onstack = 0;
    int data = 0, stack = 0, code = 0, gone = 0, ordered = 1, lines = 0;
    unsigned long last = 0;
    CHECK(sc2(LX_munmap, q + 0x1000, 0x1000) == 0);
    CHECK(slurp("/proc/self/maps", text, sizeof(text)) > 100);
    for (const char *s = text; *s; lines++) {
        unsigned long lo = hex(&s), hi;
        ordered &= *s == '-' && lo >= last;
        s++;
        hi = hex(&s);
        ordered &= *s == ' ' && hi > lo;
        last = hi;
        s++;
#define IN(p) ((unsigned long)(p) >= lo && (unsigned long)(p) < hi)
        data |= IN(&g_word) && s[0] == 'r' && s[1] == 'w' && s[3] == 'p';
        stack |= IN(&onstack) && s[1] == 'w' && s[2] == '-';
        code |= IN(maps) && s[0] == 'r' && s[1] == '-' && s[2] == 'x';
        gone |= IN(q + 0x1000);
        while (*s && *s != '\n')
            s++;
        s += *s != 0;
    }
    CHECK(ordered && lines >= 4 && data && stack && code && !gone && find(text, "[stack]") != 0);
    /* As Valkey does on ARM64: a page that was written, and that a fork left with two processes, is shared and dirty. */
    *q = 1;
    long pid = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (pid == 0) {
        int fd = (int)sc4(LX_openat, -100, "/proc/self/smaps", 0, 0), found = 0;
        long at = 0, n;
        while ((n = sc4(LX_pread64, fd, text, sizeof(text) - 1, at)) > 0 && !found) {
            text[n] = 0;
            const char *s = text, *line = text;
            unsigned long lo = 0;
            for (; *s; s++)
                if (*s == '\n')
                    line = s + 1;
            at += line - text;   /* whole lines */
            text[line - text] = 0;
            for (s = text; *s && !found; s++) {
                const char *h = s;
                unsigned long v = hex(&h);
                if (*h == '-')
                    lo = v;
                if (lo == (unsigned long)q && starts(s, "Shared_Dirty:"))
                    found = starts(s, "Shared_Dirty:          4 kB");
                while (*s && *s != '\n')
                    s++;
            }
        }
        sc1(LX_exit_group, found ? 0 : 1);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, pid, &st, 0, 0) == pid && st == 0);
    CHECK(slurp("/proc/self/statm", other, sizeof(other)) > 10 && other[0] >= '1' && other[0] <= '9');
    CHECK(slurp("/proc/self/comm", other, sizeof(other)) == 6 && starts(other, "lxdev\n"));
    CHECK(slurp("/proc/self/mounts", text, sizeof(text)) > 10 && find(text, " /proc ") != 0);
    sc2(LX_munmap, q, 0x3000);
}

static void settings(void)
{
    CHECK(slurp("/proc/sys/kernel/ostype", other, sizeof(other)) == 6 && starts(other, "Linux\n"));
    CHECK(slurp("/proc/sys/kernel/osrelease", other, sizeof(other)) > 3 && other[0] >= '1' && other[0] <= '9');
    CHECK(slurp("/proc/sys/kernel/random/boot_id", text, 100) == 37 && slurp("/proc/sys/kernel/random/boot_id", other, 100) == 37);
    CHECK(starts(text, other) && text[8] == '-' && text[14] == '4' && text[36] == '\n');
    CHECK(slurp("/proc/sys/kernel/random/uuid", text, 100) == 37 && !starts(text, other) && text[14] == '4');
    CHECK(slurp("/proc/sys/net/core/somaxconn", other, sizeof(other)) >= 3);
    CHECK(slurp("/proc/sys/vm/overcommit_memory", other, sizeof(other)) == 2 && other[0] >= '0' && other[0] <= '2');
    CHECK(slurp("/proc/sys/kernel/../fs/nr_open", other, sizeof(other)) >= 4);
    CHECK(slurp("/proc/sys/kernel/none", other, sizeof(other)) == -E_NOENT);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxdev", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("devices", devices);
    part("shm", shm);
    part("names", names);
    part("maps", maps);
    part("settings", settings);
    sc3(LX_unlinkat, -100, one, 0);
    lx_puts(g_failed ? "lxdev: FAIL\n" : "lxdev: ok\n");
    return g_failed;
}
