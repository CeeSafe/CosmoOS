/*
 * test_install_table.c - cosmo-install's partition tables on the host:
 * userland/system/install_table.cee, the C generated from it built for the
 * host with the kernel's GPT code. A disk laid out as Windows lays one out
 * (an ESP, a reserved partition, a data partition and a recovery partition
 * at the end, every entry named), with free space between the data and the
 * recovery partition, gets --free's two partitions in that space: the old
 * entries keep every byte, names included, in both copies; the kernel's
 * parser reads the result; --size takes the first part of the stretch; a
 * stretch too small, a full table and a disk without a table are refused;
 * and writing the old table back gives the disk as it was, byte for byte.
 * cosmo-shrink's edit: partition 3 made to end earlier, both copies' entry
 * changed in that field alone, the free stretch after it larger.
 * On 512- and 4096-byte sectors. Then --size's parser.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kernel/gpt.h>

/* install_table.cee's exports, as cosmo-install.c declares them. */
int install_free_plan(uint32_t ss, uint64_t n, gpt_read_fn read, void *ctx, uint64_t esp_sectors,
                      uint64_t want_sectors, const uint8_t *uuids, uint64_t *plan);
int install_free_write(int (*write)(void *, uint64_t, uint32_t, const void *), void *ctx, bool original);
const char *install_free_why(void);
uint64_t install_size_parse(const char *text);
int install_shrink_plan(uint32_t ss, uint64_t n, gpt_read_fn read, void *ctx, uint32_t index, uint64_t new_last);

static int g_fail;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        if (!(c)) {                                                                       \
            fprintf(stderr, "test_install_table: FAIL %s (line %d)\n", #c, __LINE__);    \
            g_fail++;                                                                     \
        }                                                                                 \
    } while (0)

#define MIB (1024ull * 1024ull)

struct disk {
    uint32_t ss;
    uint64_t n;
    uint8_t *bytes;
    unsigned writes;
};

static int disk_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct disk *d = ctx;
    if (lba + count > d->n)
        return -1;
    memcpy(buf, d->bytes + lba * d->ss, (size_t)count * d->ss);
    return 0;
}

static int disk_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    struct disk *d = ctx;
    if (lba + count > d->n)
        return -1;
    memcpy(d->bytes + lba * d->ss, buf, (size_t)count * d->ss);
    d->writes++;
    return 0;
}

static void guid(const char *text, uint8_t *out)
{
    if (!gpt_guid_parse(text, out))
        abort();
}

static void put32(uint8_t *b, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t le64(const uint8_t *b)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | b[i];
    return v;
}

/* Name entry `index` (1-based) in an entry array, in UTF-16LE. */
static void name_entry(uint8_t *ent, uint32_t index, const char *name)
{
    uint8_t *e = ent + (size_t)(index - 1) * GPT_BUILD_ENTRY_SIZE + 56;
    for (size_t i = 0; name[i]; i++)
        e[2 * i] = (uint8_t)name[i];
}

/* The two CRCs of the header at `hdr` over the entries at `ent`. */
static void reseal(uint8_t *hdr, const uint8_t *ent)
{
    put32(hdr + 88, gpt_crc32(ent, GPT_BUILD_ENTRIES * GPT_BUILD_ENTRY_SIZE));
    put32(hdr + 16, 0);
    put32(hdr + 16, gpt_crc32(hdr, 92));
}

/* A Windows-like disk of `mib` MiB: 1 an ESP of 100 MiB, 2 reserved 16 MiB,
 * 3 data to `data_end_mib`, 4 recovery for the last 20 MiB (before the
 * table's tail), every entry named, so the space between 3 and 4 is free. */
static void windows_disk(struct disk *d, uint32_t ss, uint64_t mib, uint64_t data_end_mib)
{
    d->ss = ss;
    d->n = mib * MIB / ss;
    d->bytes = calloc(d->n, ss);
    d->writes = 0;
    uint64_t m = MIB / ss;
    struct gpt_build_part p[4];
    memset(p, 0, sizeof(p));
    p[0] = (struct gpt_build_part){ 1, 1 * m, 101 * m - 1, { 0 }, { 0 } };
    p[1] = (struct gpt_build_part){ 2, 101 * m, 117 * m - 1, { 0 }, { 0 } };
    p[2] = (struct gpt_build_part){ 3, 117 * m, data_end_mib * m - 1, { 0 }, { 0 } };
    p[3] = (struct gpt_build_part){ 4, (mib - 21) * m, gpt_build_last_usable(ss, d->n), { 0 }, { 0 } };
    memcpy(p[0].type, gpt_type_esp, 16);
    guid("e3c9e316-0b5c-4db8-817d-f92df00215ae", p[1].type);
    guid("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", p[2].type);
    guid("de94bba4-06d1-4d40-a16a-bfd50179d6ac", p[3].type);
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 16; k++)
            p[i].uuid[k] = (uint8_t)(0x10 * (i + 1) + k);
    static const uint8_t dg[16] = { 0xd1, 0x5c };
    size_t hb = GPT_BUILD_HEAD_SECTORS(ss) * ss, tb = GPT_BUILD_TAIL_SECTORS(ss) * ss;
    uint8_t *head = d->bytes, *tail = d->bytes + (d->n - GPT_BUILD_TAIL_SECTORS(ss)) * ss;
    if (!gpt_build(ss, d->n, dg, p, 4, head, tail))
        abort();
    (void)hb;
    (void)tb;
    uint8_t *pent = head + 2 * ss, *bent = tail, *bhdr = tail + GPT_BUILD_ARRAY_SECTORS(ss) * ss;
    const char *names[4] = { "EFI system partition", "Microsoft reserved partition", "Basic data partition", "" };
    for (int c = 0; c < 2; c++) {
        uint8_t *ent = c ? bent : pent;
        for (uint32_t i = 0; i < 3; i++)
            name_entry(ent, i + 1, names[i]);
        uint8_t *e4 = ent + 3 * GPT_BUILD_ENTRY_SIZE;
        e4[48] = 1;      /* recovery: the required-partition attribute, as Windows sets it */
        e4[55] = 0x80;
    }
    reseal(head + ss, pent);
    reseal(bhdr, bent);
    /* Some data in partition 3, to see it is untouched. */
    for (uint64_t off = 117 * MIB; off < 117 * MIB + 4096; off++)
        d->bytes[off] = (uint8_t)(off * 7);
}

/* cosmo-shrink's table edit: partition 3 ends at 130 MiB, and --free then
 * finds 130 to 235 MiB; a new end past the old one, or before the start,
 * is refused. */
static void test_shrink(uint32_t ss)
{
    struct disk d;
    windows_disk(&d, ss, 256, 150);
    size_t total = (size_t)d.n * ss;
    uint8_t *before = malloc(total);
    memcpy(before, d.bytes, total);
    uint64_t m = MIB / ss;
    CHECK(install_shrink_plan(ss, d.n, disk_read, &d, 3, 150 * m) == 3);
    CHECK(strstr(install_free_why(), "partition 3 cannot end at sector") != NULL);
    CHECK(install_shrink_plan(ss, d.n, disk_read, &d, 3, 100 * m) == 3);
    CHECK(install_shrink_plan(ss, d.n, disk_read, &d, 7, 100 * m) == 3);
    CHECK(strstr(install_free_why(), "has no partition 7") != NULL);
    CHECK(d.writes == 0);
    CHECK(install_shrink_plan(ss, d.n, disk_read, &d, 3, 130 * m - 1) == 0);
    CHECK(d.writes == 0);
    CHECK(install_free_write(disk_write, &d, false) == 0);
    static struct gpt_table t;
    static uint8_t scratch[GPT_SCRATCH_BYTES];
    const char *why = "";
    CHECK(gpt_parse(ss, d.n, disk_read, &d, scratch, &t, &why) == GPT_OK && t.nparts == 4 &&
          t.parts[2].last_lba == 130 * m - 1);
    uint8_t *pent = d.bytes + 2 * ss, *opent = before + 2 * ss;
    uint8_t *bent = d.bytes + (d.n - GPT_BUILD_TAIL_SECTORS(ss)) * ss;
    for (int c = 0; c < 2; c++) {
        uint8_t *ent = c ? bent : pent;
        CHECK(memcmp(ent, opent, 2 * GPT_BUILD_ENTRY_SIZE + 40) == 0);
        CHECK(le64(ent + 2 * GPT_BUILD_ENTRY_SIZE + 40) == 130 * m - 1);
        CHECK(memcmp(ent + 2 * GPT_BUILD_ENTRY_SIZE + 48, opent + 2 * GPT_BUILD_ENTRY_SIZE + 48,
                     2 * GPT_BUILD_ENTRY_SIZE - 48) == 0);
    }
    uint8_t uuids[32];
    for (int i = 0; i < 32; i++)
        uuids[i] = (uint8_t)(0xa0 + i);   /* not the fixture's 0x10 * (i + 1) + k */
    uint64_t plan[6];
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 0, uuids, plan) == 0 && plan[1] == 130 * m &&
          plan[5] == 235 * m - 1);
    free(before);
    free(d.bytes);
}

static void test_layout(uint32_t ss)
{
    struct disk d;
    windows_disk(&d, ss, 256, 150);   /* free: 150 MiB to 235 MiB */
    size_t total = (size_t)d.n * ss;
    uint8_t *before = malloc(total);
    memcpy(before, d.bytes, total);
    uint64_t m = MIB / ss;
    static struct gpt_table t0, t1;
    static uint8_t scratch[GPT_SCRATCH_BYTES];
    const char *why = "";
    CHECK(gpt_parse(ss, d.n, disk_read, &d, scratch, &t0, &why) == GPT_OK && t0.nparts == 4);

    uint8_t uuids[32];
    for (int i = 0; i < 32; i++)
        uuids[i] = (uint8_t)(0xa0 + i);
    uint64_t plan[6] = { 0 };
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 0, uuids, plan) == 0);
    CHECK(d.writes == 0);   /* a plan reads only */
    CHECK(plan[0] == 5 && plan[1] == 150 * m && plan[2] == 166 * m - 1);
    CHECK(plan[3] == 6 && plan[4] == 166 * m && plan[5] == 235 * m - 1);
    CHECK(install_free_write(disk_write, &d, false) == 0);
    CHECK(gpt_parse(ss, d.n, disk_read, &d, scratch, &t1, &why) == GPT_OK && t1.nparts == 6);
    for (unsigned i = 0; i < 4; i++)
        CHECK(memcmp(&t0.parts[i], &t1.parts[i], sizeof(t0.parts[i])) == 0);
    CHECK(t1.parts[4].index == 5 && memcmp(t1.parts[4].type, gpt_type_esp, 16) == 0 &&
          memcmp(t1.parts[4].uuid, uuids, 16) == 0);
    CHECK(t1.parts[5].index == 6 && memcmp(t1.parts[5].type, gpt_type_cosmo_root, 16) == 0 &&
          memcmp(t1.parts[5].uuid, uuids + 16, 16) == 0 && t1.parts[5].last_lba == 235 * m - 1);
    /* Both copies: the first four entries byte for byte (names, attributes), the new ones named. */
    uint8_t *pent = d.bytes + 2 * ss;
    uint8_t *bent = d.bytes + (d.n - GPT_BUILD_TAIL_SECTORS(ss)) * ss;
    uint8_t *opent = before + 2 * ss;
    CHECK(memcmp(pent, opent, 4 * GPT_BUILD_ENTRY_SIZE) == 0);
    CHECK(memcmp(bent, opent, 4 * GPT_BUILD_ENTRY_SIZE) == 0);
    CHECK(memcmp(pent + 4 * GPT_BUILD_ENTRY_SIZE + 56, "C\0O\0S\0M\0O\0", 10) == 0 ||
          memcmp(pent + 4 * GPT_BUILD_ENTRY_SIZE + 56, "E\0F\0I\0", 6) == 0);
    CHECK(memcmp(pent + 5 * GPT_BUILD_ENTRY_SIZE + 56, "C\0o\0s\0m\0o\0O\0S\0", 14) == 0);
    CHECK(le64(pent + 5 * GPT_BUILD_ENTRY_SIZE + 48) == 0);
    /* Only the table's sectors changed: the data and everything else as before. */
    size_t hb = GPT_BUILD_HEAD_SECTORS(ss) * ss, tbytes = GPT_BUILD_TAIL_SECTORS(ss) * ss;
    CHECK(memcmp(d.bytes + hb, before + hb, total - hb - tbytes) == 0);
    CHECK(memcmp(d.bytes, before, ss) == 0);   /* the protective MBR */
    /* The old table back: the disk as it was. */
    CHECK(install_free_write(disk_write, &d, true) == 0);
    CHECK(memcmp(d.bytes, before, total) == 0);

    /* --size: the first 60 MiB of the stretch. */
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 60 * m, uuids, plan) == 0);
    CHECK(plan[1] == 150 * m && plan[4] == 166 * m && plan[5] == 210 * m - 1);
    /* More than the stretch, less than ESP plus the smallest root: refused, nothing written. */
    unsigned w0 = d.writes;
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 100 * m, uuids, plan) == 3);
    CHECK(strstr(install_free_why(), "85 MiB free in one stretch") != NULL);
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 20 * m, uuids, plan) == 3);
    CHECK(strstr(install_free_why(), "--size is below") != NULL);
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 80 * m, 0, uuids, plan) == 3);
    CHECK(install_free_write(disk_write, &d, false) == -1);   /* no plan after a refusal */
    CHECK(d.writes == w0 && memcmp(d.bytes, before, total) == 0);
    free(before);
    free(d.bytes);

    /* No free stretch at all: the data partition runs to the recovery one. */
    windows_disk(&d, ss, 256, 235);
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 0, uuids, plan) == 3);
    CHECK(strstr(install_free_why(), "0 MiB free") != NULL);
    free(d.bytes);

    /* No table: 1. */
    d.ss = ss;
    d.n = 64 * MIB / ss;
    d.bytes = calloc(d.n, ss);
    CHECK(install_free_plan(ss, d.n, disk_read, &d, 16 * m, 0, uuids, plan) == 1);
    free(d.bytes);
}

int main(void)
{
    test_layout(512);
    test_layout(4096);
    test_shrink(512);
    test_shrink(4096);
    CHECK(install_size_parse("20G") == 20ull << 30);
    CHECK(install_size_parse("512MiB") == 512ull << 20);
    CHECK(install_size_parse("1t") == 1ull << 40);
    CHECK(install_size_parse("4096") == 4096);
    CHECK(install_size_parse("100KB") == 100ull << 10);
    CHECK(install_size_parse("") == 0 && install_size_parse("G") == 0 && install_size_parse("5X") == 0);
    CHECK(install_size_parse("5GiBs") == 0 && install_size_parse("99999999999999999999") == 0);
    CHECK(install_size_parse("16777216T") == 0);   /* 2^64: does not fit */
    if (g_fail) {
        fprintf(stderr, "test_install_table: %d failed\n", g_fail);
        return 1;
    }
    printf("test_install_table: PASS\n");
    return 0;
}
