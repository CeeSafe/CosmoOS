/*
 * test_ntfs_shrink.c - cosmo-shrink's NTFS on the host:
 * userland/system/ntfs_shrink.cee, the C generated from it built for the
 * host, against volumes ntfs-3g's mkntfs makes (512- and 4096-byte
 * sectors), with files copied in by ntfscp.
 *
 * What the volume can give is its last cluster in use; below that is
 * refused, and a plan writes nothing. Shrunk to a size above it, the image
 * cut to the new partition passes ntfsresize's consistency check (its
 * --check: the boot sector, $Bitmap against every record's runs, $BadClus),
 * every file reads back with ntfscat byte for byte, the boot sector's
 * backup is at the new last sector, and $Volume is marked dirty -- so a
 * second shrink is refused until Windows has checked it. Refused as well:
 * a BitLocker volume, a journal ($LogFile) with a client still in it, and a
 * hiberfil.sys that says hibernated (one that says "wake" is not).
 *
 * Needs mkntfs, ntfscp, ntfscat and ntfsresize (ntfs-3g; ci/Dockerfile
 * installs it). Without them the test says so and passes, as on macOS.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ntfs_shrink.cee's exports, as cosmo-shrink declares them. */
int ntfs_shrink_plan(int (*read)(void *, uint64_t, uint32_t, void *), void *ctx, uint32_t ss, uint64_t sectors,
                     uint64_t want, uint64_t *info);
int ntfs_shrink_write(int (*write)(void *, uint64_t, uint32_t, const void *), void *ctx);
const char *ntfs_shrink_why(void);

static int g_fail;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        if (!(c)) {                                                                       \
            fprintf(stderr, "test_ntfs_shrink: FAIL %s (line %d)\n", #c, __LINE__);      \
            g_fail++;                                                                     \
        }                                                                                 \
    } while (0)

#define MIB (1024ull * 1024ull)

struct vol {
    uint32_t ss;
    uint64_t n;
    uint8_t *bytes;
    unsigned writes;
};

static int vol_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct vol *v = ctx;
    if (lba + count > v->n)
        return -1;
    memcpy(buf, v->bytes + lba * v->ss, (size_t)count * v->ss);
    return 0;
}

static int vol_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    struct vol *v = ctx;
    if (lba + count > v->n)
        return -1;
    memcpy(v->bytes + lba * v->ss, buf, (size_t)count * v->ss);
    v->writes++;
    return 0;
}

static char g_dir[64];

static int run(const char *cmd)
{
    char full[1024];
    snprintf(full, sizeof(full), "%s >%s/cmd.log 2>&1", cmd, g_dir);
    int rc = system(full);
    if (rc != 0) {
        fprintf(stderr, "test_ntfs_shrink: '%s' exited %d:\n", cmd, rc);
        snprintf(full, sizeof(full), "cat %s/cmd.log >&2", g_dir);
        (void)system(full);
    }
    return rc;
}

static bool have_tools(void)
{
    return system("command -v mkntfs ntfscp ntfscat ntfsresize >/dev/null 2>&1") == 0;
}

static void put_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, len, f) != len)
        abort();
    fclose(f);
}

static uint8_t *get_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n)
        abort();
    fclose(f);
    *len = (size_t)n;
    return b;
}

/* A volume of `mib` MiB and `ss`-byte sectors, made by mkntfs, with a file
 * of `big` bytes (/big.bin) and a small one (/notes.txt), and `extra` --
 * a local file -- copied in as /`extra_name` when given. Loaded into `v`. */
static void make_volume(struct vol *v, uint32_t ss, uint64_t mib, const char *extra, const char *extra_name)
{
    char cmd[512], img[128];
    snprintf(img, sizeof(img), "%s/vol.img", g_dir);
    snprintf(cmd, sizeof(cmd), "rm -f %s && truncate -s %lluM %s", img, (unsigned long long)mib, img);
    CHECK(run(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "mkntfs -F -f -q -s %u -c 4096 -L win %s", ss, img);
    CHECK(run(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "ntfscp -f %s %s/big.bin /big.bin && ntfscp -f %s %s/notes.txt /notes.txt", img,
             g_dir, img, g_dir);
    CHECK(run(cmd) == 0);
    if (extra) {
        snprintf(cmd, sizeof(cmd), "ntfscp -f %s %s /%s", img, extra, extra_name);
        CHECK(run(cmd) == 0);
    }
    size_t len;
    v->bytes = get_file(img, &len);
    v->ss = ss;
    v->n = len / ss;
    v->writes = 0;
}

static void save_volume(const struct vol *v, uint64_t sectors)
{
    char img[128];
    snprintf(img, sizeof(img), "%s/vol.img", g_dir);
    put_file(img, v->bytes, (size_t)sectors * v->ss);
}

static uint64_t le64(const uint8_t *b)
{
    uint64_t x = 0;
    for (int i = 7; i >= 0; i--)
        x = (x << 8) | b[i];
    return x;
}

static void test_shrink(uint32_t ss)
{
    struct vol v;
    uint64_t info[8];
    make_volume(&v, ss, 128, NULL, NULL);
    uint64_t m = MIB / ss;
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 0);
    CHECK(info[0] == 4096 && info[1] == (v.n - 1) * ss / 4096 && info[2] > 0 && info[3] % m == 0);
    uint64_t min = info[3];
    CHECK(min > 0 && min < v.n);
    printf("test_ntfs_shrink: %u-byte sectors: %llu clusters, %llu in use, can shrink to %llu MiB of 128\n", ss,
           (unsigned long long)info[1], (unsigned long long)info[2], (unsigned long long)(min / m));
    /* Below what it can give: refused, nothing written. */
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, min - m, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "it can shrink to") != NULL);
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, v.n, info) == 3);
    CHECK(v.writes == 0);
    /* Shrunk to its smallest. */
    uint64_t want = min;
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, want, info) == 0);
    CHECK(v.writes == 0);
    CHECK(info[4] == (want - 1) / (4096 / ss) && info[6] % 8 == 0 && info[6] * 8 >= info[4]);
    CHECK(ntfs_shrink_write(vol_write, &v) == 0);
    CHECK(v.writes == info[7]);
    CHECK(ntfs_shrink_write(vol_write, &v) == -1);   /* once */
    /* The boot sector: the new count, its backup at the new last sector. */
    CHECK(le64(v.bytes + 40) == want - 1);
    CHECK(memcmp(v.bytes, v.bytes + (want - 1) * ss, ss) == 0);
    /* The partition cut to its new size: ntfsresize finds it consistent, and every file reads back. */
    save_volume(&v, want);
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "ntfsresize --check --force --no-progress-bar %s/vol.img", g_dir);
    CHECK(run(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "ntfscat -f %s/vol.img /big.bin > %s/big.out && cmp %s/big.bin %s/big.out", g_dir,
             g_dir, g_dir, g_dir);
    CHECK(run(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "ntfscat -f %s/vol.img /notes.txt > %s/notes.out && cmp %s/notes.txt %s/notes.out",
             g_dir, g_dir, g_dir, g_dir);
    CHECK(run(cmd) == 0);
    /* Marked dirty: Windows checks it before anything shrinks it again. */
    struct vol cut = { ss, want, v.bytes, 0 };
    CHECK(ntfs_shrink_plan(vol_read, &cut, ss, cut.n, 0, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "is marked dirty") != NULL);
    free(v.bytes);
}

static void test_refusals(uint32_t ss)
{
    struct vol v;
    uint64_t info[8];
    char path[128];

    /* BitLocker's signature in place of NTFS's. */
    make_volume(&v, ss, 64, NULL, NULL);
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 0);
    uint64_t log_lcn = info[5];
    memcpy(v.bytes + 3, "-FVE-FS-", 8);
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "BitLocker") != NULL);
    memcpy(v.bytes + 3, "NTFS    ", 8);

    /* A journal with a client still in its restart area: refused; with the clean flag, not. */
    uint8_t *page = v.bytes + log_lcn * 4096;
    memset(page, 0, 4096);
    memcpy(page, "RSTR", 4);
    page[4] = 0x1e;   /* update sequence array at 0x1e, 9 words */
    page[6] = 9;
    page[16] = 0x00, page[17] = 0x10;   /* system page size 4096 */
    page[20] = 0x00, page[21] = 0x10;   /* log page size 4096 */
    page[24] = 0x30;                    /* restart area */
    page[26] = 1, page[28] = 1;
    uint8_t *ra = page + 0x30;
    ra[0] = 1;                          /* current LSN */
    ra[8] = 1;                          /* one client */
    ra[10] = 0xff, ra[11] = 0xff;       /* none free */
    ra[12] = 0, ra[13] = 0;             /* client 0 in use */
    page[0x1e] = 1;                     /* update sequence number 1 */
    for (int i = 1; i <= 8; i++) {
        page[0x1e + 2 * i] = page[i * 512 - 2];
        page[0x1e + 2 * i + 1] = page[i * 512 - 1];
        page[i * 512 - 2] = 1;
        page[i * 512 - 1] = 0;
    }
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "not shut down cleanly") != NULL);
    ra[14] = 2;                         /* RESTART_VOLUME_IS_CLEAN */
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 0);
    free(v.bytes);

    /* hiberfil.sys that says hibernated; one that says wake. */
    static uint8_t hib[65536];
    snprintf(path, sizeof(path), "%s/hiberfil.sys", g_dir);
    memcpy(hib, "HIBR", 4);
    put_file(path, hib, sizeof(hib));
    make_volume(&v, ss, 64, path, "hiberfil.sys");
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "hibernated") != NULL);
    free(v.bytes);
    memcpy(hib, "wake", 4);
    put_file(path, hib, sizeof(hib));
    make_volume(&v, ss, 64, path, "hiberfil.sys");
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 0);
    free(v.bytes);

    /* Not NTFS at all. */
    v.ss = ss;
    v.n = 8 * MIB / ss;
    v.bytes = calloc(v.n, ss);
    CHECK(ntfs_shrink_plan(vol_read, &v, ss, v.n, 0, info) == 3);
    CHECK(strstr(ntfs_shrink_why(), "is not an NTFS volume") != NULL);
    free(v.bytes);
}

int main(void)
{
    if (!have_tools()) {
        printf("test_ntfs_shrink: PASS (nothing run: mkntfs, ntfscp, ntfscat or ntfsresize is not installed)\n");
        return 0;
    }
    snprintf(g_dir, sizeof(g_dir), "/tmp/test_ntfs_shrink.XXXXXX");
    if (!mkdtemp(g_dir))
        abort();
    /* The files: 3 MiB of a pattern no run of zeros hides in, and a line. */
    static uint8_t big[3 * MIB];
    uint32_t x = 12345;
    for (size_t i = 0; i < sizeof(big); i++) {
        x = x * 1103515245u + 12345u;
        big[i] = (uint8_t)(x >> 16);
    }
    char path[128];
    snprintf(path, sizeof(path), "%s/big.bin", g_dir);
    put_file(path, big, sizeof(big));
    snprintf(path, sizeof(path), "%s/notes.txt", g_dir);
    put_file(path, (const uint8_t *)"written before the shrink\n", 26);

    test_shrink(512);
    test_shrink(4096);
    test_refusals(512);
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
    (void)system(cmd);
    if (g_fail) {
        fprintf(stderr, "test_ntfs_shrink: %d failed\n", g_fail);
        return 1;
    }
    printf("test_ntfs_shrink: PASS\n");
    return 0;
}
