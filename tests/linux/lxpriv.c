/*
 * lxpriv.c - What a container's first process gives up and keeps, and how it is started (docs/compat/linux/testing.md).
 * Freestanding, and passes on Linux too, as root.
 *   parts    a few of root's capabilities kept: what each is for goes on, the rest is refused, and none comes back
 *   bound    the bounding set: what a program that is started does not get
 *   named    O_PATH: a file that is named and not opened
 *   run      execveat: a program by a descriptor, and from a directory
 *   orphans  who takes in a process whose parent ends (PR_SET_CHILD_SUBREAPER), and what tells it (PR_SET_PDEATHSIG)
 */

#include "lxabi.h"

#if defined(__x86_64__)
enum { NR_capget = 125, NR_capset = 126, NR_prctl = 157, NR_execveat = 322, NR_getppid = 110, NR_symlinkat = 266 };
#else
enum { NR_capget = 90, NR_capset = 91, NR_prctl = 167, NR_execveat = 281, NR_getppid = 173, NR_symlinkat = 36 };
#endif
enum { AT = -100, RDONLY = 0, WRONLY = 1, RDWR = 2, CREAT = 0100, NOFOLLOW = LX_O_NOFOLLOW, O_PATH = 0x200000, CLOEXEC = 02000000, EMPTY = 0x1000, ASIDE = 0x100 };
enum { E_PERM = 1, E_NOENT = 2, E_NXIO = 6, E_BADF = 9, E_ACCES = 13, E_INVAL = 22, E_LOOP = 40 };
enum { SET_PDEATHSIG = 1, GET_PDEATHSIG = 2, BSET_READ = 23, BSET_DROP = 24, SET_SUBREAPER = 36, GET_SUBREAPER = 37 };
enum { CHOWN = 0, DAC_OVERRIDE = 1, SETGID = 6, SETUID = 7, SYS_ADMIN = 21, RAN = 42 };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxpriv: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static long child(void) { return sc5(LX_clone, 17, 0, 0, 0, 0); }
static void leave(void) { lx_exit(g_failed); }
static int status_of(long id)
{
    int st = -1;
    return id > 0 && sc4(LX_wait4, id, &st, 0, 0) == id ? st : -1;
}

static uint64_t held(int effective)
{
    unsigned h[2] = { 0x20080522, 0 }, d[6] = { 0 };
    CHECK(sc2(NR_capget, h, d) == 0);
    return effective ? d[0] | (uint64_t)d[3] << 32 : d[1] | (uint64_t)d[4] << 32;
}
static long keep(uint64_t c)
{
    unsigned h[2] = { 0x20080522, 0 }, d[6] = { (unsigned)c, (unsigned)c, 0, (unsigned)(c >> 32), (unsigned)(c >> 32), 0 };
    return sc2(NR_capset, h, d);
}
static long prctl(long what, long a, long b) { return sc5(NR_prctl, what, a, b, 0, 0); }

/* The line of /proc/self/status that begins with `name`, as a number. */
static uint64_t said(const char *name)
{
    static char text[8192];
    long fd = sc4(LX_openat, AT, "/proc/self/status", RDONLY, 0), n = sc3(LX_read, fd, text, sizeof(text) - 1);
    sc1(LX_close, fd);
    text[n > 0 ? n : 0] = 0;
    size_t len = lx_strlen(name);
    for (char *p = text; *p; p++) {
        size_t i = 0;
        while (i < len && p[i] == name[i])
            i++;
        if (i < len || (p != text && p[-1] != '\n'))
            continue;
        uint64_t v = 0;
        for (p += len + 1; (*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'); p++)
            v = v << 4 | (uint64_t)(*p <= '9' ? *p - '0' : *p - 'a' + 10);
        return v;
    }
    return ~0ull;
}

static const char g_file[] = "/tmp/lxpriv.f", g_link[] = "/tmp/lxpriv.l";

static void parts(void)
{
    /* What Podman leaves a container's root. */
    const uint64_t kept = 1u << CHOWN | 1u << DAC_OVERRIDE | 1u << 3 | 1u << 4 | 1u << 5 | 1u << SETGID | 1u << SETUID |
                          1u << 8 | 1u << 10 | 1u << 18 | 1u << 31;
    struct { uint16_t family, port; uint32_t ip; char pad[8]; } low = { 2, 0xE903, 0x0100007F, { 0 } }; /* port 1001 */
    long id = child();
    if (id == 0) {
        g_failed = 0;
        CHECK((held(1) & kept) == kept && (held(1) >> SYS_ADMIN & 1) != 0);
        CHECK(keep(kept) == 0 && held(0) == kept && held(1) == kept);
        CHECK(said("CapPrm:") == kept && said("CapEff:") == kept && said("CapAmb:") == 0);
        /* What was kept: another's file, its owner, a low port, a group. */
        long f = sc4(LX_openat, AT, g_file, RDWR, 0);
        CHECK(f >= 0 && sc3(LX_fchown, f, 7, 7) == 0 && sc3(LX_fchown, f, 1000, 1000) == 0);
        long s = sc3(LX_socket, 2, 1, 0);
        CHECK(s >= 0 && sc3(LX_bind, s, &low, sizeof(low)) == 0);
        if (g_failed)
            leave();
        /* What was not. */
        CHECK(sc5(LX_mount, "none", "/tmp", "tmpfs", 0, 0) == -E_PERM && sc2(LX_sethostname, "x", 1) == -E_PERM);
        CHECK(keep(kept | 1u << SYS_ADMIN) == -E_PERM && held(0) == kept);
        CHECK(keep(kept & ~(uint64_t)(1u << CHOWN)) == 0 && sc3(LX_fchown, f, 7, 7) == -E_PERM);
        CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0);
        CHECK(held(0) == 0 && held(1) == 0 && sc3(LX_setresuid, 0, 0, 0) == -E_PERM);
        leave();
    }
    CHECK(status_of(id) == 0);
}

static long self(long flags) { return sc4(LX_openat, AT, "/proc/self/exe", flags, 0); }
static long run(const char *word, long dir, const char *path, long flags)
{
    const char *argv[] = { "lxpriv", word, 0 }, *envp[] = { 0 };
    return sc5(NR_execveat, dir, path, argv, envp, flags);
}

static void bound(void)
{
    long id = child();
    if (id == 0) {
        g_failed = 0;
        uint64_t all = held(0);
        CHECK(prctl(BSET_READ, SYS_ADMIN, 0) == 1 && prctl(BSET_READ, 64, 0) == -E_INVAL);
        CHECK(prctl(BSET_DROP, SYS_ADMIN, 0) == 0 && prctl(BSET_READ, SYS_ADMIN, 0) == 0 && held(0) == all);
        CHECK((said("CapBnd:") >> SYS_ADMIN & 1) == 0);
        if (g_failed)
            leave();
        lx_exit(run("bound", self(RDONLY), "", EMPTY) == 0 ? 1 : 2);
    }
    CHECK(status_of(id) == RAN << 8);
}

/* Asked as a file that is open: a poll, a set of them, a request, and to wait or not. */
static int unopened(const char *path)
{
    long f = sc4(LX_openat, AT, path, O_PATH, 0), set = sc1(LX_epoll_create1, 0);
    struct { int fd; short events, got; } one = { (int)f, 5, 0 };
    int event[3] = { 5, 0, 0 };
    long now[2] = { 0, 0 };
    int ok = f >= 0 && sc5(LX_ppoll, &one, 1, now, 0, 8) == 1 && one.got == 0x20; /* POLLNVAL */
    ok &= sc4(LX_epoll_ctl, set, 1, f, event) == -E_BADF && sc3(LX_fcntl, f, 4, 04000) == -E_BADF;
    ok &= sc3(LX_ioctl, f, 0x5421, event) == -E_BADF && sc3(LX_ioctl, f, 0x5401, event) == -E_BADF; /* FIONBIO, TCGETS */
    ok &= sc3(LX_ioctl, f, 0x4C82, 0) == -E_BADF && sc3(LX_ioctl, f, 0x4C01, 0) == -E_BADF; /* LOOP_CTL_GET_FREE, LOOP_CLR_FD */
    sc1(LX_close, set), sc1(LX_close, f);
    return ok;
}

static void named(void)
{
    char b[64];
    struct lx_stat st;
    CHECK(sc4(LX_mknodat, AT, "/tmp/lxpriv-pipe", 0010666, 0) == 0);
    long id = child();
    if (id == 0) {
        g_failed = 0;
        CHECK(sc3(LX_setresgid, 1234, 1234, 1234) == 0 && sc3(LX_setresuid, 1234, 1234, 1234) == 0);
        CHECK(sc4(LX_openat, AT, g_file, RDONLY, 0) == -E_ACCES); /* its mode says no to being opened */
        long f = sc4(LX_openat, AT, g_file, O_PATH | RDWR | CREAT, 0600);
        CHECK(f >= 0 && sc3(LX_fcntl, f, 3, 0) == O_PATH && sc2(LX_fstat, f, &st) == 0 && st.st_size == 4);
        CHECK(sc3(LX_read, f, b, 1) == -E_BADF && sc3(LX_write, f, b, 1) == -E_BADF && sc2(LX_ftruncate, f, 0) == -E_BADF);
        CHECK(sc6(LX_mmap, 0, 4096, 1, 2, f, 0) == -E_BADF && sc2(LX_fchmod, f, 0777) == -E_BADF);
        /* A name is no way to a driver, nor to one that this user may not open. */
        CHECK(unopened("/tmp/lxpriv-pipe") && unopened("/dev/ptmx") && unopened("/dev/tty") && unopened("/dev/null"));
        CHECK(unopened("/dev/console") && unopened("/dev/loop-control"));
        leave();
    }
    CHECK(status_of(id) == 0);
    long f = sc4(LX_openat, AT, g_file, O_PATH, 0), up = sc4(LX_openat, AT, "/tmp", O_PATH, 0);
    long l = sc4(LX_openat, AT, g_link, O_PATH | NOFOLLOW, 0);
    CHECK(f >= 0 && up >= 0 && l >= 0);
    CHECK(sc4(LX_newfstatat, up, g_file + 5, &st, 0) == 0 && st.st_size == 4); /* a directory to go on from */
    CHECK(sc2(LX_fstat, l, &st) == 0 && (st.st_mode & 0170000) == 0120000);
    CHECK(sc4(LX_readlinkat, l, "", b, sizeof(b)) == (long)sizeof(g_file) - 1);
    CHECK(sc5(LX_fchownat, f, "", 5, 6, EMPTY) == 0 && sc2(LX_fstat, f, &st) == 0 && st.st_uid == 5 && st.st_gid == 6);
    CHECK(sc5(LX_fchownat, f, "", 1000, 1000, EMPTY) == 0);
    /* Opened by what it names, whoever has the name now. */
    char at[] = "/proc/self/fd/00";
    at[14] = (char)('0' + f / 10), at[15] = (char)('0' + f % 10);
    if (f < 10)
        at[14] = at[15], at[15] = 0;
    long r = sc4(LX_openat, AT, at, RDONLY, 0);
    CHECK(r >= 0 && sc3(LX_read, r, b, sizeof(b)) == 4 && b[0] == 't');
    long link = sc4(LX_openat, AT, at, O_PATH | NOFOLLOW, 0); /* and the link that says so is a thing of its own */
    CHECK(sc2(LX_fstat, link, &st) == 0 && (st.st_mode & 0170000) == 0120000 && sc4(LX_openat, AT, at, NOFOLLOW, 0) == -E_LOOP);
    /* A link that O_PATH named is one by its descriptor's name too, and that is where a walk that follows ends. */
    at[14] = (char)('0' + l), at[15] = 0;
    CHECK(l < 10 && sc4(LX_newfstatat, AT, at, &st, 0) == 0 && (st.st_mode & 0170000) == 0120000);
    CHECK(sc1(LX_close, link) == 0 && sc3(LX_unlinkat, AT, "/tmp/lxpriv-pipe", 0) == 0);
    sc1(LX_close, r), sc1(LX_close, f), sc1(LX_close, up), sc1(LX_close, l);
    /* A pipe has nothing to name: what O_PATH gives must not be the open pipe. */
    int ends[2];
    CHECK(sc2(LX_pipe2, ends, 0) == 0);
    char pipe[] = "/proc/self/fd/0";
    pipe[14] = (char)('0' + ends[0]);
    CHECK(ends[0] < 10 && sc4(LX_openat, AT, pipe, O_PATH, 0) == -E_NXIO && (r = sc4(LX_openat, AT, pipe, RDONLY, 0)) >= 0);
    sc1(LX_close, r), sc1(LX_close, ends[0]), sc1(LX_close, ends[1]);
}

static void runs(void)
{
    long id = child();
    if (id == 0)
        lx_exit((int)-run("run", self(O_PATH), "", EMPTY));
    CHECK(status_of(id) == RAN << 8);
    long shut = self(RDONLY);
    char path[256];
    long n = sc4(LX_readlinkat, AT, "/proc/self/exe", path, sizeof(path) - 1), cut = n;
    CHECK(n > 0);
    path[n > 0 ? n : 0] = 0;
    while (cut > 0 && path[cut] != '/')
        cut--;
    id = child();
    if (id == 0) {
        path[cut] = 0;
        long dir = sc4(LX_openat, AT, path[0] ? path : "/", O_PATH, 0);
        lx_exit((int)-run("run", dir, path + cut + 1, 0));
    }
    CHECK(status_of(id) == RAN << 8);
    CHECK(run("run", shut, "", 0) == -E_NOENT && run("run", shut, "", EMPTY | 1) == -E_INVAL);
    CHECK(run("run", 999, "", EMPTY) == -E_BADF && run("run", 999, "x", 0) == -E_BADF);
    /* A script by a descriptor: its interpreter opens that, so it has to be there still. A program has no need of it. */
    static const char script[] = "/tmp/lxpriv-script";
    long f = sc4(LX_openat, AT, script, WRONLY | CREAT, 0755);
    CHECK(sc3(LX_write, f, "#!", 2) == 2 && sc3(LX_write, f, path, n) == n && sc3(LX_write, f, " run\n", 5) == 5);
    sc1(LX_close, f);
    for (int i = 0; i < 3; i++) {
        id = child();
        if (id == 0)
            lx_exit((int)-run("run", i == 2 ? self(CLOEXEC) : sc4(LX_openat, AT, script, i == 1 ? CLOEXEC : RDONLY, 0), "", EMPTY));
        CHECK(status_of(id) == (i == 1 ? E_NOENT : RAN) << 8);
    }
    CHECK(sc3(LX_unlinkat, AT, script, 0) == 0);
    CHECK(run("run", AT, g_link, ASIDE) == -E_LOOP && run("run", AT, g_file, 0) == -E_ACCES);
    sc1(LX_close, shut);
}

/* Started by runs() and bound(). */
static int started(const char *how)
{
    if (how[0] == 'b')
        CHECK((held(0) >> SYS_ADMIN & 1) == 0 && (held(1) & 1u << CHOWN) != 0 && prctl(BSET_READ, SYS_ADMIN, 0) == 0);
    return g_failed ? 1 : RAN;
}

static void orphans(void)
{
    long id = child();
    if (id == 0) { /* asked for by who it was: not told any more once it is another */
        g_failed = 0;
        int word = 9;
        CHECK(prctl(SET_PDEATHSIG, 10, 0) == 0 && sc3(LX_setresuid, 0, 0, 0) == 0);
        CHECK(prctl(GET_PDEATHSIG, (long)&word, 0) == 0 && word == 10 && sc3(LX_setresgid, -1, 1000, -1) == 0);
        CHECK(prctl(GET_PDEATHSIG, (long)&word, 0) == 0 && word == 0 && prctl(SET_PDEATHSIG, 10, 0) == 0);
        CHECK(sc3(LX_setresuid, -1, 1000, -1) == 0 && prctl(GET_PDEATHSIG, (long)&word, 0) == 0 && word == 0);
        leave();
    }
    CHECK(status_of(id) == 0);
    id = child();
    if (id == 0) {
        g_failed = 0;
        int word = 9, up[2], st = 0;
        CHECK(prctl(SET_SUBREAPER, 1, 0) == 0 && prctl(GET_SUBREAPER, (long)&word, 0) == 0 && word == 1);
        CHECK(sc2(LX_pipe2, up, 0) == 0);
        long me = sc0(LX_getpid), middle = child();
        if (middle == 0) {
            long mine = sc0(LX_getpid);
            CHECK(prctl(GET_SUBREAPER, (long)&word, 0) == 0 && word == 0); /* not a child's */
            if (child() == 0) { /* told by a signal, which ends it */
                CHECK(prctl(SET_PDEATHSIG, 65, 0) == -E_INVAL && prctl(SET_PDEATHSIG, 10, 0) == 0);
                CHECK(prctl(GET_PDEATHSIG, (long)&word, 0) == 0 && word == 10);
                sc3(LX_write, up[1], g_failed ? "x" : "a", 1);
                for (;;)
                    sc0(LX_sched_yield);
            }
            if (child() == 0) { /* not told, but its parent is another */
                sc3(LX_write, up[1], "a", 1);
                while (sc0(NR_getppid) == mine)
                    sc0(LX_sched_yield);
                lx_exit(sc0(NR_getppid) == me ? 7 : 8);
            }
            if (child() == 0) { /* a signal like any other: this one is put off, and waits */
                uint64_t set = 1ull << 14, is = 0;
                CHECK(sc4(LX_rt_sigprocmask, 0, &set, 0, 8) == 0 && prctl(SET_PDEATHSIG, 15, 0) == 0);
                sc3(LX_write, up[1], g_failed ? "x" : "a", 1);
                while (sc2(LX_rt_sigpending, &is, 8) == 0 && is != set)
                    sc0(LX_sched_yield);
                lx_exit(9);
            }
            char b[3] = { 0 };
            for (int i = 0; i < 3; i++)
                CHECK(sc3(LX_read, up[0], b + i, 1) == 1 && b[i] == 'a');
            leave();
        }
        int ends = 0;
        for (int i = 0; i < 4; i++) {
            long gone = sc4(LX_wait4, -1, &st, 0, 0);
            CHECK(gone > 0);
            ends |= gone == middle && st == 0 ? 1 : st == 7 << 8 ? 2 : (st & 127) == 10 ? 4 : st == 9 << 8 ? 16 : 8;
        }
        CHECK(ends == 23 && sc4(LX_wait4, -1, &st, 0, 0) == -10);
        leave();
    }
    CHECK(status_of(id) == 0);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxpriv", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return started(argv[1]);
    long f = sc4(LX_openat, AT, g_file, RDWR | CREAT, 0600);
    CHECK(f >= 0 && sc3(LX_write, f, "text", 4) == 4 && sc3(LX_fchown, f, 1000, 1000) == 0 && sc1(LX_close, f) == 0);
    CHECK(sc3(NR_symlinkat, g_file, AT, g_link) == 0);
    part("parts", parts);
    part("bound", bound);
    part("named", named);
    part("run", runs);
    part("orphans", orphans);
    CHECK(sc3(LX_unlinkat, AT, g_file, 0) == 0 && sc3(LX_unlinkat, AT, g_link, 0) == 0);
    lx_puts(g_failed ? "lxpriv: FAIL\n" : "lxpriv: ok\n");
    return g_failed;
}
