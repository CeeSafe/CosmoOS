/*
 * lxdisk.c - A disk by its file in /dev (docs/compat/linux/testing.md). It
 * takes the machine's test disk ("cosmo-test-" in its serial) and no other,
 * and leaves on it what it found.
 *   node     what stat, /sys and /proc/partitions say it is
 *   bytes    any bytes at any place, the last of the disk, and past them
 *   asks     Linux's questions to a block device, and one it cannot answer
 *   refused  who may not open it, and no write while memory is on it
 *   swap     BusyBox's mkswap, swapon, swapoff and blockdev
 */

#include "lxabi.h"

enum { RDONLY = 0, WRONLY = 1, RDWR = 2, CHLD = 17, KEEP = 65536 + 8192, SEEK_FROM_END = 2 };
enum { E_ACCES = 13, E_BUSY = 16, E_NOTTY = 25, E_NOSPC = 28 };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxdisk: FAIL ");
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
        lx_part_ok("lxdisk", name);
    g_failed |= before;
}

/* ---- the disk, found through /dev/blkctl (uapi/cosmo/blkctl.h) ---- */

struct command { uint16_t version, op; uint32_t count; uint64_t sector; char name[16], fstype[16]; };
struct device { char name[16], disk[16]; uint64_t sectors; uint32_t sector_size, flags; uint8_t rest[48]; };
enum { LIST = 1, MOUNTED = 8, TEST = 16 };

static char g_path[32] = "/dev/";
static const char *g_name = g_path + 5;
static uint32_t g_sector;
static uint64_t g_size;
static long g_disk;

static int find_disk(void)
{
    static uint8_t list[8 + 40 * sizeof(struct device)];
    struct command c = { .version = 1, .op = LIST };
    long fd = sc4(LX_openat, -100, "/dev/blkctl", RDWR, 0);
    long rc = sc3(LX_write, fd, &c, sizeof(c)), n = rc < 0 ? rc : sc3(LX_read, fd, list, sizeof(list));
    sc1(LX_close, fd);
    for (long at = 8; at + (long)sizeof(struct device) <= n; at += sizeof(struct device)) {
        const struct device *d = (const struct device *)(list + at);
        if ((d->flags & (TEST | MOUNTED)) != TEST || d->disk[0] != 0 || d->name[0] != 'v')
            continue;
        for (int i = 0; i < 16; i++)
            g_path[5 + i] = d->name[i];
        g_sector = d->sector_size;
        g_size = d->sectors * d->sector_size;
        return 1;
    }
    return 0;
}

/* ---- text ---- */

static char g_text[4096];
static const char *text(const char *path)
{
    long fd = sc4(LX_openat, -100, path, 0, 0), n = 0, got;
    while (n < (long)sizeof(g_text) - 1 && (got = sc3(LX_read, fd, g_text + n, sizeof(g_text) - 1 - n)) > 0)
        n += got;
    sc1(LX_close, fd);
    g_text[n] = 0;
    return g_text;
}

static char *put(char *at, const char *s)
{
    while (*s)
        *at++ = *s++;
    *at = 0;
    return at;
}

static char *put_number(char *at, uint64_t v)
{
    char digits[24];
    int n = 0;
    do
        digits[n++] = (char)('0' + v % 10);
    while ((v /= 10) != 0);
    while (n > 0)
        *at++ = digits[--n];
    *at = 0;
    return at;
}

static int holds(const char *in, const char *what)
{
    for (; *in; in++) {
        int i = 0;
        while (what[i] && in[i] == what[i])
            i++;
        if (!what[i])
            return 1;
    }
    return 0;
}

static int same(const uint8_t *a, const uint8_t *b, long n)
{
    for (long i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* ---- the parts ---- */

static void node(void)
{
    struct lx_stat st;
    char want[80];
    CHECK(sc2(LX_fstat, g_disk, &st) == 0 && (st.st_mode & 0170000) == 0060000 && (st.st_mode & 0777) == 0600);
    CHECK(st.st_uid == 0 && st.st_size == 0 && st.st_rdev != 0);
    uint32_t major = (uint32_t)(st.st_rdev >> 8) & 0xfff;
    uint32_t minor = (uint32_t)(st.st_rdev & 0xff) | (uint32_t)((st.st_rdev >> 12) & 0xfff00);
    put(put_number(put(put_number(want, major), ":"), minor), "\n");
    char path[64];
    put(put(put(path, "/sys/block/"), g_name), "/dev");
    CHECK(major == 259 && same((const uint8_t *)text(path), (const uint8_t *)want, (long)lx_strlen(want) + 1));
    put(put(put(put_number(put(want, " "), g_size / 1024), " "), g_name), "\n");
    CHECK(holds(text("/proc/partitions"), want));
}

static uint8_t g_was[KEEP], g_buf[KEEP], g_new[KEEP];

static void bytes(void)
{
    for (long i = 0; i < KEEP; i++)
        g_new[i] = (uint8_t)(i * 7 + (i >> 8));
    /* Across sectors and across what one request to the disk moves, begun and ended inside a sector. */
    long at = 1000, n = 65536 + 3333;
    CHECK(sc4(LX_pwrite64, g_disk, g_new, n, at) == n && sc1(LX_fsync, g_disk) == 0);
    CHECK(sc4(LX_pread64, g_disk, g_buf, KEEP, 0) == KEEP);
    CHECK(same(g_buf, g_was, at) && same(g_buf + at, g_new, n) && same(g_buf + at + n, g_was + at + n, KEEP - at - n));
    /* One byte, by the file's own position. */
    CHECK(sc3(LX_lseek, g_disk, 5001, 0) == 5001 && sc3(LX_write, g_disk, "!", 1) == 1);
    CHECK(sc3(LX_lseek, g_disk, 0, 1) == 5002 && sc4(LX_pread64, g_disk, g_buf, 3, 5000) == 3);
    CHECK(g_buf[0] == g_new[4000] && g_buf[1] == '!' && g_buf[2] == g_new[4002]);
    CHECK(sc4(LX_pwrite64, g_disk, g_was, KEEP, 0) == KEEP && sc4(LX_pread64, g_disk, g_buf, KEEP, 0) == KEEP);
    CHECK(same(g_buf, g_was, KEEP));
    /* The end. */
    CHECK(sc3(LX_lseek, g_disk, 0, SEEK_FROM_END) == (long)g_size && sc3(LX_read, g_disk, g_buf, 16) == 0);
    CHECK(sc3(LX_write, g_disk, "x", 1) == -E_NOSPC);
    CHECK(sc4(LX_pread64, g_disk, g_buf, 700, g_size - 100) == 100);
    CHECK(sc4(LX_pwrite64, g_disk, g_buf, 700, g_size - 100) == 100);
}

static void asks(void)
{
    uint64_t v = 0;
    uint32_t w = 0, geometry[4] = { 0, 0, 7, 7 };
    CHECK(sc3(LX_ioctl, g_disk, 0x80081272, &v) == 0 && v == g_size);                    /* BLKGETSIZE64 */
    CHECK(sc3(LX_ioctl, g_disk, 0x1260, &v) == 0 && v == g_size / 512);                  /* BLKGETSIZE */
    CHECK(sc3(LX_ioctl, g_disk, 0x1268, &w) == 0 && w == g_sector);                      /* BLKSSZGET */
    CHECK(sc3(LX_ioctl, g_disk, 0x127b, &w) == 0 && w == g_sector);                      /* BLKPBSZGET */
    CHECK(sc3(LX_ioctl, g_disk, 0x125e, &w) == 0 && w == 0);                             /* BLKROGET */
    CHECK(sc3(LX_ioctl, g_disk, 0x0301, geometry) == 0 && (geometry[0] & 0xffff) == (255 | 63 << 8));
    CHECK(geometry[2] == 0 && geometry[3] == 0);                                         /* it starts at 0 */
    CHECK(sc3(LX_ioctl, g_disk, 0x1261, 0) == 0 && sc3(LX_ioctl, g_disk, 0x125f, 0) == 0); /* BLKFLSBUF, BLKRRPART */
    CHECK(sc3(LX_ioctl, g_disk, 0x5401, geometry) == -E_NOTTY);                          /* it is no terminal */
}

static long run(const char *applet, const char *arg, const char *arg2)
{
    const char *argv[] = { applet, arg, arg2, 0 }, *envp[] = { 0 };
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_execve, "/bin/busybox", argv, envp);
        lx_exit(127);
    }
    int status = -1;
    return sc4(LX_wait4, pid, &status, 0, 0) == pid ? status : -1;
}

static void refused(void)
{
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_setresuid, 1000, 1000, 1000);
        lx_exit(sc4(LX_openat, -100, g_path, RDONLY, 0) == -E_ACCES ? 0 : 1);
    }
    int status = -1;
    CHECK(sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 0);
    long fd = sc4(LX_openat, -100, g_path, WRONLY, 0);
    CHECK(fd >= 0 && sc3(LX_read, fd, g_buf, 1) == -9);
    sc1(LX_close, fd);
}

static void swap(void)
{
    char line[64];
    CHECK(run("mkswap", g_path, 0) == 0 && run("swapon", g_path, 0) == 0);
    put(put(line, g_path), " ");
    CHECK(holds(text("/proc/swaps"), line));
    CHECK(sc4(LX_pwrite64, g_disk, g_buf, 512, 0) == -E_BUSY && sc4(LX_pread64, g_disk, g_buf, 512, 0) == 512);
    CHECK(run("swapoff", g_path, 0) == 0 && !holds(text("/proc/swaps"), line));
    CHECK(run("blockdev", "--getsize64", g_path) == 0);
}

int main(int argc, char **argv)
{
    (void)argc, (void)argv;
    if (!find_disk() || (g_disk = sc4(LX_openat, -100, g_path, RDWR, 0)) < 0 ||
        sc4(LX_pread64, g_disk, g_was, KEEP, 0) != KEEP) {
        lx_puts("lxdisk: FAIL no test disk, or no file for it\n");
        return 1;
    }
    part("node", node);
    part("bytes", bytes);
    part("asks", asks);
    part("refused", refused);
    part("swap", swap);
    CHECK(sc4(LX_pwrite64, g_disk, g_was, KEEP, 0) == KEEP && sc1(LX_fsync, g_disk) == 0);
    lx_puts(g_failed ? "lxdisk: FAIL\n" : "lxdisk: ok\n");
    return g_failed;
}
