/*
 * lxcalls.c - The calls everyday programs make past reading and writing
 * (docs/compat/linux/testing.md): web servers and file tools copy with
 * sendfile and copy_file_range, databases set a file's size with
 * fallocate, shells and init systems wait with waitid. Freestanding, and
 * passes on Linux too.
 *   copy    sendfile, copy_file_range, preadv, pwritev and their second forms
 *   size    fallocate, truncate, the advisory calls, syncfs
 *   names   faccessat, faccessat2, renameat2, close_range
 *   list    getdents64 of many short names and of /proc, in buffers of several sizes, and of a directory that
 *           its reader changes
 *   wait    wait4 for a process group, waitid, rt_sigtimedwait
 *   sched   sched_*, getcpu, membarrier's query, prctl's names
 *   memory  madvise(MADV_DONTNEED), mlock and its family
 *   caps    capget, capset
 *   everyone  every process of a user's signalled at once, on CosmoOS alone
 *   socket  getsockopt's SO_TYPE, SO_DOMAIN, SO_PROTOCOL and SO_ACCEPTCONN
 *   clock   adjtimex, clock_adjtime
 *   others  what a user is told of names in another's directory: mkdir -p
 *           goes by EEXIST where the directory cannot be written
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_sendfile N(40, 71)
#define NR_uname N(63, 160)
#define NR_geteuid N(107, 175)
#define NR_copy_file_range N(326, 285)
#define NR_preadv N(295, 69)
#define NR_pwritev N(296, 70)
#define NR_preadv2 N(327, 286)
#define NR_pwritev2 N(328, 287)
#define NR_fallocate N(285, 47)
#define NR_truncate N(76, 45)
#define NR_fadvise64 N(221, 223)
#define NR_readahead N(187, 213)
#define NR_sync_file_range N(277, 84)
#define NR_syncfs N(306, 267)
#define NR_faccessat N(269, 48)
#define NR_faccessat2 439
#define NR_renameat2 N(316, 276)
#define NR_close_range 436
#define NR_waitid N(247, 95)
#define NR_rt_sigtimedwait N(128, 137)
#define NR_sched_setparam N(142, 118)
#define NR_sched_getparam N(143, 121)
#define NR_sched_setscheduler N(144, 119)
#define NR_sched_getscheduler N(145, 120)
#define NR_sched_max N(146, 125)
#define NR_sched_min N(147, 126)
#define NR_sched_rr N(148, 127)
#define NR_getcpu N(309, 168)
#define NR_membarrier N(324, 283)
#define NR_mlock N(149, 228)
#define NR_munlock N(150, 229)
#define NR_mlockall N(151, 230)
#define NR_munlockall N(152, 231)
#define NR_mlock2 N(325, 284)
#define NR_capget N(125, 90)
#define NR_capset N(126, 91)
#define NR_personality N(135, 92)
#define NR_madvise N(28, 233)
#define NR_prctl N(157, 167)
#define NR_getxattr N(191, 8)
#define NR_setpgid N(109, 154)
#define NR_kill N(62, 129)
#define NR_getpid N(39, 172)
#define NR_getuid N(102, 174)
#define NR_socketpair N(53, 199)
#define NR_adjtimex N(159, 171)
#define NR_clock_adjtime N(305, 266)
#define NR_mkdirat N(258, 34)
#define NR_mknodat N(259, 33)
#define NR_linkat N(265, 37)
#define NR_symlinkat N(266, 36)

enum { E_PERM = 1, E_NOENT = 2, E_SRCH = 3, E_BADF = 9, E_CHILD = 10, E_AGAIN = 11, E_NOMEM = 12, E_ACCES = 13,
       E_FAULT = 14, E_EXIST = 17, E_ISDIR = 21, E_INVAL = 22, E_SPIPE = 29, E_OPNOTSUPP = 95 };

static const char one[] = "/tmp/lxcalls.1", two[] = "/tmp/lxcalls.2";
static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxcalls: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static int open_new(const char *path)
{
    return (int)sc4(LX_openat, -100, path, LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC, 0644);
}

static long size_of(int f)
{
    long at = sc3(LX_lseek, f, 0, 1), end = sc3(LX_lseek, f, 0, 2);
    sc3(LX_lseek, f, at, 0);
    return end;
}

static int all(const char *p, long n, char c)
{
    for (long i = 0; i < n; i++)
        if (p[i] != c)
            return 0;
    return 1;
}

static int all_equal(const char *a, const char *b, long n)
{
    for (long i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static char big[200000], back[200000];

static void copies(void)
{
    int a = open_new(one), b = open_new(two), p[2] = { -1, -1 }, s[2] = { -1, -1 };
    long off = 100;
    CHECK(a >= 0 && b >= 0);
    for (unsigned long i = 0; i < sizeof(big); i++)
        big[i] = (char)('a' + i % 23);
    CHECK(sc3(LX_write, a, big, sizeof(big)) == sizeof(big));

    /* A file to a file, at an offset of the program's: the position stays. */
    CHECK(sc4(NR_sendfile, b, a, &off, 1000) == 1000 && off == 1100);
    CHECK(sc3(LX_lseek, a, 0, 1) == sizeof(big) && size_of(b) == 1000);
    CHECK(sc4(LX_pread64, b, back, 1000, 0) == 1000 && back[0] == big[100] && back[999] == big[1099]);
    /* Without one the position is used and moves; at the end there is nothing. */
    CHECK(sc4(NR_sendfile, b, a, 0, 10) == 0);
    CHECK(sc3(LX_lseek, a, 5, 0) == 5 && sc4(NR_sendfile, b, a, 0, sizeof(big)) == (long)sizeof(big) - 5);
    CHECK(sc3(LX_lseek, a, 0, 1) == sizeof(big) && size_of(b) == 1000 + (long)sizeof(big) - 5);
    /* To a pipe and to a socket. */
    CHECK(sc2(LX_pipe2, p, 0) == 0 && sc4(NR_socketpair, 1, 1, 0, s) == 0);
    off = 0;
    CHECK(sc4(NR_sendfile, p[1], a, &off, 300) == 300 && sc3(LX_read, p[0], back, 500) == 300 && back[299] == big[299]);
    CHECK(sc4(NR_sendfile, s[0], a, &off, 300) == 300 && sc3(LX_read, s[1], back, 500) == 300 && back[0] == big[300]);
    CHECK(off == 600);
    CHECK(sc4(NR_sendfile, b, p[0], 0, 10) == -E_INVAL && sc4(NR_sendfile, b, 99, 0, 10) == -E_BADF);
    CHECK(sc4(NR_sendfile, 99, a, 0, 10) == -E_BADF && sc4(NR_sendfile, b, a, 8, 10) == -E_FAULT);
    off = -1;
    CHECK(sc4(NR_sendfile, b, a, &off, 10) == -E_INVAL);

    {
        long in = 10, out = 5;
        CHECK(sc2(LX_ftruncate, b, 0) == 0 && sc3(LX_lseek, b, 0, 0) == 0);
        CHECK(sc6(NR_copy_file_range, a, &in, b, &out, 100, 0) == 100 && in == 110 && out == 105);
        CHECK(sc4(LX_pread64, b, back, 200, 0) == 105 && all(back, 5, 0) && back[5] == big[10] && back[104] == big[109]);
        in = 0, out = 50;
        CHECK(sc6(NR_copy_file_range, a, &in, a, &out, 100, 0) == -E_INVAL);   /* it would read what it writes */
        out = 100000;
        CHECK(sc6(NR_copy_file_range, a, &in, a, &out, 100, 0) == 100);
        in = sizeof(big);
        CHECK(sc6(NR_copy_file_range, a, &in, b, &out, 100, 0) == 0);          /* the end */
        CHECK(sc6(NR_copy_file_range, a, 0, b, 0, 100, 1) == -E_INVAL && sc6(NR_copy_file_range, p[0], 0, b, 0, 1, 0) == -E_INVAL);
        /* Both positions move. */
        CHECK(sc3(LX_lseek, a, 0, 0) == 0 && sc3(LX_lseek, b, 0, 0) == 0);
        CHECK(sc6(NR_copy_file_range, a, 0, b, 0, 7, 0) == 7 && sc3(LX_lseek, a, 0, 1) == 7 && sc3(LX_lseek, b, 0, 1) == 7);
    }
    {
        struct { const void *base; unsigned long len; } v[3] = { { "abc", 3 }, { "", 0 }, { "defg", 4 } },
                                                         r[2] = { { back, 2 }, { back + 10, 9 } };
        CHECK(sc2(LX_ftruncate, b, 0) == 0 && sc3(LX_lseek, b, 0, 0) == 0);
        CHECK(sc5(NR_pwritev, b, v, 3, 4, 0) == 7 && size_of(b) == 11 && sc3(LX_lseek, b, 0, 1) == 0);
        CHECK(sc5(NR_preadv, b, r, 2, 3, 0) == 8 && back[0] == 0 && back[1] == 'a' && back[10] == 'b' && back[15] == 'g');
        CHECK(sc5(NR_preadv, b, r, 2, -1, 0) == -E_INVAL && sc5(NR_preadv, b, r, -1, 0, 0) == -E_INVAL);
        /* -1 in the second forms is the position. */
        CHECK(sc6(NR_pwritev2, b, v, 1, -1, 0, 0) == 3 && sc3(LX_lseek, b, 0, 1) == 3);
        CHECK(sc6(NR_pwritev2, b, v, 1, 0, 0, 2) == 3 && sc6(NR_preadv2, b, r, 1, 0, 0, 0) == 2 && back[0] == 'a');
        CHECK(sc6(NR_preadv2, b, r, 1, 0, 0, 0x8000) == -E_OPNOTSUPP);
    }
    for (int i = 0; i < 2; i++) {
        sc1(LX_close, p[i]);
        sc1(LX_close, s[i]);
    }
    sc1(LX_close, a);
    sc1(LX_close, b);
}

static void sizes(void)
{
    int a = open_new(one), p[2] = { -1, -1 };
    CHECK(sc3(LX_write, a, big, 10000) == 10000 && sc2(LX_pipe2, p, 0) == 0);
    CHECK(sc4(NR_fallocate, a, 0, 5000, 100) == 0 && size_of(a) == 10000);      /* never shorter */
    CHECK(sc4(NR_fallocate, a, 1, 0, 50000) == 0 && size_of(a) == 10000);       /* KEEP_SIZE */
    CHECK(sc4(NR_fallocate, a, 0, 0, 50000) == 0 && size_of(a) == 50000);
    CHECK(sc4(LX_pread64, a, back, 50000, 0) == 50000 && back[9999] == big[9999] && all(back + 10000, 40000, 0));
    CHECK(sc4(NR_fallocate, a, 3, 4096, 4096) == 0 && size_of(a) == 50000);     /* PUNCH_HOLE */
    CHECK(sc4(LX_pread64, a, back, 10000, 0) == 10000 && back[4095] == big[4095] && all(back + 4096, 4096, 0) &&
          back[8192] == big[8192]);
    CHECK(sc4(NR_fallocate, a, 0, -1, 10) == -E_INVAL && sc4(NR_fallocate, a, 0, 0, 0) == -E_INVAL);
    CHECK(sc4(NR_fallocate, a, 2, 0, 10) == -E_OPNOTSUPP && sc4(NR_fallocate, p[1], 0, 0, 10) == -E_SPIPE);
    CHECK(sc4(NR_fallocate, 99, 0, 0, 10) == -E_BADF);
    CHECK(sc2(NR_truncate, one, 123) == 0 && size_of(a) == 123 && sc2(NR_truncate, one, 456) == 0 && size_of(a) == 456);
    CHECK(sc2(NR_truncate, one, -1) == -E_INVAL && sc2(NR_truncate, "/tmp/lxcalls.none", 1) == -E_NOENT);
    CHECK(sc2(NR_truncate, "/tmp", 1) == -E_ISDIR);
    for (long i = 0; i <= 5; i++)
        CHECK(sc4(NR_fadvise64, a, 0, 0, i) == 0);
    CHECK(sc4(NR_fadvise64, a, 0, 0, 77) == -E_INVAL && sc4(NR_fadvise64, p[0], 0, 0, 0) == -E_SPIPE);
    CHECK(sc4(NR_fadvise64, 99, 0, 0, 0) == -E_BADF);
    CHECK(sc3(NR_readahead, a, 0, 4096) == 0 && sc3(NR_readahead, 99, 0, 4096) == -E_BADF);
    CHECK(sc4(NR_sync_file_range, a, 0, 0, 7) == 0 && sc4(NR_sync_file_range, a, 0, 0, 8) == -E_INVAL);
    CHECK(sc4(NR_sync_file_range, p[0], 0, 0, 0) == -E_SPIPE);
    CHECK(sc1(NR_syncfs, a) == 0 && sc1(NR_syncfs, 99) == -E_BADF);
    sc1(LX_close, a);
    sc1(LX_close, p[0]);
    sc1(LX_close, p[1]);
}

static void names(void)
{
    int a = open_new(one), b;
    CHECK(sc3(NR_faccessat, -100, one, 0) == 0 && sc3(NR_faccessat, -100, one, 6) == 0);
    CHECK(sc3(NR_faccessat, -100, one, 1) == -E_ACCES);       /* no x bit, for root too */
    CHECK(sc3(NR_faccessat, -100, "/tmp", 7) == 0 && sc3(NR_faccessat, -100, "/tmp/lxcalls.none", 0) == -E_NOENT);
    CHECK(sc3(NR_faccessat, -100, one, 8) == -E_INVAL);
    CHECK(sc4(NR_faccessat2, -100, one, 4, 0x200) == 0 && sc4(NR_faccessat2, -100, one, 1, 0x200) == -E_ACCES);
    CHECK(sc4(NR_faccessat2, -100, one, 4, 0x1) == -E_INVAL);

    sc3(LX_unlinkat, -100, two, 0);
    CHECK(sc5(NR_renameat2, -100, one, -100, two, 1) == 0 && sc3(NR_faccessat, -100, one, 0) == -E_NOENT);
    b = open_new(one);
    CHECK(sc5(NR_renameat2, -100, one, -100, two, 1) == -E_EXIST && sc3(NR_faccessat, -100, one, 0) == 0);
    CHECK(sc5(NR_renameat2, -100, one, -100, two, 0) == 0 && sc3(NR_faccessat, -100, one, 0) == -E_NOENT);
    CHECK(sc5(NR_renameat2, -100, two, -100, one, 8) == -E_INVAL);

    /* Marked, then closed; the slots between need hold nothing. */
    CHECK(sc3(LX_fcntl, a, LX_F_DUPFD, 40) == 40 && sc3(LX_fcntl, a, LX_F_DUPFD, 45) == 45);
    CHECK(sc3(NR_close_range, 40, 45, 4) == 0 && sc3(LX_fcntl, 40, LX_F_GETFD, 0) == 1 && sc3(LX_fcntl, a, LX_F_GETFD, 0) == 0);
    CHECK(sc3(NR_close_range, 41, 0xFFFFFFFF, 0) == 0 && sc3(LX_fcntl, 45, LX_F_GETFD, 0) == -E_BADF);
    CHECK(sc3(LX_fcntl, 40, LX_F_GETFD, 0) == 1 && sc3(NR_close_range, 40, 39, 0) == -E_INVAL);
    CHECK(sc3(NR_close_range, 40, 40, 0) == 0 && sc3(LX_fcntl, 40, LX_F_GETFD, 0) == -E_BADF);
    CHECK(sc4(NR_getxattr, two, "user.x", back, 10) < 0);
    sc1(LX_close, a);
    sc1(LX_close, b);
}

static long child(void)
{
#if defined(__x86_64__)
    return sc5(LX_clone, 17, 0, 0, 0, 0);
#else
    return sc5(LX_clone, 17, 0, 0, 0, 0);
#endif
}

static void nap(long ms)
{
    struct lx_timespec t = { ms / 1000, ms % 1000 * 1000000 };
    sc2(LX_nanosleep, &t, 0);
}

static void waits(void)
{
    int si[32], st = 0;
    long own, grouped;
    /* One of the caller's group, one of its own: each found by its group alone. */
    own = child();
    if (own == 0)
        sc1(LX_exit_group, 5);
    grouped = child();
    if (grouped == 0) {
        sc2(NR_setpgid, 0, 0);
        nap(100);
        sc1(LX_exit_group, 6);
    }
    sc2(NR_setpgid, grouped, grouped);
    CHECK(sc4(LX_wait4, -grouped, &st, 0, 0) == grouped && st == 6 << 8);
    CHECK(sc4(LX_wait4, -grouped, &st, 0, 0) == -E_CHILD);
    CHECK(sc4(LX_wait4, 0, &st, 0, 0) == own && st == 5 << 8);
    CHECK(sc4(LX_wait4, 0, &st, 0, 0) == -E_CHILD);

    own = child();
    if (own == 0) {
        for (;;)
            nap(1000);
    }
    si[0] = si[4] = 77;
    CHECK(sc5(NR_waitid, 1, own, si, 4 | 1, 0) == 0 && si[0] == 0 && si[4] == 0);       /* WEXITED | WNOHANG: not yet */
    sc2(NR_kill, own, 19);
    CHECK(sc5(NR_waitid, 1, own, si, 2 | 0x1000000, 0) == 0 && si[0] == 17 && si[2] == 5 && si[4] == own && si[6] == 19);
    CHECK(sc5(NR_waitid, 1, own, si, 2, 0) == 0 && si[2] == 5);                          /* WNOWAIT left the stop */
    CHECK(sc5(NR_waitid, 1, own, si, 2 | 1, 0) == 0 && si[4] == 0);                      /* and this took it */
    sc2(NR_kill, own, 18);
    CHECK(sc5(NR_waitid, 1, own, si, 8, 0) == 0 && si[2] == 6 && si[6] == 18);
    sc2(NR_kill, own, 9);
    CHECK(sc5(NR_waitid, 0, 0, si, 4 | 0x1000000, 0) == 0 && si[2] == 2 && si[6] == 9 && si[4] == own);
    CHECK(sc5(NR_waitid, 1, own, si, 2 | 1, 0) == -E_CHILD);                             /* it will not stop now */
    CHECK(sc5(NR_waitid, 1, own, si, 4, 0) == 0 && si[2] == 2 && si[4] == own);
    CHECK(sc5(NR_waitid, 1, own, si, 4, 0) == -E_CHILD);
    if (sc1(NR_getuid, 0) == 0) {   /* the uid reported is the child's own, not its parent's */
        own = child();
        if (own == 0) {
            sc3(LX_setresuid, 1234, 1234, 1234);
            sc1(LX_exit_group, 0);
        }
        CHECK(sc5(NR_waitid, 1, own, si, 4, 0) == 0 && si[4] == own && si[5] == 1234);
    }
    CHECK(sc5(NR_waitid, 0, 0, si, 0, 0) == -E_INVAL && sc5(NR_waitid, 9, 0, si, 4, 0) == -E_INVAL);

    {
        uint64_t set = 1ull << (10 - 1), none = 0, old = 0;   /* SIGUSR1 */
        struct lx_timespec zero = { 0, 0 }, some = { 0, 30000000 }, most = { 5, 0 };
        CHECK(sc4(LX_rt_sigprocmask, 0, &set, &old, 8) == 0);
        CHECK(sc4(NR_rt_sigtimedwait, &set, si, &zero, 8) == -E_AGAIN);
        CHECK(sc4(NR_rt_sigtimedwait, &set, si, &some, 8) == -E_AGAIN);
        sc2(NR_kill, sc1(NR_getpid, 0), 10);
        CHECK(sc4(NR_rt_sigtimedwait, &set, si, &zero, 8) == 10 && si[0] == 10 && si[2] == 0 && si[4] == sc1(NR_getpid, 0));
        CHECK(sc4(NR_rt_sigtimedwait, &set, 0, &zero, 8) == -E_AGAIN);
        own = child();
        if (own == 0) {
            nap(50);
            sc2(NR_kill, sc1(LX_getppid, 0), 10);
            sc1(LX_exit_group, 0);
        }
        CHECK(sc4(NR_rt_sigtimedwait, &set, 0, &most, 8) == 10);   /* one that comes while it waits */
        CHECK(sc4(LX_wait4, own, 0, 0, 0) == own);
        CHECK(sc4(NR_rt_sigtimedwait, &set, 0, 0, 7) == -E_INVAL && sc4(NR_rt_sigtimedwait, 8, 0, 0, 8) == -E_FAULT);
        CHECK(sc4(LX_rt_sigprocmask, 2, &old, 0, 8) == 0);
        (void)none;
    }
}

static void sched(void)
{
    int prio = 9, rt = 5;
    unsigned cpu = 999, node = 999;
    struct lx_timespec t = { 9, 9 };
    char name[16];
    prio = 9;
    CHECK(sc1(NR_sched_getscheduler, 0) == 0 && sc2(NR_sched_getparam, 0, &prio) == 0 && prio == 0);
    CHECK(sc2(NR_sched_setparam, 0, &prio) == 0 && sc2(NR_sched_setparam, 0, &rt) == -E_INVAL);
    CHECK(sc3(NR_sched_setscheduler, 0, 0, &prio) == 0 && sc3(NR_sched_setscheduler, 0, 99, &prio) == -E_INVAL);
    CHECK(sc1(NR_sched_getscheduler, 999999) == -E_SRCH && sc1(NR_sched_getscheduler, -1) == -E_INVAL);
    CHECK(sc1(NR_sched_max, 1) == 99 && sc1(NR_sched_min, 1) == 1 && sc1(NR_sched_max, 0) == 0);
    CHECK(sc1(NR_sched_max, 77) == -E_INVAL);
    CHECK(sc2(NR_sched_rr, 0, &t) == 0 && t.tv_sec == 0 && t.tv_nsec >= 0);
    CHECK(sc3(NR_getcpu, &cpu, &node, 0) == 0 && cpu < 256 && node == 0 && sc3(NR_getcpu, 0, 0, 0) == 0);
    CHECK(sc3(NR_membarrier, 0, 0, 0) >= 0 && sc3(NR_membarrier, 0x40000000, 0, 0) == -E_INVAL);
    CHECK(sc1(NR_personality, 0xFFFFFFFF) == 0);
    CHECK(sc5(NR_prctl, 15, "a-name-longer-than-fifteen", 0, 0, 0) == 0);
    CHECK(sc5(NR_prctl, 16, name, 0, 0, 0) == 0 && name[0] == 'a' && name[14] == 't' && name[15] == 0);
    int f = (int)sc4(LX_openat, -100, "/proc/self/status", LX_O_RDONLY, 0);
    CHECK(sc3(LX_read, f, back, 1000) > 30 && all_equal(back, "Name:\ta-name-longer-t\n", 22));   /* ps and top see it */
    sc1(LX_close, f);
    CHECK(sc5(NR_prctl, 15, "lxcalls", 0, 0, 0) == 0);
    CHECK(sc5(NR_prctl, 38, 1, 0, 0, 0) == 0 && sc5(NR_prctl, 39, 0, 0, 0, 0) == 1 && sc5(NR_prctl, 38, 0, 0, 0, 0) == -E_INVAL);
}

/* One thread gives memory back while another changes what may be done with it: the change stands. */
static char g_stack[16384] __attribute__((aligned(16)));
static char *volatile g_range;
static volatile int g_stop;

static int gives_back(void *arg)
{
    (void)arg;
    while (!g_stop)
        sc3(NR_madvise, g_range, 0x10000, 4);
    return 0;
}

static void both(void)
{
    int tid = 1, zero = (int)sc4(LX_openat, -100, "/dev/zero", LX_O_RDONLY, 0), lost = 0;
    struct lx_timespec pause = { 0, 20000 };
    g_range = (char *)sc6(LX_mmap, 0, 0x10000, 3, 0x22, -1, 0);
    CHECK(zero >= 0 && lx_clone(gives_back, g_stack + sizeof(g_stack), 0,
                                LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_FILES | LX_CLONE_SIGHAND | LX_CLONE_THREAD |
                                LX_CLONE_CHILD_CLEARTID, 0, &tid, 0) > 0);
    for (int i = 0; i < 400; i++) {
        lost += sc3(LX_mprotect, g_range, 0x10000, 1) != 0;
        sc2(LX_nanosleep, &pause, 0);
        lost += sc3(LX_read, zero, g_range + 0x5000, 1) != -E_FAULT;
        lost += sc3(LX_mprotect, g_range, 0x10000, 3) != 0 || sc3(LX_read, zero, g_range + 0x5000, 1) != 1;
    }
    CHECK(lost == 0);
    g_stop = 1;
    while (*(volatile int *)&tid != 0)
        nap(1);
    sc2(LX_munmap, g_range, 0x10000);
    sc1(LX_close, zero);
}

static void memory(void)
{
    both();
    char *p = (char *)sc6(LX_mmap, 0, 0x10000, 3, 0x22, -1, 0);
    for (int i = 0; i < 0x10000; i++)
        p[i] = 'x';
    CHECK(sc3(NR_madvise, p + 0x2000, 0x3000, 4) == 0);
    CHECK(all(p, 0x2000, 'x') && all(p + 0x2000, 0x3000, 0) && all(p + 0x5000, 0xB000, 'x'));
    p[0x3000] = 'y';
    CHECK(p[0x3000] == 'y' && p[0x3001] == 0);
    CHECK(sc3(NR_madvise, p + 1, 0x1000, 4) == -E_INVAL && sc3(NR_madvise, p, 0x1000, 77) == -E_INVAL);
    CHECK(sc3(NR_madvise, p, 0, 4) == 0 && sc3(NR_madvise, p, 0x1000, 3) == 0);
    CHECK(sc2(NR_mlock, p, 0x1000) == 0 && sc2(NR_munlock, p, 0x1000) == 0 && sc3(NR_mlock2, p, 0x1000, 1) == 0);
    CHECK(sc2(NR_munlock, p, 0x1000) == 0);
    CHECK(sc3(NR_mlock2, p, 0x1000, 2) == -E_INVAL);
    CHECK(sc2(LX_munmap, p + 0x8000, 0x1000) == 0);
    CHECK(sc3(NR_madvise, p, 0x10000, 4) == -E_NOMEM && p[0] == 0 && p[0xF000] == 0);     /* past the hole too */
    CHECK(sc2(NR_mlock, p + 0x8000, 0x1000) == -E_NOMEM);
    CHECK(sc1(NR_mlockall, 0) == -E_INVAL && sc1(NR_munlockall, 0) == 0);
    sc2(LX_munmap, p, 0x10000);
}

static void caps(void)
{
    unsigned h[2] = { 0x20080522, 0 }, d[6] = { 9, 9, 9, 9, 9, 9 }, bad[2] = { 7, 0 };
    CHECK(sc2(NR_capget, h, d) == 0 && (d[0] & ~d[1]) == 0 && d[2] == 0);
    CHECK((d[1] & 1) == (sc1(NR_getuid, 0) == 0));
    CHECK(sc2(NR_capget, bad, 0) == 0 && bad[0] == 0x20080522);
    bad[0] = 7;
    CHECK(sc2(NR_capget, bad, d) == -E_INVAL);
    h[1] = 999999;
    CHECK(sc2(NR_capget, h, d) == -E_SRCH);
    h[1] = 0;
    long c = child();
    if (c == 0) {
        /* What is given up does not come back. */
        unsigned none[6] = { 0 }, was[6];
        int ok = sc2(NR_capget, h, was) == 0 && sc2(NR_capset, h, was) == 0 && sc2(NR_capset, h, none) == 0 &&
                 sc2(NR_capget, h, none) == 0 && none[0] == 0 && none[1] == 0 && none[3] == 0;
        if (was[1] != 0)
            ok = ok && sc2(NR_capset, h, was) == -E_PERM;
        sc1(LX_exit_group, ok ? 0 : 1);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0);
}

static void sockets(void)
{
    static const struct { int family, type, protocol; } kinds[] = { { 1, 1, 0 }, { 2, 1, 6 }, { 10, 1, 6 }, { 2, 2, 17 }, { 10, 2, 17 } };
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        long s = sc3(LX_socket, kinds[i].family, kinds[i].type, 0);
        if (kinds[i].family == 10 && s == -97)   /* a Linux built or booted without IPv6; CosmoOS's has lxtest's checks */
            continue;
        CHECK(s >= 0);
        int want[4] = { kinds[i].type, kinds[i].family, kinds[i].protocol, 0 };
        for (int listening = 0; listening < 2; listening++) {
            for (int k = 0; k < 4; k++) {
                static const int options[4] = { 3, 39, 38, 30 };
                int v = -1;
                unsigned n = 4;
                CHECK(sc6(LX_getsockopt, s, 1, options[k], &v, &n, 0) == 0 && v == want[k] && n == 4);
                CHECK(sc6(LX_setsockopt, s, 1, options[k], &v, 4, 0) == -92);   /* ENOPROTOOPT */
            }
            struct { unsigned short family, port; unsigned char rest[24]; } to = { (unsigned short)kinds[i].family, 0, { 0 } };
            if (kinds[i].family == 1 || sc3(LX_bind, s, &to, kinds[i].family == 2 ? 16 : 28) != 0 || sc2(LX_listen, s, 1) != 0)
                break;
            want[3] = 1;
        }
        CHECK(want[3] == (kinds[i].family != 1 && kinds[i].type == 1));
        sc1(LX_close, s);
    }
}

static void spell(char *at, int i)
{
    if (i >= 100)
        *at++ = (char)('0' + i / 100);
    if (i >= 10)
        *at++ = (char)('0' + i / 10 % 10);
    *at++ = (char)('0' + i % 10);
    *at = 0;
}

static int number(const char *s)
{
    int v = 0;
    while (*s)
        v = v * 10 + *s++ - '0';
    return v;
}

/* Every name of a directory once, whatever the reader's buffer holds: a C library's 2048 bytes, two records, one. */
enum { MANY = 300 };
static const int g_sizes[] = { 32768, 2048, 500, 64, 24 };
static char g_records[32768];

/* What `size` bytes at a time say of the directory `path`, whose names are numbers: how often each is told. -1 when
 * the reading ends in an error. */
static int told(const char *path, int size, unsigned char *seen)
{
    int others = 0;
    long n, d = sc4(LX_openat, -100, path, 0, 0);
    for (int i = 0; i < MANY; i++)
        seen[i] = 0;
    while ((n = sc3(LX_getdents64, d, g_records, size)) > 0)
        for (long at = 0; at < n; at += *(unsigned short *)(void *)(g_records + at + 16)) {
            const char *name = g_records + at + 19;
            if (name[0] == '.')
                others++;
            else if (number(name) < MANY)
                seen[number(name)]++;
        }
    sc1(LX_close, d);
    return n != 0 ? -1 : others;
}

/* `rm -r`'s way: a buffer of names, each removed, the next buffer, until there are none. With `rename` each gets an x
 * in front in place of that; a name that has one already is not told again. How many it did. */
static int changed(const char *path, int rename)
{
    int done = 0;
    long n, d = sc4(LX_openat, -100, path, 0, 0);
    while ((n = sc3(LX_getdents64, d, g_records, 500)) > 0 && done <= MANY)
        for (long at = 0; at < n; at += *(unsigned short *)(void *)(g_records + at + 16)) {
            const char *name = g_records + at + 19;
            if (name[0] == '.')
                continue;
            char to[8] = "x";
            for (int i = 0; i < 6 && name[i]; i++)
                to[i + 1] = name[i];
            done += (rename ? sc5(NR_renameat2, d, name, d, to, 0) : sc3(LX_unlinkat, d, name, 0)) == 0;
        }
    sc1(LX_close, d);
    return n == 0 ? done : -1;
}

/* /proc makes its entries as they are read, and says itself where a full buffer stopped it. */
static void list_open_files(void)
{
    enum { OPEN = 60 };
    static unsigned char seen[MANY];
    long fds[OPEN];
    for (int i = 0; i < OPEN; i++)
        CHECK((fds[i] = sc4(LX_openat, -100, "/", 0, 0)) >= 0 && fds[i] < MANY);
    for (unsigned k = 0; k < sizeof(g_sizes) / sizeof(g_sizes[0]); k++) {
        int others = told("/proc/self/fd", g_sizes[k], seen), once = 0;
        for (int i = 0; i < OPEN; i++)
            once += seen[fds[i]] == 1;
        CHECK(others == 2 && once == OPEN);
    }
    for (int i = 0; i < OPEN; i++)
        sc1(LX_close, fds[i]);
}

static void list(void)
{
    static char path[] = "/tmp/lxcalls.dir/000";
    char *digits = path + sizeof("/tmp/lxcalls.dir/") - 1;
    CHECK(sc3(LX_mkdirat, -100, "/tmp/lxcalls.dir", 0700) == 0);
    for (int i = 0; i < MANY; i++) {   /* 0 to 299: one, two and three letters */
        spell(digits, i);
        long fd = sc4(LX_openat, -100, path, 0101, 0600);
        CHECK(fd >= 0);
        sc1(LX_close, fd);
    }
    for (unsigned k = 0; k < sizeof(g_sizes) / sizeof(g_sizes[0]); k++) {
        static unsigned char seen[MANY];
        int others = told("/tmp/lxcalls.dir", g_sizes[k], seen), wrong = 0;
        for (int i = 0; i < MANY; i++)
            wrong += seen[i] != 1;
        CHECK(others == 2 && wrong == 0);
    }
    /* One that does not fit is an error, and is still there for a larger buffer. */
    long d = sc4(LX_openat, -100, "/tmp/lxcalls.dir", 0, 0);
    CHECK(sc3(LX_getdents64, d, g_records, 16) == -E_INVAL && sc3(LX_getdents64, d, g_records, 24) == 24);
    sc1(LX_close, d);
    /* A directory that its reader changes: every name is told once, and none is left behind (VFS-20). */
    CHECK(changed("/tmp/lxcalls.dir", 1) == MANY);
    CHECK(changed("/tmp/lxcalls.dir", 0) == MANY);
    CHECK(sc3(LX_unlinkat, -100, "/tmp/lxcalls.dir", 0x200) == 0);
    list_open_files();
}

struct timex {
    unsigned modes;
    long offset, freq, maxerror, esterror;
    int status;
    long constant, precision, tolerance, sec, usec, tick, pps[2];
    int shift;
    long stabil, counts[4];
    int tai, zero[11];
};

/* The clock's steering is read, and written only with what it already is. */
static void clocks(void)
{
    _Static_assert(sizeof(struct timex) == 208, "struct timex is 208 bytes");
    struct timex t = { .modes = 0 }, u;
    long ts[2];
    long state = sc1(NR_adjtimex, &t);
    CHECK(state >= 0 && state <= 5);
    CHECK(((t.status & 0x40) != 0) == (state == 5));                       /* STA_UNSYNC, TIME_ERROR */
    CHECK(t.tick >= 9000 && t.tick <= 11000 && t.precision == 1 && t.tolerance == 500 << 16);
    CHECK(sc2(LX_clock_gettime, 0, ts) == 0 && ts[0] - t.sec >= 0 && ts[0] - t.sec <= 5);
    u = (struct timex){ .modes = 0 };
    CHECK(sc2(NR_clock_adjtime, 0, &u) == state && u.freq == t.freq);
    CHECK(sc2(NR_clock_adjtime, 1, &u) == -E_OPNOTSUPP && sc1(NR_adjtimex, 8) == -E_FAULT);
    u = (struct timex){ .modes = 0xa001 };                                 /* what adjtime has left */
    CHECK(sc1(NR_adjtimex, &u) == state);
    u = (struct timex){ .modes = 0x8000 };                                 /* half of adjtime's mode */
    CHECK(sc1(NR_adjtimex, &u) == -E_INVAL);
    u = (struct timex){ .modes = 2, .freq = t.freq };
    long r = sc1(NR_adjtimex, &u);
    CHECK(r == -E_PERM || (r == state && u.freq == t.freq));
    u = (struct timex){ .modes = 0x4000, .tick = 1 };
    r = sc1(NR_adjtimex, &u);
    CHECK(r == -E_PERM || r == -E_INVAL);
    long c = child();
    if (c == 0) {
        /* Without the privilege reading is all there is. */
        unsigned h[2] = { 0x20080522, 0 }, none[6] = { 0 };
        int ok = sc2(NR_capset, h, none) == 0;
        u = (struct timex){ .modes = 0 };
        ok = ok && sc1(NR_adjtimex, &u) == state;
        u = (struct timex){ .modes = 2, .freq = t.freq };
        ok = ok && sc1(NR_adjtimex, &u) == -E_PERM;
        u = (struct timex){ .modes = 0x8001 };
        ok = ok && sc1(NR_adjtimex, &u) == -E_PERM;
        sc1(LX_exit_group, ok ? 0 : 1);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, c, &st, 0, 0) == c && st == 0);
}

/* Names in a directory of root's, made and taken away by somebody else: a
 * name that is there is said to be, before the directory's mode is. */
#define DIR "/tmp/lxcalls.d"
static void others_child(void)
{
    static const char there[] = DIR "/there", sub[] = DIR "/sub", none[] = DIR "/none", shut[] = DIR "/shut/none";
    static const struct { const char *name; long made; } ways[] = { { there, -E_EXIST }, { sub, -E_EXIST }, { none, -E_ACCES },
                                                                   { shut, -E_ACCES }, { "/", -E_EXIST } };
    for (int i = 0; i < 5; i++) {
        CHECK(sc3(NR_mkdirat, -100, ways[i].name, 0755) == ways[i].made);
        CHECK(sc4(NR_mknodat, -100, ways[i].name, 0010644, 0) == ways[i].made);
        CHECK(sc3(NR_symlinkat, "x", -100, ways[i].name) == ways[i].made);
        CHECK(sc5(NR_linkat, -100, one, -100, ways[i].name, 0) == ways[i].made);
    }
    CHECK(sc4(LX_openat, -100, there, LX_O_RDWR | LX_O_CREAT | 0200, 0644) == -E_EXIST);   /* O_EXCL */
    CHECK(sc4(LX_openat, -100, none, LX_O_RDWR | LX_O_CREAT, 0644) == -E_ACCES);
    CHECK(sc3(LX_unlinkat, -100, none, 0) == -E_NOENT && sc3(LX_unlinkat, -100, none, 0x200) == -E_NOENT);
    CHECK(sc3(LX_unlinkat, -100, there, 0) == -E_ACCES && sc3(LX_unlinkat, -100, sub, 0x200) == -E_ACCES);
    CHECK(sc3(LX_unlinkat, -100, shut, 0) == -E_ACCES);
}

static void others(void)
{
    int st = 0, f = open_new(one);
    sc3(LX_fchown, f, 1234, 1234);
    sc1(LX_close, f);
    CHECK(sc3(NR_mkdirat, -100, DIR, 0755) == 0 && sc3(NR_mkdirat, -100, DIR "/sub", 0755) == 0);
    CHECK(sc3(NR_mkdirat, -100, DIR "/shut", 0700) == 0);
    f = open_new(DIR "/there");
    CHECK(f >= 0 && sc1(LX_close, f) == 0);
    long id = child();
    if (id == 0) {
        g_failed = 0;
        sc3(LX_setresgid, 1234, 1234, 1234);
        sc3(LX_setresuid, 1234, 1234, 1234);
        others_child();
        sc1(LX_exit_group, g_failed);
    }
    CHECK(sc4(LX_wait4, id, &st, 0, 0) == id && st == 0);
    CHECK(sc3(LX_unlinkat, -100, DIR "/there", 0) == 0 && sc3(LX_unlinkat, -100, DIR "/sub", 0x200) == 0);
    CHECK(sc3(LX_unlinkat, -100, DIR "/shut", 0x200) == 0 && sc3(LX_unlinkat, -100, DIR, 0x200) == 0);
}

/* A signal to every process there is. Not on Linux, where this test may be run on somebody's own machine: only where uname
 * says CosmoOS, and only as a user nobody else is, checked after the change. Three children asleep are ended, and neither
 * their parent nor this program, which is root's. */
static int only_here(void)
{
    static char names[390];
    return sc1(NR_uname, names) == 0 && names[195] == 'C' && names[196] == 'o' && names[197] == 's' && names[198] == 'm' &&
           sc0(NR_getuid) == 54321 && sc0(NR_geteuid) == 54321;
}

static void everyone_child(void)
{
    long ids[3];
    if (!only_here())
        return;
    for (int i = 0; i < 3; i++) {
        ids[i] = child();
        if (ids[i] == 0)
            for (;;)
                nap(1000);
    }
    CHECK(sc2(NR_kill, -1, 99) == -E_INVAL && sc2(NR_kill, -1, 0) == 0);
    CHECK(sc2(NR_kill, -1, 15) == 0);
    for (int i = 0; i < 3; i++) {
        int st = 0;
        CHECK(sc4(LX_wait4, ids[i], &st, 0, 0) == ids[i] && (st & 0x7f) == 15);
    }
    CHECK(sc2(NR_kill, -1, 15) == 0);   /* nobody left who could be signalled: no error, as on Linux */
}

static void everyone(void)
{
    int st = 0;
    long id = child();
    if (id == 0) {
        g_failed = 0;
        sc3(LX_setresgid, 54321, 54321, 54321);
        sc3(LX_setresuid, 54321, 54321, 54321);
        everyone_child();
        sc1(LX_exit_group, g_failed);
    }
    CHECK(sc4(LX_wait4, id, &st, 0, 0) == id && st == 0);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxcalls", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("copy", copies);
    part("size", sizes);
    part("names", names);
    part("list", list);
    part("wait", waits);
    part("sched", sched);
    part("memory", memory);
    part("caps", caps);
    part("socket", sockets);
    part("clock", clocks);
    part("everyone", everyone);
    part("others", others);
    sc3(LX_unlinkat, -100, one, 0);
    sc3(LX_unlinkat, -100, two, 0);
    lx_puts(g_failed ? "lxcalls: FAIL\n" : "lxcalls: ok\n");
    return g_failed;
}
