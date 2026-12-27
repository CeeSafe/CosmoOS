/*
 * loader.h - Internal declarations shared by the CosmoOS UEFI loader.
 *
 * Everything here runs before ExitBootServices unless explicitly noted. The loader is single-threaded and never
 * re-entered; there is no synchronization anywhere in it.
 */

#ifndef COSMO_BOOT_LOADER_H
#define COSMO_BOOT_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "efi.h"

#define LOADER_NAME    "cosmoboot-uefi"
#define LOADER_VERSION 1u

/* boot_file.cee: \cosmo's file `which`, a COSMO_MANIFEST_* or the manifest itself, or \cosmo.ver, into fresh low memory of the
 * EFI type `kind`, whole, and measured (but the last two) into the machine's TPM (docs/boot/design.md, "Measured boot"). */
enum { BOOT_FILE_MANIFEST = 3u, BOOT_FILE_VERSION = 4u, BOOT_FILE_PROGRAMS = 5u };
EFI_STATUS read_boot_file(unsigned which, uint32_t kind, bool *fallback, uint8_t **out, size_t *out_size);
void start_programs(uint8_t **cmdline, size_t *len, const uint8_t *tar, size_t size);   /* programs.cee: signed ones only? */
void start_floor(uint32_t version);   /* floor.cee: die()s for a system too old for this machine ("Older systems") */

/* Everything the loader allocates stays below this (low memory exists on
 * every machine it has met, and the x86-64 kernel's AP trampoline wants
 * its root there). What firmware placed elsewhere -- the loader image,
 * ACPI tables, the framebuffer, RAM itself -- is covered by the direct
 * map, which the loader sizes from the memory map (direct_map_size). */
#define LOADER_ALLOC_LIMIT (4ULL << 30)
#define BOOT_HHDM_BASE     0xFFFF800000000000ULL
/* The most the direct map can span, its slide included: the kernel's arena is 64 TiB above (kernel/memory/vmm.c). */
#define BOOT_HHDM_MAX      (64ULL << 40)
#define PAGE_1G            (1ULL << 30)

#define PAGE_SIZE 4096ULL
#define PAGE_2M   (2ULL << 20)

#define ALIGN_DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))
#define ALIGN_UP(x, a)   ALIGN_DOWN((x) + ((uint64_t)(a) - 1), (a))
#define BYTES_TO_PAGES(b) (ALIGN_UP((b), PAGE_SIZE) / PAGE_SIZE)

extern EFI_SYSTEM_TABLE  *g_st;
extern EFI_BOOT_SERVICES *g_bs;
extern EFI_HANDLE         g_image;

/* console.c
 * Output goes to the firmware text console (while boot services are up)
 * and to the COM1 serial port (always). Safe to call after
 * ExitBootServices only after console_firmware_gone() has been called. */
void console_init(void);
void console_firmware_gone(void);
void lputs(const char *s);
void lprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* acpi.c: walk the firmware's ACPI tables (info->acpi_rsdp), record the
 * SPCR serial console in info->console_*, and print what the firmware
 * offers. Boot services must still be up (the firmware console prints). */
struct cosmoboot_info;
void acpi_scan(struct cosmoboot_info *info);
/* After acpi_scan: the end of the highest table it read (0 when none). */
uint64_t acpi_tables_end(void);
/* After ExitBootServices: what the MADT, MCFG, GTDT and FADT say. */
void acpi_report(void);

/* firmware.c: a seed from EFI_RNG_PROTOCOL and the time from GetTime into
 * info->fw_* (protocol v10). Boot services must still be up; call it
 * after the last allocation, just before ExitBootServices. */
void firmware_gather(struct cosmoboot_info *info);

/* display.c: set the display mode the EDID prefers, when the firmware
 * offers it with a linear framebuffer; called before the framebuffer is
 * read for the boot info. */
void display_choose_mode(void);
/* The Graphics Output Protocol both of those use, and its handle; NULL if none. */
EFI_GRAPHICS_OUTPUT_PROTOCOL *display_gop(EFI_HANDLE *handle);
/* After ExitBootServices, on the serial port: what display_choose_mode saw and did. */
void display_report(void);
/* After ExitBootServices, on the serial port: what firmware_gather found. */
void firmware_report(const struct cosmoboot_info *info);

/* Print a message and stop. Returns to firmware while boot services are
 * available, halts the CPU forever otherwise. */
void die(const char *what, EFI_STATUS status) __attribute__((noreturn));

/* string.c - freestanding replacements, may be emitted by the compiler. */
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void  *memset(void *dst, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);

/* memory.c
 * Allocate `pages` physical pages below LOADER_ALLOC_LIMIT with the given
 * EFI memory type. Falls back to EfiLoaderData if the firmware rejects a
 * loader-defined type; `*fallback_used` is set in that case. */
EFI_STATUS alloc_pages_low(UINTN pages, uint32_t type, EFI_PHYSICAL_ADDRESS *out, bool *fallback_used);
/* Whether the firmware named `vendor` (FirmwareVendor) must not be given the
 * loader-defined memory types: all but EDK II (memory_types.cee). */
bool firmware_breaks_on_os_types(const CHAR16 *vendor);
/* boot_entry.cee: the boot partition's GUID, and the firmware's boot entry
 * for each CosmoOS copy (docs/boot/design.md, "The boot entry"). */
/* firmware_info.cee: the firmware's system table, its ACPI tables and Secure Boot's state, for the kernel. */
void firmware_describe(struct cosmoboot_info *info, EFI_SYSTEM_TABLE *st);
bool boot_partition_guid(EFI_SYSTEM_TABLE *st, EFI_HANDLE device, uint8_t *out);
void boot_entry_register(EFI_SYSTEM_TABLE *st, EFI_HANDLE image);

/* elf.cee */
#define ELF_MAX_SEGMENTS 8

struct elf_segment {
    uint64_t vaddr;  /* page aligned start */
    uint64_t size;   /* page multiple */
    uint32_t flags;  /* PF_R / PF_W / PF_X */
    uint32_t reserved;
};

struct elf_image {
    uint64_t entry;
    uint64_t virt_base;      /* lowest PT_LOAD vaddr, page aligned */
    uint64_t virt_end;       /* highest PT_LOAD end, page aligned */
    uint64_t phys_base;      /* where virt_base landed in RAM */
    uint64_t slide;          /* how far above its linked address it runs; in the addresses above already */
    uint32_t note_version, security_version;   /* from .note.cosmoboot, 0 if absent */
    uint32_t segment_count;
    struct elf_segment segments[ELF_MAX_SEGMENTS];
};

#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

/* Validate an ELF64 executable for `machine` (called `machine_name` when it is not) and copy its PT_LOAD segments
 * into freshly allocated physical memory. With `random` not 0 the kernel goes to a random address (loader_random).
 * `img` describes the result. */
EFI_STATUS elf_load(const uint8_t *file, size_t size, uint16_t machine, const char *machine_name, uint64_t random,
                    struct elf_image *img, bool *fallback_used);
/* random.cee: the number to pick the address with, 0 when the command line says kaslr=off; `from` says its source. */
uint64_t loader_random(const uint8_t *cmdline, size_t len, const char **from);
uint64_t loader_map_slide(uint64_t random, uint64_t size);
/* The 64-byte seed the firmware's generator gave in the same call, once: EFI_NOT_FOUND without a generator, or its
 * own failure. */
EFI_STATUS loader_take_seed(uint8_t *out);

/* verify.c - verified boot (docs/boot/design.md, "Verified boot").
 * verify_manifest() checks \cosmo\manifest (NULL when it could not be
 * read) and fills key_id; verify_file() checks one file, by its
 * COSMO_MANIFEST_* index, once it is in memory (NULL when it could not be
 * read). Both die() on any mismatch, naming the file. verify_complete()
 * is true when every file was checked. In a VERIFY_BOOT=0 loader they
 * check nothing and verify_complete() is false. */
void verify_manifest(const uint8_t *file, size_t size, uint8_t key_id[8]);
void verify_file(unsigned which, const uint8_t *data, size_t size);
bool verify_complete(void);
const char *verify_path(unsigned which);

/* paging.c */
#include "arch/arch.h"

#endif /* COSMO_BOOT_LOADER_H */
