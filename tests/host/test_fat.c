/*
 * test_fat.c - FAT volumes, read only (kernel-services/filesystem/fat/fat.cee), on the host. The volumes are made by
 * mtools (tests/host/fat_images.py): FAT12, FAT16 and FAT32, on 512-byte and 4096-byte sectors, with files in pieces,
 * long names in several scripts, a directory of 120 files and one twelve deep. Everything on each is found by name and
 * by listing, in one go and one entry at a time, and read back whole; every read and allocation is made to fail in
 * turn; and volumes made wrong by hand (chains that end early or go round, directories that contain themselves, `..`s
 * that go in a circle, a description that cannot be true) are refused or answered with an error.
 */

#include "fat_host.h"

#include <kernel/panic.h>

/* The C library's headers are not included: their types are not the kernel's. */
char *strcpy(char *to, const char *from);
int snprintf(char *s, size_t n, const char *fmt, ...);
int sscanf(const char *s, const char *fmt, ...);
int open(const char *path, int flags, ...);
long read(int fd, void *buf, size_t n);
int close(int fd);

#define PAGE 4096u

static uint8_t *load(const char *name, const char *suffix, uint64_t *size)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s%s", FAT_IMAGES, name, suffix);
    int fd = open(path, 0);
    if (fd < 0) {
        printf("test_fat: no %s\n", path);
        abort();
    }
    uint64_t cap = 1u << 20, n = 0;
    uint8_t *p = malloc(cap);
    for (long r; (r = read(fd, p + n, cap - n)) > 0;) {
        n += (uint64_t)r;
        if (n == cap) {
            uint8_t *q = malloc(cap * 2);
            memcpy(q, p, n);
            free(p);
            p = q;
            cap *= 2;
        }
    }
    close(fd);
    *size = n;
    return p;
}

/* fat_images.py's content(). */
static uint8_t byte_at(uint64_t i, unsigned seed)
{
    uint32_t w = (uint32_t)((i / 4 + 1) * 2654435761u) ^ (seed * 40503u);
    return (uint8_t)(w >> (8 * (i % 4)));
}

static int find(struct vnode *dir, const char *name, size_t len, struct vnode **out)
{
    *out = NULL;
    int rc = dir->ops->lookup(dir, name, len, out);
    TEST_CHECK((rc == 0) == (*out != NULL));
    return rc;
}

/* The vnode at `path`, with a reference; each directory on the way let go of. */
static int walk(const char *path, struct vnode **out)
{
    struct vnode *vn = g_mnt.root;
    vnode_get(vn);
    while (*path != '\0') {
        const char *e = ++path;
        while (*e != '\0' && *e != '/')
            e++;
        struct vnode *next;
        int rc = find(vn, path, (size_t)(e - path), &next);
        vnode_put(vn);
        if (rc != 0)
            return rc;
        vn = next;
        path = e;
    }
    *out = vn;
    return 0;
}

/* The file whole, from its first page to one past its last, and then backwards. */
static void check_file(struct vnode *vn, uint64_t size, unsigned seed)
{
    static uint8_t page[PAGE];
    EXPECT(vn->type == VNODE_REG && vn->size == size);
    uint64_t pages = size / PAGE + 1;
    for (uint64_t k = 0; k < 2 * pages; k++) {
        uint64_t i = k < pages ? k : 2 * pages - 1 - k;
        memset(page, 0x77, PAGE);
        EXPECT(vn->ops->readpage(vn, i, page) == 0);
        bool right = true;
        for (unsigned b = 0; b < PAGE; b++) {
            uint64_t at = i * PAGE + b;
            right &= page[b] == (at < size ? byte_at(at, seed) : 0);
        }
        EXPECT(right);
    }
}

/* ---- listings ---- */

struct names {
    unsigned n, stop_at;   /* the call that says "full", 0 for none */
    char name[200][256];
    uint64_t ino[200];
    enum vnode_type type[200];
};

static struct names g_names;

static int collect(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct names *l = arg;
    if (l->stop_at != 0 && l->n == l->stop_at)
        return 1;
    TEST_CHECK(l->n < 200 && len > 0 && len < 256);
    memcpy(l->name[l->n], name, len);
    l->name[l->n][len] = '\0';
    l->ino[l->n] = ino;
    l->type[l->n++] = type;
    return 0;
}

/* A directory's names, all of which can be looked up and are what the listing said; the same one at a time. */
static unsigned check_dir(struct vnode *dir)
{
    memset(&g_names, 0, sizeof(g_names));
    uint64_t pos = 0;
    EXPECT(dir->ops->readdir(dir, &pos, collect, &g_names) == 0);
    unsigned all = g_names.n;
    EXPECT(all >= 2 && strcmp(g_names.name[0], ".") == 0 && strcmp(g_names.name[1], "..") == 0);
    EXPECT(g_names.ino[0] == dir->ino);
    static struct names one;
    one.n = 0;
    pos = 0;
    for (unsigned i = 0; i < all + 3; i++) {
        one.stop_at = one.n + 1;
        EXPECT(dir->ops->readdir(dir, &pos, collect, &one) == 0);
    }
    EXPECT(one.n == all);
    for (unsigned i = 1; i < all; i++) {
        EXPECT(strcmp(one.name[i], g_names.name[i]) == 0 && one.ino[i] == g_names.ino[i]);
        struct vnode *vn;
        EXPECT(find(dir, one.name[i], strlen(one.name[i]), &vn) == 0);
        if (vn == NULL)
            continue;
        EXPECT(vn->ino == one.ino[i] && vn->type == one.type[i]);
        vnode_put(vn);
    }
    return all - 2;
}

static bool under(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    if (strncmp(path, dir, n) != 0 || path[n] != '/')
        return false;
    for (const char *p = path + n + 1; *p != '\0'; p++)
        if (*p == '/')
            return false;
    return true;
}

static void a_volume(const char *name, unsigned sector, unsigned bsize)
{
    uint64_t size, textlen;
    uint8_t *disk = load(name, ".img", &size);
    char *text = (char *)load(name, ".txt", &textlen);
    TEST_CHECK(fat_try(disk, size, sector) == 0);

    static char paths[256][1100];
    unsigned npaths = 0, files = 0;
    for (char *line = text; line < text + textlen;) {
        char *end = line;
        while (*end != '\n')
            end++;
        *end = '\0';
        unsigned fsize = 0, seed = 0;
        int skip = 2;
        if (line[0] == 'f')
            sscanf(line, "f %u %u %n", &fsize, &seed, &skip);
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
    TEST_CHECK(walk("/MIXEDC~1.TEX", &a) == 0);
    TEST_CHECK(walk("/mixed case name.text", &b) == 0);
    EXPECT(a == b);
    vnode_put(a);
    vnode_put(b);

    struct vfs_statfs st;
    memset(&st, 0, sizeof(st));
    EXPECT(fat_fs_type.statfs(&g_mnt, &st) == 0);
    EXPECT(st.bsize == bsize && st.namelen == 255 && st.bfree < st.blocks && st.bfree > st.blocks / 2);
    EXPECT(st.blocks * st.bsize <= size && st.blocks * st.bsize > size - size / 20);
    fat_done();

    /* Every read and every allocation of a mount, a deep walk, a listing and a page fails once. */
    for (unsigned kind = 0; kind < 2; kind++) {
        unsigned failures = 0;
        for (unsigned at = 1; at < 5000; at++) {
            *(kind == 0 ? &g_fail_at : &g_oom_at) = at;
            int rc = fat_try(disk, size, sector);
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
                fat_done();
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

/* A file is read by following its chain once, not from its beginning for each page. */
static void test_reads_once(void)
{
    uint64_t size;
    uint8_t *disk = load("fat32", ".img", &size);
    TEST_CHECK(fat_try(disk, size, 512) == 0);
    struct vnode *vn;
    TEST_CHECK(walk("/big.bin", &vn) == 0);
    static uint8_t page[PAGE];
    unsigned before = g_reads;
    for (unsigned i = 0; i < 74; i++)
        EXPECT(vn->ops->readpage(vn, i, page) == 0);
    EXPECT(g_reads - before < 74 * 8 + 8);   /* eight clusters a page, and the table's few windows */
    vnode_put(vn);
    fat_done();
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

static int mount_tiny(void) { return fat_try(g_tiny, TINY, 512); }

static void test_wrong_descriptions(void)
{
    static const struct { unsigned at, len, value; } bad[] = {
        { 0, 1, 0 }, { 510, 2, 0 }, { 11, 2, 0 }, { 11, 2, 500 }, { 11, 2, 256 }, { 11, 2, 8192 }, { 13, 1, 0 },
        { 13, 1, 3 }, { 14, 2, 0 }, { 14, 2, 65535 }, { 16, 1, 0 }, { 16, 1, 255 }, { 17, 2, 0 }, { 17, 2, 65535 },
        { 19, 2, 0 }, { 19, 2, 3 }, { 19, 2, 65535 }, { 22, 2, 0 }, { 22, 2, 65535 },
    };
    tiny();
    TEST_CHECK(mount_tiny() == 0);
    fat_done();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        tiny();
        for (unsigned b = 0; b < bad[i].len; b++)
            g_tiny[bad[i].at + b] = (uint8_t)(bad[i].value >> (8 * b));
        EXPECT(mount_tiny() == -EINVAL);
    }
    /* A table too short for the clusters it should describe. */
    tiny();
    TEST_CHECK(fat_try(g_tiny, TINY - 512, 512) == -EINVAL);   /* a device shorter than its volume */
    static uint8_t big[800 * 512];
    memset(big, 0, sizeof(big));
    memcpy(big, g_tiny, 512);
    put16(big + 19, 800);
    TEST_CHECK(fat_try(big, sizeof(big), 512) == -EINVAL);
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
    fat_done();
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
    fat_done();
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
    fat_done();
}

int main(void)
{
    static const struct host_test tests[] = {
        { "fat12", test_fat12 },
        { "fat16", test_fat16 },
        { "fat32", test_fat32 },
        { "fat32 on 4096-byte sectors", test_fat32k },
        { "a file's chain is followed once", test_reads_once },
        { "descriptions that cannot be true", test_wrong_descriptions },
        { "chains that go wrong", test_wrong_chains },
        { "directories in circles", test_circles },
        { "names", test_names },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
