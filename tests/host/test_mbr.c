/*
 * test_mbr.c - The older partition table (kernel/block/mbr.cee) on the host: the table a USB stick comes with, an
 * extended partition's chain, volumes that have no table, and tables that must be refused; then a million tables of
 * random damage, after each of which what is accepted lies on the disk and nowhere twice.
 */

#include "harness.h"

#include <kernel/gpt.h>
#include <kernel/mbr.h>

#include <stdio.h>
#include <string.h>

#define SECTORS 100000u
#define SS 512u

static struct { uint32_t lba; uint8_t bytes[SS]; } g_at[40];   /* the sectors that are not zero */
static unsigned g_n, g_reads, g_fail;

static uint8_t *sector(uint32_t lba)
{
    for (unsigned i = 0; i < g_n; i++)
        if (g_at[i].lba == lba)
            return g_at[i].bytes;
    g_at[g_n].lba = lba;
    memset(g_at[g_n].bytes, 0, SS);
    return g_at[g_n++].bytes;
}

static int rd(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    if (count != 1 || lba >= SECTORS)
        harness_fail(__FILE__, __LINE__, "a read off the disk");
    if (++g_reads == g_fail)
        return -5;
    memset(buf, 0, SS);
    for (unsigned i = 0; i < g_n; i++)
        if (g_at[i].lba == lba)
            memcpy(buf, g_at[i].bytes, SS);
    return 0;
}

static void le32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void slot(uint32_t lba, unsigned i, uint8_t status, uint8_t type, uint32_t first, uint32_t count)
{
    uint8_t *s = sector(lba);
    s[510] = 0x55;
    s[511] = 0xaa;
    s[446 + 16 * i] = status;
    s[446 + 16 * i + 4] = type;
    le32(s + 446 + 16 * i + 8, first);
    le32(s + 446 + 16 * i + 12, count);
}

static struct gpt_table g_t;
static const char *g_why;

static uint32_t parse(void)
{
    uint8_t scratch[SS];
    g_reads = 0;
    g_why = "";
    memset(&g_t, 0xee, sizeof(g_t));
    memcpy(scratch, sector(0), SS);
    return mbr_parse(SS, SECTORS, rd, NULL, scratch, &g_t, &g_why);
}

static void reset(void) { g_n = 0; g_fail = 0; }

static bool part(unsigned i, uint32_t index, uint8_t type, uint64_t first, uint64_t count)
{
    const struct gpt_part *p = &g_t.parts[i];
    return p->index == index && p->type[0] == type && p->first_lba == first && p->last_lba == first + count - 1;
}

static void test_stick(void)
{
    reset();
    slot(0, 0, 0x80, 0x0c, 2048, SECTORS - 2048);
    le32(sector(0) + 440, 0x12345678);
    EXPECT(parse() == GPT_OK && g_t.nparts == 1 && part(0, 1, 0x0c, 2048, SECTORS - 2048));
    EXPECT(g_reads == 0);   /* the first sector is the caller's */
    char text[GPT_GUID_TEXT];
    gpt_guid_format(g_t.parts[0].uuid, text);
    EXPECT(strcmp(text, "12345678-0000-0000-0000-000000000001") == 0);
    EXPECT(g_t.backup_lba == SECTORS - 1);
}

static void test_extended(void)
{
    reset();
    slot(0, 0, 0, 0x83, 100, 100);
    slot(0, 2, 0, 0x0f, 1000, 9000);
    slot(0, 3, 0, 0x0b, 20000, 5);
    slot(1000, 0, 0, 0x83, 10, 90);
    slot(1000, 1, 0, 0x05, 200, 300);
    slot(1200, 0, 0, 0x07, 1, 50);
    slot(1200, 1, 0, 0x05, 8000, 1000);
    slot(9000, 0, 0, 0x82, 5, 995);
    EXPECT(parse() == GPT_OK && g_t.nparts == 5);
    EXPECT(part(0, 1, 0x83, 100, 100) && part(1, 4, 0x0b, 20000, 5));
    EXPECT(part(2, 5, 0x83, 1010, 90) && part(3, 6, 0x07, 1201, 50) && part(4, 7, 0x82, 9005, 995));

    slot(9000, 1, 0, 0x05, 200, 300);   /* the chain goes back: it would never end */
    EXPECT(parse() == GPT_BAD && strcmp(g_why, "the extended partition's chain is broken") == 0);
    slot(9000, 1, 0, 0x05, 8000, 300);
    EXPECT(parse() == GPT_BAD);
    slot(9000, 1, 0, 0x05, 9000, 300);  /* out of its region */
    EXPECT(parse() == GPT_BAD);
    slot(9000, 1, 0, 0x05, 8500, 300);  /* to a sector that is no table */
    EXPECT(parse() == GPT_BAD);
    slot(9000, 1, 0, 0, 0, 0);
    slot(9000, 0, 0, 0x82, 5, 996);     /* one that runs out of the region */
    EXPECT(parse() == GPT_BAD && strcmp(g_why, "a partition is not on the disk") == 0);
    slot(9000, 0, 0, 0x82, 5, 995);
    for (g_fail = 1; g_fail <= 3; g_fail++)
        EXPECT(parse() == GPT_IO);
    EXPECT(parse() == GPT_OK);
    g_fail = 0;

    reset();
    slot(0, 0, 0, 0x05, 1000, 9000);    /* a region nobody has divided */
    EXPECT(parse() == GPT_OK && g_t.nparts == 0);

    reset();                            /* more than a table holds: as many as it does */
    slot(0, 0, 0, 0x05, 1000, 90000);
    for (uint32_t i = 0; i < 39; i++) {
        slot(1000 + 100 * i, 0, 0, 0x83, 1, 50);
        slot(1000 + 100 * i, 1, 0, 0x05, 100 * (i + 1), 100);
    }
    EXPECT(parse() == GPT_OK && g_t.nparts == GPT_MAX_PARTS && part(31, 36, 0x83, 4101, 50));
}

static void test_none(void)
{
    reset();
    sector(0);
    EXPECT(parse() == GPT_NONE);                     /* blank */
    sector(0)[510] = 0x55;
    sector(0)[511] = 0xaa;
    EXPECT(parse() == GPT_NONE && g_t.nparts == 0);  /* signed, and empty */
    slot(0, 0, 0x33, 0x0c, 2048, 100);
    EXPECT(parse() == GPT_NONE);                     /* code where the table would be */

    /* A FAT volume with no table round it, whatever its boot code looks like. */
    reset();
    slot(0, 0, 0x80, 0x0c, 2048, 100);
    uint8_t *b = sector(0);
    memcpy(b, "\xeb\x3c\x90MSDOS5.0\x00\x02\x08", 14);
    b[21] = 0xf8;
    EXPECT(parse() == GPT_NONE);
    b[12] = 0;   /* a boot loader that begins with a jump and describes no volume */
    EXPECT(parse() == GPT_OK && g_t.nparts == 1);
    memcpy(b, "\xeb\x76\x90" "EXFAT   ", 11);
    EXPECT(parse() == GPT_NONE);
}

static void test_refused(void)
{
    reset();
    slot(0, 0, 0, 0x0c, 0, 100);         /* over the table itself */
    EXPECT(parse() == GPT_BAD);
    slot(0, 0, 0, 0x0c, 2048, SECTORS - 2047);
    EXPECT(parse() == GPT_BAD);
    slot(0, 0, 0, 0x0c, 0xffffffff, 0xffffffff);
    EXPECT(parse() == GPT_BAD && strcmp(g_why, "a partition is not on the disk") == 0);
    slot(0, 0, 0, 0x0c, 2048, 1000);
    slot(0, 1, 0, 0x83, 3047, 1000);
    EXPECT(parse() == GPT_BAD && strcmp(g_why, "two partitions overlap") == 0);
    slot(0, 1, 0, 0x05, 3047, 1000);     /* and with an extended region */
    EXPECT(parse() == GPT_BAD);
    slot(0, 1, 0, 0x83, 3048, 1000);
    EXPECT(parse() == GPT_OK && g_t.nparts == 2);
}

static uint32_t g_rng = 2463534242u;

static uint32_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void test_damage(void)
{
    static const uint8_t types[] = { 0, 0x05, 0x0f, 0x85, 0x0c, 0x83, 0x07, 0x05 };
    unsigned accepted = 0;
    for (unsigned round = 0; round < 1000000; round++) {
        reset();
        uint32_t base = 1 + next() % 1000;
        for (unsigned i = 0; i < 4; i++)
            slot(0, i, 0, types[next() % 8], i == 0 ? base : next() % (SECTORS + 100), 1 + next() % 30000);
        for (uint32_t k = 0; k < 6; k++)
            for (unsigned i = 0; i < 2; i++)
                slot(k == 0 ? base : base + 10 * k, i, 0, types[next() % 8], next() % 8 == 0 ? next() : 10 * (next() % 9),
                     1 + next() % 40);
        if (parse() != GPT_OK)
            continue;
        accepted++;
        bool right = g_t.nparts <= GPT_MAX_PARTS;
        for (unsigned i = 0; i < g_t.nparts && right; i++) {
            const struct gpt_part *p = &g_t.parts[i];
            right = p->first_lba > 0 && p->first_lba <= p->last_lba && p->last_lba < SECTORS && p->index > 0;
            for (unsigned j = 0; j < i; j++)
                right &= p->index != g_t.parts[j].index &&
                         (p->first_lba > g_t.parts[j].last_lba || p->last_lba < g_t.parts[j].first_lba);
        }
        EXPECT(right);
    }
    EXPECT(accepted > 1000);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "a USB stick's table", test_stick },
        { "an extended partition", test_extended },
        { "disks with no table", test_none },
        { "tables refused", test_refused },
        { "a million damaged tables", test_damage },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
