/*
 * test_smbios.c - What the firmware says the machine is
 * (drivers/acpi/smbios.cee), over a firmware's memory that the test writes:
 * the system table, its configuration table, the entry points and the
 * structures.
 *
 *   refused   no system table, no tables, damaged entry points: nothing kept,
 *             and one line says which
 *   version3  every field of a table, to the byte; the table's end
 *   version2  the older entry point, a UUID in the older order
 *   strings   numbers of strings that are not there, blank ones, none
 *   short     a table cut at every length, and structures of every length
 *   noise     20,000 tables with bytes changed: nothing read outside them
 *             (ASan: the kernel's copy is an allocation of its own)
 */

#include "harness.h"

#include <kernel/bootinfo.h>
#include <kernel/kmalloc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void smbios_note(void);
void smbios_init(void);
const char *smbios_field_name(uint32_t i);
bool smbios_field_secret(uint32_t i);
int32_t smbios_field_text(uint32_t i, uint8_t *out, size_t room);
size_t smbios_raw(bool entry, const uint8_t **at);

/* ---- the machine ---- */

#define MEMORY 0x80000u
#define SYSTEM 0x1000u
#define CONFIG 0x2000u
#define ENTRY2 0x3003u   /* they need no alignment */
#define ENTRY3 0x3101u
#define TABLE 0x4001u

static uint8_t g_mem[MEMORY];
static struct cosmoboot_info g_info;
static char g_line[256];
static void *g_copy;
static long g_live;

const struct cosmoboot_info *bootinfo_get(void) { return &g_info; }
const void *acpi_map(paddr_t pa, size_t len)
{
    return len != 0 && pa < MEMORY && len <= MEMORY - pa ? g_mem + pa : NULL;
}
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    g_live++;
    return g_copy = malloc(size);
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}
static void on_klog(int level, const char *line)
{
    (void)level;
    snprintf(g_line, sizeof(g_line), "%s", line);
}

static void put(uint32_t at, uint64_t v, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++)
        g_mem[at + i] = (uint8_t)(v >> (8 * i));
}
static void seal(uint32_t from, uint32_t len, uint32_t at)
{
    uint8_t s = 0;
    g_mem[at] = 0;
    for (uint32_t i = 0; i < len; i++)
        s = (uint8_t)(s + g_mem[from + i]);
    g_mem[at] = (uint8_t)-s;
}

static const uint8_t GUID2[16] = { 0x31, 0x2d, 0x9d, 0xeb, 0x88, 0x2d, 0xd3, 0x11, 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d };
static const uint8_t GUID3[16] = { 0x44, 0x15, 0xfd, 0xf2, 0x94, 0x97, 0x2c, 0x4a, 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 };

/* The system table with an entry that is none of ours and those asked for. */
static void system_table(bool two, bool three)
{
    unsigned n = 1;
    memset(g_mem, 0, TABLE);
    memcpy(g_mem + SYSTEM, "IBI SYST", 8);
    memset(g_mem + CONFIG, 0x5a, 24);
    if (two) {
        memcpy(g_mem + CONFIG + 24 * n, GUID2, 16);
        put(CONFIG + 24 * n++ + 16, ENTRY2, 8);
    }
    if (three) {
        memcpy(g_mem + CONFIG + 24 * n, GUID3, 16);
        put(CONFIG + 24 * n++ + 16, ENTRY3, 8);
    }
    put(SYSTEM + 104, n, 8);
    put(SYSTEM + 112, CONFIG, 8);
    g_info.firmware_system_table = SYSTEM;
}

static void entry2(uint32_t len, uint8_t major, uint8_t minor)
{
    memset(g_mem + ENTRY2, 0, 31);
    memcpy(g_mem + ENTRY2, "_SM_", 4);
    g_mem[ENTRY2 + 5] = 31;
    g_mem[ENTRY2 + 6] = major;
    g_mem[ENTRY2 + 7] = minor;
    memcpy(g_mem + ENTRY2 + 16, "_DMI_", 5);
    put(ENTRY2 + 22, len, 2);
    put(ENTRY2 + 24, TABLE, 4);
    seal(ENTRY2 + 16, 15, ENTRY2 + 21);
    seal(ENTRY2, 31, ENTRY2 + 4);
}

static void entry3(uint32_t room)
{
    memset(g_mem + ENTRY3, 0, 32);
    memcpy(g_mem + ENTRY3, "_SM3_", 5);
    g_mem[ENTRY3 + 6] = 24;
    g_mem[ENTRY3 + 7] = 3;
    g_mem[ENTRY3 + 8] = 2;
    put(ENTRY3 + 12, room, 4);
    put(ENTRY3 + 16, TABLE, 8);
    seal(ENTRY3, 24, ENTRY3 + 5);
}

static uint32_t g_end;   /* where the next structure goes */
static void structure(uint8_t kind, const uint8_t *body, unsigned len, const char *strings)
{
    uint8_t *p = g_mem + g_end;
    p[0] = kind;
    p[1] = (uint8_t)(4 + len);
    p[2] = p[3] = kind;
    memcpy(p + 4, body, len);
    p += 4 + len;
    /* `strings` ends each in a zero, and the literal's own zero is the list's. */
    size_t n = 0;
    while (strings[n] != '\0')
        n += strlen(strings + n) + 1;
    if (n == 0)
        n = 1;   /* no strings: two zeros all the same */
    memcpy(p, strings, n);
    p[n] = 0;
    g_end = (uint32_t)(p + n + 1 - g_mem);
}

/* A whole machine; its table's length. */
static uint32_t machine(void)
{
    static const uint8_t uuid[16] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    uint8_t bios[20] = { 1, 2, 0, 0xe8, 3 }, sys[23] = { 1, 2, 3, 4 }, board[11] = { 1, 2, 3, 4, 5 };
    uint8_t chassis[17] = { 1, 0x80 | 17, 2, 3, 4 };
    bios[16] = 4, bios[17] = 11;
    memcpy(sys + 4, uuid, 16);
    sys[20] = 6, sys[21] = 5, sys[22] = 6;
    g_end = TABLE;
    structure(0, bios, sizeof(bios), "Firm Inc.\0F.42\00006/01/2026\0");
    structure(1, sys, sizeof(sys), "Amazon EC2\0m7g.large\0v1\0ec2-1234\0sku\0family\0");
    structure(2, board, sizeof(board), "Board Co\0B1\0rev 2\0bs-9\0tag\0");
    structure(3, chassis, sizeof(chassis), "Case Co\0cv\0cs-7\0ct\0");
    structure(1, sys, sizeof(sys), "second\0never read\0");
    structure(127, sys, 0, "");
    return g_end - TABLE;
}

/* Field `name`'s text, or NULL. */
static const char *field(const char *name)
{
    static char text[4096];
    for (uint32_t i = 0; smbios_field_name(i) != NULL; i++)
        if (strcmp(smbios_field_name(i), name) == 0) {
            int32_t n = smbios_field_text(i, (uint8_t *)text, sizeof(text) - 1);
            if (n < 0)
                return NULL;
            text[n] = '\0';
            return text;
        }
    EXPECT(!"no such field");
    return NULL;
}
static bool says(const char *name, const char *want)
{
    const char *got = field(name);
    if (got == NULL || want == NULL ? got == want : strcmp(got, want) == 0)
        return true;
    printf("  %s: '%s', not '%s'\n", name, got ? got : "(none)", want ? want : "(none)");
    return false;
}

/* ---- the tests ---- */

static void start(void)
{
    if (g_copy != NULL)
        kfree(g_copy);   /* what the last start kept: the kernel has one */
    g_copy = NULL;
    g_line[0] = '\0';
    g_info.hhdm_base = (uintptr_t)g_mem;
    g_info.hhdm_size = MEMORY;
    smbios_note();
    uint8_t was[24 * 4];
    memcpy(was, g_mem + CONFIG, sizeof(was));
    memset(g_mem + CONFIG, 0xa5, sizeof(was));   /* it lay in memory that the kernel has given out since */
    smbios_init();
    memcpy(g_mem + CONFIG, was, sizeof(was));
}

static void test_refused(void)
{
    const uint8_t *at;
    static const char none[] = "smbios: the firmware has no tables";
    g_info.firmware_system_table = 0;
    start();
    EXPECT(strcmp(g_line, none) == 0);
    system_table(false, false);
    start();
    EXPECT(strcmp(g_line, none) == 0);
    system_table(true, true);
    entry3(machine());
    g_mem[SYSTEM] ^= 1;   /* not a system table */
    start();
    EXPECT(strcmp(g_line, none) == 0);
    g_mem[SYSTEM] ^= 1;
    put(SYSTEM + 104, 1u << 20, 8);   /* a count that cannot be */
    start();
    EXPECT(strcmp(g_line, none) == 0);
    put(SYSTEM + 104, 3, 8);
    put(SYSTEM + 112, MEMORY - 8, 8);   /* a configuration table outside memory */
    start();
    EXPECT(strcmp(g_line, none) == 0);

    /* Each byte of either entry point matters to its sum. */
    for (unsigned i = 0; i < 24; i++) {
        system_table(false, true);
        entry3(machine());
        g_mem[ENTRY3 + i] ^= 0x10;
        start();
        EXPECT(strncmp(g_line, "smbios: the tables at 0x3101 are unusable", 41) == 0);
        EXPECT(smbios_raw(false, &at) == 0 && smbios_raw(true, &at) == 0 && field("sys_vendor") == NULL);
        EXPECT(g_live == 0);
    }
    for (unsigned i = 0; i < 31; i++) {
        system_table(true, false);
        entry2(machine(), 2, 8);
        g_mem[ENTRY2 + i] ^= 0x10;
        start();
        EXPECT(strncmp(g_line, "smbios: the tables at 0x3003 are unusable", 41) == 0 && g_live == 0);
    }
    system_table(false, true);
    entry3(100);
    put(ENTRY3 + 16, MEMORY - 50, 8);   /* a table that runs out of memory */
    seal(ENTRY3, 24, ENTRY3 + 5);
    start();
    EXPECT(strncmp(g_line, "smbios: the tables at", 21) == 0 && smbios_raw(false, &at) == 0 && g_live == 0);
}

static void test_version3(void)
{
    const uint8_t *at;
    system_table(true, true);   /* the newer one counts */
    uint32_t len = machine();
    memset(g_mem + g_end, 0xee, 1000);
    entry3(len + 1000);         /* 3.x gives a most, not a length */
    start();
    EXPECT(strcmp(g_line, "smbios: 3.2, Amazon EC2 m7g.large, firmware Firm Inc. F.42") == 0);
    EXPECT(says("bios_vendor", "Firm Inc.") && says("bios_version", "F.42") && says("bios_date", "06/01/2026"));
    EXPECT(says("bios_release", "4.11"));
    EXPECT(says("sys_vendor", "Amazon EC2") && says("product_name", "m7g.large") && says("product_version", "v1"));
    EXPECT(says("product_serial", "ec2-1234") && says("product_sku", "sku") && says("product_family", "family"));
    EXPECT(says("product_uuid", "33221100-5544-7766-8899-aabbccddeeff"));
    EXPECT(says("board_vendor", "Board Co") && says("board_name", "B1") && says("board_version", "rev 2"));
    EXPECT(says("board_serial", "bs-9") && says("board_asset_tag", "tag"));
    EXPECT(says("chassis_vendor", "Case Co") && says("chassis_type", "17") && says("chassis_version", "cv"));
    EXPECT(says("chassis_serial", "cs-7") && says("chassis_asset_tag", "ct"));
    EXPECT(smbios_raw(false, &at) == len && memcmp(at, g_mem + TABLE, len) == 0);
    EXPECT(smbios_raw(true, &at) == 24 && memcmp(at, g_mem + ENTRY3, 24) == 0);

    /* The names are in order, and those that tell one machine from every other are the superuser's. */
    uint32_t n = 0, secret = 0;
    for (; smbios_field_name(n) != NULL; n++) {
        EXPECT(n == 0 || strcmp(smbios_field_name(n - 1), smbios_field_name(n)) < 0);
        const char *s = strrchr(smbios_field_name(n), '_');
        EXPECT(smbios_field_secret(n) == (strcmp(s, "_serial") == 0 || strcmp(s, "_uuid") == 0));
        secret += smbios_field_secret(n);
    }
    EXPECT(n == 21 && secret == 4 && !smbios_field_secret(n) && smbios_field_text(n, NULL, 0) == -1);

    /* A reader's room is all that is written. */
    uint8_t few[5] = { 0, 0, 0, 0, 0x77 };
    EXPECT(smbios_field_text(20, few, 4) <= 4 && memcmp(few, "Ama", 3) == 0 && few[4] == 0x77);
}

static void test_version2(void)
{
    const uint8_t *at;
    system_table(true, false);
    uint32_t len = machine();
    entry2(len, 2, 5);
    start();
    EXPECT(says("product_uuid", "00112233-4455-6677-8899-aabbccddeeff"));   /* 2.6 changed the order */
    EXPECT(smbios_raw(false, &at) == len && smbios_raw(true, &at) == 31);
    entry2(len, 2, 8);
    g_mem[ENTRY2 + 5] = 30;   /* the length that a misprint gave */
    seal(ENTRY2, 31, ENTRY2 + 4);
    start();
    EXPECT(says("sys_vendor", "Amazon EC2") && says("product_uuid", "33221100-5544-7766-8899-aabbccddeeff"));
}

static void test_strings(void)
{
    uint8_t sys[23] = { 2, 0, 9, 3 };
    system_table(false, true);
    g_end = TABLE;
    structure(1, sys, 4, "one\0   \0three\0");   /* version 2.0's: no UUID, SKU or family */
    structure(2, sys, 0, "");                     /* no fields at all: not this one */
    structure(2, sys, 4, "x\0y\0z\0");
    structure(127, sys, 0, "");
    entry3(g_end - TABLE);
    start();
    EXPECT(says("sys_vendor", "") && says("product_name", "") && says("product_version", ""));
    EXPECT(says("product_serial", "three"));
    EXPECT(says("product_uuid", NULL) && says("product_sku", NULL) && says("product_family", NULL));
    EXPECT(says("board_vendor", "y") && says("board_name", "") && says("board_asset_tag", NULL));
    EXPECT(says("bios_vendor", NULL) && says("chassis_type", NULL));
    EXPECT(strcmp(g_line, "smbios: 3.2,  , firmware  ") == 0);

    /* A UUID of zeros or of ones is none, and a release of ones. */
    uint8_t bios[20] = { 0 };
    for (int v = 0; v < 2; v++) {
        memset(sys, v ? 0xff : 0, sizeof(sys));
        memset(bios, v ? 0xff : 0, sizeof(bios));
        g_end = TABLE;
        structure(1, sys, sizeof(sys), "");
        structure(0, bios, sizeof(bios), "");
        structure(127, sys, 0, "");
        entry3(g_end - TABLE);
        start();
        EXPECT(says("product_uuid", NULL) && says("bios_release", v ? NULL : "0.0") && says("sys_vendor", ""));
    }
}

static void read_all(void)
{
    uint8_t *out = malloc(64);
    const uint8_t *at;
    size_t n = smbios_raw(false, &at);
    volatile uint8_t sink = 0;
    for (size_t i = 0; i < n; i++)
        sink ^= at[i];
    for (uint32_t i = 0; smbios_field_name(i) != NULL; i++)
        EXPECT(smbios_field_text(i, out, 64) <= 64);
    free(out);
}

static void test_short(void)
{
    system_table(true, true);
    uint32_t len = machine();
    for (uint32_t cut = 4; cut <= len; cut++) {
        const uint8_t *at;
        entry3(cut);
        start();
        EXPECT(smbios_raw(false, &at) <= cut);
        read_all();
        system_table(true, false);
        entry2(cut, 2, 8);
        start();
        EXPECT(smbios_raw(false, &at) == cut);
        read_all();
        system_table(true, true);
    }
    uint8_t body[251];
    memset(body, 1, sizeof(body));
    for (unsigned n = 0; n <= 251; n++) {
        g_end = TABLE;
        structure(1, body, n, "v\0");
        structure(127, body, 0, "");
        entry3(g_end - TABLE);
        start();
        EXPECT(says("sys_vendor", n >= 1 ? "v" : NULL) && says("product_family", n >= 23 ? "v" : NULL));
        EXPECT((field("product_uuid") != NULL) == (n >= 20));
    }
}

static void test_noise(void)
{
    uint64_t r = 0x5eed;
    system_table(false, true);
    entry3(MEMORY);   /* a most far past what is kept */
    machine();
    start();
    EXPECT(says("chassis_type", "17"));
    uint32_t len = machine();
    uint8_t *good = malloc(len);
    memcpy(good, g_mem + TABLE, len);
    for (int round = 0; round < 20000; round++) {
        memcpy(g_mem + TABLE, good, len);
        for (int k = 0; k < 1 + round % 4; k++) {
            r ^= r << 13, r ^= r >> 7, r ^= r << 17;
            g_mem[TABLE + (r >> 8) % len] = (uint8_t)(r % 3 == 0 ? 0 : r >> 40);
        }
        entry3(len);
        start();
        read_all();
    }
    free(good);
    kfree(g_copy);
    g_copy = NULL;
    EXPECT(g_live == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "refused", test_refused },
        { "version3", test_version3 },
        { "version2", test_version2 },
        { "strings", test_strings },
        { "short", test_short },
        { "noise", test_noise },
    };
    harness_klog_hook = on_klog;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
