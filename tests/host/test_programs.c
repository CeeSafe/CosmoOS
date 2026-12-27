/*
 * test_programs.c - Only signed programs run (kernel/security/programs.cee;
 * docs/kernel/security/design.md, "Signed programs"), against files, a
 * signature check, a command line and a /dev that are the test's.
 *
 * Lists come as a program writes them, in pieces of any size, whole, broken,
 * unsigned and too old, and are compared with a model of which files are
 * known. Files are looked at, change before, while and after that, and are
 * mapped, by other mappings that can write to them too.
 */

#include "harness.h"

#include <kernel/bootarchive.h>
#include <kernel/cmdline.h>
#include <kernel/cred.h>
#include <kernel/crypto.h>
#include <kernel/elf.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/modsig.h>
#include <kernel/mutex.h>
#include <kernel/pagecache.h>
#include <kernel/version.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>

#include <stdlib.h>
#include <string.h>

int printf(const char *fmt, ...);
int snprintf(char *to, size_t size, const char *fmt, ...);

#define CHECK(c) ((c) ? (void)0 : harness_fail(__FILE__, __LINE__, #c))   /* in any function */

int programs_check(struct vnode *vn, const char *name, uint64_t *seen);
int programs_map(struct vnode *vn, uint32_t prot, uint32_t *maxprot, uint32_t *flags);
bool programs_link(struct vnode *vn, bool text, bool writes);
bool programs_state(uint64_t *known, uint64_t *refused);
void programs_init(void);

static uint32_t g_seed = 1;
static uint32_t pick(uint32_t n)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % n;
}

/* ---- what the kernel around it does ---- */

static int g_locked, g_cache_locked;
static long g_live;
static bool g_no_memory;
static char g_said[512];
const unsigned g_security_version = 7;

static bool g_writing;                                   /* the lock of the writes to /dev/programs, outside the others */
static struct mutex *g_writes_lock;
static void append_now(void);                            /* a writer that had the file's lock is done with it */
void mutex_init(struct mutex *m, const char *name)
{
    CHECK(name != NULL);
    g_writes_lock = strcmp(name, "programs-write") == 0 ? m : g_writes_lock;
}
void mutex_lock(struct mutex *m)
{
    CHECK(g_locked == 0 && g_cache_locked == 0);
    if (m == g_writes_lock) {
        CHECK(!g_writing);
        g_writing = true;
        return;
    }
    append_now();
    g_locked++;
}
void mutex_unlock(struct mutex *m)
{
    CHECK(g_locked == (m == g_writes_lock ? 0 : 1));
    if (m == g_writes_lock)
        CHECK(g_writing), g_writing = false;
    else
        g_locked--;
}
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_no_memory)
        return NULL;
    g_live++;
    return memset(malloc(size), 0xA5, size);
}
void kfree(void *p) { g_live--, free(p); }
vaddr_t vm_kernel_alloc(size_t size, uint32_t flags, uint32_t prot)
{
    (void)flags;
    CHECK(prot == VM_PROT_RW);
    if (g_no_memory)
        return 0;
    g_live++;
    return (vaddr_t)(uintptr_t)calloc(1, size);
}
void vm_kernel_free(vaddr_t base) { g_live--, free((void *)(uintptr_t)base); }
static void hear(int level, const char *line)
{
    if (level >= KLOG_WARN)
        snprintf(g_said, sizeof(g_said), "%s", line);
}
static bool said(const char *what)
{
    bool so = strstr(g_said, what) != NULL;
    g_said[0] = 0;
    return so;
}

static const char *g_setting;   /* programs= on the command line, NULL for none */
int cmdline_get(const char *key, char *out, size_t len)
{
    CHECK(strcmp(key, "programs") == 0);
    if (!g_setting)
        return -1;
    if (strlen(g_setting) >= len)
        return -2;
    strcpy(out, g_setting);
    return (int)strlen(g_setting);
}
static const void *g_own;
static size_t g_own_size;
bool bootarchive_find(const char *name, const void **data, size_t *size)
{
    CHECK(strcmp(name, "programs") == 0);
    *data = g_own;
    *size = g_own_size;
    return g_own != NULL;
}
static const struct chrdev_ops *g_ops;
static bool g_sending;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    (void)priv, (void)out;
    CHECK(strcmp(path, "/dev/programs") == 0 && mode == 0200 && ops->open_priv == PRIV_SYS_ADMIN);
    g_ops = ops;
    return 0;
}

/* The signature: 80 bytes, the first of which says how it is, before the magic word. */
int modsig_check(const void *file, size_t size, size_t *payload, const char **why)
{
    const uint8_t *sig = (const uint8_t *)file + size - 88;
    *why = "for the test";
    *payload = 0;
    CHECK(g_writing == g_sending);   /* nobody writes into what is looked at */
    if (size < 88 || memcmp(sig + 80, "COSMOSIG", 8) != 0)
        return -ENOKEY;
    if (sig[0] != 'g')
        return sig[0] == 'u' ? -ENOKEY : -EKEYREJECTED;
    *payload = size - 88;
    return 0;
}

/* ---- files ---- */

struct held {
    struct vnode vn;
    uint8_t *bytes;
    unsigned reads;
    int fails;                /* this read fails, counted from 1 */
    bool written, turns;      /* somebody maps it to write; it changes while it is read */
};

static struct held *held_of(struct vnode *vn) { return container_of(vn, struct held, vn); }
static struct held *g_appends;       /* a write to it has counted itself, and has its lock still */
static size_t g_more;
static void append_now(void)
{
    if (g_appends)
        g_appends->vn.size += g_more, g_appends = NULL;
}
void pagecache_lock(struct vnode *vn) { (void)vn, CHECK(g_cache_locked++ == 0); }
void pagecache_unlock(struct vnode *vn) { (void)vn, CHECK(--g_cache_locked == 0); }
bool pagecache_map_writes(struct vnode *vn)
{
    CHECK(g_cache_locked == 1);
    return held_of(vn)->written;
}
int exec_vnode_read(struct vnode *vn, uint64_t off, void *buf, size_t n)
{
    struct held *h = held_of(vn);
    CHECK(g_locked == 0 && g_cache_locked == 0 && n != 0 && off + n <= vn->size);
    append_now();
    if (++h->reads == (unsigned)h->fails)
        return -EIO;
    memcpy(buf, h->bytes + off, n);
    if (h->turns)
        vn->pc.changes++;
    return 0;
}
static struct held file_of(size_t size, uint32_t seed)
{
    struct held h;
    memset(&h, 0, sizeof(h));
    h.vn.size = size;
    h.bytes = malloc(size + 1);
    for (size_t i = 0; i < size; i++)
        h.bytes[i] = (uint8_t)((seed + i * 7) ^ (i >> 8));
    if (size >= 4)
        memcpy(h.bytes, &seed, 4);
    return h;
}
static int look(struct held *h)
{
    uint64_t seen = 99;
    int rc = programs_check(&h->vn, "it", &seen);
    if (rc == 0)
        CHECK(programs_same(&h->vn, seen) == 0 && programs_same(&h->vn, seen + 1) == -ETXTBSY);
    return rc;
}

/* ---- lists ---- */

#define LIST_MAX (4u << 20)
static char g_list[LIST_MAX + 4096];
static size_t g_len;

static void begin(void) { g_len = (size_t)snprintf(g_list, sizeof(g_list), "name: a-package\nversion: 1.0\n"); }
static void line(const char *text) { g_len += (size_t)snprintf(g_list + g_len, sizeof(g_list) - g_len, "%s\n", text); }
static void hex_of(const uint8_t *data, size_t size, char out[129])
{
    uint8_t sum[64];
    struct sha512_ctx c;
    sha512_init(&c);
    sha512_update(&c, data, size);
    sha512_final(&c, sum);
    for (int i = 0; i < 64; i++)
        snprintf(out + i * 2, 3, "%02x", sum[i]);
}
static void lists(const struct held *h)
{
    char text[400], hex[129];
    hex_of(h->bytes, h->vn.size, hex);
    snprintf(text, sizeof(text), "file: usr/bin/it 755 %u %s", (unsigned)h->vn.size, hex);
    line(text);
}
static void sign(char how)
{
    memset(g_list + g_len, 0, 80);
    g_list[g_len] = how;
    memcpy(g_list + g_len + 80, "COSMOSIG", 8);
    g_len += 88;
}

/* Writes the list to /dev/programs in pieces of up to `piece` bytes: the last write's answer, 0 for the whole. */
static struct file g_file;
static int64_t send_in(size_t piece)
{
    int64_t rc = 0;
    for (size_t at = 0; at < g_len; at += (size_t)rc) {
        size_t n = 1 + pick((uint32_t)piece);
        n = n < g_len - at ? n : g_len - at;
        uint8_t *exact = malloc(n);
        memcpy(exact, g_list + at, n);
        g_sending = true;
        rc = g_ops->write_file(NULL, &g_file, 0, exact, n);
        g_sending = false;
        free(exact);
        CHECK(rc < 0 || rc == (int64_t)n);
        if (rc < 0) {
            CHECK(at + n == g_len);   /* only the signature's end is an answer */
            return rc;
        }
    }
    return 0;
}
static int64_t send(size_t piece)
{
    CHECK(g_ops->open(NULL, &g_file) == 0);
    int64_t rc = send_in(piece);
    g_ops->release(NULL, &g_file);
    return rc;
}
static uint64_t known(void)
{
    uint64_t n, refused;
    programs_state(&n, &refused);
    return n;
}

/* ---- the tests ---- */

/* Without the setting nothing is looked at, nor any list. */
static void test_off(void)
{
    static const char *const off[] = { NULL, "any" };
    struct held h = file_of(1000, 1);
    for (int i = 0; i < 2; i++) {
        g_setting = off[i];
        programs_init();
        uint64_t files = 9, refused = 9, seen = 0;
        CHECK(!programs_state(&files, &refused) && files == 0 && refused == 0);
        h.written = true;
        CHECK(programs_check(&h.vn, "it", &seen) == 0 && h.reads == 0 && programs_same(&h.vn, 77) == 0);
        uint32_t maxprot = VM_PROT_RW | VM_PROT_EXEC, flags = 0;
        CHECK(programs_map(&h.vn, VM_PROT_READ, &maxprot, &flags) == 0 && maxprot == (VM_PROT_RW | VM_PROT_EXEC) && flags == 0);
        CHECK(programs_map(&h.vn, VM_PROT_READ | VM_PROT_EXEC, &maxprot, &flags) == 0 && flags == 0);
        CHECK(programs_link(&h.vn, true, false));
        begin(), sign('u');
        CHECK(send(50) == 0 && known() == 0);
    }
    free(h.bytes);
}

/* What else stands on the command line switches it on, and the system's own list comes from the boot archive. */
static void test_setting(void)
{
    static const char *const on[] = { "signed", "yes", "", "anything", "a-long-word-for-it", "anyo" };
    struct held h = file_of(100000, 2);
    uint64_t files, refused;
    for (int i = 0; i < 6; i++) {
        g_setting = on[i];
        g_own = NULL;
        programs_init();
        CHECK(programs_state(&files, &refused) && files == 0);
        CHECK(said("the system's own list is missing or refused: 0 are known"));
        CHECK(look(&h) == -EACCES && said("programs: it does not run: it is in no signed list"));
    }
    begin(), lists(&h), sign('b');
    g_own = g_list, g_own_size = g_len;
    programs_init();
    CHECK(said("missing or refused") && look(&h) == -EACCES);
    begin(), lists(&h), sign('g');
    g_own_size = g_len;
    g_said[0] = 0;
    programs_init();
    CHECK(g_said[0] == 0 && known() == 1 && look(&h) == 0);
    programs_state(&files, &refused);
    CHECK(refused == 7);
    free(h.bytes);
}

/* A list is taken whole or not at all. */
static void test_lists(void)
{
    struct held a = file_of(5000, 3), b = file_of(0, 0), c = file_of(65536, 4), d = file_of(65537, 5);
    uint64_t before = known();
    static const char hex[] = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
                              "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    char text[400];

    begin(), lists(&a), sign('u');
    CHECK(send(100) == -ENOKEY && said("a list was refused: for the test"));
    begin(), lists(&a), sign('b');
    CHECK(send(100) == -EKEYREJECTED);
    static const struct { const char *how; int cut; } broken[] = {
        { "file: usr/bin/x 755 5 %s", 1 },              /* a digit short */
        { "file: usr/bin/x 755 %s", 0 },                /* a word short */
        { "file: usr/bin/x y 755 5 %s", 0 },            /* a word too many */
        { "file: usr/bin/x 755 5 0%s", 0 },             /* a digit too many */
        { "file: usr/bin/x 755  %s", 2 },
        { "file: ", 0 },
    };
    for (unsigned i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        begin(), lists(&a);
        snprintf(text, sizeof(text), broken[i].how, hex + broken[i].cut);
        line(text), sign('g');
        CHECK(send(100) == -EINVAL && said("it is signed, and no list of files"));
    }
    for (int i = 0; i < 128; i += 9) {
        static const char no[] = "ABFg/:`";   /* what stands beside the digits */
        begin(), lists(&a);
        snprintf(text, sizeof(text), "file: x 755 5 %s", hex);
        text[14 + i] = no[i % 7];
        line(text), sign('g');
        CHECK(send(100) == -EINVAL);
    }
    begin();
    snprintf(text, sizeof(text), "file: x 755 5 %064d%s", 0, hex + 64);
    line(text), sign('g');
    CHECK(send(100) == -EINVAL);                         /* no file's sum starts so, and the table has it for empty */
    g_len = (size_t)snprintf(g_list, sizeof(g_list), "nam: a\n"), sign('g');
    CHECK(send(100) == -EINVAL);
    begin(), g_len--, sign('g');
    CHECK(send(100) == -EINVAL);                         /* its last line has no end */
    g_len = 0, sign('g');
    CHECK(send(100) == -EINVAL);
    static const struct { const char *floor; int rc; } floors[] = {
        { "floor: 6", -EKEYREJECTED }, { "floor: 0", -EKEYREJECTED }, { "floor: ", -EKEYREJECTED },
        { "floor: 7", 0 }, { "floor: 70", 0 }, { "floor: 18446744073709551617", 0 },
    };
    for (unsigned i = 0; i < 6; i++) {
        begin(), line(floors[i].floor), sign('g');
        CHECK(send(100) == floors[i].rc && (floors[i].rc == 0 || said("of a system older than this one allows")));
    }
    CHECK(known() == before && look(&a) == -EACCES && look(&b) == -EACCES);

    char near[129];                                      /* a sum that starts as the file's does is another's */
    hex_of(a.bytes, a.vn.size, near);
    near[16] = near[16] == '0' ? '1' : '0';
    begin(), snprintf(text, sizeof(text), "file: x 755 5 %s", near), line(text), sign('g');
    CHECK(send(100) == 0 && known() == ++before && look(&a) == -EACCES);

    /* And a good one, a byte at a time; other lines are the package's own business. One open can bring several. */
    CHECK(g_ops->open(NULL, &g_file) == 0);
    begin(), line("dir: usr 755"), line("link: usr/bin/y it"), lists(&a), lists(&b), sign('g');
    CHECK(send_in(1) == 0 && known() == before + 2);
    begin(), lists(&a), lists(&c), sign('b');
    CHECK(send_in(300) == -EKEYREJECTED && known() == before + 2);
    begin(), lists(&a), lists(&c), sign('g');
    CHECK(send_in(300) == 0 && known() == before + 3);
    g_ops->release(NULL, &g_file);
    CHECK(look(&a) == 0 && look(&b) == 0 && look(&c) == 0 && look(&d) == -EACCES);
    CHECK(a.reads == 3 && b.reads == 0 && c.reads == 1 && d.reads == 2);

    /* As long as a list may be, and longer. */
    CHECK(g_ops->open(NULL, &g_file) == 0);
    memset(g_list, 'x', sizeof(g_list));
    CHECK(g_ops->write_file(NULL, &g_file, 0, g_list, LIST_MAX - 5) == LIST_MAX - 5);
    CHECK(g_ops->write_file(NULL, &g_file, 0, g_list, 6) == -EFBIG);
    CHECK(g_ops->write_file(NULL, &g_file, 0, g_list, 5) == 5);
    CHECK(g_ops->write_file(NULL, &g_file, 0, g_list, 1) == -EFBIG);
    g_ops->release(NULL, &g_file);
    g_no_memory = true;
    CHECK(g_ops->open(NULL, &g_file) == -ENOMEM);
    g_no_memory = false;
    free(a.bytes), free(b.bytes), free(c.bytes), free(d.bytes);
}

/* Thousands of files, in lists of any length, some in several: each is known when its list has come, and no other. */
static void test_many(void)
{
    enum { N = 6000 };
    static bool is[N];
    uint64_t before = known(), n = 0;
    for (int round = 0; round < 40; round++) {
        bool taken = pick(4) != 0;
        begin();
        for (unsigned i = pick(300); i-- > 0;) {
            unsigned k = pick(N);
            struct held h = file_of(16, 1000 + k);
            lists(&h);
            free(h.bytes);
            n += taken && !is[k] ? 1 : 0;
            is[k] = is[k] || taken;
        }
        sign(taken ? 'g' : 'b');
        CHECK((send(20000) == 0) == taken && known() == before + n);
    }
    CHECK(n > 2000);
    for (unsigned k = 0; k < N; k++) {
        struct held h = file_of(16, 1000 + k);
        CHECK(look(&h) == (is[k] ? 0 : -EACCES));
        free(h.bytes);
    }
    /* No memory for a larger table: what was known stays. */
    begin();
    for (unsigned i = 0; i < 6000; i++) {
        struct held h = file_of(16, 100000 + i);
        lists(&h);
        free(h.bytes);
    }
    sign('g');
    CHECK(g_ops->open(NULL, &g_file) == 0);
    g_no_memory = true;
    CHECK(send_in(100000) == -ENOMEM && known() == before + n);
    g_no_memory = false;
    CHECK(send_in(100000) == 0 && known() == before + n + 6000);
    g_ops->release(NULL, &g_file);
    for (unsigned k = 0; k < N; k++) {
        struct held h = file_of(16, 1000 + k);
        CHECK(look(&h) == (is[k] ? 0 : -EACCES));
        free(h.bytes);
    }
}

/* Files of no contents, only sums: the table is never full, and it has a most. */
static uint32_t g_made = 1;
static int64_t sums(uint32_t n)
{
    begin();
    for (; n-- > 0; g_made++) {
        char text[160];
        snprintf(text, sizeof(text), "file: x 1 1 %08x%08x%0112u", g_made, g_made * 2654435761u, g_made);
        line(text);
    }
    sign('g');
    return send(1 << 20);
}
static void test_full(void)
{
    struct held no = file_of(16, 777777);
    for (uint64_t to = 32768; to <= 1u << 20; to *= 2) {
        while (known() < to)
            CHECK(sums((uint32_t)(to - known() < 20000 ? to - known() : 20000)) == 0);
        CHECK(known() == to && look(&no) == -EACCES);
    }
    CHECK(sums(1) == -ENOMEM && known() == 1u << 20 && look(&no) == -EACCES);
    free(no.bytes);
}

/* What was looked at is what runs. */
static void test_changes(void)
{
    struct held h = file_of(200000, 9);
    uint64_t files, refused, after, seen = 0;
    begin(), lists(&h), sign('g');
    CHECK(send(1000) == 0);
    CHECK(look(&h) == 0 && h.reads == 4 && h.vn.pc.known);
    CHECK(look(&h) == 0 && h.reads == 4);                /* not twice */

    h.bytes[70000] ^= 1, h.vn.pc.changes++, h.vn.pc.known = false;   /* as the page cache counts a write */
    programs_state(&files, &refused);
    g_said[0] = 0;
    CHECK(programs_check(&h.vn, NULL, &seen) == -EACCES && said("programs: a library does not run") && !h.vn.pc.known);
    programs_state(&files, &after);
    CHECK(after == refused + 1 && h.reads == 8);
    h.bytes[70000] ^= 1;
    CHECK(look(&h) == 0 && h.reads == 12);

    /* Somebody can write to it, before or by the time it was read, or did. */
    h.vn.pc.known = false, h.written = true;
    CHECK(look(&h) == -ETXTBSY && h.reads == 12);
    h.written = false, h.vn.guest_maps = 1;
    CHECK(look(&h) == -ETXTBSY && h.reads == 12);
    h.vn.guest_maps = 0, h.turns = true;
    CHECK(look(&h) == -ETXTBSY && h.reads == 16 && !h.vn.pc.known);
    h.turns = false;

    /* A write that is under way has counted itself already, and the file is still as long as before it. */
    h.vn.size -= 100;
    begin(), lists(&h), sign('g');
    CHECK(send(1000) == 0 && look(&h) == 0);
    h.vn.pc.known = false, h.vn.pc.changes++, g_appends = &h, g_more = 50;
    CHECK(look(&h) == -EACCES && g_appends == NULL && !h.vn.pc.known);
    h.vn.size += 50, h.reads = 16;

    h.fails = 18;
    CHECK(look(&h) == -EIO && h.reads == 18 && !h.vn.pc.known);
    g_no_memory = true;
    CHECK(look(&h) == -ENOMEM);
    g_no_memory = false;
    programs_state(&files, &refused);
    CHECK(refused == after + 1);                           /* the longer file's; none of the others is one that no list has */
    CHECK(programs_same(NULL, 5) == 0);

    /* Mappings: one to run from makes the file busy, and another never becomes one. */
    uint32_t maxprot = VM_PROT_RW | VM_PROT_EXEC, flags = 1;
    CHECK(programs_map(&h.vn, VM_PROT_RW, &maxprot, &flags) == 0 && maxprot == VM_PROT_RW && flags == 1 && h.reads == 18);
    maxprot = VM_PROT_READ | VM_PROT_EXEC;
    CHECK(!programs_link(&h.vn, true, false));           /* it was not looked at */
    CHECK(programs_map(&h.vn, VM_PROT_READ | VM_PROT_EXEC, &maxprot, &flags) == 0);
    CHECK(maxprot == (VM_PROT_READ | VM_PROT_EXEC) && flags == (1 | VM_MAP_TEXT));
    CHECK(programs_link(&h.vn, true, false) && programs_link(&h.vn, false, false) && h.vn.pc.known);
    uint64_t changes = h.vn.pc.changes;
    CHECK(programs_link(&h.vn, false, true) && !h.vn.pc.known && h.vn.pc.changes == changes + 1);
    CHECK(!programs_link(&h.vn, true, false));
    CHECK(programs_map(&h.vn, VM_PROT_READ | VM_PROT_EXEC, &maxprot, &flags) == 0);
    CHECK(!programs_link(&h.vn, true, true));            /* to run from and to write to at once */
    h.bytes[0] ^= 1, h.vn.pc.changes++, h.vn.pc.known = false;
    CHECK(programs_map(&h.vn, VM_PROT_READ | VM_PROT_EXEC, &maxprot, &flags) == -EACCES);
    free(h.bytes);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "the setting is off", test_off },
        { "the setting is on", test_setting },
        { "a list is whole or none", test_lists },
        { "thousands of files", test_many },
        { "what was looked at runs", test_changes },
        { "as many as there may be", test_full },
    };
    harness_klog_min = 9;
    harness_klog_hook = hear;
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    if (g_live != 1 || g_locked || g_cache_locked) {     /* the table itself */
        printf("FAIL: %ld allocations, %d locks\n", g_live, g_locked + g_cache_locked);
        return 1;
    }
    return rc;
}
