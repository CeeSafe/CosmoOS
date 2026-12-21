/* cacheflush.c - arch_cache_flush_range on AArch64 (arch/cacheflush.h): dc cvac on each line to the point of
 * coherency, then dsb sy. */

#include <arch/cacheflush.h>

void arch_cache_flush_range(const void *p, size_t len)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = (uintptr_t)4 << ((ctr >> 16) & 0xf);   /* CTR_EL0.DminLine: log2 of the line in words */
    uintptr_t at = (uintptr_t)p & ~(line - 1), end = (uintptr_t)p + len;
    for (; at < end; at += line)
        __asm__ volatile("dc cvac, %0" ::"r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
