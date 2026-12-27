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

/* Files: no device has a number, and no group keeps one from its programs. */
struct chrdev_ops;
uint64_t dev_number_note(const char *name, uint64_t ino, const struct chrdev_ops *ops, bool private_);
WEAK uint64_t dev_number_note(const char *name, uint64_t ino, const struct chrdev_ops *ops, bool private_)
{
    (void)name, (void)ino, (void)ops, (void)private_;
    return 0;
}
const struct chrdev_ops *dev_number_driver(uint64_t number);
WEAK const struct chrdev_ops *dev_number_driver(uint64_t number) { (void)number; return NULL; }
WEAK uint64_t disk_nodes_number_at(uint64_t ino) { (void)ino; return 0; }
struct vnode;
bool ramfs_chr_is(struct vnode *vn, uint64_t number);
WEAK bool ramfs_chr_is(struct vnode *vn, uint64_t number) { (void)vn, (void)number; return false; }

bool dev_filter_allows(uint32_t kind, uint64_t number, uint32_t access);
WEAK bool dev_filter_allows(uint32_t kind, uint64_t number, uint32_t access) { (void)kind, (void)number, (void)access; return true; }
void dev_filter_forget(uint32_t group);
WEAK void dev_filter_forget(uint32_t group) { (void)group; }
struct vnode *process_cwd_snapshot(char *path, size_t len);
WEAK struct vnode *process_cwd_snapshot(char *path, size_t len) { (void)path, (void)len; return NULL; }
WEAK void vnode_put(struct vnode *vn) { (void)vn; }
