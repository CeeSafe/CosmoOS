/*
 * fs_files.h - Files and directories read through a file system's vnode operations, for the host tests of fat.cee and
 * ext.cee: a path walked, a file compared with what its size and seed say (fat_images.py's content), a directory
 * listed whole and one name at a time. HOST_IMAGES is where the volumes are.
 */

#ifndef COSMO_FS_FILES_H
#define COSMO_FS_FILES_H

#include "fs_host.h"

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
    snprintf(path, sizeof(path), "%s/%s%s", HOST_IMAGES, name, suffix);
    int fd = open(path, 0);
    if (fd < 0) {
        printf("no %s\n", path);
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
    char name[1300][256];
    uint64_t ino[1300];
    enum vnode_type type[1300];
};

static struct names g_names;

static int collect(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct names *l = arg;
    if (l->stop_at != 0 && l->n == l->stop_at)
        return 1;
    TEST_CHECK(l->n < 1300 && len > 0 && len < 256);
    memcpy(l->name[l->n], name, len);
    l->name[l->n][len] = '\0';
    l->ino[l->n] = ino;
    l->type[l->n++] = type;
    return 0;
}

static const char *g_refused = "";   /* the one name that is listed, and that nothing opens */

/* A directory's names, all of which can be looked up but that one, and are what the listing said; the same one at a time. */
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
        int rc = find(dir, one.name[i], strlen(one.name[i]), &vn);
        EXPECT(rc == (strcmp(one.name[i], g_refused) == 0 ? -EIO : 0));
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

#endif
