/*
 * test_syslogd.c - The system log program (userland/system/syslogd.cee;
 * docs/userland/design.md, "syslogd") run whole on the host, its system
 * calls the test's: messages taken apart and written to the file and to the
 * kernel's log, the file turned over at a megabyte with four kept, a disk
 * that is full for a while, the kernel's rate limit; the starts it refuses;
 * and `-k`, which follows a ring that moves on under it.
 */

#include "harness.h"

#include <cosmo/syscall.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int cosmo_program_main(int argc, char **argv);

/* --- the files: names and bytes --- */
#define FILES 8
static struct {
    char name[64];
    char *data;
    size_t size;
} g_files[FILES];
static int g_open = -1;        /* the file handle 3 writes to */
static bool g_full;            /* writes to it fail */
static bool g_no_var;          /* and so does opening one */

static int file_at(const char *name)
{
    for (int i = 0; i < FILES; i++)
        if (g_files[i].name[0] != '\0' && strcmp(g_files[i].name, name) == 0)
            return i;
    return -1;
}

static void forget_files(void)
{
    for (int i = 0; i < FILES; i++) {
        free(g_files[i].data);
        memset(&g_files[i], 0, sizeof(g_files[i]));
    }
    g_open = -1;
    g_full = g_no_var = false;
}

static char g_audit[4096];   /* /dev/audit: what it has not given yet */

long cosmo_open(const char *path, int flags, unsigned mode)
{
    if (strcmp(path, "/dev/audit") == 0) {
        EXPECT(flags == COSMO_O_RDONLY);
        return 5;
    }
    EXPECT(flags == (COSMO_O_WRONLY | COSMO_O_CREAT | COSMO_O_APPEND) && mode == 0640);
    if (g_no_var)
        return -COSMO_ENOENT;
    int i = file_at(path);
    for (int j = 0; i < 0 && j < FILES; j++)
        if (g_files[j].name[0] == '\0') {
            i = j;
            snprintf(g_files[i].name, sizeof(g_files[i].name), "%s", path);
            g_files[i].data = malloc(2 << 20);
        }
    EXPECT(i >= 0 && g_open < 0);
    g_open = i;
    return 3;
}

static char g_err[4096], g_out[256];

long cosmo_write(int h, const void *buf, size_t len)
{
    if (h == 1 || h == 2) {
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(h == 3 && g_open >= 0);
    if (g_full)
        return -COSMO_ENOSPC;
    EXPECT(g_files[g_open].size + len <= 1 << 20);
    memcpy(g_files[g_open].data + g_files[g_open].size, buf, len);
    g_files[g_open].size += len;
    return (long)len;
}

long cosmo_close(int h)
{
    if (h == 3)
        g_open = -1;
    return 0;
}

long cosmo_rename(const char *from, const char *to)
{
    int f = file_at(from), t = file_at(to);
    if (f < 0)
        return -COSMO_ENOENT;
    if (t >= 0) {
        free(g_files[t].data);
        memset(&g_files[t], 0, sizeof(g_files[t]));
    }
    snprintf(g_files[f].name, sizeof(g_files[f].name), "%s", to);
    return 0;
}

/* --- the socket and its node --- */
static int g_node;             /* what is at /dev/log: 0 nothing, else COSMO_DT_* */
static bool g_served, g_held;  /* someone is bound to it; the instance name is taken */
static unsigned g_node_mode;
static char g_instance[128];

static long stat_of(const char *path, struct cosmo_stat *st)
{
    int i = file_at(path);
    memset(st, 0, sizeof(*st));
    if (i >= 0) {
        st->size = g_files[i].size;
        return 0;
    }
    if (strcmp(path, "/dev") == 0 || strcmp(path, ".") == 0) {
        st->ino = 77;
        st->type = COSMO_DT_DIR;
        return 0;
    }
    if (strcmp(path, "/dev/log") == 0 && g_node != 0) {
        st->type = (uint32_t)g_node;
        return 0;
    }
    return -COSMO_ENOENT;
}

long cosmo_stat(const char *path, struct cosmo_stat *st) { return stat_of(path, st); }
long cosmo_lstat(const char *path, struct cosmo_stat *st) { return stat_of(path, st); }
long cosmo_mkdir(const char *path, unsigned mode) { (void)path; (void)mode; return -COSMO_EEXIST; }

long cosmo_socket(int family, int type, int proto)
{
    EXPECT(family == COSMO_AF_UNIX && type == COSMO_SOCK_DGRAM && proto == 0);
    return 4;
}

long cosmo_bind_len(int h, const void *sa, size_t len)
{
    const struct cosmo_sockaddr_un *a = sa;
    EXPECT(h == 4 && a->family == COSMO_AF_UNIX);
    if (a->path[0] == '\0') {
        snprintf(g_instance, sizeof(g_instance), "%.*s", (int)(len - 3), a->path + 1);
        return g_held ? -COSMO_EADDRINUSE : 0;
    }
    EXPECT(strcmp(a->path, "/dev/log") == 0 && len == sizeof(*a));
    if (g_node != 0)
        return -COSMO_EADDRINUSE;
    g_node = COSMO_DT_SOCK;
    return 0;
}

long cosmo_connect_len(int h, const void *sa, size_t len)
{
    (void)h;
    (void)sa;
    (void)len;
    return g_served ? 0 : -COSMO_ECONNREFUSED;
}

long cosmo_unlink(const char *path)
{
    EXPECT(strcmp(path, "/dev/log") == 0);
    g_node = 0;
    return 0;
}

long cosmo_chmod(const char *path, unsigned mode)
{
    EXPECT(strcmp(path, "/dev/log") == 0);
    g_node_mode = mode;
    return 0;
}

/* --- the clock, the kernel's log, and the messages --- */
static uint64_t g_seconds;
uint64_t cosmo_clock_realtime_ns(void) { return g_seconds * 1000000000ull; }

static char g_kernel[8192];
static unsigned g_refuse;      /* the rate limit takes no line for so many */

long cosmo_log(const char *s, size_t len)
{
    EXPECT(len > 0 && len < 200);
    if (g_refuse > 0) {
        g_refuse--;
        return -COSMO_EAGAIN;
    }
    if (strlen(g_kernel) + len + 2 < sizeof(g_kernel)) {
        strncat(g_kernel, s, len);
        strcat(g_kernel, "\n");
    }
    return 0;
}

static jmp_buf g_end;
#define END (-9999L)
static long (*g_next)(void *buf, size_t len);   /* the next datagram, or the end */

long cosmo_read(int h, void *buf, size_t len)
{
    if (h == 5) {
        size_t n = strlen(g_audit);
        EXPECT(n < len);
        memcpy(buf, g_audit, n);
        g_audit[0] = '\0';
        return (long)n;
    }
    EXPECT(h == 4 && len == 1024);
    long n = g_next(buf, len);
    if (n == END)
        longjmp(g_end, 1);
    return n;
}

static int run(int argc, char **argv)
{
    g_err[0] = g_out[0] = g_kernel[0] = '\0';
    if (setjmp(g_end) != 0) {
        g_open = -1;
        return -1;
    }
    return cosmo_program_main(argc, argv);
}

static const char *const *g_script;
static long scripted(void *buf, size_t len)
{
    const char *m = *g_script;
    if (m == NULL)
        return END;
    g_script++;
    if (strcmp(m, "INTERRUPTED") == 0)
        return -COSMO_EINTR;
    size_t n = strlen(m);
    EXPECT(n <= len);
    memcpy(buf, m, n);
    return (long)n;
}

static const char *kept(const char *name)
{
    static char text[8192];
    int i = file_at(name);
    if (i < 0)
        return "(none)";
    snprintf(text, sizeof(text), "%.*s", (int)g_files[i].size, g_files[i].data);
    return text;
}

static char *g_argv[] = { "syslogd", NULL };

static void test_messages(void)
{
    static const char *const script[] = {
        "<13>Dec 23 14:05:09 me: hello\n", "<86>Dec  3 04:05:09 login[7]: root in", "INTERRUPTED", "bare text",
        "<999>not a priority", "<191>x: a\tb\033[1mc\001", "<6>kernel: [ INFO] from -k", "", "<13>", NULL };
    forget_files();
    g_node = 0;
    g_seconds = 1798034709;     /* 2026-12-23 14:05:09 */
    g_script = script;
    g_next = scripted;
    EXPECT(run(1, g_argv) == -1);
    EXPECT(strcmp(g_out, "syslogd: /dev/log\n") == 0 && g_err[0] == '\0');
    EXPECT(g_node == COSMO_DT_SOCK && g_node_mode == 0666);
    EXPECT(strcmp(g_instance, "syslogd:77:log") == 0);
    const char *want = "2026-12-23T14:05:09Z syslog.info syslogd: started\n"
                       "2026-12-23T14:05:09Z user.notice me: hello\n"
                       "2026-12-23T14:05:09Z authpriv.info login[7]: root in\n"
                       "2026-12-23T14:05:09Z user.notice bare text\n"
                       "2026-12-23T14:05:09Z user.notice <999>not a priority\n"
                       "2026-12-23T14:05:09Z local7.debug x: a b [1mc \n"
                       "2026-12-23T14:05:09Z kern.info kernel: [ INFO] from -k\n"
                       "2026-12-23T14:05:09Z user.notice \n"
                       "2026-12-23T14:05:09Z user.notice \n";
    EXPECT(strcmp(kept("/var/log/messages"), want) == 0);
    EXPECT(strcmp(g_kernel, "syslog: [syslog.info] syslogd: started\nsyslog: [user.notice] me: hello\n"
                            "syslog: [authpriv.info] login[7]: root in\nsyslog: [user.notice] bare text\n"
                            "syslog: [user.notice] <999>not a priority\nsyslog: [local7.debug] x: a b [1mc \n"
                            "syslog: [user.notice] \nsyslog: [user.notice] \n") == 0);

    /* The date against the C library's, a day in every month of eighty years. */
    for (unsigned i = 0; i < 960; i++) {
        static const char *const one[] = { NULL };
        forget_files();
        g_node = 0;
        g_seconds = 86399 + (uint64_t)i * 2629746;
        g_script = one;
        EXPECT(run(1, g_argv) == -1);
        time_t t = (time_t)g_seconds;
        struct tm tm;
        char date[40];
        gmtime_r(&t, &tm);
        size_t n = strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ ", &tm);
        EXPECT(strncmp(kept("/var/log/messages"), date, n) == 0);
    }
}

static void test_limits(void)
{
    /* The rate limit: what it drops from the kernel's log is counted, and the file has all. */
    static const char *const script[] = { "<13>a: 1", "<13>a: 2", "<13>a: 3", "<13>a: 4", NULL };
    forget_files();
    g_node = 0;
    g_script = script;
    g_next = scripted;
    g_refuse = 3;    /* the first line and two more */
    EXPECT(run(1, g_argv) == -1);
    EXPECT(strcmp(g_kernel, "syslog: [user.notice] (2 dropped before) a: 3\nsyslog: [user.notice] a: 4\n") == 0);
    EXPECT(strstr(kept("/var/log/messages"), "a: 1\n") && strstr(kept("/var/log/messages"), "a: 2\n"));

    /* The longest datagram, whole in the file and cut in the kernel's log. */
    static char big[1025];
    memset(big, 'y', 1024);
    memcpy(big, "<14>", 4);
    const char *const longest[] = { big, NULL };
    forget_files();
    g_node = 0;
    g_script = longest;
    EXPECT(run(1, g_argv) == -1);
    const char *line = strstr(kept("/var/log/messages"), "user.info ");
    EXPECT(line != NULL && strlen(line) == 10 + 1020 + 1);
    EXPECT(strlen(strstr(g_kernel, "syslog: [user.info]")) == 199 + 1);
}

/* A disk that is full, or has no /var, for a while: the messages go on to the kernel's log, and the file takes the
 * next one it can. */
static unsigned g_step;
static long full_then_not(void *buf, size_t len)
{
    (void)len;
    g_step++;
    if (g_step == 2)
        g_full = true;
    if (g_step == 4)
        g_full = false, g_no_var = true;
    if (g_step == 6)
        g_no_var = false;
    return g_step > 7 ? END : sprintf(buf, "<13>n: %u", g_step);
}

static void test_full(void)
{
    forget_files();
    g_node = 0;
    g_step = 0;
    g_next = full_then_not;
    EXPECT(run(1, g_argv) == -1);
    const char *k = kept("/var/log/messages");
    EXPECT(strstr(k, "n: 1\n") && !strstr(k, "n: 2\n") && !strstr(k, "n: 4\n") && strstr(k, "n: 6\n") && strstr(k, "n: 7\n"));
    EXPECT(strstr(g_kernel, "n: 2\n") && strstr(g_kernel, "n: 5\n"));
}

/* Six megabytes: the file never past one, four set aside, the oldest gone, nothing in between lost. */
static unsigned g_count;
static long many(void *buf, size_t len)
{
    (void)len;
    if (g_count == 12000)
        return END;
    return sprintf(buf, "<13>c: %05u %0480d", g_count++, 0);
}

static void test_turned_over(void)
{
    forget_files();
    g_node = 0;
    g_count = 0;
    g_next = many;
    EXPECT(run(1, g_argv) == -1);
    unsigned next = 0, lines = 0;
    static const char *const names[] = { "/var/log/messages.4", "/var/log/messages.3", "/var/log/messages.2",
                                         "/var/log/messages.1", "/var/log/messages" };
    for (int f = 0; f < 5; f++) {
        int i = file_at(names[f]);
        EXPECT(i >= 0);
        EXPECT(g_files[i].size <= 1 << 20 && (f == 4 || g_files[i].size > (1 << 20) - 600));
        g_files[i].data[g_files[i].size - 1] = '\0';
        for (char *p = strtok(g_files[i].data, "\n"); p != NULL; p = strtok(NULL, "\n")) {
            char *c = strstr(p, "c: ");
            if (c == NULL)
                continue;
            unsigned n = (unsigned)atoi(c + 3);
            EXPECT(lines == 0 || n == next);
            next = n + 1;
            lines++;
        }
    }
    EXPECT(next == 12000 && lines > 7600 && file_at("/var/log/messages.5") < 0);

    /* A file already there from an earlier boot is added to, and counts. */
    g_count = 11000;
    g_node = 0;
    int i = file_at("/var/log/messages");
    size_t was = g_files[i].size;
    EXPECT(run(1, g_argv) == -1);
    EXPECT(file_at("/var/log/messages") == i ? g_files[i].size > was : file_at("/var/log/messages.1") == i);
}

static void test_refusals(void)
{
    static const char *const none[] = { NULL };
    g_next = scripted;
    /* A stale node goes; a live one, a file and a held name stay. */
    forget_files();
    g_script = none;
    g_node = COSMO_DT_SOCK;
    EXPECT(run(1, g_argv) == -1 && g_node == COSMO_DT_SOCK);
    g_served = true;
    EXPECT(run(1, g_argv) == 1 && strstr(g_err, "is already served (another syslogd is running)"));
    g_served = false;
    g_node = COSMO_DT_REG;
    EXPECT(run(1, g_argv) == 1 && strstr(g_err, "syslogd: /dev/log exists and is not a socket; left as it is\n"));
    EXPECT(g_node == COSMO_DT_REG);
    g_node = 0;
    g_held = true;
    EXPECT(run(1, g_argv) == 1 && strstr(g_err, "is already served (another syslogd holds it)"));
    g_held = false;
    static char dir[200], *with[] = { "syslogd", dir, NULL };
    memset(dir, 'a', 199);
    EXPECT(run(2, with) == 1 && strstr(g_err, "the path is too long"));
    snprintf(dir, sizeof(dir), "/dev/");
    EXPECT(run(2, with) == 1 && strstr(g_err, "names no socket"));
    snprintf(dir, sizeof(dir), "/nowhere/log");
    EXPECT(run(2, with) == 1 && g_err[0] != '\0');
    snprintf(dir, sizeof(dir), "-x");
    EXPECT(run(2, with) == 2 && strstr(g_err, "usage:"));
    /* Another file by name. */
    char *other[] = { "syslogd", "-O", "/tmp/kept", "/dev/log", NULL };
    g_script = none;
    EXPECT(run(4, other) == -1 && strstr(kept("/tmp/kept"), "started"));
    g_node = 0;
}

/* --- syslogd -k --- */
static char g_ring[32768];
static size_t g_ring_len;
static char g_sent[1 << 16];
static unsigned g_absent, g_rounds;

static void ring_add(const char *line)
{
    size_t n = strlen(line);
    while (g_ring_len + n > sizeof(g_ring)) {
        char *nl = memchr(g_ring, '\n', g_ring_len);
        size_t cut = (size_t)(nl - g_ring) + 1;
        memmove(g_ring, g_ring + cut, g_ring_len - cut);
        g_ring_len -= cut;
    }
    memcpy(g_ring + g_ring_len, line, n);
    g_ring_len += n;
}

long cosmo_klog(char *buf, size_t len)
{
    EXPECT(len == sizeof(g_ring));
    memcpy(buf, g_ring, g_ring_len);
    return (long)g_ring_len;
}

long cosmo_sendto_len(int h, const void *buf, size_t len, const void *to, size_t tolen)
{
    const struct cosmo_sockaddr_un *a = to;
    EXPECT(h == 4 && tolen == sizeof(*a) && strcmp(a->path, "/dev/log") == 0);
    if (g_absent > 0) {
        g_absent--;
        return -COSMO_ECONNREFUSED;
    }
    size_t at = strlen(g_sent);
    EXPECT(at + len + 2 < sizeof(g_sent));
    memcpy(g_sent + at, buf, len);
    strcpy(g_sent + at + len, "\n");
    return (long)len;
}

long cosmo_sleep_ns(uint64_t ns)
{
    if (ns == 1000000000)
        return 0;        /* waiting for the socket */
    EXPECT(ns == 2000000000);
    char line[96];
    switch (++g_rounds) {
    case 1:              /* nothing new */
        EXPECT(strcmp(g_sent, "<6>kernel: [ INFO] one\n<4>kernel: [ WARN] two\n<3>kernel: [ERROR] three\n<5>kernel: four\n") == 0);
        break;
    case 2:
        EXPECT(strstr(g_sent, "four\n")[5] == '\0');
        ring_add("[ INFO] one\n");      /* a line seen before is a new line */
        ring_add("[DEBUG] quiet\n");
        ring_add("[ INFO] syslog: [user.notice] me: hello\n");
        g_sent[0] = '\0';
        g_absent = 3;
        break;
    case 3:
        EXPECT(strcmp(g_sent, "<6>kernel: [ INFO] one\n") == 0);
        g_sent[0] = '\0';
        for (int i = 0; i < 700; i++) {   /* most of the ring moves on */
            snprintf(line, sizeof(line), "[ INFO] number %d of many lines here\n", i);
            ring_add(line);
        }
        break;
    case 4: {
        const char *p = g_sent;
        for (int i = 0; i < 700; i++) {
            snprintf(line, sizeof(line), "<6>kernel: [ INFO] number %d of many lines here\n", i);
            EXPECT(strncmp(p, line, strlen(line)) == 0);
            p += strlen(line);
        }
        EXPECT(*p == '\0');
        g_sent[0] = '\0';
        for (int i = 0; i < 1000; i++) {  /* more than the ring holds: some are lost, and it says so */
            snprintf(line, sizeof(line), "[ INFO] later %d %060d\n", i, 0);
            ring_add(line);
        }
        break;
    }
    case 5:
        EXPECT(strncmp(g_sent, "<4>kernel: syslogd: some kernel messages were lost\n", 51) == 0);
        EXPECT(strstr(g_sent, "later 999 ") != NULL && strstr(g_sent, "later 1 ") == NULL);
        longjmp(g_end, 1);
    }
    return 0;
}

static void test_kernel(void)
{
    char *k[] = { "syslogd", "-k", NULL };
    g_ring_len = 0;
    g_sent[0] = '\0';
    ring_add("[ INFO] one\n");
    ring_add("[DEBUG] not this\n");
    ring_add("[ WARN] two\n[ERROR] three\nfour\n");
    strcpy(g_audit, "sh[12] uid 0: mount /data\nmallory[40] uid 1000: set the clock: refused\n");
    forget_files();
    g_seconds = 1798034709;   /* 2026-12-23T14:05:09Z */
    EXPECT(run(2, k) == -1);
    EXPECT(g_rounds == 5);
    int i = file_at("/var/log/audit");
    static const char want[] = "2026-12-23T14:05:09Z sh[12] uid 0: mount /data\n"
                               "2026-12-23T14:05:09Z mallory[40] uid 1000: set the clock: refused\n";
    EXPECT(i >= 0 && g_files[i].size == sizeof(want) - 1 && memcmp(g_files[i].data, want, sizeof(want) - 1) == 0);
    EXPECT(strstr(g_sent, "mallory") == NULL);   /* not through the socket */
    forget_files();
}

static const struct host_test tests[] = {
    { "syslogd messages", test_messages },     { "syslogd limits", test_limits },
    { "syslogd full disk", test_full },        { "syslogd turned over", test_turned_over },
    { "syslogd refusals", test_refusals },     { "syslogd -k", test_kernel },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
