/*
 * test_kernel_elf.c - the loader's reader of the kernel's file on the host:
 * boot/uefi/elf.cee, the C generated from it built for the host
 * (docs/boot/design.md, "Loading the kernel" and "The kernel's address").
 *
 * A good file lands in memory byte for byte, .bss and the gaps zero, at its
 * linked address with no random number; with one, at an address a multiple
 * of 64 KiB above it and inside the 1 GiB window, with the slide added to
 * the two addresses the file lists and to nothing else. Every rule of the
 * file's format refuses with its own line, a list that does not fit the
 * image stops the boot, and a file without a list runs where it was linked.
 * And where the direct map goes (loader_map_slide; "The direct map").
 */
#include "kernel_image.h"

static int failures;

#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (!(cond)) {                                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                        \
            printf(__VA_ARGS__);                                                                               \
            printf("\n");                                                                                      \
            failures++;                                                                                        \
        }                                                                                                      \
    } while (0)

static struct elf_image img;

static EFI_STATUS load(const uint8_t *f, size_t size, uint64_t random)
{
    bool fallback = false;
    ki_said[0] = 0;
    memset(&img, 0, sizeof(img));
    /* A copy of exactly `size` bytes, so that a read past it is seen. */
    uint8_t *copy = malloc(size ? size : 1);
    if (size)
        memcpy(copy, f, size);
    EFI_STATUS st = elf_load(copy, size, 62, "x86-64", random, &img, &fallback);
    free(copy);
    return st;
}

static void lands(void)
{
    uint8_t f[KI_SIZE], want[KI_SPAN];
    ki_build(f);
    memset(want, 0, sizeof(want));
    memcpy(want, f + KI_TEXT, 0x100);
    memcpy(want + 0x1000, f + KI_RODATA, 0x100);
    memcpy(want + 0x2000, f + KI_DATA, 0x100);

    CHECK(load(f, sizeof(f), 0) == 0 && ki_said[0] == 0, "a good file is refused: %s", ki_said);
    CHECK(img.virt_base == KI_BASE && img.virt_end == KI_BASE + KI_SPAN && img.entry == KI_BASE + 0x10 && img.slide == 0 &&
              img.segment_count == 3 && img.note_version == COSMOBOOT_VERSION &&
              img.security_version == KI_SECURITY && img.phys_base == (uintptr_t)ki_memory,
          "where a kernel that does not slide goes");
    CHECK(img.segments[2].vaddr == KI_BASE + 0x2000 && img.segments[2].size == 0x2000 &&
              img.segments[2].flags == (PF_R | PF_W), "the data segment");
    CHECK(memcmp(ki_memory, want, sizeof(want)) == 0, "the image is not the file's");

    uint64_t lowest = UINT64_MAX, highest = 0, distinct = 0;
    static uint8_t seen[0x4000];
    for (uint64_t r = 1; r <= 60000; r++) {
        uint64_t random = r * 0x9e3779b97f4a7c15ull;
        CHECK(load(f, sizeof(f), random) == 0, "a slide is refused: %s", ki_said);
        uint64_t s = img.slide;
        CHECK(s % 0x10000 == 0 && s + KI_SPAN <= 0x40000000, "a slide of 0x%llx", (unsigned long long)s);
        CHECK(img.virt_base == KI_BASE + s && img.virt_end == KI_BASE + s + KI_SPAN && img.entry == KI_BASE + s + 0x10 &&
                  img.segments[0].vaddr == KI_BASE + s && img.segments[2].vaddr == KI_BASE + s + 0x2000,
              "not every address moved");
        uint8_t moved[KI_SPAN];
        memcpy(moved, want, sizeof(want));
        ki64(moved, KI_WIDE, KI_BASE + 0x1008 + s);
        ki32(moved, KI_NARROW, (uint32_t)(KI_BASE + 0x3000 + s));
        CHECK(memcmp(ki_memory, moved, sizeof(moved)) == 0, "the moved image at 0x%llx", (unsigned long long)s);
        lowest = s < lowest ? s : lowest;
        highest = s > highest ? s : highest;
        distinct += seen[s / 0x10000]++ == 0;
        if (failures)
            return;
    }
    CHECK(lowest == 0 && highest == 0x3fff0000 && distinct > 15800, "0x%llx to 0x%llx, %llu of 16384 places",
          (unsigned long long)lowest, (unsigned long long)highest, (unsigned long long)distinct);
}

/* The file with one field changed is refused, saying `why`. */
static void refused(size_t at, unsigned bytes, uint64_t value, uint64_t random, const char *why)
{
    uint8_t f[KI_SIZE];
    ki_build(f);
    memcpy(f + at, &value, bytes);
    EFI_STATUS st = load(f, sizeof(f), random);
    CHECK(EFI_ERROR(st) && strstr(ki_said, why) != NULL, "0x%zx = 0x%llx: 0x%llx, \"%s\", not \"%s\"", at,
          (unsigned long long)value, (unsigned long long)st, ki_said, why);
}

static void rules(void)
{
    const size_t text = KI_PH, rodata = KI_PH + 56, data = KI_PH + 112;
    uint8_t f[KI_SIZE];
    ki_build(f);
    CHECK(EFI_ERROR(load(f, 0, 0)) && EFI_ERROR(load(f, 63, 0)), "a file shorter than its header");
    refused(1, 1, 'e', 0, "not an ELF64 little-endian file");
    refused(4, 1, 1, 0, "not an ELF64 little-endian file");
    refused(16, 2, 3, 0, "must be ET_EXEC");
    refused(18, 2, 183, 0, "kernel is not x86-64");
    refused(54, 2, 57, 0, "bad program header table");
    refused(56, 2, 0, 0, "bad program header table");
    refused(32, 8, KI_SIZE - 100, 0, "bad program header table");
    refused(32, 8, UINT64_MAX - 8, 0, "bad program header table");
    refused(text + 40, 8, 0x80, 0, "PT_LOAD out of bounds");
    refused(text + 8, 8, KI_SIZE - 0x80, 0, "PT_LOAD out of bounds");
    refused(data + 40, 8, UINT64_MAX - 0x100, 0, "PT_LOAD out of bounds");
    refused(data + 40, 8, 0x7fffd801, 0, "PT_LOAD out of bounds");
    refused(text + 4, 4, 7, 0, "writable+executable");
    refused(rodata + 16, 8, KI_BASE + 0x80, 0, "overlap at page granularity");
    refused(24, 8, KI_BASE + 0x1010, 0, "entry point not inside");
    refused(24, 8, KI_BASE + KI_SPAN, 0, "entry point not inside");
    refused(KI_NOTE + 8, 4, 2, 0, "carries no .note.cosmoboot");
    refused(KI_NOTE, 4, 0xfffffff0u, 0, "carries no .note.cosmoboot");
    refused(KI_NOTE + 20, 4, COSMOBOOT_VERSION + 1, 0, "kernel wants boot protocol v11, loader speaks v10\n");
    ki_build(f);
    for (unsigned i = 0; i < 3; i++)
        ki32(f, KI_PH + i * 56, 0);
    CHECK(EFI_ERROR(load(f, sizeof(f), 0)) && strstr(ki_said, "no PT_LOAD"), "no segments: %s", ki_said);

    /* The list. Without a random number it is not looked at. */
    const char *list = "list of its addresses does not fit it";
    refused(KI_TABLE, 1, 'X', 5, list);
    refused(KI_TABLE + 8, 4, 2, 5, list);
    refused(KI_TABLE + 12, 4, UINT32_MAX, 5, list);
    refused(KI_TABLE + 16, 4, KI_SPAN - 7, 5, list);
    refused(KI_TABLE + 20, 4, KI_SPAN - 3, 5, list);
    refused(KI_TABLE + 20, 4, UINT32_MAX, 5, list);
    refused(KI_TABLE + 16, 4, 0, 5, list);          /* 8 bytes that are no kernel address */
    refused(KI_TABLE + 20, 4, 0x3000, 5, list);     /* 4 bytes of zero */
    refused(KI_SH + 128 + 32, 8, 23, 5, list);
    ki_build(f);
    f[KI_TABLE] = 'X';
    CHECK(load(f, sizeof(f), 0) == 0, "a list nobody asked for: %s", ki_said);

    /* No list to be found: the kernel runs where it was linked. */
    static const struct { size_t at; unsigned bytes; uint64_t value; } none[] = {
        { KI_NAMES + 12, 1, 'x' }, { KI_SH + 128, 4, 13 }, { KI_SH + 128, 4, UINT32_MAX }, { 40, 8, 0 },
        { 40, 8, UINT64_MAX }, { 60, 2, 0 }, { 60, 2, 2 }, { 62, 2, 3 }, { 58, 2, 40 },
        { KI_SH + 64 + 24, 8, UINT64_MAX }, { KI_SH + 64 + 32, 8, KI_SIZE }, { KI_SH + 128 + 24, 8, KI_SIZE },
    };
    for (size_t i = 0; i < sizeof(none) / sizeof(none[0]); i++) {
        ki_build(f);
        memcpy(f + none[i].at, &none[i].value, none[i].bytes);
        CHECK(load(f, sizeof(f), 5) == 0 && img.slide == 0 && img.virt_base == KI_BASE, "no list, case %zu: %s", i, ki_said);
    }
    ki_no_memory = true;
    ki_build(f);
    CHECK(load(f, sizeof(f), 5) == (EFI_ERROR_BIT | 9), "no memory");
    ki_no_memory = false;
}

/* The direct map's place: 0 for no random number and for a map that fills its window; else whole GiB, never past the
 * window's end, over all of it, and not told by the kernel's own slide, which comes from the same number. */
#define GIB (1ull << 30)

static uint64_t next(void)
{
    static uint64_t n = 0xC05F5FA2026B0225ull;
    n ^= n << 13;
    n ^= n >> 7;
    n ^= n << 17;
    return n;
}

static void map_slides(void)
{
    static const uint64_t sizes[] = { 1, 4, 5, 511, 512, 513, 2048, 32768, 65535 };
    CHECK(loader_map_slide(0, GIB) == 0, "no random number moves the map");
    CHECK(loader_map_slide(~0ull, BOOT_HHDM_MAX) == 0 && loader_map_slide(~0ull, BOOT_HHDM_MAX + GIB) == 0, "no room");
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        uint64_t size = sizes[s] * GIB, places = 65536 - sizes[s] + 1;
        unsigned eighth[8] = { 0 }, out = 0;
        for (unsigned i = 0; i < 80000; i++) {
            uint64_t slide = loader_map_slide(next(), size);
            if (slide % GIB != 0 || slide > BOOT_HHDM_MAX - size)
                out++;
            else
                eighth[slide / GIB * 8 / places]++;
        }
        CHECK(out == 0, "%u slides of a map of %llu GiB outside of the window", out, (unsigned long long)sizes[s]);
        for (unsigned e = 0; e < 8 && places >= 8; e++)
            CHECK(eighth[e] > 9000 && eighth[e] < 11000, "eighth %u of the window: %u of 80000", e, eighth[e]);
    }
    /* Numbers that all give the kernel one place, by their remainder, spread the map all the same. */
    unsigned low = 0;
    for (unsigned i = 0; i < 10000; i++) {
        uint64_t n = next();
        low += loader_map_slide(n - n % 16300 + 7, 4 * GIB) < BOOT_HHDM_MAX / 2;
    }
    CHECK(low > 4700 && low < 5300, "the kernel's place tells the map's: %u of 10000 low", low);
}

int main(void)
{
    lands();
    rules();
    map_slides();
    free(ki_memory);
    printf("test_kernel_elf: %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
