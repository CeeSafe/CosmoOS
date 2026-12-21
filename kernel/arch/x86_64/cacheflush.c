/* cacheflush.c - arch_cache_flush_range on x86-64 (arch/cacheflush.h): clflush on each line, fenced both sides. */

#include <arch/cacheflush.h>

void arch_cache_flush_range(const void *p, size_t len)
{
    uint32_t a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    uintptr_t line = ((b >> 8) & 0xff) * 8;   /* CPUID.1:EBX[15:8], the clflush line size in 8-byte units */
    if (line == 0)
        line = 64;
    uintptr_t at = (uintptr_t)p & ~(line - 1), end = (uintptr_t)p + len;
    __asm__ volatile("mfence" ::: "memory");
    for (; at < end; at += line)
        __asm__ volatile("clflush (%0)" ::"r"(at) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}
