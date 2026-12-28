/*
 * lxns.c - What a container is made of: mounts shown twice, and namespaces (docs/compat/linux/testing.md).
 *   binds      a directory and a file mounted a second time, read-only through one name; moved; seen in mountinfo
 *   here       a tmpfs with options on `.`, and a mount that no program runs from, by a mapping either
 *   overlays   directories shown as one (mount -t overlay): written in, while the lower ones stay as they are; and a
 *              file in it run, watched, mounted elsewhere, and read by who had it open before another wrote it
 *   root       a mount namespace whose root is a mount of its own (pivot_root), and what the machine sees of it
 *   name       a host name of its own
 *   processes  numbers of its own from 1, a /proc that says the same, orphans, signals to its first process, its end
 *   memory     System V shared memory of its own
 *   files      /proc/PID/ns: links, what they lead to, and one mounted, which holds its namespace
 *   terminals  a file system of terminals of its own (devpts), and an empty one of message queues
 *   programs   what /proc says of a program: its file when the name is gone, all its arguments, its open files' names
 *   threads    mounts, a root and a directory of one thread alone, and what its own threads and children have
 *   join       another process goes into all of them (setns)
 *   refused    what is no namespace, and who may not
 */

#include "lxabi.h"

#ifdef __x86_64__
enum { SIGTIMEDWAIT = 128, EXECVE = 59, INOTIFY = 294, WATCH = 254 };
#else
enum { SIGTIMEDWAIT = 137, EXECVE = 221, INOTIFY = 26, WATCH = 27 };
#endif

enum { AT = -100, RDONLY = 0, RDWR = 2, CREAT = 0100, CHLD = 17, NOHANG = 1 };
enum { E_PERM = 1, E_NOENT = 2, E_SRCH = 3, E_CHILD = 10, E_XDEV = 18, E_BUSY = 16, E_INVAL = 22, E_ROFS = 30, E_ACCES = 13, E_NOTEMPTY = 39 };
enum { MS_RDONLY = 1, MS_NOEXEC = 8, MS_REMOUNT = 32, MS_BIND = 4096, MS_MOVE = 8192, DETACH = 2 };
enum { NEWNS = 0x20000, NEWUTS = 0x4000000, NEWIPC = 0x8000000, NEWUSER = 0x10000000, NEWPID = 0x20000000 };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxns: FAIL ");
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
        lx_part_ok("lxns", name);
    g_failed |= before;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static int has(const char *text, const char *word)
{
    size_t n = lx_strlen(word);
    for (; *text; text++) {
        size_t i = 0;
        while (i < n && text[i] == word[i])
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

/* "a" "b" 7 "c" in one buffer: a path with a number in it. */
static char *join3(char *out, const char *a, long n, const char *b)
{
    char digits[20];
    int k = 0;
    char *p = out;
    while (*a)
        *p++ = *a++;
    do {
        digits[k++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (k)
        *p++ = digits[--k];
    while ((*p++ = *b++)) {}
    return out;
}

static long put(const char *path, const char *text)
{
    long fd = sc4(LX_openat, AT, path, RDWR | CREAT, 0644);
    if (fd < 0)
        return fd;
    long n = sc3(LX_write, fd, text, lx_strlen(text));
    sc1(LX_close, fd);
    return n;
}

static char g_text[16384];
static const char *get(const char *path)
{
    long fd = sc4(LX_openat, AT, path, RDONLY, 0), n = 0, r = fd;
    if (fd >= 0) {
        while ((r = sc3(LX_read, fd, g_text + n, sizeof(g_text) - 1 - n)) > 0)
            n += r;
        sc1(LX_close, fd);
    }
    g_text[n] = 0;
    return r < 0 ? "?" : g_text;
}

static long made(const char *path) { return sc3(LX_mkdirat, AT, path, 0755); }
static long gone(const char *path) { return sc3(LX_unlinkat, AT, path, 0); }
static long rmdir_(const char *path) { return sc3(LX_unlinkat, AT, path, 0x200); }
static long mount_(const char *from, const char *to, const char *type, long flags)
{
    return sc5(LX_mount, from, to, type, flags, 0);
}
static long look(const char *path)
{
    long fd = sc4(LX_openat, AT, path, RDONLY, 0);
    if (fd >= 0)
        sc1(LX_close, fd);
    return fd < 0 ? fd : 0;
}

/* fn in a child with namespaces of its own; its number. */
static long start(long flags, int (*fn)(long), long arg)
{
    long pid = sc5(LX_clone, flags | CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        g_failed = 0;
        lx_exit(fn(arg) | g_failed);
    }
    return pid;
}
static int ended(long pid)
{
    int status = -1;
    return pid > 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 0;
}

/* ---- */

static void binds(void)
{
    CHECK(made("/tmp/ns/a") == 0 && made("/tmp/ns/b") == 0 && made("/tmp/ns/c") == 0 && made("/tmp/ns/a/in") == 0);
    CHECK(put("/tmp/ns/a/f", "one") == 3 && put("/tmp/ns/one", "x") == 1);
    CHECK(mount_("/tmp/ns/a", "/tmp/ns/b", 0, MS_BIND) == 0);
    CHECK(same(get("/tmp/ns/b/f"), "one") && put("/tmp/ns/b/g", "two") == 3 && same(get("/tmp/ns/a/g"), "two"));
    CHECK(sc4(LX_renameat, AT, "/tmp/ns/b/g", AT, "/tmp/ns/a/h") == -E_XDEV); /* one file, two mounts */
    CHECK(sc4(LX_renameat, AT, "/tmp/ns/b/g", AT, "/tmp/ns/b/h") == 0 && look("/tmp/ns/a/h") == 0);
    /* `..` goes back by the name that it came by. */
    CHECK(sc1(LX_chdir, "/tmp/ns/b/in") == 0 && look("../../one") == 0 && sc1(LX_chdir, "/") == 0);
    CHECK(mount_(0, "/tmp/ns/b", 0, MS_BIND | MS_REMOUNT | MS_RDONLY) == 0);
    CHECK(put("/tmp/ns/b/f", "no") == -E_ROFS && gone("/tmp/ns/b/h") == -E_ROFS && put("/tmp/ns/a/f", "ONE") == 3);
    CHECK(same(get("/tmp/ns/b/f"), "ONE") && has(get("/proc/self/mountinfo"), " /tmp/ns/b ro"));
    /* Nor by way of a file opened there. */
    char path[64];
    long fd = sc4(LX_openat, AT, "/tmp/ns/b/f", RDONLY, 0);
    CHECK(sc3(LX_faccessat, AT, "/tmp/ns/b/f", 2) == -E_ROFS && sc3(LX_faccessat, AT, "/tmp/ns/b/f", 4) == 0);
#ifdef __x86_64__
    CHECK(sc2(LX_access, "/tmp/ns/b/f", 2) == -E_ROFS && sc2(LX_access, "/tmp/ns/b/f", 0) == 0 && sc2(LX_access, "/tmp/ns/b/f", 1) == -E_ACCES);
#endif
    CHECK(fd >= 0 && look(join3(path, "/proc/self/fd/", fd, "")) == 0 && sc4(LX_openat, AT, path, RDWR, 0) == -E_ROFS);
    CHECK(sc3(LX_fchmodat, AT, path, 0600) == -E_ROFS && sc1(LX_close, fd) == 0);
    CHECK(mount_("/tmp/ns/b", "/tmp/ns/c", 0, MS_MOVE) == 0 && look("/tmp/ns/b/f") == -E_NOENT);
    CHECK(same(get("/tmp/ns/c/f"), "ONE") && sc2(LX_umount2, "/tmp/ns/c", 0) == 0 && look("/tmp/ns/c/f") == -E_NOENT);
    /* A file, over another. */
    CHECK(mount_("/tmp/ns/a/f", "/tmp/ns/one", 0, MS_BIND) == 0 && same(get("/tmp/ns/one"), "ONE"));
    CHECK(sc2(LX_umount2, "/tmp/ns/one", 0) == 0 && same(get("/tmp/ns/one"), "x"));
    CHECK(gone("/tmp/ns/a/f") == 0 && gone("/tmp/ns/a/h") == 0 && rmdir_("/tmp/ns/a/in") == 0);
    /* And over the machine's own, whose names are made at each look: what a container is not to read. */
    CHECK(put("/tmp/ns/one", "x") == 1 && has(get("/proc/version"), "Linux"));
    CHECK(mount_("/tmp/ns/one", "/proc/version", 0, MS_BIND) == 0 && same(get("/proc/version"), "x"));
    CHECK(mount_("/proc/sys", "/proc/sys", 0, MS_BIND) == 0);
    CHECK(mount_(0, "/proc/sys", 0, MS_BIND | MS_REMOUNT | MS_RDONLY) == 0 && look("/proc/sys/kernel/ostype") == 0);
    CHECK(has(get("/proc/self/mountinfo"), " /proc/sys ro") && sc2(LX_umount2, "/proc/sys", 0) == 0);
    CHECK(sc2(LX_umount2, "/proc/version", 0) == 0 && has(get("/proc/version"), "Linux"));
    if (look("/sys/fs/cgroup") == 0) {
        CHECK(mount_("none", "/sys/fs/cgroup", "tmpfs", 0) == 0 && put("/sys/fs/cgroup/f", "in") == 2);
        CHECK(same(get("/sys/fs/cgroup/f"), "in") && look("/sys/fs/cgroup/../../kernel") == 0);
        CHECK(sc2(LX_umount2, "/sys/fs/cgroup", 0) == 0 && look("/sys/fs/cgroup/f") == -E_NOENT);
    }
    CHECK(rmdir_("/tmp/ns/a") == 0 && rmdir_("/tmp/ns/b") == 0 && rmdir_("/tmp/ns/c") == 0 && gone("/tmp/ns/one") == 0);
}

static unsigned mode_of(const char *path)
{
    struct lx_stat st;
    return sc4(LX_newfstatat, AT, path, &st, 0) == 0 ? st.st_mode & 07777 : 0;
}

static void here(void)
{
    /* The options are the new mount's. By its name, `.` is still what the mount covers. */
    CHECK(made("/tmp/ns/a") == 0 && sc1(LX_chdir, "/tmp/ns/a") == 0);
    CHECK(sc5(LX_mount, "none", ".", "tmpfs", 0, "mode=2750,uid=7,size=4k") == 0);
    CHECK(mode_of(".") == 0755 && mode_of("/tmp/ns/a") == 02750 && put("/tmp/ns/a/one", "1") == 1);
    CHECK(put("/tmp/ns/a/two", "2") < 0 && put("/tmp/ns/two", "2") == 1 && gone("/tmp/ns/two") == 0);
    CHECK(sc1(LX_chdir, "/") == 0 && sc2(LX_umount2, "/tmp/ns/a", 0) == 0 && mode_of("/tmp/ns/a") == 0755);
    CHECK(sc5(LX_mount, "none", "/tmp/ns/a", "tmpfs", 0, "mode=9") == -E_INVAL && look("/tmp/ns/a") == 0);

    CHECK(mount_("none", "/tmp/ns/a", "tmpfs", MS_NOEXEC) == 0 && put("/tmp/ns/a/code", "x") == 1);
    long fd = sc4(LX_openat, AT, "/tmp/ns/a/code", RDONLY, 0);
    CHECK(sc6(LX_mmap, 0, 4096, 1 | 4, 2, fd, 0) == -E_PERM); /* PROT_READ | PROT_EXEC, MAP_PRIVATE */
    long at = sc6(LX_mmap, 0, 4096, 1, 2, fd, 0);
    CHECK(at > 0 && sc3(LX_mprotect, at, 4096, 1 | 4) == -E_ACCES && sc2(LX_munmap, at, 4096) == 0);
    CHECK(mount_(0, "/tmp/ns/a", 0, MS_BIND | MS_REMOUNT) == 0);
    at = sc6(LX_mmap, 0, 4096, 1 | 4, 2, fd, 0);
    CHECK(at > 0 && sc2(LX_munmap, at, 4096) == 0 && sc1(LX_close, fd) == 0);
    /* What the mount refused it still does through a file that was open when it went, and only that. */
    CHECK(mount_(0, "/tmp/ns/a", 0, MS_BIND | MS_REMOUNT | MS_NOEXEC) == 0 && made("/tmp/ns/b") == 0);
    CHECK(mount_("/tmp/ns/a", "/tmp/ns/b", 0, MS_BIND) == 0 && mount_(0, "/tmp/ns/b", 0, MS_BIND | MS_REMOUNT) == 0);
    fd = sc4(LX_openat, AT, "/tmp/ns/a/code", RDWR, 0);
    long free_ = sc4(LX_openat, AT, "/tmp/ns/b/code", RDWR, 0);
    CHECK(sc2(LX_umount2, "/tmp/ns/a", DETACH) == 0 && sc2(LX_umount2, "/tmp/ns/b", DETACH) == 0);
    CHECK(sc6(LX_mmap, 0, 4096, 1 | 4, 2, fd, 0) == -E_PERM && sc3(LX_write, fd, "y", 1) == 1);
    at = sc6(LX_mmap, 0, 4096, 1 | 4, 2, free_, 0);
    CHECK(at > 0 && sc2(LX_munmap, at, 4096) == 0 && sc1(LX_close, fd) == 0 && sc1(LX_close, free_) == 0);

    /* A file system in memory whose root alone is in use is in use, whether by a process that stands there or by a bind. */
    CHECK(mount_("none", "/tmp/ns/a", "tmpfs", 0) == 0 && put("/tmp/ns/a/mark", "in") == 2 && sc1(LX_chdir, "/tmp/ns/a") == 0);
    CHECK(sc2(LX_umount2, "/tmp/ns/a", 0) == -E_BUSY && look("mark") == 0);
    CHECK(sc2(LX_umount2, "/tmp/ns/a", DETACH) == 0 && look("mark") == 0 && put("more", "x") == 1 && look("more") == 0);
    CHECK(sc1(LX_chdir, "/") == 0);

    /* What is mounted on a directory of /proc is there through a bind of it, though such a directory is made anew at
     * each look. And the root of a process that never had one of its own leads to the system's. */
    CHECK(mount_("/proc", "/tmp/ns/a", 0, MS_BIND) == 0 && mount_("none", "/tmp/ns/a/sys", "tmpfs", 0) == 0);
    CHECK(put("/tmp/ns/a/sys/mine", "1") == 1 && look("/tmp/ns/a/sys/mine") == 0 && look("/proc/sys/mine") == -E_NOENT);
    CHECK(look("/tmp/ns/a/sys/kernel") == -E_NOENT && look("/proc/sys/kernel") == 0);
    CHECK(sc2(LX_umount2, "/tmp/ns/a/sys", 0) == 0 && look("/tmp/ns/a/sys/kernel") == 0);
    CHECK(look("/proc/self/root/tmp/ns") == 0 && look("/proc/1/root/tmp/ns") == 0);
    CHECK(sc2(LX_umount2, "/tmp/ns/a", 0) == 0 && rmdir_("/tmp/ns/a") == 0 && rmdir_("/tmp/ns/b") == 0);
}

static long overlay(const char *options) { return sc5(LX_mount, "none", "/tmp/ns/r/all", "overlay", 0, options); }

/* This program as `path`; and the end of it, run from there: 7. */
static long copied(const char *path)
{
    long from = sc4(LX_openat, AT, "/proc/self/exe", RDONLY, 0), to = sc4(LX_openat, AT, path, RDWR | CREAT, 0755), n, all = 0;
    while (from >= 0 && to >= 0 && (n = sc3(LX_read, from, g_text, sizeof(g_text))) > 0)
        all += sc3(LX_write, to, g_text, n);
    sc1(LX_close, from);
    sc1(LX_close, to);
    return all;
}
static int runs(long path)
{
    const char *const args[] = { (const char *)path, "there", 0 }, *const none[] = { 0 };
    return (int)sc3(EXECVE, path, args, none);
}

/* What the layers have of a file is one file to whoever has it open, runs it, watches it or mounts it elsewhere. */
static void overlay_files(void)
{
    unsigned event[80];
    char text[8] = "";
    int status = 0;
    CHECK(copied("one/prog") > 4096 && put("one/open", "old") == 3 && put("one/bound", "old") == 3 && put("place", "") == 0);
    CHECK(made("u:p") == 0 && made("w:k") == 0 && overlay("lowerdir=one,upperdir=u\\:p,workdir=w\\:k") == 0);
    long pid = start(0, runs, (long)"all/prog");
    CHECK(pid > 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 7 << 8 && look("u:p/prog") == -E_NOENT);
    long fd = sc4(LX_openat, AT, "all/open", RDONLY, 0), in = sc1(INOTIFY, 04000); /* IN_NONBLOCK */
    long w = sc3(WATCH, in, "all/open", 2);                                      /* IN_MODIFY */
    CHECK(fd >= 0 && w > 0 && put("all/open", "new") == 3 && look("u:p/open") == 0);
    CHECK(sc3(LX_read, fd, text, 3) == 3 && same(text, "new"));
    CHECK(sc3(LX_read, in, event, sizeof(event)) >= 16 && event[0] == (unsigned)w && event[1] == 2);
    sc1(LX_close, in);
    sc1(LX_close, fd);
    CHECK(mount_("all/bound", "place", 0, MS_BIND) == 0 && put("place", "new") == 3);
    CHECK(same(get("all/bound"), "new") && same(get("one/bound"), "old") && same(get("u:p/bound"), "new"));
    CHECK(sc2(LX_umount2, "place", 0) == 0 && sc2(LX_umount2, "all", 0) == 0);
}

static void overlays(void)
{
    CHECK(mount_("none", "/tmp/ns/r", "tmpfs", 0) == 0 && sc1(LX_chdir, "/tmp/ns/r") == 0);
    CHECK(made("one") == 0 && made("two") == 0 && made("up") == 0 && made("work") == 0 && made("all") == 0);
    CHECK(made("one/d") == 0 && made("two/d") == 0 && put("one/d/x", "x") == 1 && put("two/d/y", "y") == 1);
    CHECK(put("one/f", "1") == 1 && put("one/g", "g") == 1 && put("two/f", "2") == 1);
    CHECK(overlay("upperdir=up,workdir=work") == -E_INVAL && overlay("lowerdir=one,upperdir=up") == -E_INVAL);
    CHECK(overlay("lowerdir=none") == -E_NOENT);
    CHECK(overlay("lowerdir=two:one,upperdir=up,workdir=work") == 0);
    CHECK(same(get("all/f"), "2") && same(get("all/g"), "g") && same(get("all/d/x"), "x") && same(get("all/d/y"), "y"));
    /* What is written goes to the topmost layer. */
    CHECK(put("all/g", "G") == 1 && same(get("all/g"), "G") && same(get("one/g"), "g") && same(get("up/g"), "G"));
    CHECK(put("all/d/new", "n") == 1 && look("up/d/new") == 0 && look("two/d/new") == -E_NOENT);
    /* What is taken away is away, and in its layer still. */
    CHECK(gone("all/f") == 0 && look("all/f") == -E_NOENT && same(get("two/f"), "2") && same(get("one/f"), "1"));
    CHECK(put("all/f", "3") == 1 && same(get("all/f"), "3"));
    CHECK(sc4(LX_renameat, AT, "all/g", AT, "all/h") == 0 && look("all/g") == -E_NOENT && same(get("all/h"), "G"));
    CHECK(sc4(LX_renameat, AT, "all/d", AT, "all/e") == -E_XDEV); /* mv(1) copies then, as on Linux */
    CHECK(rmdir_("all/d") == -E_NOTEMPTY && gone("all/d/x") == 0 && gone("all/d/y") == 0 && gone("all/d/new") == 0);
    CHECK(rmdir_("all/d") == 0 && look("all/d") == -E_NOENT && made("all/d") == 0 && look("all/d/x") == -E_NOENT);
    CHECK(look("one/d/x") == 0 && sc2(LX_umount2, "all", 0) == 0 && look("all/f") == -E_NOENT);
    /* The same layers another time, and only to be read. */
    CHECK(overlay("lowerdir=up:two:one") == 0 && same(get("all/f"), "3") && look("all/g") == -E_NOENT);
    CHECK(look("all/d/x") == -E_NOENT && put("all/f", "4") == -E_ROFS && gone("all/f") == -E_ROFS);
    CHECK(sc2(LX_umount2, "all", 0) == 0);
    overlay_files();
    /* A device that is brought up is the same one. */
    struct lx_stat st;
    long zero = -1;
    char b[2] = { 1, 1 };
    CHECK(sc4(LX_mknodat, AT, "one/zero", 0020600, 1 << 8 | 5) == 0 && overlay("lowerdir=one,upperdir=up,workdir=work") == 0);
    CHECK(sc3(LX_fchmodat, AT, "all/zero", 0644) == 0 && sc4(LX_newfstatat, AT, "up/zero", &st, 0) == 0);
    CHECK(st.st_mode == 0020644 && st.st_rdev == (1 << 8 | 5) && (zero = sc4(LX_openat, AT, "all/zero", RDONLY, 0)) >= 0);
    CHECK(sc3(LX_read, zero, b, 2) == 2 && b[0] == 0 && b[1] == 0 && sc1(LX_close, zero) == 0 && sc2(LX_umount2, "all", 0) == 0);
    CHECK(sc1(LX_chdir, "/") == 0 && sc2(LX_umount2, "/tmp/ns/r", 0) == 0);
}

/* A root of its own on `/tmp/ns/r`, with /proc in it: what a container's first process does. */
static int g_ends[4];
static int enter_root(void)
{
    CHECK(mount_("none", "/tmp/ns/r", "tmpfs", 0) == 0 && put("/tmp/ns/r/mark", "in") == 2);
    CHECK(made("/tmp/ns/r/proc") == 0 && made("/tmp/ns/r/old") == 0);
    CHECK(sc1(LX_chdir, "/tmp/ns/r") == 0 && sc2(LX_pivot_root, ".", "old") == 0 && sc1(LX_chdir, "/") == 0);
    CHECK(look("/mark") == 0 && look("/old/tmp/ns") == 0);
    CHECK(sc2(LX_umount2, "/old", DETACH) == 0 && rmdir_("/old") == 0);
    CHECK(look("/tmp/ns") == -E_NOENT && look("../../tmp") == -E_NOENT);
    CHECK(mount_("proc", "/proc", "proc", 0) == 0);
    return g_failed;
}

/* A process of the namespace whose root is that by its own word (`own`) or by none: both follow a new one. */
static int follows(long own)
{
    char c;
    if (own)
        CHECK(sc1(LX_chroot, "/") == 0);
    CHECK(sc1(LX_chdir, "/") == 0 && sc3(LX_write, g_ends[3], "x", 1) == 1 && sc3(LX_read, g_ends[0], &c, 1) == 1);
    CHECK(look("/mark") == 0 && look("mark") == 0 && look("/tmp/ns") == -E_NOENT && look("../../tmp") == -E_NOENT);
    char path[128];
    long n = sc4(LX_readlinkat, AT, "/proc/self/exe", path, 127); /* this program is not in the new root */
    path[n > 0 ? n : 0] = 0;
    CHECK(n < 0 || look(path) == -E_NOENT);
    return 0;
}

static int in_root(long arg)
{
    (void)arg;
    char c;
    CHECK(sc1(LX_unshare, NEWNS) == 0 && sc2(LX_pipe2, g_ends, 0) == 0 && sc2(LX_pipe2, g_ends + 2, 0) == 0);
    long one = start(0, follows, 0), two = start(0, follows, 1);
    CHECK(sc3(LX_read, g_ends[2], &c, 1) == 1 && sc3(LX_read, g_ends[2], &c, 1) == 1);
    enter_root();
    CHECK(sc3(LX_write, g_ends[1], "xx", 2) == 2 && ended(one) && ended(two));
    const char *all = get("/proc/self/mountinfo");
    CHECK(has(all, " / / ") && has(all, " /proc ") && !has(all, "/tmp/ns") && !has(all, "/dev"));
    return 0;
}

/* The other way to go in: the old root is put on the new one itself, and is the first to go from there. */
static int same_place(long arg)
{
    (void)arg;
    CHECK(sc1(LX_unshare, NEWNS) == 0 && mount_("none", "/tmp/ns/r", "tmpfs", 0) == 0 && put("/tmp/ns/r/mark", "in") == 2);
    CHECK(sc1(LX_chdir, "/tmp/ns/r") == 0 && sc2(LX_pivot_root, ".", ".") == 0);
    CHECK(look("/mark") == 0 && sc2(LX_umount2, ".", DETACH) == 0 && look("/mark") == 0 && look("/tmp/ns") == -E_NOENT);
    CHECK(sc1(LX_chdir, "/") == 0 && look("mark") == 0 && look("../tmp") == -E_NOENT);
    CHECK(sc2(LX_umount2, ".", DETACH) < 0 && look("/mark") == 0); /* the root itself stays */
    return 0;
}

static void root(void)
{
    long pid = start(0, in_root, 0);
    CHECK(ended(pid));
    pid = start(0, same_place, 0);
    CHECK(ended(pid));
    CHECK(look("/tmp/ns/r/mark") == -E_NOENT && !has(get("/proc/self/mountinfo"), "/tmp/ns"));
}

static char g_name[65 * 6];
static const char *host(void) { return sc1(LX_uname, g_name) == 0 ? g_name + 65 : "?"; }

static int in_name(long arg)
{
    (void)arg;
    CHECK(sc2(LX_sethostname, "inside", 6) == 0 && same(host(), "inside"));
    return 0;
}

static void name(void)
{
    CHECK(sc1(LX_uname, g_name) == 0);
    static char before[65];
    for (int i = 0; i < 65; i++)
        before[i] = g_name[65 + i];
    CHECK(ended(start(NEWUTS, in_name, 0)) && same(host(), before));
}

/* Waits to be ended; inside, once its parent is the first process, which an orphan's becomes. */
static int leaf(long in)
{
    struct { long s, ns; } t = { 0, 1000000 };
    for (int i = 0; in && i < 2000 && sc0(LX_getppid) != 1; i++)
        sc2(LX_nanosleep, &t, 0);
    CHECK(!in || (sc0(LX_getpid) > 1 && sc0(LX_getppid) == 1));
    for (;;)
        sc2(LX_nanosleep, &t, 0);
}

static int branch(long arg)
{
    (void)arg;
    CHECK(sc0(LX_getppid) == 1 && start(0, leaf, 1) > sc0(LX_getpid)); /* an orphan, once this one has ended */
    return 3;
}

static int sends(long sig)
{
    CHECK(sc2(LX_kill, 1, sig) == 0);
    return 0;
}

/* A first process that takes its signals by waiting for them, as tini does, gets those from inside; one that it lets in
 * with no handler does nothing. */
static void waits(void)
{
    uint64_t term = 1ull << 14, usr1 = 1ull << 9, both = term | usr1, was;
    struct { long s, ns; } now = { 0, 0 };
    CHECK(sc4(LX_rt_sigprocmask, 0, &both, &was, 8) == 0 && ended(start(0, sends, 15)) && ended(start(0, sends, 10)));
    CHECK(sc4(SIGTIMEDWAIT, &term, 0, &now, 8) == 15 && sc4(SIGTIMEDWAIT, &term, 0, &now, 8) == -11);
    CHECK(sc4(LX_rt_sigprocmask, 2, &was, 0, 8) == 0 && sc4(SIGTIMEDWAIT, &usr1, 0, &now, 8) == -11);
}

static int first(long outside)
{
    char path[64];
    long self = sc4(LX_readlinkat, AT, "/proc/self", path, 63);
    CHECK(sc0(LX_getpid) == 1 && sc0(LX_getppid) == 0 && sc0(LX_gettid) == 1);
    CHECK(self == 1 && path[0] == '1'); /* the machine's /proc says what the reader is called */
    CHECK(sc2(LX_kill, 1, 15) == 0 && sc2(LX_kill, 1, 9) == 0); /* no handler: nothing, from inside */
    waits();
    CHECK(sc2(LX_kill, outside, 0) == -E_SRCH);
    long two = start(0, leaf, 1);
    CHECK(two > 1 && two < outside && has(get(join3(path, "/proc/", two, "/status")), "PPid:\t1\n"));
    CHECK(look(join3(path, "/proc/", outside, "/stat")) == -E_NOENT);
    int status = 0;
    long three = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (three == 0)
        lx_exit(branch(0));
    CHECK(three > two && sc4(LX_wait4, three, &status, 0, 0) == three && status == 3 << 8);
    CHECK(sc4(LX_wait4, -1, &status, NOHANG, 0) == 0); /* the leaf and the orphan */
    /* A signal to every process there is stays inside, ends those of a namespace further in, and spares the sender. */
    long in = start(NEWPID, leaf, 0);
    CHECK(in > three && sc2(LX_kill, -1, 9) == 0);
    for (int i = 0; i < 3; i++)
        CHECK(sc4(LX_wait4, -1, &status, 0, 0) > 0 && status == 9);
    CHECK(sc4(LX_wait4, -1, &status, 0, 0) == -E_CHILD && sc2(LX_kill, -1, 0) == -E_SRCH);
    start(0, leaf, 1);
    return 0; /* and what is there ends with it */
}

static void processes(void)
{
    struct { long s, ns; } t = { 0, 1000000 };
    long me = sc0(LX_getpid), pid = start(NEWPID, first, me), after = start(0, leaf, 0);
    int status = 0;
    char path[64];
    CHECK(pid > me && ended(pid));
    sc2(LX_kill, after, 9);
    sc4(LX_wait4, after, &status, 0, 0);
    /* From outside, its first process can be ended like any other. */
    int ends[2];
    CHECK(sc2(LX_pipe2, ends, 0) == 0);
    pid = sc5(LX_clone, NEWPID | CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        long child = sc5(LX_clone, CHLD, 0, 0, 0, 0);
        if (child > 0)
            sc3(LX_write, ends[1], "x", 1);
        for (;;)
            sc2(LX_nanosleep, &t, 0);
    }
    char c;
    CHECK(sc3(LX_read, ends[0], &c, 1) == 1);
    CHECK(sc2(LX_kill, pid, 9) == 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 9);
    CHECK(look(join3(path, "/proc/", pid + 1, "/stat")) == -E_NOENT); /* its child went first */
    sc1(LX_close, ends[0]);
    sc1(LX_close, ends[1]);
}

static int in_memory(long id)
{
    char stat[256];
    CHECK(sc3(LX_shmget, 77, 4096, 0600) == -E_NOENT && sc3(LX_shmctl, id, 2, stat) == -E_INVAL);
    CHECK(sc3(LX_shmget, 77, 8192, 03600) >= 0);
    return 0; /* and what it made goes with it */
}

static void memory(void)
{
    char stat[256];
    long id = sc3(LX_shmget, 77, 4096, 03600);
    CHECK(id >= 0 && ended(start(NEWIPC, in_memory, id)));
    CHECK(sc3(LX_shmget, 77, 4096, 0600) == id && sc3(LX_shmctl, id, 2, stat) == 0 && sc3(LX_shmctl, id, 0, 0) == 0);
}

static uint64_t number(const char *path)
{
    struct lx_stat st;
    return sc4(LX_newfstatat, AT, path, &st, 0) == 0 ? st.st_ino : 0;
}

static int wait_byte(long ends)
{
    char c;
    CHECK(sc2(LX_sethostname, "held", 4) == 0);
    sc3(LX_write, ((int *)ends)[3], "x", 1);
    return sc3(LX_read, ((int *)ends)[0], &c, 1) == 1 ? 0 : 1;
}

static int to_name(long fd)
{
    CHECK(sc2(LX_setns, fd, NEWUTS) == 0 && same(host(), "held"));
    return 0;
}

/* Its own namespace's file is not mounted in it, nor its parent's; and what is mounted over a file of /proc is there for
 * it alone: to others the file is what it was. */
static int covers(long ends)
{
    char c;
    CHECK(mount_("/proc/self/ns/mnt", "/tmp/ns/held", 0, MS_BIND) == -E_INVAL);
    CHECK(mount_("/tmp/ns/held", "/proc/uptime", 0, MS_BIND) == 0 && same(get("/proc/uptime"), ""));
    CHECK(sc3(LX_write, ((int *)ends)[3], "x", 1) == 1 && sc3(LX_read, ((int *)ends)[0], &c, 1) == 1);
    return 0;
}

static void covered(int *ends)
{
    struct { long s, ns; } t = { 0, 60000000 };
    char before[64], c, path[64];
    CHECK(put("/tmp/ns/held", "") == 0 && look("/proc/uptime") == 0);
    long pid = start(NEWNS, covers, (long)ends);
    CHECK(pid > 0 && sc3(LX_read, ends[2], &c, 1) == 1);
    const char *now = get("/proc/uptime");
    int n = 0;
    while (now[n] && n < 63) {
        before[n] = now[n];
        n++;
    }
    before[n] = 0;
    sc2(LX_nanosleep, &t, 0);
    CHECK(n > 3 && !same(get("/proc/uptime"), before));
    CHECK(mount_(join3(path, "/proc/", pid, "/ns/mnt"), "/tmp/ns/held", 0, MS_BIND) == 0);
    CHECK(sc3(LX_write, ends[1], "x", 1) == 1 && ended(pid));
    CHECK(sc2(LX_umount2, "/tmp/ns/held", 0) == 0 && gone("/tmp/ns/held") == 0);
}

static void files(void)
{
    static const char *const names[] = { "cgroup", "ipc", "mnt", "net", "pid", "pid_for_children", "user", "uts" };
    char path[64], text[64], c;
    for (int i = 0; i < 8; i++) {
        char *p = path;
        for (const char *s = "/proc/self/ns/"; *s;)
            *p++ = *s++;
        for (const char *s = names[i]; (*p++ = *s++);) {}
        uint64_t n = number(path);
        long got = sc4(LX_readlinkat, AT, path, text, 63);
        CHECK(n != 0 && got > 6);
        text[got > 0 ? got : 0] = 0;
        char want[64];
        CHECK(has(text, join3(want, ":[", (long)n, "]")));
    }
    CHECK(number("/proc/self/ns/pid") == number("/proc/self/ns/pid_for_children"));
    int ends[4];
    CHECK(sc2(LX_pipe2, ends, 0) == 0 && sc2(LX_pipe2, ends + 2, 0) == 0);
    long pid = start(NEWUTS, wait_byte, (long)ends);
    CHECK(pid > 0 && sc3(LX_read, ends[2], &c, 1) == 1);
    join3(path, "/proc/", pid, "/ns/uts");
    uint64_t theirs = number(path);
    CHECK(theirs != 0 && theirs != number("/proc/self/ns/uts") && put("/tmp/ns/held", "") == 0);
    CHECK(mount_(path, "/tmp/ns/held", 0, MS_BIND) == 0 && number("/tmp/ns/held") == theirs);
    sc3(LX_write, ends[1], "x", 1);
    CHECK(ended(pid)); /* nobody is in it, and its name holds it */
    long fd = sc4(LX_openat, AT, "/tmp/ns/held", RDONLY, 0);
    CHECK(fd >= 0 && ended(start(0, to_name, fd)));
    sc1(LX_close, fd);
    CHECK(sc2(LX_umount2, "/tmp/ns/held", 0) == 0 && gone("/tmp/ns/held") == 0);
    covered(ends);
    for (int i = 0; i < 4; i++)
        sc1(LX_close, ends[i]);
}

static int box(long ends)
{
    enter_root();
    wait_byte(ends);
    return 0;
}

static int inside(long arg)
{
    CHECK(sc0(LX_getpid) > 1 && look("/mark") == 0 && look("/tmp/ns") == -E_NOENT && same(host(), "held"));
    CHECK(has(get("/proc/1/stat"), "1 (") && sc3(LX_shmget, 78, 4096, 0600) == arg);
    return 0;
}

static int goes_in(long pid)
{
    char path[64];
    long fd[4];
    static const char *const names[] = { "/ns/uts", "/ns/ipc", "/ns/pid", "/ns/mnt" };
    static const long kinds[] = { NEWUTS, NEWIPC, 0, NEWNS };
    for (int i = 0; i < 4; i++)
        fd[i] = sc4(LX_openat, AT, join3(path, "/proc/", pid, names[i]), RDONLY, 0);
    CHECK(sc2(LX_setns, fd[0], NEWNS) == -E_INVAL);
    for (int i = 0; i < 4; i++) {
        CHECK(fd[i] >= 0 && sc2(LX_setns, fd[i], kinds[i]) == 0);
        sc1(LX_close, fd[i]);
    }
    CHECK(sc0(LX_getpid) != 1); /* its own number stays; its children's are the namespace's */
    CHECK(ended(start(0, inside, -E_NOENT)));
    return 0;
}

static void joins(void)
{
    char c;
    int ends[4];
    CHECK(sc2(LX_pipe2, ends, 0) == 0 && sc2(LX_pipe2, ends + 2, 0) == 0);
    long pid = start(NEWNS | NEWUTS | NEWIPC | NEWPID, box, (long)ends);
    CHECK(pid > 0 && sc3(LX_read, ends[2], &c, 1) == 1);
    CHECK(ended(start(0, goes_in, pid)));
    sc3(LX_write, ends[1], "x", 1);
    CHECK(ended(pid));
    for (int i = 0; i < 4; i++)
        sc1(LX_close, ends[i]);
}

/* One thread of two in a view of its own, as programs in languages with threads of their own make a container: it goes
 * on when the other has looked. */
static volatile int g_turn;
static char g_stack[2][16384] __attribute__((aligned(16)));
static uint64_t g_tcb[2][8];
static int32_t g_tid[2], g_gone[2];

static void turn(int n)
{
    while (__atomic_load_n(&g_turn, __ATOMIC_ACQUIRE) != n)
        sc0(LX_sched_yield);
}
static void next_turn(void) { __atomic_add_fetch(&g_turn, 1, __ATOMIC_ACQ_REL); }

static long thread(int i, lx_thread_fn fn)
{
    unsigned long flags = 0x3d0f00; /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */
    g_gone[i] = 1;
    return lx_clone(fn, g_stack[i] + sizeof(g_stack[i]), 0, flags, &g_tid[i], &g_gone[i], g_tcb[i]);
}
static void joined(int i)
{
    while (__atomic_load_n(&g_gone[i], __ATOMIC_ACQUIRE) != 0)
        sc0(LX_sched_yield);
}

static int sees(long arg)
{
    (void)arg;
    CHECK(look("mark") == 0 && look("/tmp/ns/r/mark") == 0); /* those of the thread that made it */
    return 0;
}

static int second(void *arg)
{
    (void)arg;
    CHECK(look("mark") == 0 && look("/tmp/ns/r/mark") == 0);
    CHECK(sc1(LX_chdir, "/tmp") == 0);
    return 0;
}

static int third(void *arg)
{
    (void)arg;
    CHECK(sc1(LX_chroot, "/tmp/ns/r") == 0 && look("/mark") == 0);
    return 0;
}

static int apart(void *arg)
{
    (void)arg;
    CHECK(sc1(LX_unshare, NEWUTS) == -E_INVAL && sc1(LX_unshare, NEWNS) == 0 && sc1(LX_umask, 077) == 022);
    CHECK(mount_("none", "/tmp/ns/r", "tmpfs", 0) == 0 && put("/tmp/ns/r/mark", "in") == 2);
    CHECK(sc1(LX_chdir, "/tmp/ns/r") == 0 && look("mark") == 0);
    CHECK(has(get("/proc/thread-self/mountinfo"), " /tmp/ns/r "));
    next_turn();
    turn(2);
    CHECK(ended(start(0, sees, 0)));
    CHECK(thread(1, second) > 0);
    joined(1);
    char at[64];
    CHECK(sc2(LX_getcwd, at, 64) == 5 && same(at, "/tmp")); /* what the thread it started did */
    CHECK(thread(1, third) > 0);   /* and a new root is for both */
    joined(1);
    CHECK(look("/mark") == 0 && look("/tmp") == -E_NOENT && sc2(LX_getcwd, at, 64) == 2 && same(at, "/"));
    next_turn();
    turn(4);
    return 0;
}

static int in_threads(long arg)
{
    char at[64], path[64];
    (void)arg;
    CHECK(sc1(LX_chdir, "/tmp/ns") == 0 && thread(0, apart) > 0);
    for (int n = 1; n <= 3; n += 2) {
        turn(n);
        CHECK(look("/tmp/ns/r/mark") == -E_NOENT && look("/mark") == -E_NOENT && look("r") == 0);
        CHECK(sc2(LX_getcwd, at, 64) == 8 && same(at, "/tmp/ns") && !has(get("/proc/self/mountinfo"), "/tmp/ns"));
        CHECK(n != 1 || has(get(join3(path, "/proc/self/task/", g_tid[0], "/mountinfo")), " /tmp/ns/r "));
        CHECK(sc1(LX_umask, 022) == 022 && sc4(LX_readlinkat, AT, "/proc/self/exe", path, 63) > 0);
        CHECK(n == 1 || sc1(LX_chroot, "/") == 0); /* the other thread has a view of its own, so this one is alone */
        next_turn();
    }
    joined(0);
    return 0;
}

/* The thread that is left when a process's first has ended: that one has no directory, mounts or namespace any more. */
static int stays(void *arg)
{
    char path[64];
    (void)arg;
    while (sc4(LX_readlinkat, AT, "/proc/self/cwd", path, 63) >= 0)
        sc0(LX_sched_yield);
    CHECK(sc4(LX_readlinkat, AT, "/proc/self/cwd", path, 63) == -E_NOENT);
    CHECK(sc4(LX_readlinkat, AT, "/proc/self/root", path, 63) == -E_NOENT);
    CHECK(sc4(LX_readlinkat, AT, "/proc/self/ns/mnt", path, 63) == -E_NOENT && look("/proc/self/ns/uts") == -E_NOENT);
    CHECK(same(get("/proc/self/mountinfo"), "?") && has(get("/proc/thread-self/mountinfo"), " / "));
    CHECK(sc1(LX_chdir, "/tmp/ns") == 0 && look("r") == 0);
    lx_exit(g_failed);
    return 0;
}
static int leaves(long arg)
{
    (void)arg;
    CHECK(thread(0, stays) > 0);
    sc1(LX_exit, 0);
    return 1;
}

/* The first thread in a root of its own: the others still have the program's name. */
static int still(void *arg)
{
    char path[64];
    (void)arg;
    turn(1);
    CHECK(sc4(LX_readlinkat, AT, "/proc/self/exe", path, 63) > 0 && look("/tmp/ns/r") == 0);
    next_turn();
    return 0;
}
static int first_apart(long arg)
{
    (void)arg;
    CHECK(thread(0, still) > 0);
    CHECK(sc1(LX_unshare, 0x200) == 0 && sc1(LX_chroot, "/tmp/ns") == 0); /* CLONE_FS */
    CHECK(look("/r") == 0 && look("/tmp") == -E_NOENT);
    next_turn();
    turn(2);
    joined(0);
    return 0;
}

static void threads(void)
{
    CHECK(ended(start(0, first_apart, 0)));
    CHECK(ended(start(0, leaves, 0)));
    CHECK(ended(start(0, in_threads, 0)) && look("/tmp/ns/r/mark") == -E_NOENT);
}

static int as_nobody(long unused)
{
    (void)unused;
    struct lx_stat st;
    char path[40];
    int n = -1;
    CHECK(sc3(LX_setresgid, 1000, 1000, 1000) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0);
    long m = sc4(LX_openat, AT, "/tmp/ns/r/ptmx", RDWR | LX_O_NOCTTY, 0);
    CHECK(m >= 0 && sc3(LX_ioctl, m, LX_TIOCGPTN, &n) == 0);
    CHECK(sc4(LX_newfstatat, AT, join3(path, "/tmp/ns/r/", n, ""), &st, 0) == 0 && st.st_uid == 1000 && st.st_gid == 5);
    return g_failed;
}

static int in_terminals(long outside)
{
    struct lx_stat st;
    char b[8], b2[40];
    int n = -1, no = 0;
    CHECK(sc5(LX_mount, "none", "/tmp/ns/r", "devpts", 0, "mode=9") == -E_INVAL);
    CHECK(sc5(LX_mount, "none", "/tmp/ns/r", "devpts", 0, "newinstance,ptmxmode=0666,mode=0620,gid=5") == 0);
    long m = sc4(LX_openat, AT, "/tmp/ns/r/ptmx", RDWR | LX_O_NOCTTY, 0), m2 = sc4(LX_openat, AT, "/tmp/ns/r/ptmx", RDWR | LX_O_NOCTTY, 0);
    CHECK(m >= 0 && m2 >= 0 && sc3(LX_ioctl, m2, LX_TIOCGPTN, &n) == 0 && n == 1);
    CHECK(sc3(LX_ioctl, m, LX_TIOCGPTN, &n) == 0 && n == 0 && sc3(LX_ioctl, m, LX_TIOCSPTLCK, &no) == 0);
    CHECK(sc4(LX_newfstatat, AT, "/tmp/ns/r/0", &st, 0) == 0 && (st.st_mode & 07777) == 0620 && st.st_gid == 5);
    CHECK(st.st_rdev == (136 << 8) && sc4(LX_newfstatat, AT, "/tmp/ns/r/ptmx", &st, 0) == 0 && (st.st_mode & 07777) == 0666);
    long s = sc4(LX_openat, AT, "/tmp/ns/r/0", RDWR | LX_O_NOCTTY, 0);
    CHECK(s >= 0 && sc3(LX_write, m, "hi\n", 3) == 3 && sc3(LX_read, s, b, 8) == 3 && b[0] == 'h' && b[2] == '\n');
    /* A descriptor's name leads to its own terminal, whatever has that name in /dev. */
    struct lx_stat own;
    long s2 = sc4(LX_openat, AT, join3(b2, "/proc/self/fd/", (int)s, ""), RDWR | LX_O_NOCTTY, 0);
    CHECK(s2 >= 0 && sc2(LX_fstat, s, &st) == 0 && sc2(LX_fstat, s2, &own) == 0 && own.st_ino == st.st_ino && own.st_dev == st.st_dev);
    sc1(LX_close, s2);
    /* Whoever opens a ptmx, the slave has the group that the mount says. */
    CHECK(ended(start(0, as_nobody, 0)));
    /* The machine's own, opened before, has a number there and nothing here, and the other way round. */
    char path[40];
    CHECK(sc3(LX_ioctl, outside, LX_TIOCGPTN, &n) == 0 && look(join3(path, "/tmp/ns/r/", n + 2, "")) == -E_NOENT);
    CHECK(sc4(LX_newfstatat, AT, join3(path, "/dev/pts/", n, ""), &st, 0) == 0);
    sc1(LX_close, m2);
    CHECK(look("/tmp/ns/r/1") == -E_NOENT && look("/tmp/ns/r/ptmx") == 0);
    sc1(LX_close, m);
    CHECK(sc3(LX_read, s, b, 8) == 0 && sc1(LX_close, s) == 0 && look("/tmp/ns/r/0") == -E_NOENT);
    CHECK(sc2(LX_umount2, "/tmp/ns/r", 0) == 0 && look("/tmp/ns/r/ptmx") == -E_NOENT);
    CHECK(sc5(LX_mount, "none", "/tmp/ns/r", "mqueue", 0, "size=1m") == -E_INVAL);
    CHECK(mount_("none", "/tmp/ns/r", "mqueue", 0) == 0 && sc2(LX_umount2, "/tmp/ns/r", 0) == 0);
    return 0;
}

static void terminals(void)
{
    long m = sc4(LX_openat, AT, "/dev/ptmx", RDWR | LX_O_NOCTTY, 0);
    CHECK(m >= 0 && ended(start(NEWNS, in_terminals, m)));
    sc1(LX_close, m);
}

static char g_long[6001];

static void programs(void)
{
    struct lx_stat a, b;
    char path[64];
    const char *args[] = { "/tmp/ns/prog", g_long, "last", 0 }, *env[] = { 0 };
    for (int i = 0; i < 6000; i++)
        g_long[i] = (char)('a' + i % 26);
    long in = sc4(LX_openat, AT, "/proc/self/exe", RDONLY, 0), out = sc4(LX_openat, AT, args[0], RDWR | CREAT, 0755), n;
    while ((n = sc3(LX_read, in, g_text, sizeof(g_text))) > 0)
        CHECK(sc3(LX_write, out, g_text, n) == n);
    sc1(LX_close, in), sc1(LX_close, out);
    CHECK(sc4(LX_newfstatat, AT, args[0], &a, 0) == 0);
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_execve, args[0], args, env);
        lx_exit(1);
    }
    struct lx_timespec t = { 0, 5000000 };
    for (int i = 0; i < 1000 && get(join3(path, "/proc/", pid, "/cmdline"))[5] != 'n'; i++) /* until it has started */
        sc2(LX_nanosleep, &t, 0);
    long fd = sc4(LX_openat, AT, path, RDONLY, 0), all = 0;
    while ((n = sc3(LX_read, fd, g_text + all, sizeof(g_text) - all)) > 0)
        all += n;
    sc1(LX_close, fd);
    CHECK(all == 13 + 6001 + 5 && same(g_text, args[0]) && same(g_text + 13, g_long) && same(g_text + 13 + 6001, "last"));
    /* The name goes; the link still leads to the file. */
    CHECK(gone(args[0]) == 0 && sc4(LX_newfstatat, AT, join3(path, "/proc/", pid, "/exe"), &b, 0) == 0);
    CHECK(a.st_ino == b.st_ino && a.st_dev == b.st_dev && a.st_size == b.st_size && look(path) == 0);
    int status;
    CHECK(sc2(LX_kill, pid, 9) == 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 9);
    /* An open file by its name, and through it by the mount it was opened through. */
    CHECK(put("/tmp/ns/r/f", "one") == 3 && put("/tmp/ns/g", "two") == 3);
    CHECK(mount_("/tmp/ns/r/f", "/tmp/ns/g", 0, MS_BIND) == 0);
    CHECK(mount_("none", "/tmp/ns/g", 0, MS_BIND | MS_REMOUNT | MS_RDONLY) == 0);
    fd = sc4(LX_openat, AT, "/tmp/ns/g", RDONLY, 0);
    n = sc4(LX_readlinkat, AT, join3(path, "/proc/self/fd/", fd, ""), g_text, 64);
    g_text[n > 0 ? n : 0] = 0;
    CHECK(fd >= 0 && same(g_text, "/tmp/ns/g"));
    CHECK(look(path) == 0);
    CHECK(sc4(LX_openat, AT, path, RDWR, 0) == -E_ROFS);
    sc1(LX_close, fd);
    CHECK(sc2(LX_umount2, "/tmp/ns/g", 0) == 0 && gone("/tmp/ns/g") == 0 && gone("/tmp/ns/r/f") == 0);
}

static int nobody(long fd)
{
    CHECK(sc3(LX_setresuid, 1000, 1000, 1000) == 0);
    CHECK(sc1(LX_unshare, NEWUTS) == -E_PERM && sc2(LX_setns, fd, 0) == -E_PERM);
    CHECK(sc5(LX_clone, NEWPID | CHLD, 0, 0, 0, 0) == -E_PERM);
    return 0;
}

static void refused(void)
{
    long plain = sc4(LX_openat, AT, "/proc/self/stat", RDONLY, 0);
    long fd = sc4(LX_openat, AT, "/proc/self/ns/uts", RDONLY, 0);
    CHECK(plain >= 0 && fd >= 0 && sc2(LX_setns, plain, 0) == -E_INVAL && sc2(LX_setns, 999, 0) == -9);
    CHECK(sc1(LX_unshare, NEWUSER) == -E_INVAL && sc1(LX_unshare, 1) == -E_INVAL);
    CHECK(ended(start(0, nobody, fd)));
    sc1(LX_close, plain);
    sc1(LX_close, fd);
}

int main(int argc, char **argv)
{
    if (argc > 1 && same(argv[1], "there"))
        return 7;
    if (argc > 1) { /* as `programs` starts it: until it is ended */
        struct lx_timespec t = { 1, 0 };
        for (;;)
            sc2(LX_nanosleep, &t, 0);
    }
    if (made("/tmp/ns") != 0 || made("/tmp/ns/r") != 0) {
        lx_puts("lxns: FAIL no place for it\n");
        return 1;
    }
    part("binds", binds);
    part("here", here);
    part("overlays", overlays);
    part("root", root);
    part("name", name);
    part("processes", processes);
    part("memory", memory);
    part("files", files);
    part("terminals", terminals);
    part("programs", programs);
    part("threads", threads);
    part("join", joins);
    part("refused", refused);
    CHECK(rmdir_("/tmp/ns/r") == 0 && rmdir_("/tmp/ns") == 0);
    lx_puts(g_failed ? "lxns: FAIL\n" : "lxns: ok\n");
    return g_failed;
}
