/*
 * test_iso.c - ISO 9660 volumes, read only (kernel-services/filesystem/iso/iso.cee), on the host. The volumes are made
 * by xorriso, by genisoimage and by hand (tests/host/iso_images.py): with Rock Ridge's names, with Joliet's and with
 * the plain ones, with directories that were too deep and lie elsewhere, a file in pieces, links cut up. Everything on
 * each is found by name and by listing and read back whole; every read and allocation is made to fail in turn; and
 * volumes made wrong, by hand or at random, are refused or answered with an error.
 */

#define HOST_FS iso_fs_type
#define HOST_IMAGES ISO_IMAGES
#include "fs_damage.h"

#include <kernel/panic.h>

#define WHEN 1700000000ull

static void check_link(struct vnode *vn, unsigned length)
{
    static char text[PAGE];
    EXPECT(vn->type == VNODE_LNK && vn->size == length);
    int n = vn->ops->readlink(vn, text, sizeof(text));
    EXPECT(n == (int)length);
    for (int i = 0; i < n; i++)
        EXPECT(text[i] == ((i + 1) % 11 != 0 ? 'a' + (i + 1) % 26 : '/'));
    EXPECT(vn->ops->readlink(vn, text, 7) == 7);
}

static void one_line(const char *name, const char *line, bool rock, const char **path)
{
    unsigned size = 0, seed = 0;
    int skip = 2;
    if (line[0] == 'f')
        sscanf(line, "%*c %u %u %n", &size, &seed, &skip);
    else if (line[0] == 'l')
        sscanf(line, "%*c %u %n", &size, &skip);
    *path = line + skip;
    struct vnode *vn;
    int rc = walk(*path, &vn);
    if (line[0] == 'b') {   /* fs_done counts what it left */
        EXPECT(rc == -EIO);
        return;
    }
    if (rc != 0) {
        printf("%s: %s: %d\n", name, *path, rc);
        EXPECT(false);
        return;
    }
    unsigned mode = vn->mode & 07777;
    if (line[0] == 'f') {
        check_file(vn, size, seed);
        EXPECT(mode == (rock ? 0644u : 0555u));
    } else if (line[0] == 'l') {
        check_link(vn, size);
    } else if (line[0] == 'd') {
        EXPECT(vn->type == VNODE_DIR && (mode == (rock ? 0755u : 0555u) || strcmp(*path, "/sub") == 0));
    } else if (line[0] == 'p') {
        EXPECT(vn->type == VNODE_FIFO && mode == 0600);
    } else if (line[0] == 'n') {
        EXPECT(vn->type == (strcmp(*path, "/disk") == 0 ? VNODE_BLK : VNODE_CHR) && vn->ops->open(vn, NULL) == -ENXIO);
    }
    EXPECT(vn->mtime_ns == WHEN * 1000000000 && vn->nlink >= 1);
    vnode_put(vn);
}

/* The same volume from a disk of 512-byte sectors, and from a CD, whose sectors are blocks. */
static void a_volume(const char *name, unsigned sector, bool rock, unsigned least)
{
    uint64_t size, textlen;
    uint8_t *disk = load(name, ".img", &size);
    char *text = (char *)load(name, ".txt", &textlen);
    TEST_CHECK(fs_try(disk, size, sector) == 0);
    EXPECT((g_mnt.flags & MOUNT_RDONLY) != 0);
    static const char *paths[1400];
    unsigned npaths = 0;
    for (char *line = text; line < text + textlen;) {
        char *end = line;
        while (*end != '\n')
            end++;
        *end = '\0';
        TEST_CHECK(npaths < 1400);
        one_line(name, line, rock, &paths[npaths++]);
        line = end + 1;
    }
    EXPECT(npaths > least);
    /* Each directory holds what the text says and nothing else, but for where genisoimage puts the deep ones. */
    bool moved = false;
    for (unsigned d = 0; d <= npaths; d++) {
        const char *dir = d == npaths ? "" : paths[d];
        struct vnode *vn, *up, *none;
        if (walk(dir, &vn) != 0)
            continue;
        if (vn->type == VNODE_DIR) {
            unsigned want = 0;
            for (unsigned i = 0; i < npaths; i++)
                want += under(paths[i], dir) ? 1 : 0;
            unsigned got = check_dir(vn);
            if (d == npaths && got == want + 1) {
                moved = find(vn, "rr_moved", 8, &none) == 0;
                TEST_CHECK(moved);
                EXPECT(check_dir(none) == 0);   /* what is in it is shown where it belongs, and not here */
                vnode_put(none);
                got--;
            }
            EXPECT(got == want);
            TEST_CHECK(find(vn, "..", 2, &up) == 0);
            EXPECT(up->type == VNODE_DIR && (vn == g_mnt.root) == (up == vn));
            char above[1024];
            if (d != npaths) {
                size_t n = strlen(dir);
                while (n > 0 && dir[n - 1] != '/')
                    n--;
                memcpy(above, dir, n);
                above[n > 0 ? n - 1 : 0] = '\0';
                struct vnode *right;
                TEST_CHECK(walk(above, &right) == 0);
                EXPECT(right == up);
                vnode_put(right);
            }
            vnode_put(up);
            EXPECT(find(vn, "no such name", 12, &none) == -ENOENT);
        }
        vnode_put(vn);
    }
    EXPECT(moved == (strcmp(name, "rock-old") == 0 || strcmp(name, "tiny-deep") == 0));
    struct vfs_statfs st;
    memset(&st, 0x77, sizeof(st));
    EXPECT(HOST_FS.statfs(&g_mnt, &st) == 0);
    EXPECT(st.bsize == 2048 && st.namelen == 255 && st.bfree == 0 && st.bavail == 0);
    EXPECT(st.blocks * 2048 <= size && st.blocks * 2048 > size / 2);
    fs_done();
    free(disk);
    free(text);
}

static void test_rock(void) { a_volume("rock", 2048, true, 1200); }
static void test_rock_old(void) { a_volume("rock-old", 512, true, 300); }
static void test_joliet(void) { a_volume("joliet", 512, false, 7); }
static void test_plain(void) { a_volume("plain", 2048, false, 5); }
static void test_deep(void) { a_volume("tiny-deep", 512, true, 12); }

/* What neither program writes into a small volume. */
static void test_by_hand(void)
{
    g_refused = "torn";
    a_volume("hand", 512, true, 5);
    g_refused = "";
    uint64_t size;
    uint8_t *disk = load("hand", ".img", &size);
    static uint8_t page[PAGE];
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    struct vnode *vn;
    TEST_CHECK(walk("/kept", &vn) == 0);
    EXPECT(vn->uid == 1000 && vn->gid == 100);
    vnode_put(vn);
    TEST_CHECK(walk("/name in pieces", &vn) == 0);
    EXPECT(vn->nlink == 2);
    vnode_put(vn);
    TEST_CHECK(walk("/shut", &vn) == 0);
    EXPECT((vn->mode & 07777) == 0755);   /* nobody becomes somebody else by it */
    vnode_put(vn);
    static const char *const other[] = { "/packed", "/stripes" };
    for (unsigned i = 0; i < 2; i++) {
        TEST_CHECK(walk(other[i], &vn) == 0);
        EXPECT(vn->type == VNODE_REG && vn->ops->readpage(vn, 0, page) == -ENOTSUP);
        vnode_put(vn);
    }
    TEST_CHECK(walk("/short piece", &vn) == 0);   /* what would come after half a block has no place in a page */
    EXPECT(vn->size == 1000 + 3 * 2048 && vn->ops->readpage(vn, 0, page) == -EIO);
    vnode_put(vn);
    TEST_CHECK(walk("/up", &vn) == 0);
    EXPECT(vn->size == 19 && vn->ops->readlink(vn, (char *)page, PAGE) == 19 &&
           memcmp(page, "../../target/./abcd", 19) == 0);
    vnode_put(vn);
    TEST_CHECK(walk("/sub/x", &vn) == 0);
    EXPECT(vn->ops->readpage(vn, 1u << 20, page) == 0 && page[0] == 0 && page[PAGE - 1] == 0);
    vnode_put(vn);
    fs_done();
    free(disk);
}

/* Every read and every allocation of a mount, a deep walk, a step up, a listing, a link and pages fails once. */
static void test_failures(void)
{
    uint64_t size;
    uint8_t *disk = load("rock-old", ".img", &size), *hand;
    uint64_t handsize;
    hand = load("hand", ".img", &handsize);
    static uint8_t page[PAGE];
    for (unsigned kind = 0; kind < 4; kind++) {
        bool byhand = kind >= 2;
        unsigned failures = 0, at;
        for (at = 1; at < 5000; at++) {
            struct vnode *a = NULL, *b;
            *(kind % 2 == 0 ? &g_fail_at : &g_oom_at) = at;
            int rc = fs_try(byhand ? hand : disk, byhand ? handsize : size, 512);
            if (rc == 0) {
                rc = walk(byhand ? "/sub" : "/level0/level1/level2/level3/level4/level5/level6/level7/level8", &a);
                if (rc == 0) {
                    rc = find(a, "..", 2, &b);
                    vnode_put(a);
                    if (rc == 0)
                        vnode_put(b);
                }
                if (rc == 0)
                    rc = walk(byhand ? "/pieces" : "/big", &a);
                if (rc == 0) {
                    rc = a->ops->readpage(a, byhand ? 1 : 700, page);
                    vnode_put(a);
                }
                if (rc == 0)
                    rc = walk(byhand ? "/link" : "/long", &a);
                if (rc == 0) {
                    rc = a->ops->readlink(a, (char *)page, sizeof(page));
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
            unsigned left = kind % 2 == 0 ? g_fail_at : g_oom_at;
            g_fail_at = g_oom_at = 0;
            if (left != 0)
                break;
            EXPECT(rc == (kind % 2 != 0 ? -ENOMEM : -EIO));
            failures++;
        }
        EXPECT(failures > 5 && at < 5000);
    }
    free(disk);
    free(hand);
}

/* What the volume says of itself, and its root. */
static void test_wrong_descriptions(void)
{
    static const struct { unsigned at, len; uint32_t value; } bad[] = {
        { 0, 1, 2 }, { 0, 1, 255 }, { 1, 1, 'c' }, { 5, 1, '2' }, { 6, 1, 2 }, { 128, 2, 512 }, { 128, 2, 4096 },
        { 156, 1, 0 }, { 156, 1, 33 }, { 156 + 2, 4, 0 }, { 156 + 2, 4, 1 }, { 156 + 2, 4, 21 }, { 156 + 2, 4, 5000 },
        { 156 + 2, 4, 0xffffffff }, { 156 + 25, 1, 0 }, { 157, 1, 1 },
    };
    uint64_t size;
    uint8_t *disk = load("hand", ".img", &size), kept[4];
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    fs_done();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint8_t *at = disk + 16 * 2048 + bad[i].at;
        memcpy(kept, at, 4);
        for (unsigned b = 0; b < bad[i].len; b++)
            at[b] = (uint8_t)(bad[i].value >> (8 * b));
        int rc = fs_try(disk, size, 512);
        /* The next block is a directory too, and one that a volume may have as its root. */
        if ((bad[i].value == 21 || bad[i].at == 157) ? rc != 0 : rc != -EINVAL && rc != -EIO)
            printf("%u=%u: %d\n", bad[i].at, bad[i].value, rc);
        EXPECT((bad[i].value == 21 || bad[i].at == 157) ? rc == 0 : rc == -EINVAL || rc == -EIO);
        if (rc == 0)
            fs_done();
        memcpy(at, kept, 4);
    }
    EXPECT(fs_try(disk, 16 * 2048, 512) == -EINVAL);   /* a device that ends before it */
    EXPECT(fs_try(disk, size, 4096) == -EINVAL);       /* sectors larger than its blocks */
    EXPECT(HOST_FS.mount(&HOST_FS, NULL, 0, &g_mnt) == -EINVAL);
    /* A file larger than the disc is a read that fails, and a directory is refused. */
    uint8_t *x = disk + 21 * 2048;
    while (memcmp(x, "X.;1", 4) != 0)
        x++;
    memcpy(kept, x - 33 + 2, 4);
    memset(x - 33 + 2, 0xff, 4);
    TEST_CHECK(fs_try(disk, size, 512) == 0);
    struct vnode *vn;
    static uint8_t page[PAGE];
    TEST_CHECK(walk("/sub/x", &vn) == 0);
    EXPECT(vn->ops->readpage(vn, 0, page) == -EIO);
    vnode_put(vn);
    fs_done();
    memcpy(x - 33 + 2, kept, 4);
    free(disk);
}

static void test_damaged(void)
{
    damaged("hand");
    damaged("tiny-rock");
    damaged("tiny-deep");
    damaged("tiny-joliet");
}

int main(void)
{
    static const struct host_test tests[] = {
        { "Rock Ridge, by xorriso", test_rock },
        { "Rock Ridge, by genisoimage", test_rock_old },
        { "Joliet", test_joliet },
        { "plain names", test_plain },
        { "directories that were moved", test_deep },
        { "made by hand", test_by_hand },
        { "every read and allocation fails", test_failures },
        { "descriptions that cannot be true", test_wrong_descriptions },
        { "volumes damaged at random", test_damaged },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
