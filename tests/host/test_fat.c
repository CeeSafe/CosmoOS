/*
 * test_fat.c - FAT and exFAT volumes, read only (kernel-services/filesystem/fat/fat.cee), on the host. The volumes are
 * made by mtools (tests/host/fat_images.py), FAT12, FAT16 and FAT32, and by exfat_images.py, on 512-byte and 4096-byte
 * sectors, with files in pieces, long names in several scripts, a directory of 120 files and one twelve deep. Everything on each is found by name and
 * by listing, in one go and one entry at a time, and read back whole; every read and allocation is made to fail in
 * turn; and volumes made wrong by hand (chains that end early or go round, directories that contain themselves, `..`s
 * that go in a circle, a description that cannot be true) are refused or answered with an error.
 */

#define HOST_FS fat_fs_type
#define HOST_IMAGES FAT_IMAGES
#include "fs_files.h"

#include <kernel/panic.h>

extern struct fs_type exfat_fs_type;

/* A file that was given its length and never written past `valid`: zeros, whatever its clusters held before. */
static void check_begun(struct vnode *vn, unsigned valid, unsigned size, unsigned seed)
{
    static uint8_t page[PAGE];
    EXPECT(vn->type == VNODE_REG && vn->size == size);
    for (unsigned i = 0; i <= size / PAGE; i++) {
        EXPECT(vn->ops->readpage(vn, i, page) == 0);
        bool right = true;
        for (unsigned b = 0; b < PAGE; b++)
            right &= page[b] == (i * PAGE + b < valid ? byte_at(i * PAGE + b, seed) : 0);
        EXPECT(right);
    }
}

static void a_volume(const char *name, unsigned sector, unsigned bsize)
{
    uint64_t size, textlen;
    uint8_t *disk = load(name, ".img", &size);
    char *text = (char *)load(name, ".txt", &textlen);
    TEST_CHECK(fs_try(disk, size, sector) == 0);

    static char paths[600][1100];
    unsigned npaths = 0, files = 0;
    for (char *line = text; line < text + textlen;) {
        char *end = line;
        while (*end != '\n')
            end++;
        *end = '\0';
        unsigned fsize = 0, seed = 0;
        int skip = 2;
        unsigned valid = 0;
        if (line[0] == 'f')
            sscanf(line, "f %u %u %n", &fsize, &seed, &skip);
        else if (line[0] == 'v')
            sscanf(line, "v %u %u %u %n", &valid, &fsize, &seed, &skip);
        strcpy(paths[npaths], line + skip);
        struct vnode *vn;
        int rc = walk(paths[npaths], &vn);
        if (rc != 0)
            printf("%s: %s: %d\n", name, paths[npaths], rc);
        EXPECT(rc == 0);
        if (rc == 0 && line[0] == 'f') {
            check_file(vn, fsize, seed);
            EXPECT(vn->mtime_ns == 1700000000ull * 1000000000);
            files++;
        } else if (rc == 0 && line[0] == 'v') {
            check_begun(vn, valid, fsize, seed);
        } else if (rc == 0) {
            EXPECT(vn->type == VNODE_DIR);
        }
        if (rc == 0)
            vnode_put(vn);
        npaths++;
        line = end + 1;
    }
    EXPECT(files > 140);

    /* Each directory holds what the text says and nothing else, and `..` goes back up. */
    for (unsigned d = 0; d <= npaths; d++) {
        const char *dir = d == npaths ? "" : paths[d];
        struct vnode *vn;
        if (walk(dir, &vn) != 0)
            continue;
        if (vn->type == VNODE_DIR) {
            unsigned want = 0;
            for (unsigned i = 0; i < npaths; i++)
                want += under(paths[i], dir) ? 1 : 0;
            EXPECT(check_dir(vn) == want);
            char up[1100];
            strcpy(up, dir);
            char *slash = up;
            for (char *p = up; *p != '\0'; p++)
                if (*p == '/')
                    slash = p;
            *slash = '\0';
            struct vnode *a, *b;
            TEST_CHECK(find(vn, "..", 2, &a) == 0);
            TEST_CHECK(walk(up, &b) == 0);
            EXPECT(a == b);
            vnode_put(a);
            vnode_put(b);
            struct vnode *none;
            EXPECT(find(vn, "no such name", 12, &none) == -ENOENT);
        }
        vnode_put(vn);
    }

    /* Either case, and the short form of a long name. */
    struct vnode *a, *b;
    TEST_CHECK(walk("/efi/boot/bootx64.efi", &a) == 0);
    TEST_CHECK(walk("/EFI/Boot/BOOTX64.EFI", &b) == 0);
    EXPECT(a == b);
    vnode_put(a);
    vnode_put(b);
    TEST_CHECK(walk(g_fs == &fat_fs_type ? "/MIXEDC~1.TEX" : "/MIXED CASE NAME.TEXT", &a) == 0);
    TEST_CHECK(walk("/mixed case name.text", &b) == 0);
    EXPECT(a == b);
    vnode_put(a);
    vnode_put(b);

    struct vfs_statfs st;
    memset(&st, 0, sizeof(st));
    EXPECT(g_fs->statfs(&g_mnt, &st) == 0);
    EXPECT(st.bsize == bsize && st.namelen == 255 && st.bfree < st.blocks && st.bfree > st.blocks / 2);
    EXPECT(st.blocks * st.bsize <= size && st.blocks * st.bsize > size - size / 20);
    fs_done();

    /* Every read and every allocation of a mount, a deep walk, a listing and a page fails once. */
    for (unsigned kind = 0; kind < 2; kind++) {
        unsigned failures = 0;
        for (unsigned at = 1; at < 5000; at++) {
            *(kind == 0 ? &g_fail_at : &g_oom_at) = at;
            int rc = fs_try(disk, size, sector);
            if (rc == 0) {
                rc = walk("/level0/level1/level2/bottom", &a);
                if (rc == 0)
                    vnode_put(a);
                if (rc == 0 || rc == -ENOENT)
                    rc = walk("/big.bin", &a);
                if (rc == 0) {
                    static uint8_t page[PAGE];
                    rc = a->ops->readpage(a, 40, page);
                    vnode_put(a);
                }
                if (rc == 0) {
                    uint64_t pos = 0;
                    memset(&g_names, 0, sizeof(g_names));
                    rc = g_mnt.root->ops->readdir(g_mnt.root, &pos, collect, &g_names);
                }
                if (rc == 0 && walk("/level0/level1/level2", &a) == 0) {
                    rc = find(a, "..", 2, &b);
                    vnode_put(a);
                    if (rc == 0)
                        vnode_put(b);
                }
                fs_done();
            }
            unsigned left = kind == 0 ? g_fail_at : g_oom_at;
            g_fail_at = g_oom_at = 0;
            if (left != 0)
                break;
            EXPECT(rc == (kind == 0 ? -EIO : -ENOMEM) || rc == 0);
            failures += rc != 0 ? 1 : 0;
        }
        EXPECT(failures > 5);
    }
    free(disk);
    free(text);
}

static void test_fat12(void) { a_volume("fat12", 512, 512); }
static void test_fat16(void) { a_volume("fat16", 512, 2048); }
static void test_fat32(void) { a_volume("fat32", 512, 512); }
static void test_fat32k(void) { a_volume("fat32k", 4096, 4096); }

static void an_exfat(const char *name, unsigned sector, unsigned bsize)
{
    uint64_t size;
    uint8_t *disk = load(name, ".img", &size);
    TEST_CHECK(fs_try(disk, size, sector) == -EINVAL);   /* not as vfat, */
    g_fs = &exfat_fs_type;
    free(disk);
    a_volume(name, sector, bsize);
    disk = load("fat32", ".img", &size);
    TEST_CHECK(fs_try(disk, size, 512) == -EINVAL);      /* nor FAT32 as exfat */
    free(disk);
    g_fs = &fat_fs_type;
}
static void test_exfat(void) { an_exfat("exfat", 512, 4096); }
static void test_exfat128k(void) { an_exfat("exfat128k", 4096, 131072); }

/* A file is read by following its chain once, not from its beginning for each page. */
static void test_reads_once(void)
{
    uint64_t size;
    uint8_t *disk = load("fat32", ".img", &size);
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    struct vnode *vn;
    TEST_CHECK(walk("/big.bin", &vn) == 0);
    static uint8_t page[PAGE];
    unsigned before = g_reads;
    for (unsigned i = 0; i < 74; i++)
        EXPECT(vn->ops->readpage(vn, i, page) == 0);
    EXPECT(g_reads - before < 74 * 8 + 8);   /* eight clusters a page, and the table's few windows */
    vnode_put(vn);
    fs_done();
    free(disk);
}

/* ---- a volume made by hand: FAT12, one sector a cluster, 200 clusters ---- */

#define ROOT_AT (2 * 512u)
#define DATA_AT (3 * 512u)
#define CLUSTERS 200u
#define TINY ((3 + CLUSTERS) * 512u)

static uint8_t g_tiny[TINY];

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void chain(unsigned c, unsigned next)
{
    uint8_t *p = g_tiny + 512 + c * 3 / 2;
    unsigned v = p[0] | (unsigned)p[1] << 8;
    v = c % 2 == 0 ? (v & 0xf000) | next : (v & 0x000f) | next << 4;
    put16(p, v);
}

static void entry(unsigned at, const char *name, unsigned attr, unsigned first, unsigned size)
{
    uint8_t *e = g_tiny + at;
    memset(e, 0, 32);
    memcpy(e, name, 11);
    e[11] = (uint8_t)attr;
    put16(e + 26, first);
    put16(e + 28, size);
    put16(e + 30, size >> 16);
}

static void tiny(void)
{
    memset(g_tiny, 0, sizeof(g_tiny));
    uint8_t *b = g_tiny;
    b[0] = 0xeb;
    b[1] = 0x3c;
    b[2] = 0x90;
    put16(b + 11, 512);
    b[13] = 1;
    put16(b + 14, 1);
    b[16] = 1;
    put16(b + 17, 16);
    put16(b + 19, 3 + CLUSTERS);
    b[21] = 0xf8;
    put16(b + 22, 1);
    b[510] = 0x55;
    b[511] = 0xaa;
    chain(0, 0xff8);
    chain(1, 0xfff);
}

static unsigned cluster_at(unsigned c) { return DATA_AT + (c - 2) * 512; }

static int mount_tiny(void) { return fs_try(g_tiny, TINY, 512); }

static void test_wrong_descriptions(void)
{
    static const struct { unsigned at, len, value; } bad[] = {
        { 0, 1, 0 }, { 510, 2, 0 }, { 11, 2, 0 }, { 11, 2, 500 }, { 11, 2, 256 }, { 11, 2, 8192 }, { 13, 1, 0 },
        { 13, 1, 3 }, { 14, 2, 0 }, { 14, 2, 65535 }, { 16, 1, 0 }, { 16, 1, 255 }, { 17, 2, 0 }, { 17, 2, 65535 },
        { 19, 2, 0 }, { 19, 2, 3 }, { 19, 2, 65535 }, { 22, 2, 0 }, { 22, 2, 65535 },
    };
    tiny();
    TEST_CHECK(mount_tiny() == 0);
    fs_done();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        tiny();
        for (unsigned b = 0; b < bad[i].len; b++)
            g_tiny[bad[i].at + b] = (uint8_t)(bad[i].value >> (8 * b));
        EXPECT(mount_tiny() == -EINVAL);
    }
    /* A table too short for the clusters it should describe. */
    tiny();
    TEST_CHECK(fs_try(g_tiny, TINY - 512, 512) == -EINVAL);   /* a device shorter than its volume */
    static uint8_t big[800 * 512];
    memset(big, 0, sizeof(big));
    memcpy(big, g_tiny, 512);
    put16(big + 19, 800);
    TEST_CHECK(fs_try(big, sizeof(big), 512) == -EINVAL);
    TEST_CHECK(fat_fs_type.mount(&fat_fs_type, NULL, 0, &g_mnt) == -EINVAL);
}

static void test_wrong_chains(void)
{
    static uint8_t page[PAGE];
    struct vnode *vn;
    tiny();
    entry(ROOT_AT, "SHORT   BIN", 0x20, 2, 3 * 512);
    chain(2, 3);
    chain(3, 0xfff);   /* two clusters for three */
    entry(ROOT_AT + 32, "ROUND   BIN", 0x20, 4, 1u << 30);
    chain(4, 5);
    chain(5, 4);
    entry(ROOT_AT + 64, "NOWHERE BIN", 0x20, 0, 10);
    entry(ROOT_AT + 96, "OUTSIDE BIN", 0x20, 4000, 10);
    entry(ROOT_AT + 128, "EMPTY   BIN", 0x20, 0, 0);
    entry(ROOT_AT + 160, "NODIR      ", 0x10, 0, 0);
    TEST_CHECK(mount_tiny() == 0);
    TEST_CHECK(walk("/short.bin", &vn) == 0);
    EXPECT(vn->ops->readpage(vn, 0, page) == -EIO);
    vnode_put(vn);
    TEST_CHECK(walk("/round.bin", &vn) == 0);
    EXPECT(vn->ops->readpage(vn, 1000, page) == 0);   /* round and round, as far as the size says */
    vnode_put(vn);
    EXPECT(walk("/nowhere.bin", &vn) == -EIO);
    EXPECT(walk("/outside.bin", &vn) == -EIO);
    EXPECT(walk("/nodir", &vn) == -EIO);
    TEST_CHECK(walk("/empty.bin", &vn) == 0);
    EXPECT(vn->ops->readpage(vn, 0, page) == 0 && page[0] == 0);
    vnode_put(vn);
    fs_done();
}

/* Directories that contain themselves, never end, or are each other's parent. */
static void test_circles(void)
{
    struct vnode *vn, *up;
    tiny();
    entry(ROOT_AT, "A          ", 0x10, 2, 0);
    chain(2, 2);   /* a directory of one cluster over and over */
    entry(cluster_at(2), ".          ", 0x10, 2, 0);
    entry(cluster_at(2) + 32, "..         ", 0x10, 3, 0);
    entry(cluster_at(2) + 64, "B          ", 0x10, 3, 0);
    entry(cluster_at(2) + 96, "SELF       ", 0x10, 2, 0);
    for (unsigned i = 4; i < 16; i++)
        entry(cluster_at(2) + 32 * i, "FILE       ", 0x20, 0, 0);
    chain(3, 0xfff);
    entry(cluster_at(3), ".          ", 0x10, 3, 0);
    entry(cluster_at(3) + 32, "..         ", 0x10, 2, 0);
    entry(cluster_at(3) + 64, "A          ", 0x10, 2, 0);
    TEST_CHECK(mount_tiny() == 0);
    EXPECT(walk("/a/nothing", &vn) == -ENOENT);   /* it ends all the same */
    TEST_CHECK(walk("/a/b/a/b/a/self/self/b", &vn) == 0);
    unsigned steps = 0;
    while (vn != g_mnt.root && steps < 100) {
        int rc = find(vn, "..", 2, &up);
        vnode_put(vn);
        steps++;
        if (rc != 0) {
            EXPECT(rc == -EIO);
            vn = NULL;
            break;
        }
        vn = up;
    }
    EXPECT(steps < 20);
    if (vn != NULL)
        vnode_put(vn);
    fs_done();
}

/* Names: the short name's small letters, its 0xE5, a long name cut into the wrong parts or for another entry. */
static void test_names(void)
{
    struct vnode *vn;
    tiny();
    unsigned at = ROOT_AT;
    entry(at, "TESTVOLUME ", 0x08, 0, 0);
    entry(at += 32, "SMALL   TXT", 0x20, 0, 0);
    g_tiny[at + 12] = 0x18;
    entry(at += 32, "HALF    TXT", 0x20, 0, 0);
    g_tiny[at + 12] = 0x10;
    entry(at += 32, "\x05TART      ", 0x20, 0, 0);
    entry(at += 32, "\xe5GONE      ", 0x20, 0, 0);
    /* A long name's one part, whose checksum is another short name's. */
    entry(at += 32, "\x41x\0y\0z\0\0\0\xff", 0x0f, 0, 0);
    g_tiny[at + 13] = 0x12;
    entry(at += 32, "ORPHAN     ", 0x20, 0, 0);
    /* The second part without the first. */
    entry(at += 32, "\x42x\0y\0z\0\0\0\xff", 0x0f, 0, 0);
    entry(at += 32, "HEADLESS   ", 0x20, 0, 0);
    entry(at += 32, "           ", 0x20, 0, 0);
    entry(at += 32, "S/ASH   T T", 0x20, 0, 0);
    TEST_CHECK(mount_tiny() == 0);
    memset(&g_names, 0, sizeof(g_names));
    uint64_t pos = 0;
    vn = g_mnt.root;
    EXPECT(vn->ops->readdir(vn, &pos, collect, &g_names) == 0);
    static const char *const want[] = { ".", "..", "small.txt", "HALF.txt", "_TART", "ORPHAN", "HEADLESS", "S_ASH.TT" };
    EXPECT(g_names.n == sizeof(want) / sizeof(want[0]));
    for (unsigned i = 0; i < g_names.n && i < sizeof(want) / sizeof(want[0]); i++)
        if (strcmp(g_names.name[i], want[i]) != 0) {
            printf("%s, not %s\n", g_names.name[i], want[i]);
            EXPECT(false);
        }
    fs_done();
}

int main(void)
{
    static const struct host_test tests[] = {
        { "fat12", test_fat12 },
        { "fat16", test_fat16 },
        { "fat32", test_fat32 },
        { "fat32 on 4096-byte sectors", test_fat32k },
        { "exfat", test_exfat },
        { "exfat in 128 KiB clusters", test_exfat128k },
        { "a file's chain is followed once", test_reads_once },
        { "descriptions that cannot be true", test_wrong_descriptions },
        { "chains that go wrong", test_wrong_chains },
        { "directories in circles", test_circles },
        { "names", test_names },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
