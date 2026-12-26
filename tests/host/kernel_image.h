/*
 * kernel_image.h - a small kernel ELF file for test_kernel_elf.c and fuzz_kernel_elf.c, and what boot/uefi/elf.cee asks
 * of the rest of the loader: text (RX) and rodata, data (RW, with .bss), the cosmoboot note, a .cosmo.slide section
 * naming one 8-byte and one 4-byte address, and a section table to find it by.
 */
#ifndef TESTS_HOST_KERNEL_IMAGE_H
#define TESTS_HOST_KERNEL_IMAGE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loader.h"
#include "cosmoboot.h"

#define KI_BASE   0xffffffff80000000ull
#define KI_SIZE   0x1800u       /* the file */
#define KI_SPAN   0x4000u       /* the image: text, rodata, data, .bss's last page */
#define KI_PH     64u           /* three PT_LOAD, then the PT_NOTE */
#define KI_NOTE   0x200u        /* two notes: the protocol version, the security version */
#define KI_SECURITY 7u
#define KI_TEXT   0x400u
#define KI_RODATA 0x800u
#define KI_DATA   0xc00u
#define KI_TABLE  0x1000u
#define KI_NAMES  0x1100u
#define KI_SH     0x1200u
#define KI_WIDE   0x2010u       /* image offsets of the two addresses */
#define KI_NARROW 0x0021u

static void ki16(uint8_t *f, size_t at, uint16_t v) { memcpy(f + at, &v, 2); }
static void ki32(uint8_t *f, size_t at, uint32_t v) { memcpy(f + at, &v, 4); }
static void ki64(uint8_t *f, size_t at, uint64_t v) { memcpy(f + at, &v, 8); }

static void ki_phdr(uint8_t *f, unsigned i, uint32_t type, uint32_t flags, uint64_t off, uint64_t va, uint64_t filesz,
                    uint64_t memsz)
{
    size_t at = KI_PH + i * 56u;
    ki32(f, at, type);
    ki32(f, at + 4, flags);
    ki64(f, at + 8, off);
    ki64(f, at + 16, va);
    ki64(f, at + 24, va);
    ki64(f, at + 32, filesz);
    ki64(f, at + 40, memsz);
    ki64(f, at + 48, 0x1000);
}

static void ki_build(uint8_t *f)
{
    memset(f, 0, KI_SIZE);
    memcpy(f, "\177ELF\2\1\1", 7);
    ki16(f, 16, 2);              /* ET_EXEC */
    ki16(f, 18, 62);
    ki32(f, 20, 1);
    ki64(f, 24, KI_BASE + 0x10); /* entry */
    ki64(f, 32, KI_PH);
    ki64(f, 40, KI_SH);
    ki16(f, 52, 64);
    ki16(f, 54, 56);
    ki16(f, 56, 4);
    ki16(f, 58, 64);
    ki16(f, 60, 3);
    ki16(f, 62, 1);
    ki_phdr(f, 0, 1, PF_R | PF_X, KI_TEXT, KI_BASE, 0x100, 0x100);
    ki_phdr(f, 1, 1, PF_R, KI_RODATA, KI_BASE + 0x1000, 0x100, 0x100);
    ki_phdr(f, 2, 1, PF_R | PF_W, KI_DATA, KI_BASE + 0x2000, 0x100, 0x1800);
    ki_phdr(f, 3, 4, PF_R, KI_NOTE, 0, 48, 48);
    ki32(f, KI_NOTE, 6);
    ki32(f, KI_NOTE + 4, 4);
    ki32(f, KI_NOTE + 8, COSMOBOOT_NOTE_TYPE);
    memcpy(f + KI_NOTE + 12, "COSMO", 6);
    ki32(f, KI_NOTE + 20, COSMOBOOT_VERSION);
    ki32(f, KI_NOTE + 24, 6);
    ki32(f, KI_NOTE + 28, 4);
    ki32(f, KI_NOTE + 32, COSMOBOOT_NOTE_SECURITY);
    memcpy(f + KI_NOTE + 36, "COSMO", 6);
    ki32(f, KI_NOTE + 44, KI_SECURITY);
    for (unsigned i = 0; i < 0x100; i++) {
        f[KI_TEXT + i] = (uint8_t)(i * 7 + 1);
        f[KI_RODATA + i] = (uint8_t)(i * 5 + 2);
        f[KI_DATA + i] = (uint8_t)(i * 3 + 3);
    }
    ki64(f, KI_DATA + (KI_WIDE - 0x2000), KI_BASE + 0x1008);
    ki32(f, KI_TEXT + KI_NARROW, (uint32_t)(KI_BASE + 0x3000));
    memcpy(f + KI_TABLE, "COSMOSLD", 8);
    ki32(f, KI_TABLE + 8, 1);
    ki32(f, KI_TABLE + 12, 1);
    ki32(f, KI_TABLE + 16, KI_WIDE);
    ki32(f, KI_TABLE + 20, KI_NARROW);
    memcpy(f + KI_NAMES, "\0.shstrtab\0.cosmo.slide", 24);
    /* section 0 is null; 1 the names; 2 the table */
    ki32(f, KI_SH + 64, 1);
    ki32(f, KI_SH + 64 + 4, 3);
    ki64(f, KI_SH + 64 + 24, KI_NAMES);
    ki64(f, KI_SH + 64 + 32, 24);
    ki32(f, KI_SH + 128, 11);
    ki32(f, KI_SH + 128 + 4, 1);
    ki64(f, KI_SH + 128 + 24, KI_TABLE);
    ki64(f, KI_SH + 128 + 32, 24);
}

/* The loader's: memory from the heap, and what it would print. */
static char ki_said[256];
static void *ki_memory;
static bool ki_no_memory;

EFI_STATUS alloc_pages_low(UINTN pages, uint32_t type, EFI_PHYSICAL_ADDRESS *out, bool *fallback_used)
{
    (void)type;
    (void)fallback_used;
    free(ki_memory);
    ki_memory = NULL;
    if (ki_no_memory || pages == 0 || pages > 1024)
        return EFI_ERROR_BIT | 9;
    ki_memory = calloc(pages, 4096);
    *out = (uintptr_t)ki_memory;
    return EFI_SUCCESS;
}

void lputs(const char *s) { snprintf(ki_said + strlen(ki_said), sizeof(ki_said) - strlen(ki_said), "%s", s); }

#endif
