/*
 * lxext.c - Volumes that another system made, mounted (docs/compat/linux/testing.md). It puts them on the machine's
 * test disk ("cosmo-test-" in its serial), through the disk's file in /dev, and leaves on it what it found.
 *   journal  an ext4 volume whose last change is only in its journal
 *   old      an ext2 volume, whose type mount(8) finds out by itself
 *   circle   directories that contain themselves
 *   card     an exFAT volume, as large memory cards have
 *   disc     ISO 9660 volumes, whose type mount(8) finds out too
 *   file     a disc's image in a file, mounted from there; and a file written to as a disk
 *   drive    a disc in a drive on USB, where the machine has one
 *   refused  every way to write to one, and a damaged one
 */

#include "lxabi.h"

#include "exfat_seeds.h" /* tests/host/exfat_images.py --seeds */
#include "ext_seeds.h"   /* tests/host/ext_images.py --seeds */
#include "iso_seeds.h"   /* tests/host/iso_images.py --seeds */

enum { RDONLY = 0, WRONLY = 1, RDWR = 2, CREAT = 0100, CHLD = 17, SIZE = 4 << 20, RW = 3, PRIVATE_ANON = 0x22 };
enum { E_NOENT = 2, E_NXIO = 6, E_BUSY = 16, E_NODEV = 19, E_INVAL = 22, E_ROFS = 30 };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxext: FAIL ");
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
        lx_part_ok("lxext", name);
    g_failed |= before;
}

/* ---- the disk, found through /dev/blkctl (uapi/cosmo/blkctl.h) ---- */

struct command { uint16_t version, op; uint32_t count; uint64_t sector; char name[16], fstype[16]; };
struct device { char name[16], disk[16]; uint64_t sectors; uint32_t sector_size, flags; uint8_t rest[48]; };
enum { LIST = 1, READ_ONLY = 2, MOUNTED = 8, TEST = 16 };

static char g_path[32] = "/dev/", g_drive[32];
static long g_disk;
static uint8_t *g_was, *g_new;

static int find_disk(void)
{
    static uint8_t list[8 + 40 * sizeof(struct device)];
    struct command c = { .version = 1, .op = LIST };
    int found = 0;
    long fd = sc4(LX_openat, -100, "/dev/blkctl", RDWR, 0);
    long rc = sc3(LX_write, fd, &c, sizeof(c)), n = rc < 0 ? rc : sc3(LX_read, fd, list, sizeof(list));
    sc1(LX_close, fd);
    for (long at = 8; at + (long)sizeof(struct device) <= n; at += sizeof(struct device)) {
        const struct device *d = (const struct device *)(list + at);
        if ((d->flags & READ_ONLY) != 0 && d->sector_size == 2048 && d->name[0] == 's')
            for (int i = 0; i < 21; i++)
                g_drive[i] = i < 5 ? g_path[i] : d->name[i - 5];
        if (found || (d->flags & (TEST | MOUNTED)) != TEST || d->disk[0] != 0 || d->name[0] != 'v' ||
            d->sector_size != 512 || d->sectors < SIZE / 512)
            continue;
        for (int i = 0; i < 16; i++)
            g_path[5 + i] = d->name[i];
        found = 1;
    }
    return found;
}

static int whole(long op, uint8_t *b)
{
    for (long at = 0; at < SIZE; at += 65536)
        if (sc4(op, g_disk, b + at, 65536, at) != 65536)
            return 0;
    return 1;
}

/* A seed is its sectors, each after its number. */
static int volume(const uint8_t *seed, long size)
{
    for (long i = 0; i < SIZE; i++)
        g_new[i] = 0;
    for (long at = 0; at < size; at += 516) {
        uint32_t lba = (uint32_t)seed[at] | (uint32_t)seed[at + 1] << 8 | (uint32_t)seed[at + 2] << 16;
        for (int b = 0; b < 512; b++)
            g_new[lba * 512 + b] = seed[at + 4 + b];
    }
    return whole(LX_pwrite64, g_new) && sc1(LX_fsync, g_disk) == 0;
}

/* ---- what is on them (ext_images.py, tiny) ---- */

static uint8_t byte_at(uint32_t i, uint32_t seed)
{
    uint32_t w = (i / 4 + 1) * 2654435761u ^ seed * 40503u;
    return (uint8_t)(w >> (8 * (i % 4)));
}

static int is(const char *path, long size, uint32_t seed, int holes)
{
    static uint8_t b[1000];
    long fd = sc4(LX_openat, -100, path, RDONLY, 0), at = 0, n;
    if (fd < 0)
        return 0;
    int right = 1;
    while ((n = sc3(LX_read, fd, b, sizeof(b))) > 0)
        for (long i = 0; i < n; i++, at++)
            right &= b[i] == (holes && at / 4096 % 2 != 0 ? 0 : byte_at((uint32_t)at, seed));
    sc1(LX_close, fd);
    return right && n == 0 && at == size;
}

static long at_mount(const char *type, long flags) { return sc5(LX_mount, g_path, "/tmp/ext", type, flags, 0); }

static void the_files(void)
{
    struct lx_stat st;
    char link[64];
    CHECK(is("/tmp/ext/a", 1500, 2, 0) && is("/tmp/ext/holes", 9000, 3, 1));
    CHECK(sc4(LX_readlinkat, -100, "/tmp/ext/short", link, sizeof(link)) == 20 && link[0] == 'b' && link[10] == '/');
    CHECK(sc4(LX_readlinkat, -100, "/tmp/ext/long", link, sizeof(link)) == 64 && link[63] == 'm');
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/a", &st, 0) == 0 && st.st_size == 1500 && st.st_mtime == 1700000000);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/n", &st, 0) == 0 && (st.st_mode & 0170000) == 0060000);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/d/e", &st, 0) == 0 && (st.st_mode & 0170000) == 0040000);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/none", &st, 0) == -E_NOENT);
}

static void journal(void)
{
    CHECK(volume(seed_tiny4, sizeof(seed_tiny4)));
    CHECK(at_mount("ext4", 1) == 0);
    the_files();
    CHECK(is("/tmp/ext/d/e/g", 700, 1, 0) && !is("/tmp/ext/d/e/f", 700, 1, 0));   /* its new name, in the journal */
    CHECK(sc4(LX_pwrite64, g_disk, g_new, 512, 0) == -E_BUSY);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

/* BusyBox's mount, which is not told what is on the disk. */
static int by_mount(const char *disk)
{
    const char *argv[] = { "mount", "-r", disk, "/tmp/ext", 0 }, *envp[] = { 0 };
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_execve, "/bin/busybox", argv, envp);
        lx_exit(127);
    }
    int status = -1;
    return sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 0;
}

static void old(void)
{
    CHECK(volume(seed_tiny2, sizeof(seed_tiny2)));
    CHECK(by_mount(g_path));
    the_files();
    CHECK(is("/tmp/ext/d/e/f", 700, 1, 0));
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

static void circle(void)
{
    struct lx_stat a, b;
    CHECK(volume(seed_circle, sizeof(seed_circle)));
    CHECK(at_mount("ext2", 1) == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/d/e/below/e/self/self/below/e/f", &a, 0) == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/d/e/f", &b, 0) == 0 && a.st_ino == b.st_ino);
    CHECK(sc1(LX_chdir, "/tmp/ext/d/e/below/e") == 0);
    static char cwd[4096];
    CHECK(sc2(LX_getcwd, cwd, sizeof(cwd)) != 0);   /* a path or an error, and it ends */
    CHECK(sc1(LX_chdir, "/") == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/d/e/odd/..", &a, 0) < 0);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

static void card(void)
{
    static uint8_t b[5000];
    struct lx_stat a, c;
    CHECK(volume(seed_exfat, sizeof(seed_exfat)));
    CHECK(at_mount("vfat", 1) == -E_INVAL && at_mount("exfat", 1) == 0);
    CHECK(is("/tmp/ext/one.txt", 700, 1, 0) && is("/tmp/ext/in pieces.bin", 1500, 2, 0));
    CHECK(is("/tmp/ext/a directory/BELOW/deep.txt", 100, 4, 0));   /* in either case */
    long fd = sc4(LX_openat, -100, "/tmp/ext/begun.bin", RDONLY, 0), wrong = 0;
    CHECK(sc3(LX_read, fd, b, sizeof(b)) == 5000);
    sc1(LX_close, fd);
    for (uint32_t i = 0; i < 5000; i++)   /* 600 of its bytes were ever written */
        wrong += b[i] != (i < 600 ? byte_at(i, 3) : 0);
    CHECK(wrong == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/A Directory/below/../../A Directory", &a, 0) == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/A Directory/below/..", &c, 0) == 0 && a.st_ino == c.st_ino);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

static void its_files(void)
{
    struct lx_stat st, up;
    char link[64];
    CHECK(is("/tmp/ext/a", 5000, 2, 0) && is("/tmp/ext/d/e/f", 700, 1, 0));
    CHECK(sc4(LX_readlinkat, -100, "/tmp/ext/long", link, sizeof(link)) == 64 && link[10] == '/');
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/a", &st, 0) == 0 && st.st_mtime == 1700000000 &&
          (st.st_mode & 07777) == 0644);
    /* The ninth directory lies elsewhere on the disc, and is found where it was. */
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/0/1/2/3/4/5/6/7/8/..", &up, 0) == 0);
    CHECK(sc4(LX_newfstatat, -100, "/tmp/ext/0/1/2/3/4/5/6/7", &st, 0) == 0 && st.st_ino == up.st_ino);
    CHECK(sc4(LX_openat, -100, "/tmp/ext/a", RDWR, 0) == -E_ROFS);
}

static void disc(void)
{
    CHECK(volume(seed_tiny_deep, sizeof(seed_tiny_deep)));
    CHECK(at_mount("ext4", 1) == -E_INVAL && by_mount(g_path));
    its_files();
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
    CHECK(volume(seed_tiny_joliet, sizeof(seed_tiny_joliet)));
    CHECK(at_mount("iso9660", 0) == 0);
    CHECK(is("/tmp/ext/D/f \xc3\xa9", 700, 1, 0) && is("/tmp/ext/a", 3000, 2, 0));
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

static void copy_name(char *to, const char *from)
{
    while ((*to++ = *from++) != 0)
        ;
}

/* linux/loop.h's struct loop_config. */
struct loop {
    uint32_t fd, block_size;
    uint64_t device, inode, rdevice, offset, sizelimit;
    uint32_t number, kind, key_size, flags;
    char name[64], crypt[64], key[32];
    uint64_t rest[10];
};
enum { CLR_FD = 0x4C01, GET_STATUS = 0x4C05, CONFIGURE = 0x4C0A, GET_FREE = 0x4C82, BY_ITSELF = 4 };

/* The file `name` as a disk from `offset`; the open disk, whose path is in `path` then, or -errno. */
static long as_disk(const char *name, long mode, uint64_t offset, uint32_t flags, char *path)
{
    static struct loop l;
    long control = sc4(LX_openat, -100, "/dev/loop-control", RDWR, 0), n = sc3(LX_ioctl, control, GET_FREE, 0);
    long fd = sc4(LX_openat, -100, name, mode, 0), disk;
    if (n < 0 || n > 9 || fd < 0)
        return -1;
    copy_name(path, "/dev/loop0");
    path[9] = (char)('0' + n);
    l = (struct loop){ .fd = (uint32_t)fd, .offset = offset, .flags = flags };
    copy_name(l.name, name);
    disk = sc4(LX_openat, -100, path, mode, 0);
    long rc = disk < 0 ? disk : sc3(LX_ioctl, disk, CONFIGURE, &l);
    sc1(LX_close, fd);
    sc1(LX_close, control);
    return rc < 0 ? rc : disk;
}

static void file(void)
{
    static uint8_t b[1024];
    static struct loop l;
    static struct lx_stat st;
    char path[16];
    uint64_t size = 0;
    long fd = sc4(LX_openat, -100, "/tmp/ext.iso", CREAT | WRONLY, 0600);
    CHECK(fd >= 0 && volume(seed_tiny_deep, sizeof(seed_tiny_deep)));
    for (long at = 0; at < SIZE; at += 65536)
        CHECK(sc3(LX_write, fd, g_new + at, 65536) == 65536);
    sc1(LX_close, fd);
    /* Mounted, closed, unmounted: then it is no disk any more. */
    long disk = as_disk("/tmp/ext.iso", RDONLY, 0, BY_ITSELF, path);
    CHECK(disk >= 0 && sc3(LX_ioctl, disk, 0x80081272, &size) == 0 && size == SIZE);
    CHECK(sc4(LX_newfstatat, -100, path, &st, 0) == 0 && st.st_rdev == (7u << 8 | (unsigned)(path[9] - '0')));
    CHECK(sc5(LX_mount, path, "/tmp/ext", "iso9660", 1, 0) == 0);
    sc1(LX_close, disk);
    its_files();
    CHECK(sc4(LX_openat, -100, path, RDWR, 0) == -E_ROFS);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
    disk = sc4(LX_openat, -100, path, RDONLY, 0);
    CHECK(disk >= 0 && sc3(LX_ioctl, disk, GET_STATUS, (char *)&l + 8) == -E_NXIO);
    sc1(LX_close, disk);
    /* From the middle, written to: the bytes are in the file, and the file keeps them when it is no disk. */
    disk = as_disk("/tmp/ext.iso", RDWR, 4096, 0, path);
    for (int i = 0; i < 1024; i++)
        b[i] = (uint8_t)(i * 7);
    CHECK(disk >= 0 && sc4(LX_pwrite64, disk, b, 1024, 700) == 1024 && sc1(LX_fsync, disk) == 0);
    CHECK(sc3(LX_ioctl, disk, GET_STATUS, (char *)&l + 8) == 0 && l.offset == 4096 && l.number == (uint32_t)(path[9] - '0'));
    CHECK(l.name[0] == '/' && l.name[11] == 'o' && l.name[12] == 0 && sc4(LX_pread64, disk, b, 1, SIZE - 4096) == 0);
    CHECK(sc3(LX_ioctl, disk, CLR_FD, 0) == 0 && sc3(LX_ioctl, disk, CLR_FD, 0) == -E_NXIO);
    sc1(LX_close, disk);
    fd = sc4(LX_openat, -100, "/tmp/ext.iso", RDONLY, 0);
    CHECK(sc4(LX_pread64, fd, b, 1024, 4096 + 700) == 1024 && b[0] == 0 && b[3] == 21 && b[1023] == (uint8_t)(1023 * 7));
    sc1(LX_close, fd);
    CHECK(sc3(LX_unlinkat, -100, "/tmp/ext.iso", 0) == 0);
}

static void drive(void)
{
    CHECK(by_mount(g_drive));
    its_files();
    CHECK(sc4(LX_openat, -100, g_drive, RDWR, 0) == -E_ROFS);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
}

static void refused(void)
{
    CHECK(volume(seed_tiny3, sizeof(seed_tiny3)));
    CHECK(at_mount("ext3", 0) == 0);   /* it is read-only whatever was asked */
    CHECK(sc4(LX_openat, -100, "/tmp/ext/a", RDWR, 0) == -E_ROFS);
    CHECK(sc4(LX_openat, -100, "/tmp/ext/new", CREAT | WRONLY, 0600) == -E_ROFS);
    CHECK(sc3(LX_mkdirat, -100, "/tmp/ext/new", 0700) == -E_ROFS && sc3(LX_unlinkat, -100, "/tmp/ext/a", 0) == -E_ROFS);
    CHECK(sc2(LX_umount2, "/tmp/ext", 0) == 0);
    g_new[1024 + 96] ^= 8;   /* a feature that a reader must know, and this one does not */
    CHECK(sc4(LX_pwrite64, g_disk, g_new + 1024, 512, 1024) == 512 && at_mount("ext3", 1) == -E_INVAL);
    CHECK(at_mount("ext5", 1) == -E_NODEV);
}

int main(int argc, char **argv)
{
    (void)argc, (void)argv;
    long mem = sc6(LX_mmap, 0, 2 * SIZE, RW, PRIVATE_ANON, -1, 0);
    g_was = (uint8_t *)mem;
    g_new = g_was + SIZE;
    if (mem < 0 || !find_disk() || (g_disk = sc4(LX_openat, -100, g_path, RDWR, 0)) < 0 || !whole(LX_pread64, g_was)) {
        lx_puts("lxext: FAIL no test disk, or no file for it\n");
        return 1;
    }
    sc3(LX_mkdirat, -100, "/tmp/ext", 0700);
    part("journal", journal);
    part("old", old);
    part("circle", circle);
    part("card", card);
    part("disc", disc);
    part("file", file);
    if (g_drive[0] != 0)
        part("drive", drive);
    part("refused", refused);
    CHECK(whole(LX_pwrite64, g_was) && sc1(LX_fsync, g_disk) == 0);
    sc3(LX_unlinkat, -100, "/tmp/ext", 0x200);
    lx_puts(g_failed ? "lxext: FAIL\n" : "lxext: ok\n");
    return g_failed;
}
