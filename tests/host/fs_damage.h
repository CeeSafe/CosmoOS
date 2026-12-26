/*
 * fs_damage.h - Volumes made wrong at random, for the host tests of ext.cee and iso.cee: everything that a few steps
 * from the root reach is listed, looked up and read, and every climb must end.
 */

#ifndef COSMO_FS_DAMAGE_H
#define COSMO_FS_DAMAGE_H

#include "fs_files.h"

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

#endif
