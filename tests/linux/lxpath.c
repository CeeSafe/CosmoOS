/*
 * lxpath.c - A directory opened with O_PATH (docs/compat/linux/testing.md):
 * one that a program goes through and does not read, as musl's O_SEARCH and
 * programs that follow no symbolic link open each directory on the way.
 * Freestanding, and passes on Linux too.
 *   walk      from the root by one name at a time; files read and made through it
 *   closed    what is on the descriptor itself: EBADF
 *   refused   a link, a file, a name that is not there; flags that do not count
 *   rights    a directory its opener may pass through but not read, and one it may not enter
 */

#include "lxabi.h"

#define E_NOENT 2
#define E_BADF 9
#define E_ACCES 13
#define E_NOTDIR 20
#define PATH_DIR (LX_O_PATH | LX_O_DIRECTORY | LX_O_CLOEXEC)
#define TOP "/tmp/lxpath"
#define AT LX_AT_FDCWD
#if defined(__x86_64__)
#define NR_flock 73
#else
#define NR_flock 32
#endif

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxpath: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static char g_buf[4096];

static long openat4(long dir, const char *name, long flags, long mode)
{
    return sc4(LX_openat, dir, name, flags, mode);
}

/* The names in a directory opened for reading, "." and ".." among them; or the error. */
static long names(long fd)
{
    long n, count = 0;
    while ((n = sc3(LX_getdents64, fd, g_buf, sizeof(g_buf))) > 0)
        for (long at = 0; at < n; at += *(uint16_t *)(void *)(g_buf + at + 16))
            count++;
    return n < 0 ? n : count;
}

/* Whether `name` in `dir` reads as "word". */
static int says_word(long dir, const char *name)
{
    char b[8];
    long fd = openat4(dir, name, LX_O_RDONLY, 0);
    long n = sc3(LX_read, fd, b, sizeof(b));
    sc1(LX_close, fd);
    return fd >= 0 && n == 4 && b[0] == 'w' && b[3] == 'd';
}

static void make(const char *name)
{
    long fd = openat4(AT, name, LX_O_WRONLY | LX_O_CREAT, 0644);
    CHECK(fd >= 0 && sc3(LX_write, fd, "word", 4) == 4 && sc1(LX_close, fd) == 0);
}

static void walk(void)
{
    static const char *const way[] = { "tmp", "lxpath", "a" };
    long dir = openat4(AT, "/", PATH_DIR, 0);
    CHECK(dir >= 0);
    for (int i = 0; i < 3; i++) {
        long next = openat4(dir, way[i], PATH_DIR | LX_O_NOFOLLOW, 0);
        CHECK(next >= 0);
        sc1(LX_close, dir);
        dir = next;
    }
    CHECK(says_word(dir, "f"));
    /* Entries are made, moved and removed through it. */
    CHECK(sc3(LX_mkdirat, dir, "made", 0755) == 0);
    CHECK(sc3(LX_unlinkat, dir, "made", LX_AT_REMOVEDIR) == 0);
    long fd = openat4(dir, "new", LX_O_WRONLY | LX_O_CREAT | LX_O_EXCL, 0644);
    CHECK(fd >= 0 && sc1(LX_close, fd) == 0 && sc3(LX_unlinkat, dir, "new", 0) == 0);
    /* Opened again by ".", for reading, it can be listed: ".", "..", "f". */
    long again = openat4(dir, ".", LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECK(names(again) == 3);
    sc1(LX_close, again);
    /* It is somewhere to stand, and a copy is as it is. */
    long copy = sc1(LX_dup, dir);
    CHECK(sc1(LX_fchdir, copy) == 0 && says_word(AT, "f") && sc1(LX_chdir, "/") == 0);
    CHECK((sc3(LX_fcntl, dir, LX_F_GETFL, 0) & (LX_O_PATH | LX_O_ACCMODE)) == LX_O_PATH);
    CHECK((sc3(LX_fcntl, copy, LX_F_GETFL, 0) & LX_O_PATH) != 0 && names(copy) == -E_BADF);
    sc1(LX_close, copy);
    sc1(LX_close, dir);
}

static void closed(void)
{
    long dir = openat4(AT, TOP "/a", PATH_DIR, 0);
    char b[8];
    CHECK(dir >= 0);
    CHECK(names(dir) == -E_BADF);
    CHECK(sc3(LX_read, dir, b, 1) == -E_BADF);
    CHECK(sc3(LX_write, dir, b, 1) == -E_BADF);
    CHECK(sc3(LX_lseek, dir, 0, 0) == -E_BADF);
    CHECK(sc1(LX_fsync, dir) == -E_BADF);
    CHECK(sc2(NR_flock, dir, 1) == -E_BADF);
    CHECK(sc2(LX_fchmod, dir, 0755) == -E_BADF);
    CHECK(sc3(LX_fchown, dir, 0, 0) == -E_BADF);
    CHECK(sc4(LX_utimensat, dir, 0, 0, 0) == -E_BADF);
    struct lx_stat st;
    CHECK(sc2(LX_fstat, dir, &st) == 0 && (st.st_mode & 0170000) == 0040000);
    CHECK(sc1(LX_close, dir) == 0 && sc1(LX_close, dir) == -E_BADF);
}

static void refused(void)
{
    CHECK(openat4(AT, TOP "/a/f", PATH_DIR, 0) == -E_NOTDIR);
    CHECK(openat4(AT, TOP "/link", PATH_DIR | LX_O_NOFOLLOW, 0) == -E_NOTDIR);
    long dir = openat4(AT, TOP "/link", PATH_DIR, 0);
    CHECK(dir >= 0 && says_word(dir, "f"));
    /* Nothing is made, and the access mode is not looked at. */
    CHECK(openat4(dir, "none", PATH_DIR | LX_O_CREAT, 0755) == -E_NOENT);
    sc1(LX_close, dir);
    dir = openat4(AT, TOP "/a", PATH_DIR | LX_O_RDWR | LX_O_TRUNC, 0);
    CHECK(dir >= 0 && sc1(LX_close, dir) == 0);
}

/* In a child, which is user 1000 then. */
static int as_another(void)
{
    if (sc3(LX_setresuid, 1000, 1000, 1000) != 0)
        return 1;
    CHECK(openat4(AT, TOP "/pass", LX_O_RDONLY | LX_O_DIRECTORY, 0) == -E_ACCES);
    long dir = openat4(AT, TOP "/pass", PATH_DIR, 0);
    CHECK(dir >= 0 && says_word(dir, "f"));
    CHECK(names(dir) == -E_BADF && openat4(dir, ".", LX_O_RDONLY | LX_O_DIRECTORY, 0) == -E_ACCES);
    CHECK(sc3(LX_mkdirat, dir, "x", 0755) == -E_ACCES);
    long shut = openat4(AT, TOP "/shut", PATH_DIR, 0);
    CHECK(shut >= 0 && openat4(shut, "f", LX_O_RDONLY, 0) == -E_ACCES);
    CHECK(openat4(AT, TOP "/shut/in", PATH_DIR, 0) == -E_ACCES);
    CHECK(sc1(LX_fchdir, shut) == -E_ACCES);
    return g_failed;
}

static void rights(void)
{
    int32_t status = -1;
    long pid = sc5(LX_clone, 17 /* SIGCHLD */, 0, 0, 0, 0);
    if (pid == 0)
        sc1(LX_exit_group, as_another());
    CHECK(pid > 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 0);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const struct {
        const char *name;
        void (*run)(void);
    } parts[] = { { "walk", walk }, { "closed", closed }, { "refused", refused }, { "rights", rights } };

    sc1(LX_umask, 0);
    CHECK(sc3(LX_mkdirat, AT, TOP, 0755) == 0 && sc3(LX_mkdirat, AT, TOP "/a", 0755) == 0);
    CHECK(sc3(LX_mkdirat, AT, TOP "/pass", 0755) == 0 && sc3(LX_mkdirat, AT, TOP "/shut", 0755) == 0);
    CHECK(sc3(LX_mkdirat, AT, TOP "/shut/in", 0755) == 0);
    make(TOP "/a/f");
    make(TOP "/pass/f");
    make(TOP "/shut/f");
    CHECK(sc3(LX_symlinkat, "a", AT, TOP "/link") == 0);
    CHECK(sc3(LX_fchmodat, AT, TOP "/pass", 0711) == 0 && sc3(LX_fchmodat, AT, TOP "/shut", 0700) == 0);

    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        int before = g_failed;
        g_failed = 0;
        parts[i].run();
        if (!g_failed)
            lx_part_ok("lxpath", parts[i].name);
        g_failed |= before;
    }

    sc3(LX_unlinkat, AT, TOP "/a/f", 0);
    sc3(LX_unlinkat, AT, TOP "/pass/f", 0);
    sc3(LX_unlinkat, AT, TOP "/shut/f", 0);
    sc3(LX_unlinkat, AT, TOP "/link", 0);
    sc3(LX_unlinkat, AT, TOP "/shut/in", LX_AT_REMOVEDIR);
    sc3(LX_unlinkat, AT, TOP "/shut", LX_AT_REMOVEDIR);
    sc3(LX_unlinkat, AT, TOP "/pass", LX_AT_REMOVEDIR);
    sc3(LX_unlinkat, AT, TOP "/a", LX_AT_REMOVEDIR);
    CHECK(sc3(LX_unlinkat, AT, TOP, LX_AT_REMOVEDIR) == 0);
    lx_puts(g_failed ? "lxpath: FAIL\n" : "lxpath: ok\n");
    return g_failed;
}
