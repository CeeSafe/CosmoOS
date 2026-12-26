/*
 * fuzz_smbios.c - The firmware's description of the machine
 * (drivers/acpi/smbios.c) against bytes a firmware, or a hypervisor that
 * means harm, could give (docs/verification/design.md;
 * docs/drivers/acpi/invariants.md AC9).
 *
 * The input is physical memory from address 4096 up: the system table, and
 * whatever it points at. Assertions: nothing outside it is read (ASan: it is
 * an allocation of the input's size), what is kept is no longer than what was
 * there, every field fits the room it was given, and the same table says the
 * same twice.
 */

#include "fuzz.h"

#include <kernel/bootinfo.h>
#include <kernel/kmalloc.h>

#include <stdlib.h>
#include <string.h>

#define BASE 4096u

void smbios_note(void);
void smbios_init(void);
const char *smbios_field_name(uint32_t i);
int32_t smbios_field_text(uint32_t i, uint8_t *out, size_t room);
size_t smbios_raw(bool entry, const uint8_t **at);

static const uint8_t *g_mem;
static size_t g_size;
static void *g_kept;
static struct cosmoboot_info g_info = { .firmware_system_table = BASE };

const struct cosmoboot_info *bootinfo_get(void) { return &g_info; }
const void *acpi_map(paddr_t pa, size_t len)
{
    return len != 0 && pa >= BASE && pa - BASE < g_size && len <= g_size - (size_t)(pa - BASE) ? g_mem + (pa - BASE) : NULL;
}
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    FUZZ_ASSERT(g_kept == NULL && size <= g_size);
    return g_kept = malloc(size);
}
void kfree(void *p) { free(p); }

size_t fuzz_max_len(void) { return 2048; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t *mem = calloc(1, BASE + size), out[40], again[40];   /* what is below BASE is memory too, and empty */
    const uint8_t *at;
    memcpy(mem + BASE, data, size);
    g_info.hhdm_base = (uintptr_t)mem;
    g_info.hhdm_size = BASE + size;
    g_mem = mem + BASE;
    g_size = size;
    smbios_note();
    smbios_init();
    size_t n = smbios_raw(false, &at);
    FUZZ_ASSERT(n <= size && (n == 0 || at == g_kept) && (n != 0) == (smbios_raw(true, &at) != 0));
    for (uint32_t i = 0; smbios_field_name(i) != NULL; i++)
        for (size_t room = 0; room <= sizeof(out); room += 20) {
            int32_t a = smbios_field_text(i, out, room), b = smbios_field_text(i, again, room);
            FUZZ_ASSERT(a == b && a <= (int32_t)room && (n != 0 || a == -1) && (a <= 0 || memcmp(out, again, (size_t)a) == 0));
        }
    free(g_kept);
    g_kept = NULL;
    free(mem);
    return 0;
}

/* Seeds: a machine by either entry point, with the sums right, and with a
 * structure's strings running to the table's end. */
size_t fuzz_seed(unsigned i, uint8_t *b, size_t cap)
{
    static const uint8_t guid[2][16] = {
        { 0x44, 0x15, 0xfd, 0xf2, 0x94, 0x97, 0x2c, 0x4a, 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 },
        { 0x31, 0x2d, 0x9d, 0xeb, 0x88, 0x2d, 0xd3, 0x11, 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d },
    };
    static const uint8_t table[] = {
        0, 24, 0, 0, 1, 2, 0, 0xe8, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 11, 0xff, 0xff, 'F', 0, 'v', 0, '1', 0, 0,
        1, 27, 1, 0, 1, 2, 3, 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 6, 0, 1, 'A', 0, 'm', 0, ' ', 0, 's', 0, 0,
        2, 9, 2, 0, 1, 1, 0, 0, 1, 'B', 0, 0,
        3, 9, 3, 0, 1, 0x81, 0, 0, 1, 'C', 0, 0,
        127, 4, 4, 0, 0, 0,
    };
    enum { CONFIG = 120, ENTRY = 144, TABLE = 176 };
    if (i >= 4 || cap < TABLE + sizeof(table))
        return 0;
    memset(b, 0, TABLE);
    memcpy(b, "IBI SYST", 8);
    b[104] = 1;
    b[112] = CONFIG;
    b[113] = BASE >> 8;
    memcpy(b + CONFIG, guid[i & 1], 16);
    b[CONFIG + 16] = ENTRY;
    b[CONFIG + 17] = BASE >> 8;
    uint8_t *e = b + ENTRY, sum = 0;
    if (i & 1) {
        memcpy(e, "_SM_\0\x1f\x02\x08", 8);
        memcpy(e + 16, "_DMI_", 5);
        e[22] = (uint8_t)sizeof(table);
        e[24] = TABLE;
        e[25] = BASE >> 8;
        for (unsigned k = 16; k < 31; k++)
            sum = (uint8_t)(sum + e[k]);
        e[21] = (uint8_t)-sum;
        sum = 0;
        for (unsigned k = 0; k < 31; k++)
            sum = (uint8_t)(sum + e[k]);
        e[4] = (uint8_t)-sum;
    } else {
        memcpy(e, "_SM3_\0\x18\x03\x02", 9);
        e[12] = (uint8_t)sizeof(table);
        e[16] = TABLE;
        e[17] = BASE >> 8;
        for (unsigned k = 0; k < 24; k++)
            sum = (uint8_t)(sum + e[k]);
        e[5] = (uint8_t)-sum;
    }
    memcpy(b + TABLE, table, sizeof(table));
    if (i >= 2)
        memset(b + TABLE + 58, 'x', sizeof(table) - 58);
    return TABLE + sizeof(table);
}
