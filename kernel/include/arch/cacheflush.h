/*
 * cacheflush.h - Write a range's cache lines back to memory, for a device that reads memory without snooping the
 * CPU's caches: a VT-d unit whose ECAP.C is 0 walks its tables in RAM (docs/kernel/iommu/design.md §3). An
 * instruction wrapper, so C by the CeeSafe rule's point 3 (scripts/cee-share.py, FLOOR): CeeSafe has no syntax for
 * clflush or dc cvac.
 */

#ifndef ARCH_CACHEFLUSH_H
#define ARCH_CACHEFLUSH_H

#include <kernel/types.h>

/* Every line [p, p + len) touches reaches memory before this returns. Any context. */
void arch_cache_flush_range(const void *p, size_t len);

#endif
