/*
 * test_floor.c - the oldest system that the loader still starts (boot/uefi/floor.cee; docs/boot/design.md, "Older
 * systems"), the C generated from it built for the host. The firmware is the test's: one variable, by UEFI's rules.
 * Every state that the variable can be in is met by every version, with every version said to have completed a boot.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loader.h"

static int failures;
#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

enum { KEPT = 1 | 2, OPEN = KEPT | 4 };   /* EFI_VARIABLE_NON_VOLATILE | BOOTSERVICE_ACCESS, and RUNTIME_ACCESS */

static struct { bool there; uint32_t attributes; UINTN size; uint8_t data[16]; } v;
static EFI_STATUS g_read, g_write;      /* what the firmware answers instead */
static unsigned g_writes;
static bool g_dead;
static jmp_buf g_end;
static char g_said[400];
static uint8_t g_file[600];
static size_t g_file_size;              /* 0: no \cosmo.ver */

static bool ours(const CHAR16 *name, const EFI_GUID *vendor)
{
    static const char want[] = "CosmoFloor";
    for (unsigned i = 0; i < sizeof(want); i++)
        if (name[i] != (CHAR16)want[i])
            return false;
    return vendor->Data1 == 0xc05305ec;
}

static EFI_STATUS EFIAPI get(CHAR16 *name, EFI_GUID *vendor, uint32_t *attributes, UINTN *size, void *data)
{
    CHECK(ours(name, vendor));
    if (g_read != 0)
        return g_read;
    if (!v.there)
        return EFI_NOT_FOUND;
    UINTN room = *size;
    *size = v.size;
    if (attributes != NULL)
        *attributes = v.attributes;
    if (room < v.size)
        return EFI_BUFFER_TOO_SMALL;
    memcpy(data, v.data, v.size);
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI set(CHAR16 *name, EFI_GUID *vendor, uint32_t attributes, UINTN size, void *data)
{
    CHECK(ours(name, vendor));
    g_writes++;
    if (g_write != 0)
        return g_write;
    if (attributes == 0 || size == 0) {
        if (!v.there)
            return EFI_NOT_FOUND;
        v.there = false;
        return EFI_SUCCESS;
    }
    if (v.there && v.attributes != attributes)
        return EFI_INVALID_PARAMETER;
    CHECK(attributes == KEPT && size == 4);
    v.there = true, v.attributes = attributes, v.size = size;
    memcpy(v.data, data, size);
    return EFI_SUCCESS;
}

static EFI_RUNTIME_SERVICES_HEAD g_runtime = { .GetVariable = get, .SetVariable = set };
static EFI_SYSTEM_TABLE g_table = { .RuntimeServices = (void *)&g_runtime };
EFI_SYSTEM_TABLE *g_st = &g_table;

EFI_STATUS read_boot_file(unsigned which, uint32_t kind, bool *fallback, uint8_t **out, size_t *out_size)
{
    (void)kind;
    CHECK(which == BOOT_FILE_VERSION && fallback == NULL);
    if (g_file_size == 0)
        return EFI_NOT_FOUND;
    *out = g_file;
    *out_size = g_file_size;
    return EFI_SUCCESS;
}
void lputs(const char *s) { snprintf(g_said + strlen(g_said), sizeof(g_said) - strlen(g_said), "%s", s); }
void die(const char *what, EFI_STATUS st) { (void)what; CHECK(EFI_ERROR(st)); g_dead = true; longjmp(g_end, 1); }

static uint32_t stored(void) { uint32_t n; memcpy(&n, v.data, 4); return v.there && v.size == 4 && v.attributes == KEPT ? n : 0; }

/* One start of a system of this version, where `done` is what \cosmo.ver says (no file for 0): whether it goes on. */
static bool starts(uint32_t version, uint32_t done)
{
    g_file_size = done != 0 ? 512 : 0;
    memset(g_file, 0, sizeof(g_file));
    memcpy(g_file, "COSMOVER", 8);
    memcpy(g_file + 8, &done, 4);
    done = ~done;
    memcpy(g_file + 12, &done, 4);
    g_dead = false, g_writes = 0, g_said[0] = '\0';
    if (setjmp(g_end) == 0)
        start_floor(version);
    return !g_dead;
}

static void holds(uint32_t attributes, UINTN size, uint32_t n)
{
    v.there = true, v.attributes = attributes, v.size = size;
    memset(v.data, 0, sizeof(v.data));
    memcpy(v.data, &n, 4);
}

static void every_version(void)
{
    for (uint32_t floor = 0; floor < 4; floor++)
        for (uint32_t version = 0; version < 4; version++)
            for (uint32_t done = 0; done < 5; done++) {
                v.there = false;
                if (floor != 0)
                    holds(KEPT, 4, floor);
                bool on = starts(version, done);
                CHECK(on == (version >= floor));
                uint32_t next = done < version ? done : version;
                uint32_t want = on && next > floor ? next : floor;
                CHECK(stored() == want && g_writes == (want != floor));
                CHECK((g_said[0] != '\0') == (!on || want != floor));
                CHECK(want == floor || strstr(g_said, "from now on this machine starts no system") != NULL);
                CHECK(on || strstr(g_said, "starts none below") != NULL);
            }
}

/* What this function did not write: it refuses nothing, and is out of the way. */
static void not_the_floor(void)
{
    static const struct { uint32_t attributes; UINTN size; } odd[] = {
        { OPEN, 4 }, { 2, 4 }, { KEPT, 3 }, { KEPT, 5 }, { KEPT, 16 }, { OPEN, 16 }, { OPEN, 1 },
    };
    for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
        holds(odd[i].attributes, odd[i].size, 9);
        CHECK(starts(1, 0) && !v.there);
        holds(odd[i].attributes, odd[i].size, 9);
        CHECK(starts(2, 2) && stored() == 2);
        CHECK(!starts(1, 2) && stored() == 2);
    }
}

/* A floor that can't be read: nothing starts, and it stays. A firmware that has no variables has no floor. */
static void not_readable(void)
{
    static const EFI_STATUS errors[] = { EFI_DEVICE_ERROR, EFI_SECURITY_VIOLATION, EFI_INVALID_PARAMETER };
    for (unsigned i = 0; i < 3; i++) {
        holds(KEPT, 4, 2);
        g_read = errors[i];
        CHECK(!starts(1, 0) && !starts(3, 3) && g_writes == 0);
        g_read = 0;
        CHECK(stored() == 2);
    }
    v.there = false;
    g_read = g_write = EFI_UNSUPPORTED;
    CHECK(starts(0, 0) && g_said[0] == '\0');
    CHECK(starts(2, 2) && strstr(g_said, "did not keep the security version 2; the lowest that starts stays 0") != NULL);
    g_read = g_write = 0;
    g_table.RuntimeServices = NULL;
    CHECK(starts(2, 2) && g_writes == 0);
    g_table.RuntimeServices = (void *)&g_runtime;
}

/* A \cosmo.ver that is not one. */
static void not_a_version(void)
{
    for (unsigned at = 0; at < 16; at++) {
        v.there = false;
        starts(0, 2);
        g_file[at] ^= 0x10;
        start_floor(3);
        CHECK(!v.there && !g_dead);
    }
    starts(0, 2);
    g_file_size = 15;
    start_floor(3);
    CHECK(!v.there);
    g_file_size = 16;
    start_floor(3);
    CHECK(stored() == 2);
}

int main(void)
{
    every_version();
    not_the_floor();
    not_readable();
    not_a_version();
    printf("host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures != 0;
}
