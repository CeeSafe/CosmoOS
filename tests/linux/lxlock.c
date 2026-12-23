/*
 * lxlock.c - Linux's file locks and the small calls ordinary servers and
 * databases make first (docs/compat/linux/testing.md). SQLite takes POSIX
 * record locks; Redis, nginx and Python's asyncio put a descriptor in
 * non-blocking mode with FIONBIO; asyncio asks clock_getres. Freestanding.
 *   posix   F_SETLK, F_GETLK, F_SETLKW: the process owns them
 *   ofd     F_OFD_*: the open file owns them
 *   flock   the whole file, apart from the record locks
 *   ioctl   FIONBIO, FIOCLEX, FIONCLEX, FIOASYNC
 *   clock   clock_getres
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define NR_flock 73
#define NR_clock_getres 229
#else
#define NR_flock 32
#define NR_clock_getres 114
#endif
enum { F_GETLK_ = 5, F_SETLK_ = 6, F_SETLKW_ = 7, F_OFD_GETLK_ = 36, F_OFD_SETLK_ = 37, F_OFD_SETLKW_ = 38 };
enum { RD = 0, WR = 1, UN = 2 };
enum { SH_ = 1, EX_ = 2, NB_ = 4, UN_ = 8 };
#define FIONBIO_ 0x5421
#define FIONCLEX_ 0x5450
#define FIOCLEX_ 0x5451
#define FIOASYNC_ 0x5452
#define E_INTR 4
#define E_BADF 9
#define E_AGAIN 11
#define E_FAULT 14
#define E_INVAL 22
#define E_OVERFLOW 75

struct lock {
    short type, whence;
    long start, len;
    int pid, pad;
};

static const char path[] = "/tmp/lxlock.tmp";
static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxlock: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static int open_file(int flags)
{
    return (int)sc4(LX_openat, -100, path, flags, 0600);
}

static long lk(int fd, int cmd, int type, long start, long len)
{
    struct lock l = { (short)type, 0, start, len, 0, 0 };
    return sc3(LX_fcntl, fd, cmd, &l);
}

/* What F_GETLK says stands in the way of `type` on one byte; its pid in *pid. */
static int probe(int fd, int cmd, int type, long at, int *pid)
{
    struct lock l = { (short)type, 0, at, 1, 0, 0 };
    if (sc3(LX_fcntl, fd, cmd, &l) != 0)
        return -1;
    if (pid)
        *pid = l.pid;
    return l.type;
}

static long fork_(void)
{
    return sc5(LX_clone, 17, 0, 0, 0, 0);
}

static int reap(long pid)
{
    int st = -1;
    sc4(LX_wait4, pid, &st, 0, 0);
    return st;
}

/* Runs `body` in a child, and its return as the exit status. */
#define IN_CHILD(body)                                                                                               \
    ({                                                                                                               \
        long c_ = fork_();                                                                                           \
        if (c_ == 0)                                                                                                 \
            lx_exit(body);                                                                                           \
        reap(c_) >> 8;                                                                                               \
    })

static void nap(long ms)
{
    struct lx_timespec t = { ms / 1000, ms % 1000 * 1000000 };
    sc2(LX_nanosleep, &t, 0);
}

static void posix_locks(void)
{
    int a = open_file(LX_O_RDWR | LX_O_CREAT), b = open_file(LX_O_RDWR), me = (int)sc0(LX_getpid), pid = 0;
    CHECK(a >= 0 && b >= 0);
    CHECK(sc3(LX_write, a, "0123456789", 10) == 10);

    /* The process owns them: its other open of the file is no other owner. */
    CHECK(lk(a, F_SETLK_, WR, 2, 4) == 0);
    CHECK(lk(b, F_SETLK_, WR, 2, 4) == 0);
    CHECK(probe(b, F_GETLK_, WR, 3, &pid) == UN);

    /* A child is another process: it has none of them, and meets them. */
    CHECK(IN_CHILD(lk(b, F_SETLK_, RD, 5, 1) == -E_AGAIN && lk(b, F_SETLK_, WR, 6, 1) == 0) == 1);
    CHECK(IN_CHILD(probe(b, F_GETLK_, RD, 3, &pid) == WR && pid == me) == 1);
    {
        /* The whole answer: the lock that is there, from the file's start. */
        struct lock l = { WR, 1, -1, 0, 7, 0 };   /* from one before the position: 9 on `a` */
        CHECK(sc3(LX_fcntl, a, F_GETLK_, &l) == 0 && l.type == UN && l.whence == 1 && l.start == -1 && l.pid == 7);
        CHECK(IN_CHILD(({
                  struct lock x = { RD, 0, 0, 0, 0, 0 };
                  sc3(LX_fcntl, b, F_GETLK_, &x) == 0 && x.type == WR && x.whence == 0 && x.start == 2 && x.len == 4;
              })) == 1);
    }

    /* Shared ones meet only an exclusive one; an unlock inside cuts. */
    CHECK(lk(a, F_SETLK_, RD, 0, 0) == 0);
    CHECK(IN_CHILD(lk(b, F_SETLK_, RD, 0, 0) == 0 && lk(b, F_SETLK_, WR, 9, 1) == -E_AGAIN) == 1);
    CHECK(lk(a, F_SETLK_, UN, 4, 2) == 0);
    CHECK(IN_CHILD(lk(b, F_SETLK_, WR, 4, 2) == 0 && lk(b, F_SETLK_, WR, 6, 1) == -E_AGAIN) == 1);

    /* Any close of the file in the process ends them all: POSIX's rule. */
    CHECK(lk(a, F_SETLK_, WR, 0, 0) == 0);
    sc1(LX_close, b);
    b = open_file(LX_O_RDWR);
    CHECK(IN_CHILD(lk(b, F_SETLK_, WR, 0, 0) == 0) == 1);
    /* The child's end gave its lock up. */
    CHECK(lk(a, F_SETLK_, WR, 0, 0) == 0);
    /* A child's close ends nothing of its parent's. */
    CHECK(IN_CHILD((sc1(LX_close, a), sc1(LX_close, b), 1)) == 1);
    CHECK(IN_CHILD(lk(b, F_SETLK_, WR, 0, 1) == -E_AGAIN) == 1);

    /* A waiter gets it when the holder lets go, and not before. */
    {
        long c = fork_();
        int st = 0;
        if (c == 0)
            lx_exit(lk(b, F_SETLKW_, WR, 0, 1) == 0 ? 7 : 3);
        nap(200);
        CHECK(sc4(LX_wait4, c, &st, 1 /* WNOHANG */, 0) == 0);
        CHECK(lk(a, F_SETLK_, UN, 0, 0) == 0);
        CHECK(reap(c) == 7 << 8);
    }

    /* The refusals. */
    CHECK(lk(a, F_SETLK_, 3, 0, 1) == -E_INVAL);
    CHECK(lk(a, F_GETLK_, UN, 0, 1) == -E_INVAL);
    CHECK(lk(a, F_SETLK_, WR, -1, 1) == -E_INVAL);
    CHECK(lk(a, F_SETLK_, WR, 0x7FFFFFFFFFFFFFFF, 2) == -E_OVERFLOW);
    CHECK(lk(a, F_SETLK_, WR, 0x7FFFFFFFFFFFFFFF, 1) == 0);
    CHECK(sc3(LX_fcntl, a, F_SETLK_, 8) == -E_FAULT);
    CHECK(lk(99, F_SETLK_, WR, 0, 1) == -E_BADF);
    {
        int r = open_file(LX_O_RDONLY), w = open_file(LX_O_WRONLY);
        CHECK(lk(r, F_SETLK_, WR, 0, 1) == -E_BADF && lk(r, F_SETLK_, RD, 0, 1) == 0);
        CHECK(lk(w, F_SETLK_, RD, 0, 1) == -E_BADF && lk(w, F_SETLK_, WR, 0, 1) == 0);
        sc1(LX_close, r);
        sc1(LX_close, w);
    }
    {
        /* Bytes before the end of the file, by a length below zero. */
        struct lock l = { WR, 2, 0, -3, 0, 0 };
        CHECK(sc3(LX_fcntl, a, F_SETLK_, &l) == 0);
        CHECK(IN_CHILD(lk(b, F_SETLK_, WR, 7, 1) == -E_AGAIN && lk(b, F_SETLK_, WR, 6, 1) == 0 &&
                       lk(b, F_SETLK_, WR, 10, 1) == 0) == 1);
    }
    sc1(LX_close, a);
    sc1(LX_close, b);
}

static void ofd_locks(void)
{
    int a = open_file(LX_O_RDWR), b = open_file(LX_O_RDWR), d = (int)sc1(LX_dup, a), pid = 0;
    CHECK(lk(a, F_OFD_SETLK_, WR, 0, 4) == 0);
    CHECK(lk(b, F_OFD_SETLK_, WR, 3, 1) == -E_AGAIN && lk(d, F_OFD_SETLK_, WR, 3, 1) == 0);
    CHECK(probe(b, F_OFD_GETLK_, RD, 1, &pid) == WR && pid == -1);
    /* The two kinds of owner meet each other, in one process too. */
    CHECK(lk(b, F_SETLK_, WR, 0, 1) == -E_AGAIN && lk(b, F_SETLK_, WR, 4, 1) == 0);
    CHECK(lk(a, F_OFD_SETLK_, WR, 4, 1) == -E_AGAIN);
    /* Closing one of its descriptors gives nothing up; the last does. */
    sc1(LX_close, d);
    CHECK(lk(b, F_OFD_SETLK_, RD, 0, 1) == -E_AGAIN);
    sc1(LX_close, a);
    CHECK(lk(b, F_OFD_SETLKW_, WR, 0, 1) == 0);
    {
        struct lock l = { WR, 0, 0, 1, 5, 0 };
        CHECK(sc3(LX_fcntl, b, F_OFD_SETLK_, &l) == -E_INVAL);
    }
    sc1(LX_close, b);
}

static volatile int g_alarms;
static void on_alarm(int sig)
{
    (void)sig;
    g_alarms++;
}
#if defined(__x86_64__)
void lx_restore(void);
__asm__(".text\n.globl lx_restore\nlx_restore:\n    movl $15, %eax\n    syscall\n    ud2\n");
#endif

static void flocks(void)
{
    int a = open_file(LX_O_RDWR), b = open_file(LX_O_RDONLY), t = (int)sc4(LX_openat, -100, "/tmp", LX_O_RDONLY, 0);
    CHECK(sc2(NR_flock, a, EX_) == 0);
    CHECK(sc2(NR_flock, b, SH_ | NB_) == -E_AGAIN && sc2(NR_flock, b, EX_ | NB_) == -E_AGAIN);
    /* flock's and fcntl's do not meet. */
    CHECK(IN_CHILD(lk(a, F_SETLK_, WR, 0, 0) == 0) == 1);
    /* The open file's, so a child's descriptor of it is the same owner, and
     * its unlock is everybody's. */
    CHECK(IN_CHILD(sc2(NR_flock, a, SH_ | NB_) == 0) == 1);
    CHECK(sc2(NR_flock, b, SH_ | NB_) == 0);
    /* Two sharers, and one asks for more: refused, and its own is gone. */
    CHECK(sc2(NR_flock, a, EX_ | NB_) == -E_AGAIN);
    CHECK(sc2(NR_flock, b, EX_ | NB_) == 0);
    CHECK(sc2(NR_flock, b, UN_) == 0 && sc2(NR_flock, a, EX_ | NB_) == 0);
    /* A signal ends a wait: how flock(1) keeps to its time limit. */
    {
        struct lx_sigaction_t {
            void (*fn)(int);
            unsigned long flags;
            void (*restorer)(void);
            uint64_t mask;
        } sa = { on_alarm, 0, 0, 0 };
        struct {
            long is, iu, vs, vu;
        } it = { 0, 0, 0, 100000 };
#if defined(__x86_64__)
        sa.flags = 0x04000000;   /* SA_RESTORER */
        sa.restorer = lx_restore;
#endif
        CHECK(sc4(LX_rt_sigaction, 14, &sa, 0, 8) == 0);
        CHECK(sc3(LX_setitimer, 0, &it, 0) == 0);
        CHECK(sc2(NR_flock, b, EX_) == -E_INTR && g_alarms == 1);
    }
    /* A directory's descriptor will do. */
    CHECK(t >= 0 && sc2(NR_flock, t, EX_ | NB_) == 0 && sc2(NR_flock, t, UN_ | NB_) == 0);
    CHECK(sc2(NR_flock, a, 0) == -E_INVAL && sc2(NR_flock, a, SH_ | EX_) == -E_INVAL && sc2(NR_flock, 99, SH_) == -E_BADF);
    /* The last close gives it up. */
    sc1(LX_close, a);
    CHECK(sc2(NR_flock, b, EX_ | NB_) == 0);
    sc1(LX_close, b);
    sc1(LX_close, t);
}

static void ioctls(void)
{
    int p[2] = { -1, -1 }, on = 1, off = 0, f = open_file(LX_O_RDWR);
    char c;
    CHECK(sc2(LX_pipe2, p, 0) == 0);
    CHECK(sc3(LX_ioctl, p[0], FIONBIO_, &on) == 0);
    CHECK(sc3(LX_read, p[0], &c, 1) == -E_AGAIN);
    CHECK((sc3(LX_fcntl, p[0], LX_F_GETFL, 0) & LX_O_NONBLOCK) != 0);
    CHECK(sc3(LX_ioctl, p[0], FIONBIO_, &off) == 0);
    CHECK((sc3(LX_fcntl, p[0], LX_F_GETFL, 0) & LX_O_NONBLOCK) == 0);
    CHECK(sc3(LX_ioctl, p[0], FIONBIO_, 8) == -E_FAULT);
    CHECK(sc3(LX_ioctl, 99, FIONBIO_, &on) == -E_BADF);
    {
        int s = (int)sc3(LX_socket, LX_AF_INET, 1, 0);
        CHECK(s >= 0 && sc3(LX_ioctl, s, FIONBIO_, &on) == 0);
        CHECK((sc3(LX_fcntl, s, LX_F_GETFL, 0) & LX_O_NONBLOCK) != 0);
        CHECK(sc3(LX_ioctl, s, FIOASYNC_, &on) == 0);
        /* A listener may listen again, with another backlog: nginx does. */
        struct { unsigned short family, port; unsigned addr; char pad[8]; } to = { LX_AF_INET, 0, 0x0100007F, { 0 } };
        CHECK(sc3(LX_bind, s, &to, 16) == 0 && sc2(LX_listen, s, 1) == 0 && sc2(LX_listen, s, 511) == 0);
        sc1(LX_close, s);
    }
    CHECK(sc3(LX_ioctl, f, FIONBIO_, &on) == 0);
    CHECK(sc3(LX_ioctl, f, FIOCLEX_, 0) == 0 && sc3(LX_fcntl, f, LX_F_GETFD, 0) == 1);
    CHECK(sc3(LX_ioctl, f, FIONCLEX_, 0) == 0 && sc3(LX_fcntl, f, LX_F_GETFD, 0) == 0);
    sc1(LX_close, f);
    sc1(LX_close, p[0]);
    sc1(LX_close, p[1]);
}

static void clocks(void)
{
    for (int c = 0; c <= 7; c++) {
        struct lx_timespec t = { 9, 9 };
        CHECK(sc2(NR_clock_getres, c, &t) == 0 && t.tv_sec == 0 && t.tv_nsec >= 1 && t.tv_nsec <= 10000000);
    }
    CHECK(sc2(NR_clock_getres, 1, 0) == 0 && sc2(NR_clock_getres, 1, 8) == -E_FAULT);
    CHECK(sc2(NR_clock_getres, 99, 0) == -E_INVAL);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed) {
        lx_puts("lxlock: ");
        lx_puts(name);
        lx_puts(" ok\n");
    }
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("posix", posix_locks);
    part("ofd", ofd_locks);
    part("flock", flocks);
    part("ioctl", ioctls);
    part("clock", clocks);
    sc3(LX_unlinkat, -100, path, 0);
    lx_puts(g_failed ? "lxlock: FAIL\n" : "lxlock: ok\n");
    return g_failed;
}
