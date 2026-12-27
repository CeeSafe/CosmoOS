/*
 * test_start_programs.c - the machine's setting that only signed programs run (boot/uefi/programs.cee;
 * docs/boot/design.md, "Signed programs"), the C generated from it built for the host. The firmware is the test's: one
 * variable, by UEFI's rules, and a keyboard. Every state that the variable can be in meets every wish.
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
static unsigned g_writes, g_asked;
static bool g_dead;
static jmp_buf g_end;
static char g_said[600];
static char g_wish;                     /* \cosmo.run's word, 0: no such file */
static char g_early, g_key;             /* a key from before the question, and the answer */
static uint8_t g_tar[3 * 512];

static bool ours(const CHAR16 *name, const EFI_GUID *vendor)
{
    static const char want[] = "CosmoPrograms";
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
    CHECK(attributes == KEPT && size == 1);
    v.there = true, v.attributes = attributes, v.size = size;
    memcpy(v.data, data, size);
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI key(void *self, uint16_t *out)
{
    char c = g_early ? g_early : strstr(g_said, "Press Y") != NULL && g_asked++ >= 3 ? g_key : 0;
    CHECK(self != NULL);
    g_early = 0;
    if (c == 0)
        return EFI_NOT_READY;
    out[0] = 0, out[1] = (uint16_t)c;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI stall(UINTN us) { CHECK(us == 50000); return EFI_SUCCESS; }

static struct { void *reset; EFI_STATUS (EFIAPI *read)(void *, uint16_t *); } g_keys = { NULL, key };
static EFI_RUNTIME_SERVICES_HEAD g_runtime = { .GetVariable = get, .SetVariable = set };
static EFI_BOOT_SERVICES g_boot;
static EFI_SYSTEM_TABLE g_table = { .ConIn = (void *)&g_keys, .RuntimeServices = (void *)&g_runtime };
EFI_SYSTEM_TABLE *g_st = &g_table;
EFI_BOOT_SERVICES *g_bs = &g_boot;

EFI_STATUS read_boot_file(unsigned which, uint32_t kind, bool *fallback, uint8_t **out, size_t *out_size)
{
    static uint8_t file[512];
    (void)kind;
    CHECK(which == BOOT_FILE_PROGRAMS && fallback == NULL);
    if (g_wish == 0)
        return EFI_NOT_FOUND;
    memcpy(file, "COSMORUN", 8);
    file[8] = (uint8_t)g_wish;
    *out = file;
    *out_size = sizeof(file);
    return EFI_SUCCESS;
}
void lputs(const char *s) { snprintf(g_said + strlen(g_said), sizeof(g_said) - strlen(g_said), "%s", s); }
void die(const char *what, EFI_STATUS st)
{
    snprintf(g_said, sizeof(g_said), "%s", what);
    CHECK(EFI_ERROR(st));
    g_dead = true;
    longjmp(g_end, 1);
}

/* One start with this wish and this key pressed: 's' when the kernel is told, 'a' when not, 0 when nothing starts. */
static bool g_list = true;
static char starts(char wish, char pressed)
{
    static char line[] = "root=boot-disk";
    uint8_t *text = (uint8_t *)line;
    size_t length = strlen(line);
    memset(g_tar, 0, sizeof(g_tar));
    strcpy((char *)g_tar, g_list ? "programs" : "init");
    strcpy((char *)g_tar + 124, "00000000001");
    g_wish = wish, g_key = pressed, g_asked = 0;
    g_dead = false, g_writes = 0, g_said[0] = '\0';
    if (setjmp(g_end) == 0)
        start_programs(&text, &length, g_tar, sizeof(g_tar));
    if (g_dead)
        return 0;
    if (length == strlen(line) && text == (uint8_t *)line)
        return 'a';
    CHECK(length == 30 && memcmp(text, "programs=signed root=boot-disk", 30) == 0);
    return 's';
}

static void holds(uint32_t attributes, UINTN size, uint8_t n)
{
    v.there = true, v.attributes = attributes, v.size = size;
    memset(v.data, 0, sizeof(v.data));
    v.data[0] = n;
}
static bool stored(void) { return v.there && v.attributes == KEPT && v.size == 1 && v.data[0] == 1; }

/* It is turned on by a word, and off only with a key at the machine. */
static void test_wishes(void)
{
    static const char wishes[] = { 0, 'x', 's', 'a' }, keys[] = { 0, 'n', 'y', 'Y' };
    for (unsigned on = 0; on < 2; on++)
        for (unsigned w = 0; w < 4; w++)
            for (unsigned k = 0; k < 4; k++) {
                v.there = false;
                if (on)
                    holds(KEPT, 1, 1);
                g_early = 'y';                          /* from before the question: it is no answer */
                bool off = on && wishes[w] == 'a' && k >= 2, now = (on && !off) || wishes[w] == 's';
                CHECK(starts(wishes[w], keys[k]) == (now ? 's' : 'a'));
                CHECK(stored() == now && v.there == now && g_writes == (now != (on != 0)));
                CHECK((strstr(g_said, "Press Y") != NULL) == (on && wishes[w] == 'a'));
            }
    g_early = 0;
    holds(KEPT, 1, 1);
    g_table.ConIn = NULL;
    CHECK(starts('a', 'y') == 's' && stored());
    g_table.ConIn = (void *)&g_keys;
}

/* What a running system made is not the setting, and does not stand in its way. */
static void test_not_the_setting(void)
{
    static const struct { uint32_t attributes; UINTN size; } odd[] = {
        { OPEN, 1 }, { 2, 1 }, { KEPT, 0 }, { KEPT, 2 }, { KEPT, 16 }, { OPEN, 16 },
    };
    for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
        holds(odd[i].attributes, odd[i].size, 1);
        CHECK(starts(0, 0) == 'a' && !v.there);
        holds(odd[i].attributes, odd[i].size, 1);
        CHECK(starts('s', 0) == 's' && stored());
        CHECK(starts(0, 0) == 's' && stored());
    }
}

/* A setting that can't be read may be on: nothing starts, and it stays. A firmware without variables has none. */
static void test_not_readable(void)
{
    static const EFI_STATUS errors[] = { EFI_DEVICE_ERROR, EFI_SECURITY_VIOLATION, EFI_INVALID_PARAMETER };
    for (unsigned i = 0; i < 3; i++) {
        holds(KEPT, 1, 1);
        g_read = errors[i];
        CHECK(starts(0, 0) == 0 && strstr(g_said, "could not be read") != NULL && g_writes == 0);
        CHECK(starts('a', 'y') == 0 && starts('s', 0) == 0 && g_writes == 0);
        g_read = 0;
        CHECK(stored());
    }
    v.there = false;
    g_read = g_write = EFI_UNSUPPORTED;
    CHECK(starts(0, 0) == 'a' && g_said[0] == '\0');
    CHECK(starts('s', 0) == 's' && strstr(g_said, "the firmware did not keep the setting") != NULL);
    g_read = g_write = 0;
    g_table.RuntimeServices = NULL;
    CHECK(starts('s', 0) == 's' && starts(0, 0) == 'a' && g_writes == 0);
    g_table.RuntimeServices = (void *)&g_runtime;
}

/* A system from before the setting would run anything: it does not start. */
static void test_older(void)
{
    g_list = false;
    v.there = false;
    CHECK(starts(0, 0) == 'a');
    holds(KEPT, 1, 1);
    CHECK(starts(0, 0) == 0 && stored() && starts('a', 'y') == 'a' && !v.there);
    g_list = true;
}

int main(void)
{
    g_boot.Stall = stall;
    test_wishes();
    test_not_the_setting();
    test_not_readable();
    test_older();
    printf("host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures != 0;
}
