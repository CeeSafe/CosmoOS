/*
 * test_reloc_x86_64.c - Host test of the x86-64 module relocation patcher
 * (kernel/arch/x86_64/modreloc.cee): each type the loader supports, its
 * 32-bit range checks, the section and symbol bounds, NONE skipped and other
 * types refused, each refusal's reason. The expected values are computed
 * here as the psABI defines them (S + A, S + A - P). ASan/UBSan. Runs on any
 * host: the patcher is arithmetic over a buffer.
 */

#include "harness.h"

#include <kernel/elf64.h>
#include <kernel/errno.h>
#include <arch/module.h>

#include <stdio.h>
#include <string.h>

static int g_failures;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        if (!(c)) {                                                                       \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                         \
            g_failures++;                                                                 \
        }                                                                                 \
    } while (0)

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static uint64_t info(uint32_t sym, uint32_t type) { return ((uint64_t)sym << 32) | type; }

/* One entry applied to a zeroed 64-byte section; its result, and `why`. */
static uint8_t g_section[64];
static int one(uint64_t off, uint32_t sym, uint32_t type, int64_t addend, const uintptr_t *syms, size_t nr,
               const char **why)
{
    memset(g_section, 0, sizeof(g_section));
    struct elf64_rela r = { .r_offset = off, .r_info = info(sym, type), .r_addend = addend };
    *why = "";
    return arch_module_reloc((vaddr_t)g_section, sizeof(g_section), &r, 1, syms, nr, why);
}

int main(void)
{
    const char *why = "";
    uintptr_t base = (uintptr_t)g_section;
    uintptr_t syms[6] = {
        0x12345678u,                  /* 0: fits 32 and 32S */
        base + 0x100,                 /* 1: near the section, for PC32 */
        (uintptr_t)-16,               /* 2: -16 as 32S; too big for 32 */
        0x80000000u,                  /* 3: fits 32, not 32S */
        (uintptr_t)1 << 32,           /* 4: fits neither */
        base + ((uintptr_t)1 << 33),  /* 5: too far for PC32 */
    };

    /* R_X86_64_64: S + A, eight bytes */
    CHECK(one(16, 1, R_X86_64_64, 4, syms, 6, &why) == 0 && rd64(g_section + 16) == (uint64_t)(base + 0x104));
    CHECK(one(56, 2, R_X86_64_64, -1, syms, 6, &why) == 0 && rd64(g_section + 56) == (uint64_t)-17);

    /* PC32 and PLT32: S + A - P, signed */
    CHECK(one(8, 1, R_X86_64_PC32, -4, syms, 6, &why) == 0 && rd32(g_section + 8) == (uint32_t)(0x100 - 4 - 8));
    CHECK(one(8, 1, R_X86_64_PLT32, -4, syms, 6, &why) == 0 && rd32(g_section + 8) == (uint32_t)(0x100 - 4 - 8));
    CHECK(one(8, 5, R_X86_64_PC32, 0, syms, 6, &why) == -ERANGE && strcmp(why, "relocation overflow (32S/PC32)") == 0);

    /* 32: S + A, unsigned; 32S: signed */
    CHECK(one(0, 0, R_X86_64_32, 2, syms, 6, &why) == 0 && rd32(g_section) == 0x1234567Au);
    CHECK(one(0, 3, R_X86_64_32, 0, syms, 6, &why) == 0 && rd32(g_section) == 0x80000000u);
    CHECK(one(0, 4, R_X86_64_32, -1, syms, 6, &why) == 0 && rd32(g_section) == 0xFFFFFFFFu);
    CHECK(one(0, 4, R_X86_64_32, 0, syms, 6, &why) == -ERANGE && strcmp(why, "relocation overflow (32)") == 0);
    CHECK(one(0, 2, R_X86_64_32, 0, syms, 6, &why) == -ERANGE && strcmp(why, "relocation overflow (32)") == 0);
    CHECK(one(60, 2, R_X86_64_32S, 0, syms, 6, &why) == 0 && rd32(g_section + 60) == (uint32_t)-16);
    CHECK(one(0, 3, R_X86_64_32S, -1, syms, 6, &why) == 0 && rd32(g_section) == 0x7FFFFFFFu);
    CHECK(one(0, 3, R_X86_64_32S, 0, syms, 6, &why) == -ERANGE &&
          strcmp(why, "relocation overflow (32S/PC32)") == 0);

    /* bounds: the last word fits exactly; one byte more, or past the end, does not */
    CHECK(one(60, 0, R_X86_64_32, 0, syms, 6, &why) == 0);
    CHECK(one(61, 0, R_X86_64_32, 0, syms, 6, &why) == -EINVAL &&
          strcmp(why, "relocation offset outside its section") == 0);
    CHECK(one(57, 0, R_X86_64_64, 0, syms, 6, &why) == -EINVAL);
    CHECK(one(65, 0, R_X86_64_32, 0, syms, 6, &why) == -EINVAL);
    CHECK(one((uint64_t)-1, 0, R_X86_64_32, 0, syms, 6, &why) == -EINVAL);
    CHECK(one(0, 6, R_X86_64_32, 0, syms, 6, &why) == -EINVAL &&
          strcmp(why, "relocation symbol index out of range") == 0);

    /* NONE is skipped whatever it names; anything else is refused */
    CHECK(one(1000, 99, R_X86_64_NONE, 0, syms, 6, &why) == 0 && why[0] == '\0');
    CHECK(one(0, 0, 3 /* GOT32 */, 0, syms, 6, &why) == -ENOEXEC && strcmp(why, "unsupported relocation type") == 0);

    /* several entries: all applied in order; the first refusal stops the rest */
    memset(g_section, 0, sizeof(g_section));
    struct elf64_rela r[3] = {
        { .r_offset = 0, .r_info = info(0, R_X86_64_32), .r_addend = 0 },
        { .r_offset = 8, .r_info = info(4, R_X86_64_32), .r_addend = 0 },
        { .r_offset = 16, .r_info = info(0, R_X86_64_32), .r_addend = 0 },
    };
    CHECK(arch_module_reloc((vaddr_t)g_section, sizeof(g_section), r, 3, syms, 6, &why) == -ERANGE);
    CHECK(rd32(g_section) == 0x12345678u && rd32(g_section + 16) == 0);
    CHECK(arch_module_reloc((vaddr_t)g_section, sizeof(g_section), r, 0, syms, 6, &why) == 0);

    if (g_failures) {
        printf("reloc-x86_64                  FAIL (%d)\n", g_failures);
        return 1;
    }
    printf("reloc-x86_64                  ok\n");
    return 0;
}
