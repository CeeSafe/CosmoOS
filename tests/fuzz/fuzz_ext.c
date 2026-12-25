/*
 * fuzz_ext.c - ext2, ext3, ext4 and ISO 9660 volumes under fuzzing (kernel-services/filesystem/ext/ext.cee,
 * .../iso/iso.cee; docs/verification/design.md).
 *
 * The input is a list of sectors, each after its number, of a 4 MiB device whose every other sector is zeros. The seeds
 * are small volumes made by e2fsprogs (tests/host/ext_images.py --seeds), two of them with changes in their journals,
 * and discs (iso_images.py --seeds). The volume, which is a disc if it has a disc's mark, is mounted, its journal read, its directories walked through the vnode operations, each entry looked up by
 * the name it was listed under, `..` climbed to the root, the first and last pages of every file and the text of every
 * link read, and it is unmounted. Whatever the bytes are: no read off the device, none outside the file system's own
 * memory, no lock left held, nothing left behind, and every climb ends.
 */

#include "fuzz.h"

#define HOST_FS ext4_fs_type
#include "../host/fs_host.h"

#include "ext_seeds.h"
#include "iso_seeds.h"

extern struct fs_type iso_fs_type;

#define SECTORS 8192u
#define RECORD (4u + 512u)
#define RECORDS_MOST 126u   /* in the driver's 64 KiB */

static const uint8_t *g_input;
static uint8_t g_where[SECTORS];   /* a sector's record, plus one */

static const uint8_t *input_sector(uint64_t lba)
{
    unsigned r = lba < SECTORS ? g_where[lba] : 0;
    return r != 0 ? g_input + (r - 1) * RECORD + 4 : NULL;
}

struct listing {
    unsigned n;
    struct { char name[256]; size_t len; uint64_t ino; } e[16];
};

static int collect(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct listing *l = arg;
    (void)type;
    FUZZ_ASSERT(len > 0 && len <= VFS_NAME_MAX);
    for (size_t i = 0; i < len; i++)
        FUZZ_ASSERT(name[i] != '\0' && name[i] != '/');
    if (l->n == 16)
        return 1;
    memcpy(l->e[l->n].name, name, len);
    l->e[l->n].len = len;
    l->e[l->n++].ino = ino;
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
    FUZZ_ASSERT(rc == 0 || rc == -EIO || rc == -ENOKEY || rc == -ENOTSUP);
    for (unsigned i = 0; i < l->n && *budget > 0; i++) {
        (*budget)--;
        struct vnode *vn = NULL;
        rc = dir->ops->lookup(dir, l->e[i].name, l->e[i].len, &vn);
        FUZZ_ASSERT(rc == 0 || rc == -EIO || rc == -ENOKEY || rc == -ENOTSUP);   /* a name just listed is there */
        if (rc != 0)
            continue;
        uint8_t *page = malloc(4096);
        if (vn->type == VNODE_DIR && l->e[i].name[0] != '.') {
            climb(vn);
            if (depth < 7)
                walk(vn, depth + 1, budget);
        } else if (vn->type == VNODE_REG) {
            (void)vn->ops->readpage(vn, vn->size / 4096, page);
            (void)vn->ops->readpage(vn, 0, page);
        } else if (vn->type == VNODE_LNK) {
            int n = vn->ops->readlink(vn, (char *)page, 4096);
            FUZZ_ASSERT(n < 4096);
        }
        free(page);
        vnode_put(vn);
    }
    free(l);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    g_input = data;
    size_t records = size / RECORD < RECORDS_MOST ? size / RECORD : RECORDS_MOST;
    memset(g_where, 0, sizeof(g_where));
    for (size_t i = 0; i < records; i++) {
        const uint8_t *r = data + i * RECORD;
        uint32_t lba = (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
        if (lba < SECTORS)
            g_where[lba] = (uint8_t)(i + 1);
    }
    g_sector = input_sector;
    const uint8_t *mark = input_sector(64);
    g_fs = mark != NULL && memcmp(mark + 1, "CD001", 5) == 0 ? &iso_fs_type : &ext4_fs_type;
    if (fs_try(NULL, (uint64_t)SECTORS * 512, 512) != 0)
        return 0;
    struct vfs_statfs st;
    FUZZ_ASSERT(g_fs->statfs(&g_mnt, &st) == 0);
    FUZZ_ASSERT(st.bavail <= st.bfree && st.bfree <= st.blocks && st.blocks * st.bsize <= (uint64_t)SECTORS * 512);
    unsigned budget = 40;
    walk(g_mnt.root, 0, &budget);
    fs_done();
    return 0;
}

size_t fuzz_max_len(void) { return RECORDS_MOST * RECORD; }

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    static const struct { const uint8_t *at; size_t size; } seeds[] = {
        { seed_tiny2, sizeof(seed_tiny2) }, { seed_tiny3, sizeof(seed_tiny3) }, { seed_tiny4, sizeof(seed_tiny4) },
        { seed_circle, sizeof(seed_circle) }, { seed_hand, sizeof(seed_hand) },
        { seed_tiny_rock, sizeof(seed_tiny_rock) }, { seed_tiny_deep, sizeof(seed_tiny_deep) },
        { seed_tiny_joliet, sizeof(seed_tiny_joliet) },
    };
    if (i >= sizeof(seeds) / sizeof(seeds[0]) || seeds[i].size > cap)
        return 0;
    memcpy(buf, seeds[i].at, seeds[i].size);
    return seeds[i].size;
}
