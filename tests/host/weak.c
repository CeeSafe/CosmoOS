/*
 * weak.c - What a host test gets for the parts of the kernel that it is not
 * about and does not stand in for itself: weak, so a test's own wins, and so
 * does the kernel's where a test links it. Each answers as on a machine
 * without containers.
 */

#include "harness.h"

#include <kernel/cred.h>
#include <kernel/vfs.h>

#define WEAK __attribute__((weak))

/* Whole privileges, as cred.cee has them while none is given up in part. */
WEAK bool cred_has(const struct credentials *c, uint32_t priv)
{
    return (c->privs & priv) == priv && priv != 0 && c->euid == 0;
}

struct vnode *process_cwd_snapshot(char *path, size_t len);
WEAK struct vnode *process_cwd_snapshot(char *path, size_t len) { (void)path, (void)len; return NULL; }
WEAK void vnode_put(struct vnode *vn) { (void)vn; }
