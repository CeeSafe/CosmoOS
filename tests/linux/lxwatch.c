/*
 * lxwatch.c - inotify (docs/compat/linux/testing.md): what a file watcher
 * hears, in which order and with which names. Freestanding, and passes on
 * Linux too.
 *   file     a watched file: opens, reads, writes, attributes, closes
 *   names    a watched directory: entries made, moved, removed, by name
 *   gone     a file deleted while open, a directory removed, a file replaced
 *   masks    adding, replacing, one event only, what is refused
 *   queue    poll, epoll-free waiting, short buffers, repeats, overflow
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_inotify_init1 N(294, 26)
#define NR_inotify_add_watch N(254, 27)
#define NR_inotify_rm_watch N(255, 28)
#define NR_ppoll N(271, 73)
#define NR_fchmodat N(268, 53)
#define NR_ftruncate N(77, 46)
#define NR_renameat2 N(316, 276)
#define NR_linkat N(265, 37)
#define NR_symlinkat N(266, 36)
#define NR_mkdirat N(258, 34)

enum { ACCESS = 1, MODIFY = 2, ATTRIB = 4, CLOSE_WRITE = 8, CLOSE_NOWRITE = 0x10, OPEN = 0x20, MOVED_FROM = 0x40,
       MOVED_TO = 0x80, CREATE = 0x100, DELETE = 0x200, DELETE_SELF = 0x400, MOVE_SELF = 0x800, ALL = 0xfff,
       Q_OVERFLOW = 0x4000, IGNORED = 0x8000, ONLYDIR = 0x1000000, DONT_FOLLOW = 0x2000000, EXCL_UNLINK = 0x4000000,
       MASK_CREATE = 0x10000000, MASK_ADD = 0x20000000, ISDIR = 0x40000000 };
#define ONESHOT 0x80000000u
enum { E_AGAIN = 11, E_NOENT = 2, E_BADF = 9, E_ACCES = 13, E_EXIST = 17, E_NOTDIR = 20, E_INVAL = 22, REMOVE_DIR = 0x200 };

struct event {
    int wd;
    unsigned mask, cookie, len;
    char name[];
};

static int g_failed, g_fd;
static const char dir[] = "/tmp/lxwatch", sub[] = "/tmp/lxwatch/sub", file[] = "/tmp/lxwatch/file",
                  other[] = "/tmp/lxwatch/other-name-of-23", within[] = "/tmp/lxwatch/sub/within";

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxwatch: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static char g_buf[4096] __attribute__((aligned(8)));
static long g_have, g_at;
static unsigned g_cookie;

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* The next event is this one: the watch, the mask and, for a directory's, the name. */
static int heard(int wd, unsigned mask, const char *name)
{
    if (g_at >= g_have) {
        g_have = sc3(LX_read, g_fd, g_buf, sizeof(g_buf));
        g_at = 0;
    }
    if (g_have <= 0)
        return 0;
    const struct event *e = (const struct event *)(const void *)(g_buf + g_at);
    g_at += 16 + (long)e->len;
    g_cookie = e->cookie;
    if (e->len % 16 != 0 || (name == 0) != (e->len == 0) || e->wd != wd || e->mask != mask)
        return 0;
    return name == 0 || streq(name, e->name);
}

/* And after it there is no other. */
static int silent(void)
{
    if (g_at < g_have)
        return 0;
    g_have = g_at = 0;
    return sc3(LX_read, g_fd, g_buf, sizeof(g_buf)) == -E_AGAIN;
}

static void forget(void)
{
    g_have = g_at = 0;
    while (sc3(LX_read, g_fd, g_buf, sizeof(g_buf)) > 0)
        ;
}

static int watch(const char *path, unsigned mask)
{
    return (int)sc3(NR_inotify_add_watch, g_fd, path, mask);
}

static int open_as(const char *path, int flags)
{
    return (int)sc4(LX_openat, -100, path, flags, 0644);
}

static void put(const char *path, const char *text)
{
    int f = open_as(path, LX_O_RDWR | LX_O_CREAT);
    sc3(LX_write, f, text, lx_strlen(text));
    sc1(LX_close, f);
}

static void fresh(void)
{
    if (g_fd > 0)
        sc1(LX_close, g_fd);
    g_fd = (int)sc1(NR_inotify_init1, LX_O_NONBLOCK);
    g_have = g_at = 0;
    CHECK(g_fd >= 0);
}

static void a_file(void)
{
    char c[4];
    fresh();
    put(file, "text");
    int w = watch(file, ALL);
    CHECK(w == 1 && silent());
    int f = open_as(file, LX_O_RDWR);
    CHECK(f >= 0 && heard(w, OPEN, 0));
    CHECK(sc3(LX_read, f, c, 4) == 4 && heard(w, ACCESS, 0));
    CHECK(sc3(LX_read, f, c, 4) == 0 && silent());   /* at the end nothing is read */
    CHECK(sc3(LX_write, f, "more", 4) == 4 && heard(w, MODIFY, 0));
    CHECK(sc2(NR_ftruncate, f, 2) == 0 && heard(w, MODIFY, 0));
    CHECK(sc3(NR_fchmodat, -100, file, 0600) == 0 && heard(w, ATTRIB, 0));
    CHECK(sc1(LX_close, f) == 0 && heard(w, CLOSE_WRITE, 0) && silent());
    f = open_as(file, LX_O_RDONLY);
    CHECK(sc1(LX_close, f) == 0 && heard(w, OPEN, 0) && heard(w, CLOSE_NOWRITE, 0) && silent());
    CHECK(sc5(NR_linkat, -100, file, -100, other, 0) == 0 && heard(w, ATTRIB, 0));
    CHECK(sc3(LX_unlinkat, -100, other, 0) == 0 && heard(w, ATTRIB, 0) && silent());
    /* A name that starts from the working directory. */
    CHECK(sc1(LX_chdir, dir) == 0 && watch("file", MODIFY) == w && watch("./file", ALL) == w && sc1(LX_chdir, "/") == 0);
    CHECK(watch("file", MODIFY) == -E_NOENT);
    /* The watch's end is told, and nothing after it. */
    CHECK(sc2(NR_inotify_rm_watch, g_fd, w) == 0 && heard(w, IGNORED, 0));
    put(file, "x");
    CHECK(silent() && sc2(NR_inotify_rm_watch, g_fd, w) == -E_INVAL);
}

static void names(void)
{
    fresh();
    int early = open_as(file, LX_O_RDWR);   /* open since before the watch */
    int w = watch(dir, ALL), s;
    CHECK(sc3(LX_write, early, "e", 1) == 1 && heard(w, MODIFY, "file"));
    CHECK(sc1(LX_close, early) == 0 && heard(w, CLOSE_WRITE, "file") && silent());
    put(other, "new");
    CHECK(heard(w, CREATE, "other-name-of-23") && heard(w, OPEN, "other-name-of-23"));
    CHECK(heard(w, MODIFY, "other-name-of-23") && heard(w, CLOSE_WRITE, "other-name-of-23") && silent());
    CHECK(sc3(NR_fchmodat, -100, other, 0600) == 0 && heard(w, ATTRIB, "other-name-of-23"));
    CHECK(sc3(LX_unlinkat, -100, other, 0) == 0 && heard(w, DELETE, "other-name-of-23") && silent());
    CHECK(sc3(NR_mkdirat, -100, sub, 0755) == 0 && heard(w, CREATE | ISDIR, "sub"));
    CHECK(sc3(NR_symlinkat, "file", -100, other) == 0 && heard(w, CREATE, "other-name-of-23"));
    CHECK(sc3(LX_unlinkat, -100, other, 0) == 0 && heard(w, DELETE, "other-name-of-23") && silent());
    /* A move is two events with one number, the second where it went. */
    s = watch(sub, ALL);
    CHECK(s == w + 1);
    CHECK(sc5(NR_renameat2, -100, file, -100, within, 0) == 0);
    CHECK(heard(w, MOVED_FROM, "file"));
    unsigned pair = g_cookie;
    CHECK(pair != 0 && heard(s, MOVED_TO, "within") && g_cookie == pair && silent());
    put(within, "z");   /* and there it has its new name */
    CHECK(heard(s, OPEN, "within") && heard(s, MODIFY, "within") && heard(s, CLOSE_WRITE, "within") && silent());
    CHECK(sc5(NR_renameat2, -100, within, -100, file, 0) == 0);
    CHECK(heard(s, MOVED_FROM, "within") && g_cookie != pair && heard(w, MOVED_TO, "file") && silent());
    /* A watched directory itself: opened, and gone. */
    int d = open_as(sub, LX_O_RDONLY | LX_O_DIRECTORY);
    CHECK(d >= 0 && heard(w, OPEN | ISDIR, "sub") && heard(s, OPEN | ISDIR, 0));
    sc1(LX_close, d);
    forget();
    CHECK(sc3(LX_unlinkat, -100, sub, REMOVE_DIR) == 0);
    CHECK(heard(s, DELETE_SELF, 0) && heard(s, IGNORED, 0) && heard(w, DELETE | ISDIR, "sub") && silent());
    /* Both watched, the directory hears of a file first, but last that it is gone. */
    int f = watch(file, ALL);
    CHECK(sc3(NR_fchmodat, -100, file, 0600) == 0 && heard(w, ATTRIB, "file") && heard(f, ATTRIB, 0) && silent());
    CHECK(sc3(LX_unlinkat, -100, file, 0) == 0 && heard(f, ATTRIB, 0) && heard(f, DELETE_SELF, 0));
    CHECK(heard(f, IGNORED, 0) && heard(w, DELETE, "file") && silent());
}

static void gone(void)
{
    char c[2];
    fresh();
    put(file, "text");
    int w = watch(file, ALL);
    int f = open_as(file, LX_O_RDONLY);
    CHECK(heard(w, OPEN, 0));
    /* Without its name it is still there for who has it open. */
    CHECK(sc3(LX_unlinkat, -100, file, 0) == 0 && heard(w, ATTRIB, 0) && silent());
    CHECK(sc3(LX_read, f, c, 1) == 1 && heard(w, ACCESS, 0));
    CHECK(sc1(LX_close, f) == 0 && heard(w, CLOSE_NOWRITE, 0));
    CHECK(heard(w, DELETE_SELF, 0) && heard(w, IGNORED, 0) && silent());
    CHECK(sc2(NR_inotify_rm_watch, g_fd, w) == -E_INVAL);
    /* One replaced by another; the other keeps its watch under its new name. */
    put(file, "old");
    put(other, "new");
    w = watch(file, DELETE_SELF | MOVE_SELF | MODIFY);
    int n = watch(other, DELETE_SELF | MOVE_SELF | MODIFY);
    CHECK(sc5(NR_renameat2, -100, other, -100, file, 0) == 0);
    CHECK(heard(n, MOVE_SELF, 0) && heard(w, DELETE_SELF, 0) && heard(w, IGNORED, 0) && silent());
    put(file, "!");
    CHECK(heard(n, MODIFY, 0) && silent());
}

static void masks(void)
{
    fresh();
    put(file, "text");
    int w = watch(file, OPEN);
    CHECK(watch(file, MODIFY) == w);   /* the new mask in the old one's place */
    put(file, "a");
    CHECK(heard(w, MODIFY, 0) && silent());
    CHECK(watch(file, OPEN | MASK_ADD) == w);
    put(file, "b");
    CHECK(heard(w, OPEN, 0) && heard(w, MODIFY, 0) && silent());
    CHECK(watch(file, OPEN | MASK_CREATE) == -E_EXIST && watch(file, OPEN | MASK_ADD | MASK_CREATE) == -E_INVAL);
    CHECK((unsigned)watch(file, OPEN | ONESHOT) == (unsigned)w);
    put(file, "c");
    CHECK(heard(w, OPEN, 0) && heard(w, IGNORED, 0) && silent());
    CHECK(watch(file, 0) == -E_INVAL && watch("/tmp/lxwatch/none", OPEN) == -E_NOENT);
    CHECK(watch(file, OPEN | ONLYDIR) == -E_NOTDIR && sc3(NR_inotify_add_watch, 99, file, OPEN) == -E_BADF);
    int f = open_as(file, LX_O_RDONLY);
    CHECK(sc3(NR_inotify_add_watch, f, file, OPEN) == -E_INVAL && sc2(NR_inotify_rm_watch, f, 1) == -E_INVAL);
    sc1(LX_close, f);
    CHECK(sc1(NR_inotify_init1, 1) == -E_INVAL);
    /* A link itself, or what it names. */
    CHECK(sc3(NR_symlinkat, "file", -100, other) == 0);
    int l = watch(other, DELETE_SELF | DONT_FOLLOW), t = watch(other, MODIFY);
    CHECK(l > 0 && t > 0 && l != t);
    put(file, "d");
    CHECK(heard(t, MODIFY, 0) && silent());
    CHECK(sc3(LX_unlinkat, -100, other, 0) == 0 && heard(l, DELETE_SELF, 0) && heard(l, IGNORED, 0) && silent());
    /* A file without its name, to a directory's watcher that wants none of it. */
    int d = watch(dir, MODIFY | EXCL_UNLINK);
    f = open_as(file, LX_O_RDWR);
    CHECK(sc3(LX_write, f, "1", 1) == 1);
    CHECK(sc3(LX_unlinkat, -100, file, 0) == 0);
    forget();
    CHECK(sc3(LX_write, f, "2", 1) == 1 && heard(t, MODIFY, 0) && silent());
    sc1(LX_close, f);
    (void)d;
}

struct pollfd {
    int fd;
    short events, revents;
};

static void a_queue(void)
{
    struct lx_timespec none = { 0, 0 }, most = { 5, 0 };
    fresh();
    put(file, "text");
    int w = watch(dir, MODIFY);
    struct pollfd p = { g_fd, 1, 0 };
    CHECK(sc5(NR_ppoll, &p, 1, &none, 0, 8) == 0);
    /* One that comes while it is waited for. */
    long c = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (c == 0) {
        struct lx_timespec t = { 0, 30000000 };
        sc2(LX_nanosleep, &t, 0);
        put(file, "child");
        sc1(LX_exit_group, 0);
    }
    CHECK(sc5(NR_ppoll, &p, 1, &most, 0, 8) == 1 && p.revents == 1);
    CHECK(sc4(LX_wait4, c, 0, 0, 0) == c);
    /* A buffer too small for it takes nothing. */
    CHECK(sc3(LX_read, g_fd, g_buf, 16) == -E_INVAL && sc3(LX_read, g_fd, g_buf, 31) == -E_INVAL);
    int ready = 0;
    CHECK(sc3(LX_ioctl, g_fd, 0x541B, &ready) == 0 && ready == 32);   /* FIONREAD */
    CHECK(sc3(LX_read, g_fd, g_buf, 32) == 32 && silent());
    /* What repeats is told once. */
    int f = open_as(file, LX_O_RDWR);
    for (int n = 0; n < 50; n++)
        sc3(LX_write, f, "x", 1);
    CHECK(heard(w, MODIFY, "file") && silent());
    /* And what is too much is said to be. */
    int a = open_as(other, LX_O_RDWR | LX_O_CREAT);
    for (int n = 0; n < 10000; n++) {
        sc3(LX_write, f, "x", 1);
        sc4(LX_pwrite64, a, "y", 1, 0);
    }
    long events = 0;
    int lost = 0;
    for (;;) {
        long got = sc3(LX_read, g_fd, g_buf, sizeof(g_buf));
        if (got <= 0)
            break;
        for (long at = 0; at < got; events++) {
            const struct event *e = (const struct event *)(const void *)(g_buf + at);
            lost += e->wd == -1 && e->mask == Q_OVERFLOW;
            at += 16 + (long)e->len;
        }
    }
    CHECK(events == 16385 && lost == 1);
    sc3(LX_write, f, "x", 1);
    CHECK(heard(w, MODIFY, "file") && silent());
    sc1(LX_close, f);
    sc1(LX_close, a);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxwatch", name);
    g_failed |= before;
}

static void clean(void)
{
    sc3(LX_unlinkat, -100, within, 0);
    sc3(LX_unlinkat, -100, sub, REMOVE_DIR);
    sc3(LX_unlinkat, -100, file, 0);
    sc3(LX_unlinkat, -100, other, 0);
    sc3(LX_unlinkat, -100, dir, REMOVE_DIR);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    clean();
    CHECK(sc3(NR_mkdirat, -100, dir, 0755) == 0);
    part("file", a_file);
    part("names", names);
    part("gone", gone);
    part("masks", masks);
    part("queue", a_queue);
    clean();
    lx_puts(g_failed ? "lxwatch: FAIL\n" : "lxwatch: ok\n");
    return g_failed;
}
