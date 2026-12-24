/*
 * rlimit.h - Per-process resource limits (docs/kernel/security/design.md §2).
 *
 * One 64-bit value per COSMO_RLIMIT_* resource, inherited by copy at
 * spawn, lowered freely and raised only with privilege. The limits that
 * other subsystems enforce are copied into their structures when set
 * (vm_space, handle_table, vm) so those layers stay ignorant of processes.
 */

#ifndef KERNEL_RLIMIT_H
#define KERNEL_RLIMIT_H

#include <kernel/types.h>
#include <uapi/cosmo/syscall.h>

struct rlimits {
    uint64_t v[COSMO_RLIMIT_COUNT];
    uint64_t nofile_max;   /* how far the process may raise COSMO_RLIMIT_NOFILE itself: Linux's hard limit */
};

struct vm_space;
struct handle_table;

/* The limits a process created by the kernel (init) starts with, by the
 * memory there is; and the copies its space and handle table enforce. */
void rlimits_initial(struct rlimits *out);
void rlimits_apply(struct vm_space *space, const struct rlimits *rlim);
void rlimits_apply_files(struct handle_table *t, const struct rlimits *rlim);

#endif /* KERNEL_RLIMIT_H */
