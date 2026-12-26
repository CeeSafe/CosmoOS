/*
 * lxsysfs.c - /sys as programs read it (docs/compat/linux/testing.md):
 * freestanding, and passes on Linux too.
 *   files  the processors, the loopback interface, a file read in pieces,
 *          one that cannot be written
 *   lists  /sys/class/net has lo, and `..` leads back
 *   dmi    what the firmware says the machine is: its maker in a line, and
 *          its tables for the superuser alone (a machine may have none)
 */

#include "lxabi.h"

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxsysfs: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* A file's text into `buf`; its length or the errno. */
static long text(const char *path, char *buf, long room)
{
    long fd = sc4(LX_openat, LX_AT_FDCWD, path, LX_O_RDONLY, 0);
    if (fd < 0)
        return fd;
    long n = sc3(LX_read, fd, buf, room - 1);
    CHECK(sc3(LX_read, fd, buf + (n > 0 ? n : 0), 1) == 0);   /* that was all of it */
    sc1(LX_close, fd);
    buf[n > 0 ? n : 0] = '\0';
    return n;
}

static void files(void)
{
    char b[4097], c[8];
    long n = text("/sys/devices/system/cpu/online", b, sizeof(b));
    CHECK(n >= 2 && b[0] == '0' && b[n - 1] == '\n');
    CHECK(text("/sys/devices/system/cpu/cpu0/topology/core_id", b, sizeof(b)) >= 2 && b[0] >= '0' && b[0] <= '9');
    CHECK(text("/sys/class/net/lo/ifindex", b, sizeof(b)) == 2 && same(b, "1\n"));
    CHECK(text("/sys/class/net/lo/type", b, sizeof(b)) == 4 && same(b, "772\n"));
    n = text("/sys/class/net/lo/address", b, sizeof(b));
    CHECK(n == 18 && same(b, "00:00:00:00:00:00\n"));
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/sys/class/net/lo/address", LX_O_RDONLY, 0);
    CHECK(fd >= 0 && sc4(LX_pread64, fd, c, 5, 15) == 3 && c[0] == '0' && c[2] == '\n');
    CHECK(sc4(LX_pread64, fd, c, 5, 18) == 0 && sc4(LX_pread64, fd, c, 5, 4000) == 0);
    sc1(LX_close, fd);
    CHECK(text("/sys/class/net/nosuch/mtu", b, sizeof(b)) == -2);
    fd = sc4(LX_openat, LX_AT_FDCWD, "/sys/class/net/lo/type", 1 /* O_WRONLY */, 0);
    CHECK(fd < 0 || sc3(LX_write, fd, "1", 1) == -5);
    if (fd >= 0)
        sc1(LX_close, fd);
    CHECK(text("/sys/class/net/lo/type", b, sizeof(b)) == 4 && same(b, "772\n"));
}

static void lists(void)
{
    static union { char b[4096]; long align; } d;
    int lo = 0, dots = 0;
    long n, fd = sc4(LX_openat, LX_AT_FDCWD, "/sys/class/net", LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECK(fd >= 0);
    while ((n = sc3(LX_getdents64, fd, d.b, sizeof(d.b))) > 0)
        for (long at = 0; at < n; at += *(unsigned short *)(void *)(d.b + at + 16)) {
            lo += same(d.b + at + 19, "lo");
            dots += same(d.b + at + 19, ".") || same(d.b + at + 19, "..");
        }
    CHECK(n == 0 && lo == 1 && dots == 2);
    long up = sc4(LX_openat, fd, "../../devices/system/cpu/cpu0", LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECK(up >= 0);
    sc1(LX_close, up);
    sc1(LX_close, fd);
}

static void dmi(void)
{
    char b[4097];
    long fd = sc4(LX_openat, LX_AT_FDCWD, "/sys/class/dmi/id", LX_O_RDONLY | LX_O_DIRECTORY, 0);
    if (fd < 0)
        return;
    sc1(LX_close, fd);
    long n = text("/sys/class/dmi/id/sys_vendor", b, sizeof(b));
    CHECK(n >= 1 && b[n - 1] == '\n');
    n = text("/sys/firmware/dmi/tables/smbios_entry_point", b, sizeof(b));
    CHECK(n >= 24 && b[0] == '_' && b[1] == 'S' && b[2] == 'M');
    fd = sc4(LX_openat, LX_AT_FDCWD, "/sys/firmware/dmi/tables/DMI", LX_O_RDONLY, 0);
    CHECK(fd >= 0 && sc3(LX_read, fd, b, 4) == 4 && (unsigned char)b[1] >= 4);   /* a structure's header */
    sc1(LX_close, fd);
    long pid = sc5(LX_clone, 17 /* SIGCHLD */, 0, 0, 0, 0);
    if (pid == 0) {
        int ok = sc3(LX_setresuid, 1000, 1000, 1000) == 0;
        ok = ok && sc4(LX_openat, LX_AT_FDCWD, "/sys/firmware/dmi/tables/DMI", LX_O_RDONLY, 0) == -13;
        ok = ok && text("/sys/class/dmi/id/sys_vendor", b, sizeof(b)) >= 1;
        sc1(LX_exit_group, ok ? 0 : 1);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, pid, &st, 0, 0) == pid && st == 0);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    files();
    if (!g_failed)
        lx_part_ok("lxsysfs", "files");
    int before = g_failed;
    lists();
    if (g_failed == before)
        lx_part_ok("lxsysfs", "lists");
    before = g_failed;
    dmi();
    if (g_failed == before)
        lx_part_ok("lxsysfs", "dmi");
    lx_puts(g_failed ? "lxsysfs: FAIL\n" : "lxsysfs: ok\n");
    return g_failed;
}
