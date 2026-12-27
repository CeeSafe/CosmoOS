/*
 * test_cfsmap.c - a cosmofs file's map in both its shapes (kernel-services/filesystem/cosmofs/cosmofs_data.cee) on the
 * host, against a model: CFS-40, format version 16.
 *
 * The model is an array with one word for each logical block: the pool block it is mapped to, or the compressed record
 * it is part of. It knows nothing of runs, lists, leaves or index blocks. A round starts from an empty file and puts
 * single blocks, aligned runs of eight and compressed records over what is there, truncates it, and asks where blocks
 * are; the model says before each call what must come out, which blocks must be released and which must not. The map
 * starts as a list, is made a tree when it passes the list's runs (lowered, with what a leaf and an index block take,
 * so that the tree is four levels deep after a few thousand runs), and is walked whole by this file's own reader every
 * so often and after every failure: the levels, the spans, the order, the leaves' fill, each run against the model,
 * and every metadata block the code holds against the blocks the walk reached. Reads, the set-aside, new blocks, the
 * format's raise and kmalloc fail now and then; a change that fails must leave the map and the model's blocks as they
 * were (a truncate of a tree may have released a tail: design.md, "Format version 16").
 *
 * The run checks (cfsparse) and CRC32C are the real ones; the block cache, the allocator and the checksum entries are
 * this file's.
 */

#include "harness.h"

#include <kernel/chacha20.h>
#include <kernel/cosmofs.h>
#include <kernel/crc32c.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/lz4.h>

#include "cosmofs_internal.h"   /* before the C library's headers, as test_cfsdata.c */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(CONFIG_SELFTEST == 1, "the seams that lower the bounds are a self-test build's");
_Static_assert(sizeof(struct cfs_extidx_entry) == 16 && offsetof(struct cfs_extidx_entry, lblk) == 8 &&
                   offsetof(struct cfs_extidx_block, ent) == 8 &&
                   sizeof(struct cfs_extidx_block) <= CFS_PAYLOAD && CFS_KIND_EXTIDX == 19 && CFS_MAP_LEVELS == 6 &&
                   CFS_VERSION == 16,
               "cosmofs_data.cee's index block");

static uint64_t g_rng;

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static unsigned pick(unsigned n) { return (unsigned)(next() % n); }

static bool g_faults;
static unsigned g_injected;

static bool chance(unsigned n)
{
    if (g_faults && pick(n) == 0) {
        g_injected++;
        return true;
    }
    return false;
}

/* ---- the allocator ---- */

static long g_live;

void *kmalloc(size_t size, unsigned flags)
{
    if (size == 0 || chance(400))
        return NULL;
    void *p = malloc(size);
    EXPECT(p != NULL);
    memset(p, (flags & KMEM_ZERO) ? 0 : 0xA5, size);
    g_live++;
    return p;
}

void *kzalloc(size_t size) { return kmalloc(size, KMEM_ZERO); }

void *krealloc(void *ptr, size_t new_size, unsigned flags)
{
    EXPECT(ptr != NULL && flags == 0);
    if (chance(400))
        return NULL;
    void *p = realloc(ptr, new_size);
    EXPECT(p != NULL);
    return p;
}

void kfree(void *p)
{
    if (p != NULL)
        g_live--;
    free(p);
}

/* ---- metadata blocks and the buffer cache ---- */

#define META_FIRST 1000ull
#define DATA_FIRST (1ull << 24)

struct mblock {
    bool live;       /* handed out and not released */
    bool seen;       /* this file's walk reached it */
    unsigned refs;
    uint8_t *data;
};

static struct mblock *g_meta;
static uint64_t g_nmeta, g_meta_cap;
static uint64_t g_meta_live;
static int g_bufs;
static struct cfs g_fs;
static struct cfs_memstate g_mem[1];

static bool is_meta(uint64_t no) { return no >= META_FIRST && no < DATA_FIRST; }

static struct mblock *mblock(uint64_t no)
{
    EXPECT(is_meta(no) && no - META_FIRST < g_nmeta);
    return &g_meta[no - META_FIRST];
}

static uint64_t meta_new(uint32_t kind)
{
    if (g_nmeta == g_meta_cap) {
        g_meta_cap = g_meta_cap ? g_meta_cap * 2 : 1024;
        g_meta = realloc(g_meta, g_meta_cap * sizeof(*g_meta));
        EXPECT(g_meta != NULL);
    }
    struct mblock *m = &g_meta[g_nmeta];
    memset(m, 0, sizeof(*m));
    m->live = true;
    m->data = aligned_alloc(16, CFS_BLOCK);
    EXPECT(m->data != NULL);
    memset(m->data, 0, CFS_BLOCK);
    struct cfs_mhdr *h = (struct cfs_mhdr *)m->data;
    h->kind = kind;
    h->generation = g_fs.gen;
    g_meta_live++;
    return META_FIRST + g_nmeta++;
}

static struct cfs_buf *hold(uint64_t no)
{
    struct mblock *m = mblock(no);
    struct cfs_buf *b = calloc(1, sizeof(*b));
    EXPECT(b != NULL);
    b->blkno = no;
    b->data = m->data;
    b->refs = 1;
    m->refs++;
    g_bufs++;
    return b;
}

struct cfs_mhdr *cfs_buf_hdr(struct cfs_buf *b) { return (struct cfs_mhdr *)b->data; }

int cfs_buf_get(struct cfs *fs, uint64_t blkno, uint32_t kind, struct cfs_buf **out)
{
    EXPECT(fs == &g_fs && kind != 0);
    if (!is_meta(blkno) || blkno - META_FIRST >= g_nmeta)
        return -EIO;
    if (chance(300))
        return pick(2) ? -EIO : -ENOMEM;
    struct mblock *m = mblock(blkno);
    EXPECT(m->live);   /* a block released is not read again */
    if (((struct cfs_mhdr *)m->data)->kind != kind)
        return -EIO;
    *out = hold(blkno);
    return 0;
}

void cfs_buf_put(struct cfs *fs, struct cfs_buf *b)
{
    EXPECT(fs == &g_fs && g_bufs > 0);
    struct mblock *m = mblock(b->blkno);
    EXPECT(m->refs > 0);
    m->refs--;
    g_bufs--;
    free(b);
}

/* A list's block changed where it is (CFS-36): this transaction's own, and still held. */
void cfs_buf_mark_dirty(struct cfs *fs, struct cfs_buf *b)
{
    EXPECT(fs == &g_fs && mblock(b->blkno)->refs > 0 && mblock(b->blkno)->live);
    EXPECT(cfs_buf_hdr(b)->generation == fs->gen);
}

static uint64_t *g_dead;   /* released since the last commit: their bytes go at the next */
static uint64_t g_ndead, g_dead_cap;

static void meta_release(uint64_t no)
{
    struct mblock *m = mblock(no);
    EXPECT(m->live);   /* released once */
    m->live = false;
    g_meta_live--;
    if (g_ndead == g_dead_cap) {
        g_dead_cap = g_dead_cap ? g_dead_cap * 2 : 1024;
        g_dead = realloc(g_dead, g_dead_cap * sizeof(*g_dead));
        EXPECT(g_dead != NULL);
    }
    g_dead[g_ndead++] = no;
}

int cfs_prep_meta(struct cfs *fs, struct cfs_prep *p, unsigned n)
{
    EXPECT(fs == &g_fs && n <= CFS_PREP_MAX);
    if (chance(120))
        return pick(2) ? -ENOSPC : -ENOMEM;
    p->n = n;
    p->used = 0;
    return 0;
}

void cfs_buf_cow_prep(struct cfs *fs, struct cfs_buf **bp, uint64_t *parent_slot, struct cfs_prep *p)
{
    EXPECT(fs == &g_fs);
    struct cfs_buf *b = *bp;
    EXPECT(*parent_slot == b->blkno);   /* the word given is the one that names the block */
    if (cfs_buf_hdr(b)->generation == fs->gen)
        return;
    EXPECT(p->used < p->n);
    p->used++;
    uint64_t no = meta_new(cfs_buf_hdr(b)->kind);
    memcpy(mblock(no)->data + CFS_MHDR_SIZE, b->data + CFS_MHDR_SIZE, CFS_PAYLOAD);
    meta_release(b->blkno);
    cfs_buf_put(fs, b);
    *bp = hold(no);
    *parent_slot = no;
}

struct cfs_buf *cfs_buf_new_prep(struct cfs *fs, uint32_t kind, struct cfs_prep *p)
{
    EXPECT(fs == &g_fs && p->used < p->n);
    p->used++;
    return hold(meta_new(kind));
}

void cfs_prep_release(struct cfs *fs, struct cfs_prep *p)
{
    EXPECT(fs == &g_fs && p->used <= p->n);
    p->n = p->used = 0;
}

int cfs_buf_new(struct cfs *fs, uint32_t kind, struct cfs_buf **out)
{
    EXPECT(fs == &g_fs);
    if (chance(100))
        return pick(2) ? -ENOSPC : -ENOMEM;
    *out = hold(meta_new(kind));
    return 0;
}

static unsigned g_raises;

int cfs_map_raise(struct cfs *fs)
{
    EXPECT(fs == &g_fs);
    if (!cfs_map_tree_possible(fs))
        return -EFBIG;
    if (fs->sb.version >= 16)
        return 0;
    if (chance(4))
        return -ENOSPC;
    fs->sb.version = 16;
    g_raises++;
    return 0;
}

void cfs_fail(struct cfs *fs, int rc)
{
    EXPECT(fs == &g_fs);
    if (fs->failed == 0)
        fs->failed = rc;
}

/* ---- data blocks: what an operation took and what it released ---- */

#define OPBLK 65536u   /* more than a truncate of everything releases */

static void hand_out(uint64_t b);

static uint64_t g_next_data;
static uint64_t g_freed[OPBLK], g_taken[OPBLK];
static unsigned g_nfreed, g_ntaken;

void cfs_free_block_deferred(struct cfs *fs, uint64_t blk)
{
    EXPECT(fs == &g_fs);
    if (is_meta(blk)) {
        meta_release(blk);
        return;
    }
    EXPECT(g_nfreed < OPBLK);
    g_freed[g_nfreed++] = blk;
}

int cfs_alloc_run(struct cfs *fs, enum cfs_alloc_class cls, uint64_t hint, uint32_t want, uint64_t *start,
                  uint64_t *got)
{
    EXPECT(fs == &g_fs);
    (void)cls;
    (void)hint;
    if (chance(60))
        return -ENOSPC;
    *start = g_next_data;
    *got = want;
    for (uint32_t i = 0; i < want; i++) {
        EXPECT(g_ntaken < OPBLK);
        g_taken[g_ntaken++] = g_next_data + i;
        hand_out(g_next_data + i);
    }
    g_next_data += want + 1;   /* a gap: what merges is what the test puts next to each other */
    return 0;
}

int cfs_data_write(struct cfs *fs, uint64_t blk, const void *buf)
{
    EXPECT(fs == &g_fs && buf != NULL && !is_meta(blk));
    return chance(80) ? -EIO : 0;
}

int cfs_csum_put(struct cfs *fs, struct cfs_inode *in, uint64_t lblk, uint32_t crc)
{
    EXPECT(fs == &g_fs);
    (void)in;
    (void)lblk;
    (void)crc;
    return chance(80) ? -ENOSPC : 0;
}

int cfs_csum_get(struct cfs *fs, struct cfs_inode *in, uint64_t lblk, uint32_t *crc)
{
    EXPECT(fs == &g_fs);
    (void)in;
    (void)lblk;
    (void)crc;
    return -ENOENT;
}

int cfs_aead_put(struct cfs *fs, struct cfs_inode *in, uint64_t lblk, const struct cfs_csum_aead *e)
{
    (void)fs;
    (void)in;
    (void)lblk;
    (void)e;
    EXPECT(false);
    return -EIO;
}

int cfs_aead_get(struct cfs *fs, struct cfs_inode *in, uint64_t lblk, struct cfs_csum_aead *e)
{
    (void)fs;
    (void)in;
    (void)lblk;
    (void)e;
    EXPECT(false);
    return -EIO;
}

int cfs_record_read(struct cfs *fs, struct cfs_inode *in, const struct cfs_extent *e, uint8_t *out)
{
    EXPECT(fs == &g_fs);
    (void)in;
    if (chance(20))
        return -EIO;
    memset(out, 0x42, (size_t)cfs_ext_count(e) * CFS_BLOCK);
    return 0;
}

/* The kept blocks of cosmofs_buf.cee, which a file's data never asks for. */
bool cfs_raw_get(struct cfs *fs, uint64_t blkno, void *buf) { return (void)fs, (void)blkno, (void)buf, false; }
void cfs_raw_keep(struct cfs *fs, uint64_t blkno, const void *buf) { (void)fs, (void)blkno, (void)buf; EXPECT(false); }

int cfs_data_read_verified(struct cfs *fs, struct cfs_inode *in, uint64_t lblk, uint64_t dva, void *buf)
{
    (void)fs;
    (void)in;
    (void)lblk;
    (void)dva;
    (void)buf;
    EXPECT(false);
    return -EIO;
}

int cfs_inode_write(struct cfs *fs, uint64_t ino, const struct cfs_inode *in)
{
    (void)fs;
    (void)ino;
    (void)in;
    EXPECT(false);
    return -EIO;
}

void cfs_csum_free(struct cfs *fs, struct cfs_inode *in)
{
    EXPECT(fs == &g_fs);
    in->csum_root = 0;
}

void cfs_file_key(const struct cfs *fs, uint64_t ino, uint8_t *out)
{
    (void)fs;
    (void)ino;
    (void)out;
    EXPECT(false);
}

void cfs_block_nonce(uint8_t *nonce)
{
    (void)nonce;
    EXPECT(false);
}

void chacha20_seal(const uint8_t *key, const uint8_t *nonce, const void *aad, size_t aad_len, void *data, size_t len,
                   uint8_t *tag)
{
    (void)key;
    (void)nonce;
    (void)aad;
    (void)aad_len;
    (void)data;
    (void)len;
    (void)tag;
    EXPECT(false);
}

size_t lz4_compress(const void *src, size_t slen, void *dst, size_t dcap, void *work)
{
    (void)src;
    (void)slen;
    (void)dst;
    (void)dcap;
    (void)work;
    EXPECT(false);
    return 0;
}

/* ---- the model: each logical block's pool block, or the record it is in ---- */

#define SPACE 24000u

struct rec {
    uint64_t start;
    uint32_t word;    /* the run's count word */
    uint32_t lblk;
};

static uint64_t m_blk[SPACE];     /* a plain block's pool block, or 0 */
static uint32_t m_rec[SPACE];     /* the record it is in, + 1, or 0 */
static struct rec *g_rec;
static unsigned g_nrec, g_rec_cap;
static struct cfs_inode g_in;

#define DATA_MAX (1u << 24)   /* data blocks a round may take */

static uint8_t g_gap[DATA_MAX / 8];   /* every data block the test has handed out */

static void hand_out(uint64_t b)
{
    uint64_t i = b - DATA_FIRST;
    EXPECT(i < DATA_MAX);
    g_gap[i / 8] |= (uint8_t)(1u << (i % 8));
}

static uint64_t fresh(unsigned n)
{
    uint64_t b = g_next_data;
    g_next_data += n + 1;
    for (unsigned k = 0; k < n; k++)
        hand_out(b + k);
    return b;
}

/* The block after `prev` on the disk, when nothing was put there yet: the one that makes two runs one. */
static uint64_t beside(uint64_t prev)
{
    uint64_t b = prev + 1, i = b - DATA_FIRST;
    if (i >= DATA_MAX || b >= g_next_data || (g_gap[i / 8] & (1u << (i % 8))) != 0)
        return 0;
    hand_out(b);
    return b;
}

static int by_value(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* What the code released is exactly `want`, each block once. */
static void expect_freed(uint64_t *want, unsigned n)
{
    EXPECT(g_nfreed == n);
    if (g_nfreed != n)
        return;
    qsort(want, n, sizeof(*want), by_value);
    qsort(g_freed, n, sizeof(g_freed[0]), by_value);
    for (unsigned i = 0; i < n; i++) {
        EXPECT(want[i] == g_freed[i]);
        EXPECT(i == 0 || want[i] != want[i - 1]);
    }
}

/* The blocks the range [lblk, lblk + count) holds now, into `out`: each plain block, and every block of each record
 * that lies in it. `*straddle` when a record reaches out of the range. */
static unsigned range_blocks(uint32_t lblk, uint32_t count, uint64_t *out, bool *straddle)
{
    unsigned n = 0;
    *straddle = false;
    for (uint32_t l = lblk; l < lblk + count; l++) {
        if (m_blk[l] != 0)
            out[n++] = m_blk[l];
        if (m_rec[l] != 0) {
            const struct rec *r = &g_rec[m_rec[l] - 1];
            uint32_t rc = r->word & CFS_EXT_COUNT_MASK;
            if (r->lblk < lblk || r->lblk + rc > lblk + count)
                *straddle = true;
            if (l == r->lblk || l == lblk)
                for (uint32_t k = 0; k <= ((r->word >> CFS_EXT_PSIZE_SHIFT) & CFS_EXT_PSIZE_MASK); k++)
                    out[n++] = r->start + k;
        }
    }
    return n;
}

static void range_clear(uint32_t lblk, uint32_t count)
{
    for (uint32_t l = lblk; l < lblk + count; l++) {
        m_blk[l] = 0;
        m_rec[l] = 0;
    }
}

/* ---- this file's reader of the map ---- */

struct walk {
    unsigned runs, leaves, index, depth;
    uint64_t blocks;      /* metadata blocks reached */
    uint64_t next_lblk;   /* where the run before ended */
    bool bad;
};

static void walk_run(struct walk *w, const struct cfs_extent *e, uint64_t lo, uint64_t hi)
{
    uint32_t count = cfs_ext_count(e);
    if (count == 0 || e->lblk < lo || (uint64_t)e->lblk + count > hi || e->lblk < w->next_lblk ||
        (uint64_t)e->lblk + count > SPACE) {
        w->bad = true;
        return;
    }
    w->next_lblk = (uint64_t)e->lblk + count;
    w->runs++;
    if (cfs_ext_compressed(e)) {
        const struct rec *r = m_rec[e->lblk] ? &g_rec[m_rec[e->lblk] - 1] : NULL;
        if (r == NULL || r->lblk != e->lblk || r->word != e->count || r->start != e->start)
            w->bad = true;
        for (uint32_t k = 0; k < count && !w->bad; k++)
            if (m_rec[e->lblk + k] != m_rec[e->lblk])
                w->bad = true;
        return;
    }
    for (uint32_t k = 0; k < count; k++)
        if (m_blk[e->lblk + k] != e->start + k || m_rec[e->lblk + k] != 0)
            w->bad = true;
}

static struct mblock *walk_block(struct walk *w, uint64_t no, uint32_t kind)
{
    if (!is_meta(no) || no - META_FIRST >= g_nmeta) {
        w->bad = true;
        return NULL;
    }
    struct mblock *m = mblock(no);
    if (!m->live || m->seen || ((struct cfs_mhdr *)m->data)->kind != kind) {
        w->bad = true;
        return NULL;
    }
    m->seen = true;
    w->blocks++;
    return m;
}

static void walk_leaf(struct walk *w, uint64_t no, uint64_t lo, uint64_t hi, bool chained, uint64_t *nextp)
{
    struct mblock *m = walk_block(w, no, CFS_KIND_EXTENTS);
    if (m == NULL)
        return;
    const struct cfs_extent_block *eb = (const struct cfs_extent_block *)(m->data + CFS_MHDR_SIZE);
    unsigned n = 0;
    while (n < CFS_EXTENTS_PER_BLOCK && cfs_ext_count(&eb->ext[n]) != 0) {
        walk_run(w, &eb->ext[n], lo, hi);
        n++;
    }
    for (unsigned k = n; k < CFS_EXTENTS_PER_BLOCK; k++)
        if (eb->ext[k].start != 0 || eb->ext[k].count != 0 || eb->ext[k].lblk != 0)
            w->bad = true;   /* nothing after the last run */
    w->leaves++;
    if (chained) {
        *nextp = eb->next;
    } else if (n == 0 || eb->next != 0) {
        w->bad = true;   /* a tree's leaf holds a run and has no chain */
    }
}

static void walk_index(struct walk *w, uint64_t no, uint32_t level, uint64_t lo, uint64_t hi)
{
    struct mblock *m = walk_block(w, no, CFS_KIND_EXTIDX);
    if (m == NULL)
        return;
    struct cfs_extidx_block ib;
    memcpy(&ib, m->data + CFS_MHDR_SIZE, sizeof(ib));
    if (ib.level != level || ib.pad != 0) {
        w->bad = true;
        return;
    }
    unsigned n = 0;
    while (n < CFS_EXTENTS_PER_BLOCK && ib.ent[n].child != 0)
        n++;
    for (unsigned k = n; k < CFS_EXTENTS_PER_BLOCK; k++)
        if (ib.ent[k].child != 0 || ib.ent[k].lblk != 0 || ib.ent[k].pad != 0)
            w->bad = true;
    if (n == 0) {
        w->bad = true;
        return;
    }
    w->index++;
    for (unsigned i = 0; i < n && !w->bad; i++) {
        /* The first child has the block's span from its start: its entry's lblk is not used. */
        uint64_t clo = i == 0 ? lo : ib.ent[i].lblk, chi = i + 1 < n ? ib.ent[i + 1].lblk : hi;
        if (clo % CFS_RECORD_BLOCKS != 0 || clo >= chi || chi > hi || ib.ent[i].pad != 0) {
            w->bad = true;
            return;
        }
        if (level > 1)
            walk_index(w, ib.ent[i].child, level - 1, clo, chi);
        else
            walk_leaf(w, ib.ent[i].child, clo, chi, false, NULL);
    }
}

/* The whole map: sound, every run the model's, every mapped block of the model in a run, and the metadata blocks the
 * code holds exactly the ones reached. */
static unsigned g_ends_tree;   /* the trees whose map's end verify() has checked */

static void verify(void)
{
    struct walk w;
    memset(&w, 0, sizeof(w));
    for (uint64_t i = 0; i < g_nmeta; i++)
        g_meta[i].seen = false;
    bool tree = cfs_map_is_tree(&g_fs, &g_in);
    if (tree) {
        struct mblock *root = is_meta(g_in.indirect) && g_in.indirect - META_FIRST < g_nmeta ? mblock(g_in.indirect)
                                                                                           : NULL;
        if (root == NULL) {
            w.bad = true;
        } else {
            uint32_t level;
            memcpy(&level, root->data + CFS_MHDR_SIZE, sizeof(level));
            if (level == 0 || level > CFS_MAP_LEVELS)
                w.bad = true;
            else
                walk_index(&w, g_in.indirect, level, 0, 0x100000000ull);
            w.depth = level;
        }
        for (unsigned i = 0; i < CFS_DIRECT; i++)
            if (g_in.direct[i].start != 0 || g_in.direct[i].count != 0 || g_in.direct[i].lblk != 0)
                w.bad = true;
    } else {
        unsigned i = 0;
        while (i < CFS_DIRECT && cfs_ext_count(&g_in.direct[i]) != 0)
            walk_run(&w, &g_in.direct[i++], 0, SPACE);
        if (i < CFS_DIRECT && g_in.indirect != 0)
            w.bad = true;   /* a list fills the direct runs first */
        uint64_t at = g_in.indirect;
        while (at != 0 && !w.bad)
            walk_leaf(&w, at, 0, SPACE, true, &at);
        if (w.runs > cfs_max_extents(&g_fs))
            w.bad = true;
    }
    EXPECT(!w.bad);
    EXPECT(w.blocks == g_meta_live);   /* no block of the map leaked, none released that the map names */
    /* Every block the model maps is under a run: the runs covered only the model's blocks, so counting is enough. */
    uint64_t mapped = 0, covered = 0;
    for (uint32_t l = 0; l < SPACE; l++)
        mapped += m_blk[l] != 0 || m_rec[l] != 0;
    for (uint64_t i = 0; i < g_nmeta && !w.bad; i++) {
        struct mblock *m = &g_meta[i];
        if (!m->seen || ((struct cfs_mhdr *)m->data)->kind != CFS_KIND_EXTENTS)
            continue;
        const struct cfs_extent_block *eb = (const struct cfs_extent_block *)(m->data + CFS_MHDR_SIZE);
        for (unsigned k = 0; k < CFS_EXTENTS_PER_BLOCK && cfs_ext_count(&eb->ext[k]) != 0; k++)
            covered += cfs_ext_count(&eb->ext[k]);
    }
    if (!tree)
        for (unsigned i = 0; i < CFS_DIRECT; i++)
            covered += cfs_ext_count(&g_in.direct[i]);
    EXPECT(mapped == covered);
    unsigned counted = 0;
    bool was = g_faults;
    g_faults = false;
    EXPECT(cfs_extents_count(&g_fs, &g_in, &counted) == 0 && counted == w.runs);
    /* Where the map ends, which a cut in steps counts from (CF36): after the last block the model maps. */
    uint64_t last = 0, end = UINT64_MAX;
    for (uint32_t l = 0; l < SPACE; l++)
        if (m_blk[l] != 0 || m_rec[l] != 0)
            last = (uint64_t)l + 1;
    EXPECT(cfs_map_end(&g_fs, &g_in, &end) == 0 && end == last);
    g_ends_tree += last != 0 && tree;
    g_faults = was;
}

/* ---- the operations ---- */

static struct {
    unsigned ops, failed, made_tree, deepest, splits_seen, emptied;
    uint64_t most_runs;
} g_stat;

/* A logical block the code is asked about: where the model says it is. */
static void ask(uint32_t lblk)
{
    bool was = g_faults;
    g_faults = false;
    uint64_t pblk = 0;
    struct cfs_extent e;
    memset(&e, 0, sizeof(e));
    int rc = cfs_map(&g_fs, &g_in, lblk, &pblk);
    int erc = cfs_map_ext(&g_fs, &g_in, lblk, &e);
    if (m_rec[lblk] != 0) {
        const struct rec *r = &g_rec[m_rec[lblk] - 1];
        /* cfs_map says -1 of a record, but 0 of one in an inode's direct runs when there is no chain: it looks
         * there only for a plain block, as the C did. Nothing asks it about a file's record. */
        EXPECT(rc == -1 || (rc == 0 && g_in.indirect == 0));
        EXPECT(erc == 1 && e.start == r->start && e.count == r->word && e.lblk == r->lblk);
    } else if (m_blk[lblk] != 0) {
        EXPECT(rc == 1 && pblk == m_blk[lblk]);
        EXPECT(erc == 1 && !cfs_ext_compressed(&e) && e.lblk <= lblk && lblk - e.lblk < e.count &&
               e.start + (lblk - e.lblk) == m_blk[lblk]);
    } else {
        EXPECT(rc == 0 && erc == 0);
    }
    g_faults = was;
}

static void begin_op(void)
{
    g_nfreed = 0;
    g_ntaken = 0;
    g_injected = 0;
}

/* After a change that failed: nothing released, the model as it was. */
static void refused(int rc, int allowed)
{
    EXPECT(rc != 0);
    EXPECT(g_injected != 0 || rc == allowed);
    EXPECT(g_nfreed == 0);
    g_stat.failed++;
}

static void op_block(uint32_t lblk)
{
    /* Next to the block before it now and then, so that runs merge as a file written in order does. */
    uint64_t pblk = lblk > 0 && m_blk[lblk - 1] != 0 && pick(3) == 0 ? beside(m_blk[lblk - 1]) : 0;
    if (pblk == 0)
        pblk = fresh(1);
    uint64_t old = 0xDEAD;
    bool want_old = pick(3) != 0;
    bool in_record = m_rec[lblk] != 0;
    begin_op();
    int rc = cfs_set_block(&g_fs, &g_in, lblk, pblk, want_old ? &old : NULL);
    if (rc != 0) {
        refused(rc, in_record ? -EIO : -EFBIG);
        return;
    }
    EXPECT(!in_record);   /* one block of a record is not replaced: -EIO */
    uint64_t was = m_blk[lblk];
    if (want_old) {
        EXPECT(old == was && g_nfreed == 0);
    } else {
        expect_freed(&was, was != 0 ? 1 : 0);
    }
    m_blk[lblk] = pblk;
}

static void op_extent(uint32_t lblk, bool record)
{
    uint32_t at = lblk / CFS_RECORD_BLOCKS * CFS_RECORD_BLOCKS;
    uint32_t count = record ? 2 + pick(CFS_RECORD_BLOCKS - 1) : CFS_RECORD_BLOCKS;
    uint32_t psize = record ? 1 + pick(count - 1) : count;
    struct cfs_extent ne = { .start = fresh(psize), .lblk = at,
                             .count = record ? cfs_ext_pack(CFS_COMPRESS_LZ4, psize, count) : count };
    static uint64_t want[OPBLK];
    bool straddle;
    unsigned n = range_blocks(at, count, want, &straddle);
    begin_op();
    int rc = cfs_set_extent(&g_fs, &g_in, &ne, NULL);
    if (rc != 0) {
        refused(rc, straddle ? -EIO : -EFBIG);
        return;
    }
    EXPECT(!straddle);
    expect_freed(want, n);
    range_clear(at, count);
    if (record) {
        if (g_nrec == g_rec_cap) {
            g_rec_cap = g_rec_cap ? g_rec_cap * 2 : 256;
            g_rec = realloc(g_rec, g_rec_cap * sizeof(*g_rec));
            EXPECT(g_rec != NULL);
        }
        g_rec[g_nrec] = (struct rec){ .start = ne.start, .word = ne.count, .lblk = at };
        g_nrec++;
        for (uint32_t k = 0; k < count; k++)
            m_rec[at + k] = g_nrec;
    } else {
        for (uint32_t k = 0; k < count; k++)
            m_blk[at + k] = ne.start + k;
    }
}

/* In what an operation took or released, both sorted first (op_truncate). */
static bool was_taken(uint64_t b) { return bsearch(&b, g_taken, g_ntaken, sizeof(b), by_value) != NULL; }

static bool was_freed(uint64_t b) { return bsearch(&b, g_freed, g_nfreed, sizeof(b), by_value) != NULL; }

/* The model after a truncate, from what the map holds now: below `keep` every block as it was, but for a record cut by
 * `keep`, whose blocks below it are new plain ones; from `keep` on nothing when it succeeded, and when it failed each
 * block either as it was or gone and released. */
static void op_truncate(uint32_t keep)
{
    static uint64_t was_blk[SPACE];
    static uint32_t was_rec[SPACE];
    memcpy(was_blk, m_blk, sizeof(m_blk));
    memcpy(was_rec, m_rec, sizeof(m_rec));
    begin_op();
    int rc = cfs_truncate_blocks(&g_fs, &g_in, keep);
    if (g_fs.failed != 0)
        return;   /* a record's survivors could not be written again: the transaction is abandoned */
    if (rc != 0) {
        EXPECT(g_injected != 0);
        g_stat.failed++;
    }
    bool was = g_faults;
    g_faults = false;
    qsort(g_taken, g_ntaken, sizeof(g_taken[0]), by_value);
    qsort(g_freed, g_nfreed, sizeof(g_freed[0]), by_value);
    for (unsigned i = 1; i < g_nfreed; i++)
        EXPECT(g_freed[i] != g_freed[i - 1]);   /* each block once */
    unsigned released = 0;
    for (uint32_t l = 0; l < SPACE; l++) {
        uint64_t pblk = 0;
        struct cfs_extent e;
        memset(&e, 0, sizeof(e));
        int mrc = cfs_map_ext(&g_fs, &g_in, l, &e);   /* 1, or 0 for a hole; -1 below for a record's block */
        if (mrc == 1 && cfs_ext_compressed(&e))
            mrc = -1;
        else if (mrc == 1)
            pblk = e.start + (l - e.lblk);
        const struct rec *r = was_rec[l] ? &g_rec[was_rec[l] - 1] : NULL;
        bool cut = r != NULL && r->lblk < keep && r->lblk + (r->word & CFS_EXT_COUNT_MASK) > keep;
        if (was_blk[l] == 0 && r == NULL) {
            EXPECT(mrc == 0);   /* a hole stays one */
            continue;
        }
        if (mrc == 0) {
            /* Gone: past the end, or what a cut record had there. */
            EXPECT(l >= keep || (rc != 0 && cut));
            if (was_blk[l] != 0) {
                EXPECT(was_freed(was_blk[l]));
                released++;
            }
            if (r != NULL && (l == r->lblk || l == 0 || was_rec[l - 1] != was_rec[l])) {
                for (uint32_t k = 0; k <= ((r->word >> CFS_EXT_PSIZE_SHIFT) & CFS_EXT_PSIZE_MASK); k++)
                    EXPECT(was_freed(r->start + k));
                released += ((r->word >> CFS_EXT_PSIZE_SHIFT) & CFS_EXT_PSIZE_MASK) + 1;
            }
            m_blk[l] = 0;
            m_rec[l] = 0;
        } else if (mrc == 1 && r != NULL) {
            /* A cut record's block, written again as a plain one. */
            EXPECT(cut && l < keep && was_taken(pblk));
            if (l == r->lblk) {
                for (uint32_t k = 0; k <= ((r->word >> CFS_EXT_PSIZE_SHIFT) & CFS_EXT_PSIZE_MASK); k++)
                    EXPECT(was_freed(r->start + k));
                released += ((r->word >> CFS_EXT_PSIZE_SHIFT) & CFS_EXT_PSIZE_MASK) + 1;
            }
            m_blk[l] = pblk;
            m_rec[l] = 0;
        } else if (mrc == 1) {
            EXPECT(pblk == was_blk[l]);
            EXPECT(rc != 0 || l < keep);
        } else {
            EXPECT(mrc == -1 && r != NULL && e.start == r->start && e.count == r->word);
            EXPECT(rc != 0 || r->lblk + (r->word & CFS_EXT_COUNT_MASK) <= keep);
        }
    }
    /* Nothing released but what went: blocks a failed rewrite took and gave back aside. */
    unsigned undone = 0;
    for (unsigned i = 0; i < g_nfreed; i++)
        undone += was_taken(g_freed[i]);
    EXPECT(g_nfreed == released + undone);
    g_faults = was;
    if (rc == 0 && keep == 0) {
        EXPECT(g_in.indirect == 0 && g_meta_live == 0);
        g_stat.emptied++;
    }
}

static void commit(void)
{
    g_fs.gen++;
    for (uint64_t i = 0; i < g_ndead; i++) {
        struct mblock *m = mblock(g_dead[i]);
        EXPECT(!m->live && m->refs == 0);
        free(m->data);
        m->data = NULL;
    }
    g_ndead = 0;
}

static void reset(unsigned max_runs, unsigned fanout, bool no_tree, unsigned version)
{
    for (uint64_t i = 0; i < g_nmeta; i++)
        free(g_meta[i].data);
    g_nmeta = 0;
    g_meta_live = 0;
    g_ndead = 0;
    memset(g_gap, 0, sizeof(g_gap));
    memset(&g_fs, 0, sizeof(g_fs));
    memset(g_mem, 0, sizeof(g_mem));
    memset(&g_in, 0, sizeof(g_in));
    memset(m_blk, 0, sizeof(m_blk));
    memset(m_rec, 0, sizeof(m_rec));
    g_nrec = 0;
    g_next_data = DATA_FIRST;
    g_mem[0].nblocks = 1ull << 40;
    g_mem[0].first_usable = 2;
    g_fs.mem = g_mem;
    g_fs.nmembers = 1;
    g_fs.gen = 10;
    g_fs.sb.version = version;
    g_fs.test_max_extents = max_runs;
    g_fs.test_map_fanout = fanout;
    g_fs.test_no_tree = no_tree;
    g_in.ino = 5;
    g_in.csum_algo = CFS_CSUM_CRC32C;
}

static uint32_t some_lblk(unsigned spread)
{
    /* Mostly in a part of the space, so that blocks are written over and runs cut; now and then anywhere. */
    return pick(8) == 0 ? pick(SPACE - CFS_RECORD_BLOCKS) : pick(spread);
}

static void round_(unsigned ops, unsigned max_runs, unsigned fanout, bool no_tree, unsigned version, bool faults,
                   unsigned spread)
{
    reset(max_runs, fanout, no_tree, version);
    g_faults = faults;
    bool tree = false;
    for (unsigned k = 0; k < ops && g_fs.failed == 0; k++) {
        tree = tree || cfs_map_is_tree(&g_fs, &g_in);
        uint32_t version_was = g_fs.sb.version;
        unsigned w = pick(100);
        uint32_t lblk = some_lblk(spread);
        g_stat.ops++;
        if (pick(700) == 0) {
            unsigned kw = pick(40);
            op_truncate(kw == 0 ? 0 : kw < 8 ? lblk : spread - pick(spread / 8 + 1));
        } else if (w < 72) {
            op_block(lblk);
        } else if (w < 82) {
            op_extent(lblk, false);
        } else if (w < 92) {
            op_extent(lblk, true);
        } else {
            ask(lblk);
        }
        if (g_fs.failed != 0)
            break;
        EXPECT(g_bufs == 0 && g_live == 0);
        /* The pool is raised by the change that leaves a tree, and by no change that fails on the way to one. */
        EXPECT(g_fs.sb.version == version_was || cfs_map_is_tree(&g_fs, &g_in));
        ask(lblk);
        ask(lblk > 0 ? lblk - 1 : lblk + 1);
        if (pick(8) == 0)
            commit();
        if (pick(1500) == 0 || (g_injected != 0 && pick(6) == 0)) {
            verify();
            if (cfs_map_is_tree(&g_fs, &g_in)) {
                uint32_t level;
                memcpy(&level, mblock(g_in.indirect)->data + CFS_MHDR_SIZE, sizeof(level));
                if (level > g_stat.deepest)
                    g_stat.deepest = level;
            }
        }
        if (harness_failures != 0)
            return;   /* the first thing wrong is the one worth reading */
    }
    g_stat.made_tree += tree;
    if (g_fs.failed == 0) {
        verify();
        /* And the file deleted: every block of the map goes. */
        g_faults = false;
        op_truncate(0);
        EXPECT(g_in.indirect == 0 && g_meta_live == 0 && g_bufs == 0 && g_live == 0);
    }
    g_faults = false;
}

/* A tree of four levels and more, from a list of 40 runs: leaves of 32, index blocks of 4. */
static void test_deep(void)
{
    g_rng = 0x16A9C0FFEE2026ull;
    memset(&g_stat, 0, sizeof(g_stat));
    for (unsigned r = 0; r < 6 && harness_failures == 0; r++)
        round_(20000, 40, 32, false, 15, false, 2000 + 4000 * r);
    printf("  %u ops, %u maps made trees, deepest %u levels, %u emptied part way\n", g_stat.ops, g_stat.made_tree,
           g_stat.deepest, g_stat.emptied);
    EXPECT(g_stat.made_tree == 6 && g_stat.deepest >= 4 && g_raises >= 1);
    EXPECT(g_ends_tree >= 6);   /* the end of a tree's map was checked, in every round at least */
}

/* The same with what can fail failing: reads, the set-aside, new blocks, the raise, kmalloc. */
static void test_faults(void)
{
    g_rng = 0xFA17ED2026ull;
    memset(&g_stat, 0, sizeof(g_stat));
    for (unsigned r = 0; r < 10 && harness_failures == 0; r++)
        round_(10000, 40, 32, false, 11 + r % 6, true, 1500 + 2500 * r);
    printf("  %u ops, %u refused or failed, %u maps made trees, deepest %u levels\n", g_stat.ops, g_stat.failed,
           g_stat.made_tree, g_stat.deepest);
    EXPECT(g_stat.failed > 1000 && g_stat.made_tree >= 8 && g_stat.deepest >= 3);
}

/* The format's own sizes: a list of 4096 runs, leaves of 253. */
static void test_full_size(void)
{
    g_rng = 0xF011517E2026ull;
    memset(&g_stat, 0, sizeof(g_stat));
    round_(50000, 0, 0, false, 15, false, SPACE - CFS_RECORD_BLOCKS);
    printf("  %u ops, %u maps made trees, deepest %u levels\n", g_stat.ops, g_stat.made_tree, g_stat.deepest);
    EXPECT(g_stat.made_tree == 1 && g_stat.deepest == 1);
}

/* A pool that cannot hold a tree keeps the bound: the change that would pass it is refused -EFBIG, the map as it
 * was. One below version 11, one encrypted below 14 (cfs_map_tree_possible), and the seam that stands for either. */
static void test_no_tree(void)
{
    static const struct {
        unsigned version;
        uint64_t key_root;
        bool seam;
    } pools[] = { { 10, 0, false }, { 13, 77, false }, { 15, 0, true }, { 16, 0, true } };
    for (unsigned p = 0; p < sizeof(pools) / sizeof(pools[0]) && harness_failures == 0; p++) {
        g_rng = 0xB0D2026ull + p;
        reset(40, 32, pools[p].seam, pools[p].version);
        g_fs.sb.key_root = pools[p].key_root;
        EXPECT(!cfs_map_tree_possible(&g_fs));
        unsigned refusals = 0;
        for (unsigned k = 0; k < 4000; k++) {
            uint32_t lblk = pick(4000);
            if (m_rec[lblk] != 0 || m_blk[lblk] != 0)
                continue;
            uint64_t pblk = fresh(1);
            begin_op();
            int rc = cfs_set_block(&g_fs, &g_in, lblk, pblk, NULL);
            if (rc == 0) {
                m_blk[lblk] = pblk;
            } else {
                EXPECT(rc == -EFBIG && g_nfreed == 0);
                refusals++;
            }
        }
        verify();
        unsigned runs = 0;
        EXPECT(cfs_extents_count(&g_fs, &g_in, &runs) == 0 && runs == 40);
        EXPECT(refusals > 1000 && !cfs_map_is_tree(&g_fs, &g_in) && g_fs.sb.version == pools[p].version);
    }
}

/* What the walk must refuse: a tree whose blocks are not what the format says, each damaged one way. */
static void test_damage(void)
{
    static const char *const names[] = { "level", "below its span", "order", "unaligned", "child kind", "empty leaf",
                                         "run out of span", "runs out of order", "root kind", "leaf with a chain",
                                         "level's reserved word", "entry's reserved word", "wild child" };
    for (unsigned d = 0; d < sizeof(names) / sizeof(names[0]); d++) {
        g_rng = 0xDA11A6E2026ull;
        reset(40, 32, false, 15);
        for (unsigned k = 0; k < 3000; k++) {
            uint32_t lblk = pick(6000);
            if (m_blk[lblk] != 0)
                continue;
            uint64_t pblk = fresh(1);
            begin_op();
            if (cfs_set_block(&g_fs, &g_in, lblk, pblk, NULL) == 0)
                m_blk[lblk] = pblk;
        }
        verify();
        EXPECT(cfs_map_is_tree(&g_fs, &g_in));
        /* The root, the index block its second entry names when there is one, and that block's first leaf. */
        struct cfs_extidx_block *root = (struct cfs_extidx_block *)(mblock(g_in.indirect)->data + CFS_MHDR_SIZE);
        EXPECT(root->level >= 2 && root->ent[1].child != 0);
        struct cfs_extidx_block *mid = (struct cfs_extidx_block *)(mblock(root->ent[1].child)->data + CFS_MHDR_SIZE);
        struct cfs_extidx_block *low = mid;
        while (low->level > 1)
            low = (struct cfs_extidx_block *)(mblock(low->ent[0].child)->data + CFS_MHDR_SIZE);
        struct mblock *leafm = mblock(low->ent[0].child);
        struct cfs_extent_block *leaf = (struct cfs_extent_block *)(leafm->data + CFS_MHDR_SIZE);
        uint32_t inside = leaf->ext[0].lblk;   /* a block the damaged path leads to */
        uint64_t pblk = 0;
        EXPECT(cfs_map(&g_fs, &g_in, inside, &pblk) == 1);
        switch (d) {
        case 0: mid->level++; break;
        case 1:   /* a second entry at its block's span's start */
            EXPECT(mid->ent[1].child != 0);
            mid->ent[1].lblk = root->ent[1].lblk;
            break;
        case 2: root->ent[1].lblk = root->ent[0].lblk; break;
        case 3: root->ent[1].lblk += 1; inside = root->ent[1].lblk + 16; break;
        case 4: ((struct cfs_mhdr *)leafm->data)->kind = CFS_KIND_EXTIDX; break;
        case 5: memset(leaf, 0, sizeof(*leaf)); break;
        case 6: leaf->ext[0].lblk = 0; break;
        case 7: leaf->ext[1].lblk = leaf->ext[0].lblk; break;
        case 8: ((struct cfs_mhdr *)mblock(g_in.indirect)->data)->kind = CFS_KIND_EXTENTS; break;
        /* What the check calls damage, a lookup refuses too. */
        case 9: leaf->next = low->ent[0].child; break;
        case 10: mid->pad = 1; break;
        case 11: mid->ent[0].pad = 1; break;
        default: low->ent[0].child = CFS_DVA(9, 9); break;
        }
        struct cfs_extent e;
        unsigned runs = 0;
        uint64_t old = 0;
        begin_op();
        bool refused_all = cfs_map(&g_fs, &g_in, inside, &pblk) == -EIO &&
                           cfs_map_ext(&g_fs, &g_in, inside, &e) == -EIO &&
                           cfs_set_block(&g_fs, &g_in, inside, fresh(1), &old) == -EIO &&
                           cfs_extents_count(&g_fs, &g_in, &runs) == -EIO && g_nfreed == 0;
        if (!refused_all)
            printf("  damage '%s' was not refused\n", names[d]);
        EXPECT(refused_all);
        EXPECT(g_bufs == 0 && g_live == 0);
    }
}

/* An index block's first entry's `lblk` is not used: the first child has the block's span from its start (the entries
 * before it may have been taken out). The same tree with every first entry given another value answers every question
 * as before, and takes changes below what the entries say. */
static void test_first_entry(void)
{
    g_rng = 0xF1257E2026ull;
    reset(40, 32, false, 15);
    for (unsigned k = 0; k < 3000; k++) {
        uint32_t lblk = 16 + pick(6000);
        if (m_blk[lblk] != 0)
            continue;
        uint64_t pblk = fresh(1);
        begin_op();
        if (cfs_set_block(&g_fs, &g_in, lblk, pblk, NULL) == 0)
            m_blk[lblk] = pblk;
    }
    verify();
    EXPECT(cfs_map_is_tree(&g_fs, &g_in));
    unsigned raised = 0;
    for (uint64_t i = 0; i < g_nmeta; i++) {
        struct mblock *m = &g_meta[i];
        if (!m->live || ((struct cfs_mhdr *)m->data)->kind != CFS_KIND_EXTIDX)
            continue;
        struct cfs_extidx_block *ib = (struct cfs_extidx_block *)(m->data + CFS_MHDR_SIZE);
        ib->ent[0].lblk = raised % 3 == 0 ? 0xFFFFFFF8u : raised % 3 == 1 ? ib->ent[0].lblk + 13 : 0x7FFF0000u;
        raised++;
    }
    EXPECT(raised > 20);
    verify();
    for (uint32_t l = 0; l < 6100; l++)
        ask(l);
    /* Changes below the raised entries, the first of them below everything the tree holds. */
    for (uint32_t l = 0; l < 6100; l += 7) {
        if (m_blk[l] != 0)
            continue;
        uint64_t pblk = fresh(1);
        begin_op();
        EXPECT(cfs_set_block(&g_fs, &g_in, l, pblk, NULL) == 0);
        m_blk[l] = pblk;
        ask(l);
    }
    verify();
    g_nfreed = 0;
    EXPECT(cfs_truncate_blocks(&g_fs, &g_in, 0) == 0 && g_in.indirect == 0 && g_meta_live == 0);
    EXPECT(g_bufs == 0 && g_live == 0);
}

/* The ends of the logical space: the last block there is, and a run that would pass it. */
static void test_ends(void)
{
    reset(40, 32, false, 16);
    uint64_t old = 0, pblk = 0, end = 1;
    EXPECT(cfs_map_end(&g_fs, &g_in, &end) == 0 && end == 0);   /* a map of nothing ends at 0 */
    EXPECT(cfs_set_block(&g_fs, &g_in, 0xFFFFFFFFull, DATA_FIRST + 5, &old) == 0);
    EXPECT(cfs_map(&g_fs, &g_in, 0xFFFFFFFFull, &pblk) == 1 && pblk == DATA_FIRST + 5);
    EXPECT(!cfs_map_is_tree(&g_fs, &g_in) && cfs_map_end(&g_fs, &g_in, &end) == 0 && end == 0x100000000ull);
    struct cfs_extent ne = { .start = DATA_FIRST + 100, .count = 8, .lblk = 0xFFFFFFFCu };
    EXPECT(cfs_set_extent(&g_fs, &g_in, &ne, NULL) == -EFBIG);
    /* The same in a tree: blocks at both ends of a map of many runs. */
    for (uint32_t k = 0; k < 200; k++)
        EXPECT(cfs_set_block(&g_fs, &g_in, 16 + k * 2, DATA_FIRST + 1000 + k * 2, NULL) == 0);
    EXPECT(cfs_map_is_tree(&g_fs, &g_in));
    EXPECT(cfs_map(&g_fs, &g_in, 0xFFFFFFFFull, &pblk) == 1 && pblk == DATA_FIRST + 5);
    EXPECT(cfs_map_end(&g_fs, &g_in, &end) == 0 && end == 0x100000000ull);
    EXPECT(cfs_set_block(&g_fs, &g_in, 0xFFFFFFFEull, DATA_FIRST + 6, &old) == 0 && old == 0);
    EXPECT(cfs_set_block(&g_fs, &g_in, 0, DATA_FIRST + 7, &old) == 0 && old == 0);
    EXPECT(cfs_map(&g_fs, &g_in, 0xFFFFFFFEull, &pblk) == 1 && pblk == DATA_FIRST + 6);
    EXPECT(cfs_map(&g_fs, &g_in, 0, &pblk) == 1 && pblk == DATA_FIRST + 7);
    EXPECT(cfs_set_extent(&g_fs, &g_in, &ne, NULL) == -EFBIG);
    unsigned runs = 0;
    EXPECT(cfs_extents_count(&g_fs, &g_in, &runs) == 0 && runs == 203);
    g_nfreed = 0;
    EXPECT(cfs_truncate_blocks(&g_fs, &g_in, 0) == 0 && g_in.indirect == 0 && g_meta_live == 0);
    EXPECT(g_nfreed == 203 && g_bufs == 0 && g_live == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "map_ends", test_ends },
        { "map_no_tree", test_no_tree },
        { "map_damage", test_damage },
        { "map_first_entry", test_first_entry },
        { "map_deep", test_deep },
        { "map_full_size", test_full_size },
        { "map_faults", test_faults },
    };
    harness_klog_min = KLOG_ERROR + 1;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
