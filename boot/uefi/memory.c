/*
 * memory.c - Physical page allocation for the loader.
 *
 * Every allocation is pinned below LOADER_ALLOC_LIMIT so the bootstrap
 * page tables (which map exactly that range) cover it. Loader-defined EFI
 * memory types let the kernel see kernel/bootinfo/page-table ranges by
 * type; a firmware that rejects them gets EfiLoaderData instead and the
 * kernel relies on the explicit ranges in cosmoboot_info.
 */

#include "loader.h"

/* Hyper-V's UEFI firmware (FirmwareVendor "Microsoft ...") accepts the
 * loader-defined memory types in AllocatePages and then takes a fault inside
 * ExitBootServices, in its own handlers walking the memory map (a garbage
 * index read: a Hyper-V generation-2 VM reset in a loop, roadmap C1's first
 * run, 2026-12-06). It is given EfiLoaderData from the start, as a firmware
 * that refuses the types is. */
static bool firmware_breaks_on_os_types(void)
{
    static const char hyperv[] = "Microsoft";
    const CHAR16 *v = g_st != NULL ? g_st->FirmwareVendor : NULL;
    if (v == NULL)
        return false;
    for (size_t i = 0; hyperv[i] != 0; i++) {
        if (v[i] != (CHAR16)hyperv[i])
            return false;
    }
    return true;
}

EFI_STATUS alloc_pages_low(UINTN pages, uint32_t type, EFI_PHYSICAL_ADDRESS *out, bool *fallback_used)
{
    EFI_PHYSICAL_ADDRESS addr = LOADER_ALLOC_LIMIT - 1;
    EFI_STATUS st;

    if (pages == 0 || out == NULL)
        return EFI_INVALID_PARAMETER;

    st = type >= 0x80000000u && firmware_breaks_on_os_types()
             ? EFI_INVALID_PARAMETER   /* as a refusal: the fallback below */
             : g_bs->AllocatePages(AllocateMaxAddress, (EFI_MEMORY_TYPE)type, pages, &addr);
    if (st == EFI_INVALID_PARAMETER && type >= 0x80000000u) {
        addr = LOADER_ALLOC_LIMIT - 1;
        st = g_bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, pages, &addr);
        if (!EFI_ERROR(st) && fallback_used)
            *fallback_used = true;
    }
    if (EFI_ERROR(st))
        return st;

    memset((void *)(uintptr_t)addr, 0, pages * PAGE_SIZE);
    *out = addr;
    return EFI_SUCCESS;
}
