/*
 * test_ext.c - ext2, ext3 and ext4 volumes, read only (kernel-services/filesystem/ext/ext.cee), on the host. The volumes
 * are made by e2fsprogs (tests/host/ext_images.py): with the old map and with extents, in blocks of 1 KiB and 4 KiB,
 * with 32-byte and 64-byte group descriptions, with the descriptions among the groups, with indexed directories, and
 * two whose last changes are only in their journals. Everything on each is found by name and by listing and read back
 * whole; every read and allocation is made to fail in turn; and volumes made wrong by hand, a byte here and there or a
 * thousand times at random, are refused or answered with an error.
 */

#define HOST_FS ext4_fs_type
#define HOST_IMAGES EXT_IMAGES
#include "fs_files.h"

#include <kernel/crc32c.h>
#include <kernel/panic.h>

static uint8_t zero_or(uint64_t i, unsigned seed) { return i / PAGE % 2 == 0 ? byte_at(i, seed) : 0; }

/* A file whose every 4 KiB begin with a journal's mark (ext_images.py, unfinished). */
static uint8_t marked(uint64_t i, unsigned seed)
{
    static const uint8_t mark[4] = { 0xc0, 0x3b, 0x39, 0x98 };
    return i % PAGE < 4 ? mark[i % PAGE] : byte_at(i % PAGE - 4, seed);
}

static void check_bytes(struct vnode *vn, uint64_t size, unsigned seed, uint8_t (*is)(uint64_t, unsigned))
{
    static uint8_t page[PAGE];
    EXPECT(vn->type == VNODE_REG && vn->size == size);
    for (uint64_t i = 0; i <= size / PAGE; i++) {
        memset(page, 0x77, PAGE);
        EXPECT(vn->ops->readpage(vn, i, page) == 0);
        bool right = true;
        for (unsigned b = 0; b < PAGE; b++)
            right &= page[b] == (i * PAGE + b < size ? is(i * PAGE + b, seed) : 0);
        EXPECT(right);
    }
}

static void check_link(struct vnode *vn, unsigned length)
{
    static char text[PAGE];
    EXPECT(vn->type == VNODE_LNK && vn->size == length);
    int n = vn->ops->readlink(vn, text, sizeof(text));
    EXPECT(n == (int)length);
    for (int i = 0; i < n; i++)
        EXPECT(text[i] == ((i + 1) % 11 != 0 ? 'a' + (i + 1) % 26 : '/'));
}

static void one_line(const char *name, const char *line, const char **path)
{
    unsigned size = 0, seed = 0;
    int skip = 2;
    if (line[0] == 'f' || line[0] == 'h')
        sscanf(line, "%*c %u %u %n", &size, &seed, &skip);
    else if (line[0] == 'l' || line[0] == 'm')
        sscanf(line, "%*c %u %n", &size, &skip);
    *path = line + skip;
    struct vnode *vn;
    int rc = walk(*path, &vn);
    if (rc != 0) {
        printf("%s: %s: %d\n", name, *path, rc);
        EXPECT(false);
        return;
    }
    if (line[0] == 'f')
        check_file(vn, size, seed);
    else if (line[0] == 'h')
        check_bytes(vn, size, seed, zero_or);
    else if (line[0] == 'm')
        check_bytes(vn, size, 7, marked);
    else if (line[0] == 'l')
        check_link(vn, size);
    else if (line[0] == 'd')
        EXPECT(vn->type == VNODE_DIR && (vn->mode & 07777) == 0755);
    else if (line[0] == 'p')
        EXPECT(vn->type == VNODE_FIFO && vn->mode == 0600);
    else
        EXPECT(vn->type == (strcmp(*path, "/disk") == 0 ? VNODE_BLK : VNODE_CHR) &&
               vn->ops->open(vn, NULL) == -ENXIO);
    if (line[0] == 'f' && strcmp(*path, "/big") == 0)
        EXPECT(vn->mtime_ns == 1700000000ull * 1000000000);
    vnode_put(vn);
}

static void a_volume(const char *name, unsigned sector, unsigned bsize)
{
    uint64_t size, textlen;
    uint8_t *disk = load(name, ".img", &size);
    char *text = (char *)load(name, ".txt", &textlen);
    TEST_CHECK(fs_try(disk, size, sector) == 0);

    static const char *paths[1400];
    unsigned npaths = 0;
    for (char *line = text; line < text + textlen;) {
        char *end = line;
        while (*end != '\n')
            end++;
        *end = '\0';
        TEST_CHECK(npaths < 1400);
        one_line(name, line, &paths[npaths++]);
        line = end + 1;
    }
    EXPECT(npaths > (bsize == 65536 ? 120 : 1200));

    /* Each directory holds what the text says and nothing else, but for what mke2fs puts there; `..` goes back up. */
    for (unsigned d = 0; d <= npaths; d++) {
        const char *dir = d == npaths ? "" : paths[d];
        struct vnode *vn;
        if (walk(dir, &vn) != 0)
            continue;
        if (vn->type == VNODE_DIR) {
            unsigned want = d == npaths ? 1 : 0;   /* lost+found */
            for (unsigned i = 0; i < npaths; i++)
                want += under(paths[i], dir) ? 1 : 0;
            EXPECT(check_dir(vn) == want);
            struct vnode *up, *none;
            TEST_CHECK(find(vn, "..", 2, &up) == 0);
            EXPECT(up->type == VNODE_DIR && (vn == g_mnt.root) == (up == vn));
            vnode_put(up);
            EXPECT(find(vn, "no such name", 12, &none) == -ENOENT);
        }
        vnode_put(vn);
    }
    struct vfs_statfs st;
    memset(&st, 0, sizeof(st));
    EXPECT(HOST_FS.statfs(&g_mnt, &st) == 0);
    EXPECT(st.bsize == bsize && st.namelen == 255 && st.blocks * st.bsize == size);
    EXPECT(st.bavail < st.bfree && st.bfree < st.blocks - st.blocks / 8 && st.bfree > st.blocks / 2);
    fs_done();
    free(disk);
    free(text);
}

static void test_ext2(void) { a_volume("ext2", 512, 1024); }
static void test_ext3(void) { a_volume("ext3", 512, 4096); }
static void test_ext4(void) { a_volume("ext4", 512, 4096); }
static void test_ext4_4k(void) { a_volume("ext4", 4096, 4096); }
static void test_ext4_1k(void) { a_volume("ext4-1k", 512, 1024); }
static void test_ext4_64k(void) { a_volume("ext4-64k", 512, 65536); }
static void test_ext3_journal(void) { a_volume("ext3-journal", 512, 4096); }
static void test_ext4_journal(void) { a_volume("ext4-journal", 512, 4096); }

/* Every read and every allocation of a mount, a deep walk, a listing, a link and a page fails once. */
static void failures_of(const char *name)
{
    uint64_t size;
    uint8_t *disk = load(name, ".img", &size);
    static char text[PAGE];
    static uint8_t page[PAGE];
    for (unsigned kind = 0; kind < 2; kind++) {
        unsigned failures = 0, at;
        for (at = 1; at < 5000; at++) {
            struct vnode *a = NULL, *b;
            *(kind == 0 ? &g_fail_at : &g_oom_at) = at;
            int rc = fs_try(disk, size, 512);
            if (rc == 0) {
                rc = walk("/level0/level1/level2/level3", &a);
                if (rc == 0) {
                    rc = find(a, "..", 2, &b);
                    vnode_put(a);
                    if (rc == 0)
                        vnode_put(b);
                }
                if (rc == 0)
                    rc = walk("/big", &a);
                if (rc == 0) {
                    rc = a->ops->readpage(a, 700, page);
                    vnode_put(a);
                }
                if (rc == 0)
                    rc = walk("/long", &a);
                if (rc == 0) {
                    rc = a->ops->readlink(a, text, sizeof(text));
                    rc = rc > 0 ? 0 : rc;
                    vnode_put(a);
                }
                if (rc == 0) {
                    uint64_t pos = 0;
                    memset(&g_names, 0, sizeof(g_names));
                    rc = g_mnt.root->ops->readdir(g_mnt.root, &pos, collect, &g_names);
                }
                fs_done();
            }
            unsigned left = kind == 0 ? g_fail_at : g_oom_at;
            g_fail_at = g_oom_at = 0;
            if (left != 0)
                break;
            EXPECT(rc == (kind == 0 ? -EIO : -ENOMEM));
            failures++;
        }
        EXPECT(failures > 5 && at < 5000);
    }
    free(disk);
}

static void test_failures(void)
{
    failures_of("ext2");
    failures_of("ext4");
}

/* A journal's failures are found at the mount: nothing older is shown in place of what could not be read. */
static void test_journal_failures(void)
{
    uint64_t size;
    uint8_t *disk = load("ext4-journal", ".img", &size);
    for (unsigned kind = 0; kind < 2; kind++) {
        unsigned refused = 0, at;
        for (at = 1; at < 5000; at++) {
            *(kind == 0 ? &g_fail_at : &g_oom_at) = at;
            int rc = fs_try(disk, size, 512);
            unsigned left = kind == 0 ? g_fail_at : g_oom_at;
            g_fail_at = g_oom_at = 0;
            if (rc == 0) {
                struct vnode *a;
                EXPECT(left != 0);
                EXPECT(walk("/new/later", &a) == 0);
                if (a != NULL)
                    vnode_put(a);
                fs_done();
                break;
            }
            EXPECT(rc == (kind == 0 ? -EIO : -ENOMEM));
            refused++;
        }
        EXPECT(refused > 5 && at < 5000);
    }
    free(disk);
}

/* ---- small volumes, made wrong ---- */

/* Up to the root, or as far as it goes: no further than it went down. */
static void climb(struct vnode *vn, unsigned most)
{
    vnode_get(vn);
    for (unsigned steps = 0; vn != g_mnt.root; steps++) {
        TEST_CHECK(steps < most);
        struct vnode *up;
        int rc = find(vn, "..", 2, &up);
        vnode_put(vn);
        if (rc != 0)
            return;
        vn = up;
    }
    vnode_put(vn);
}

struct few {
    unsigned n;
    char name[12][256];
};

static int a_few(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct few *f = arg;
    (void)ino;
    (void)type;
    TEST_CHECK(len > 0 && len < 256);
    if (f->n == 12)
        return 1;
    memcpy(f->name[f->n], name, len);
    f->name[f->n++][len] = '\0';
    return 0;
}

static unsigned g_seen, g_errors;

/* Everything below `dir` that a few steps reach. */
static void look(struct vnode *dir, unsigned depth, unsigned *budget)
{
    static uint8_t page[PAGE];
    struct few *f = calloc(1, sizeof(*f));
    uint64_t pos = 0;
    int rc = dir->ops->readdir(dir, &pos, a_few, f);
    TEST_CHECK(rc == 0 || rc == -EIO || rc == -ENOTSUP || rc == -ENOKEY);
    g_errors += rc != 0 ? 1 : 0;
    for (unsigned i = 2; i < f->n && *budget > 0; i++) {
        (*budget)--;
        struct vnode *vn;
        if (find(dir, f->name[i], strlen(f->name[i]), &vn) != 0) {
            g_errors++;
            continue;
        }
        g_seen++;
        if (vn->type == VNODE_DIR) {
            climb(vn, 12);
            if (depth < 8)
                look(vn, depth + 1, budget);
        } else if (vn->type == VNODE_REG) {
            uint64_t last = vn->size / PAGE;
            for (unsigned k = 0; k < 3; k++)
                g_errors += vn->ops->readpage(vn, k == 0 ? last : k * 3 - 3, page) != 0 ? 1 : 0;
        } else if (vn->type == VNODE_LNK) {
            g_errors += vn->ops->readlink(vn, (char *)page, sizeof(page)) < 0 ? 1 : 0;
        }
        vnode_put(vn);
    }
    free(f);
}

static void test_circle(void)
{
    uint64_t size;
    uint8_t *disk = load("circle", ".img", &size);
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    struct vnode *vn;
    TEST_CHECK(walk("/d/e/below/e/self/self/below", &vn) == 0);
    climb(vn, 12);
    vnode_put(vn);
    struct vnode *up;
    TEST_CHECK(walk("/d/e/odd", &vn) == 0);
    EXPECT(find(vn, "..", 2, &up) == -EIO);
    vnode_put(vn);
    unsigned budget = 200;
    look(g_mnt.root, 0, &budget);
    fs_done();
    free(disk);
}

/* What the volume says of itself: each of these makes it one that no careful reader can use. */
static void test_wrong_descriptions(void)
{
    static const struct { unsigned at, len; uint32_t value; } bad[] = {
        { 56, 2, 0 }, { 24, 4, 7 }, { 24, 4, 0xffffffff }, { 24, 4, 1 }, { 4, 4, 0 }, { 4, 4, 1 }, { 4, 4, 5000 },
        { 4, 4, 0xffffffff }, { 336, 4, 1 }, { 20, 4, 0 }, { 20, 4, 2 }, { 32, 4, 0 }, { 32, 4, 8193 }, { 40, 4, 0 },
        { 40, 4, 8193 }, { 40, 4, 1 }, { 0, 4, 0 }, { 0, 4, 0xffffffff }, { 88, 2, 0 }, { 88, 2, 127 }, { 88, 2, 192 },
        { 88, 2, 2048 }, { 254, 2, 0 }, { 254, 2, 32 }, { 254, 2, 96 }, { 254, 2, 2048 }, { 96, 4, 0x80000000 },
        { 96, 4, 8 }, { 96, 4, 1 },
    };
    uint64_t size;
    uint8_t *disk = load("tiny4", ".img", &size), kept[4];
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    fs_done();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint8_t *at = disk + 1024 + bad[i].at;
        memcpy(kept, at, 4);
        for (unsigned b = 0; b < bad[i].len; b++)
            at[b] = (uint8_t)(bad[i].value >> (8 * b));
        int rc = fs_try(disk, size, 512);
        if (rc != -EINVAL)
            printf("%u=%u: %d\n", bad[i].at, bad[i].value, rc);
        EXPECT(rc == -EINVAL);
        if (rc == 0)
            fs_done();
        memcpy(at, kept, 4);
    }
    EXPECT(fs_try(disk, size - 1024, 512) == -EINVAL);   /* a device shorter than its volume */
    EXPECT(fs_try(disk, size, 4096) == -EINVAL);         /* sectors larger than its blocks */
    EXPECT(fs_try(disk, 2048, 512) == -EIO);
    EXPECT(HOST_FS.mount(&HOST_FS, NULL, 0, &g_mnt) == -EINVAL);
    free(disk);
}

/* The journal, a byte at a time: a damaged one ends early, or the volume is refused; what it had whole still counts. */
static void test_wrong_journal(void)
{
    uint64_t size;
    uint8_t *disk = load("tiny4", ".img", &size);
    struct vnode *vn;
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    EXPECT(walk("/d/e/f", &vn) == -ENOENT && walk("/d/e/g", &vn) == 0);
    if (vn != NULL)
        vnode_put(vn);
    fs_done();
    unsigned whole = 0, without = 0, refused = 0;
    static const uint8_t mark[4] = { 0xc0, 0x3b, 0x39, 0x98 };
    uint64_t at = 0;
    while (memcmp(disk + at, mark, 4) != 0)
        at += 1024;
    for (unsigned i = 0; i < 9 * 1024; i++) {
        uint8_t *b = disk + at + i, old = *b;
        *b ^= 0x41;
        int rc = fs_try(disk, size, 512);
        TEST_CHECK(rc == 0 || rc == -EIO || rc == -EINVAL);
        if (rc == 0) {
            int g = walk("/d/e/g", &vn);
            if (g == 0)
                vnode_put(vn);
            int f = walk("/d/e/f", &vn);
            if (f == 0)
                vnode_put(vn);
            EXPECT((g == 0) != (f == 0));   /* one or the other, never a mixture */
            whole += g == 0 ? 1 : 0;
            without += f == 0 ? 1 : 0;
            fs_done();
        } else {
            refused++;
        }
        *b = old;
    }
    EXPECT(whole > 5000 && without > 2000 && refused > 10);
    free(disk);
}

/* Damage at random, in what is not zeros: an answer or an error, never a loop, a bad access or a thing left behind. */
static void damaged(const char *name)
{
    uint64_t size;
    uint8_t *disk = load(name, ".img", &size);
    static uint32_t used[8192];
    unsigned nused = 0;
    for (uint32_t i = 0; i < size / 512; i++) {
        bool any = false;
        for (unsigned b = 0; b < 512; b++)
            any |= disk[i * 512 + b] != 0;
        if (any)
            used[nused++] = i;
    }
    uint32_t x = 2463534242u;
    unsigned mounted = 0;
    g_seen = g_errors = 0;
    for (unsigned round = 0; round < 4000; round++) {
        struct { uint32_t at; uint8_t old; } undo[16];
        unsigned n = 1 + round % 16;
        for (unsigned i = 0; i < n; i++) {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            uint32_t s = used[(x >> 8) % nused] * 512;
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            undo[i].at = s + (x >> 4) % (x % 2 != 0 ? 512 : 128);
            undo[i].old = disk[undo[i].at];
            disk[undo[i].at] = x % 3 == 0 ? 0xff : x % 3 == 1 ? 0 : (uint8_t)(x >> 16);
        }
        if (fs_try(disk, size, 512) == 0) {
            unsigned budget = 40;
            look(g_mnt.root, 0, &budget);
            fs_done();
            mounted++;
        }
        while (n-- > 0)
            disk[undo[n].at] = undo[n].old;
    }
    EXPECT(mounted > 2000 && mounted < 4000 && g_seen > 10000 && g_errors > 150);
    free(disk);
}

static void test_damaged(void)
{
    damaged("tiny2");
    damaged("tiny3");
    damaged("tiny4");
}

int main(void)
{
    harness_klog_min = KLOG_ERROR;   /* what is said of each unfinished journal */
    static const struct host_test tests[] = {
        { "ext2", test_ext2 },
        { "ext3", test_ext3 },
        { "ext4", test_ext4 },
        { "ext4 on 4096-byte sectors", test_ext4_4k },
        { "ext4 in 1 KiB blocks", test_ext4_1k },
        { "ext4 in 64 KiB blocks", test_ext4_64k },
        { "ext3 with a journal to read", test_ext3_journal },
        { "ext4 with a journal to read", test_ext4_journal },
        { "every read and allocation fails", test_failures },
        { "a journal that cannot be read", test_journal_failures },
        { "directories in circles", test_circle },
        { "descriptions that cannot be true", test_wrong_descriptions },
        { "a journal made wrong", test_wrong_journal },
        { "volumes damaged at random", test_damaged },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
