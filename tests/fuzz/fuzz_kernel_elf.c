/*
 * fuzz_kernel_elf.c - the loader's reader of the kernel's file (boot/uefi/elf.cee) under fuzzing. The first eight bytes
 * are the random number, the rest the file. Any file is read inside itself and copied inside the pages asked for; an
 * accepted one has its entry in an executable segment, its segments apart, and all of it moved by one slide.
 */

#include "fuzz.h"

#include "../host/kernel_image.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct elf_image img;
    uint64_t random;
    bool fallback = false;
    if (size < 8)
        return 0;
    memcpy(&random, data, 8);
    memset(&img, 0, sizeof(img));
    ki_said[0] = 0;
    if (elf_load(data + 8, size - 8, 62, "x86-64", random, &img, &fallback) != EFI_SUCCESS)
        return 0;
    FUZZ_ASSERT(img.segment_count >= 1 && img.segment_count <= ELF_MAX_SEGMENTS);
    FUZZ_ASSERT(img.slide % 0x10000 == 0 && (random != 0 || img.slide == 0));
    FUZZ_ASSERT(img.phys_base == (uintptr_t)ki_memory);
    bool entry = false;
    for (uint32_t i = 0; i < img.segment_count; i++) {
        const struct elf_segment *s = &img.segments[i];
        FUZZ_ASSERT(s->vaddr >= img.virt_base && s->vaddr + s->size <= img.virt_end && s->vaddr % PAGE_SIZE == 0);
        FUZZ_ASSERT((s->flags & (PF_W | PF_X)) != (PF_W | PF_X));
        entry |= (s->flags & PF_X) && img.entry >= s->vaddr && img.entry < s->vaddr + s->size;
        for (uint32_t j = 0; j < i; j++)
            FUZZ_ASSERT(s->vaddr >= img.segments[j].vaddr + img.segments[j].size ||
                        s->vaddr + s->size <= img.segments[j].vaddr);
    }
    FUZZ_ASSERT(entry);
    return 0;
}

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    if (i > 1 || cap < 8 + KI_SIZE)
        return 0;
    memset(buf, 0, 8);
    buf[0] = (uint8_t)(i * 5);
    ki_build(buf + 8);
    return 8 + KI_SIZE;
}
