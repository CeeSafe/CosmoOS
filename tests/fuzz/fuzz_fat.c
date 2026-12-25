/*
 * fuzz_fat.c - FAT and exFAT volumes under fuzzing (kernel-services/filesystem/fat/fat.cee; docs/verification/design.md).
 *
 * The input is a list of sectors, each after its number: a 36 MB device whose every other sector is zeros, so that a
 * FAT32 volume, which has a quarter of a megabyte of allocation table, is a few kilobytes of input. The volume, which
 * is one or the other by its first sector, is
 * mounted, its directories walked through the vnode operations, each entry looked up by the name it was listed under,
 * `..` climbed to the root, the first and last pages of every file read, and it is unmounted. Whatever the bytes are:
 * no read off the device, none outside the file system's own memory, no lock left held, nothing left behind, and every
 * climb ends.
 */

#include "fuzz.h"

#define HOST_FS fat_fs_type
#include "../host/fs_host.h"

#include "exfat_seeds.h"   /* tests/host/exfat_images.py --seeds */

extern struct fs_type exfat_fs_type;

#define SECTORS 72000u
#define RECORD (4u + 512u)
#define RECORDS_MOST 126u   /* in the driver's 64 KiB */

static const uint8_t *g_input;
static size_t g_records;

static uint32_t lba_of(size_t i)
{
    const uint8_t *r = g_input + i * RECORD;
    return (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
}

static const uint8_t *input_sector(uint64_t lba)
{
    for (size_t i = 0; i < g_records; i++)
        if (lba_of(i) == lba)
            return g_input + i * RECORD + 4;
    return NULL;
}

struct listing {
    unsigned n;
    struct { char name[256]; size_t len; uint64_t ino; enum vnode_type type; } e[24];
};

static int collect(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct listing *l = arg;
    FUZZ_ASSERT(len > 0 && len <= VFS_NAME_MAX);
    for (size_t i = 0; i < len; i++)
        FUZZ_ASSERT(name[i] != '\0' && name[i] != '/');
    if (l->n == 24)
        return 1;
    memcpy(l->e[l->n].name, name, len);
    l->e[l->n].len = len;
    l->e[l->n].ino = ino;
    l->e[l->n++].type = type;
    return 0;
}

static void climb(struct vnode *vn)
{
    vnode_get(vn);
    for (unsigned steps = 0; vn != g_mnt.root; steps++) {
        FUZZ_ASSERT(steps < 16);   /* no deeper than the walk went */
        struct vnode *up = NULL;
        int rc = vn->ops->lookup(vn, "..", 2, &up);
        vnode_put(vn);
        if (rc != 0)
            return;
        vn = up;
    }
    vnode_put(vn);
}

static void walk(struct vnode *dir, unsigned depth, unsigned *budget)
{
    struct listing *l = calloc(1, sizeof(*l));
    uint64_t pos = 0;
    int rc = dir->ops->readdir(dir, &pos, collect, l);
    FUZZ_ASSERT(rc == 0 || rc == -EIO);
    for (unsigned i = 2; i < l->n && *budget > 0; i++) {
        (*budget)--;
        struct vnode *vn = NULL;
        rc = dir->ops->lookup(dir, l->e[i].name, l->e[i].len, &vn);
        FUZZ_ASSERT(rc == 0 || rc == -EIO);   /* a name just listed is there */
        if (rc != 0)
            continue;
        FUZZ_ASSERT(vn->type == VNODE_DIR || vn->type == VNODE_REG);
        if (vn->type == VNODE_DIR) {
            climb(vn);
            if (depth < 7)
                walk(vn, depth + 1, budget);
        } else {
            uint8_t *page = malloc(4096);
            uint64_t last = vn->size == 0 ? 0 : (vn->size - 1) / 4096;
            if (last < 4000) {   /* a chain may go round: a long one takes the reads its length says */
                (void)vn->ops->readpage(vn, last, page);
                (void)vn->ops->readpage(vn, 0, page);
            }
            free(page);
        }
        vnode_put(vn);
    }
    free(l);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    g_input = data;
    g_records = size / RECORD;
    g_sector = input_sector;
    const uint8_t *first = input_sector(0);
    g_fs = first != NULL && memcmp(first + 3, "EXFAT", 5) == 0 ? &exfat_fs_type : &fat_fs_type;
    if (fs_try(NULL, (uint64_t)SECTORS * 512, 512) != 0)
        return 0;
    struct vfs_statfs st;
    FUZZ_ASSERT(g_fs->statfs(&g_mnt, &st) == 0);
    FUZZ_ASSERT(st.bfree <= st.blocks && st.blocks * st.bsize < (uint64_t)SECTORS * 512);
    unsigned budget = 48;
    walk(g_mnt.root, 0, &budget);
    fs_done();
    return 0;
}

size_t fuzz_max_len(void) { return RECORDS_MOST * RECORD; }

/* ---- seeds: the same small tree on each kind of volume, clusters of one sector ---- */

static uint8_t *g_seed;
static unsigned g_seed_n;

static uint8_t *sector(uint32_t lba)
{
    for (unsigned i = 0; i < g_seed_n; i++) {
        uint8_t *r = g_seed + i * RECORD;
        if (((uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16) == lba)
            return r + 4;
    }
    uint8_t *r = g_seed + g_seed_n++ * RECORD;
    memset(r, 0, RECORD);
    r[0] = (uint8_t)lba;
    r[1] = (uint8_t)(lba >> 8);
    r[2] = (uint8_t)(lba >> 16);
    return r + 4;
}

static void put(uint8_t *p, unsigned bytes, uint32_t v)
{
    for (unsigned i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void entry(uint8_t *e, const char *name, uint8_t attr, uint32_t first, uint32_t size)
{
    memcpy(e, name, 11);
    e[11] = attr;
    put(e + 22, 2, 0x6000);
    put(e + 24, 2, 0x5c21);
    put(e + 20, 2, first >> 16);
    put(e + 26, 2, first);
    put(e + 28, 4, size);
}

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    static const struct { unsigned width; uint32_t sectors, table; } kinds[] = {
        { 12, 2000, 6 }, { 16, 20000, 80 }, { 32, 70000, 560 },
    };
    if (i == 3 && cap >= sizeof(seed_exfat)) {
        memcpy(buf, seed_exfat, sizeof(seed_exfat));
        return sizeof(seed_exfat);
    }
    if (i >= 3 || cap < 40 * RECORD)
        return 0;
    g_seed = buf;
    g_seed_n = 0;
    unsigned w = kinds[i].width;
    uint32_t table = 2, data = 2 + kinds[i].table + (w == 32 ? 0 : 2);
    uint8_t *b = sector(0);
    memcpy(b, "\xeb\x3c\x90SEEDSEED", 11);
    put(b + 11, 2, 512);
    b[13] = 1;
    put(b + 14, 2, 2);
    b[16] = 1;
    put(b + 17, 2, w == 32 ? 0 : 32);
    put(b + 19, 2, w == 32 ? 0 : kinds[i].sectors);
    b[21] = 0xf8;
    put(b + 22, 2, w == 32 ? 0 : kinds[i].table);
    put(b + 32, 4, kinds[i].sectors);
    put(b + 510, 2, 0xaa55);
    if (w == 32) {
        put(b + 36, 4, kinds[i].table);
        put(b + 44, 4, 2);
        put(b + 48, 2, 1);
        uint8_t *f = sector(1);
        put(f, 4, 0x41615252);
        put(f + 484, 4, 0x61417272);
        put(f + 488, 4, 60000);
    }
    /* 2 the FAT32 root; 3 and 9 a directory; 4, 7, 5 a file in pieces; 6 a directory below it; 8 a file there. */
    static const uint32_t chain[10] = { 0, 0, 0xfffffff, 9, 7, 0xfffffff, 0xfffffff, 5, 0xfffffff, 0xfffffff };
    uint8_t *t = sector(table);
    for (unsigned c = 2; c < 10; c++) {
        uint32_t v = chain[c];
        if (w == 32) {
            put(t + 4 * c, 4, v);
        } else if (w == 16) {
            put(t + 2 * c, 2, v);
        } else {
            uint8_t *p = t + c * 3 / 2;
            uint32_t old = (uint32_t)p[0] | (uint32_t)p[1] << 8;
            put(p, 2, c % 2 == 0 ? (old & 0xf000) | (v & 0xfff) : (old & 0xf) | (v & 0xfff) << 4);
        }
    }
    uint8_t *root = sector(w == 32 ? data : table + kinds[i].table);
    entry(root, "SEED       ", 0x08, 0, 0);
    uint8_t *l = root + 32;   /* "a longer name.txt": two parts, the last first */
    static const char name[] = "a longer name.txt";
    uint8_t sum = 0;
    for (const char *s = "ALONGE~1TXT"; *s != '\0'; s++)
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + (uint8_t)*s);
    for (unsigned part = 0; part < 2; part++, l += 32) {
        unsigned from = part == 0 ? 13 : 0;
        l[0] = part == 0 ? 0x42 : 0x01;
        l[11] = 0x0f;
        l[13] = sum;
        for (unsigned k = 0; k < 13; k++) {
            unsigned at = k < 5 ? 1 + 2 * k : k < 11 ? 14 + 2 * (k - 5) : 28 + 2 * (k - 11);
            unsigned c = from + k;
            put(l + at, 2, c < sizeof(name) ? (uint8_t)name[c] : 0xffff);
        }
    }
    entry(l, "ALONGE~1TXT", 0x20, 4, 1400);
    entry(l + 32, "DIR        ", 0x10, 3, 0);
    entry(l + 64, "EMPTY   BIN", 0x20, 0, 0);
    uint8_t *d = sector(data + 1);
    entry(d, ".          ", 0x10, 3, 0);
    entry(d + 32, "..         ", 0x10, 0, 0);
    entry(d + 64, "SUB        ", 0x10, 6, 0);
    for (unsigned k = 3; k < 16; k++)
        entry(d + 32 * k, "GONE       ", 0x20, 0, 0), d[32 * k] = 0xe5;
    entry(sector(data + 7), "SECOND     ", 0x20, 8, 512);
    d = sector(data + 4);
    entry(d, ".          ", 0x10, 6, 0);
    entry(d + 32, "..         ", 0x10, 3, 0);
    entry(d + 64, "DEEP    TXT", 0x20, 8, 100);
    memset(sector(data + 2), 'a', 512);
    memset(sector(data + 6), 'd', 512);
    return g_seed_n * RECORD;
}
