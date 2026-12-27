/*
 * mountns.h - Mount namespaces: what set of mounts a process can see
 * (docs/kernel/security/design.md §1d, docs/kernel-services/vfs/design.md).
 *
 * A namespace is a set of mounts, not a set of filesystems. Starting one
 * copies the parent's view -- every mount it can see gains a reference
 * saying the new namespace can see it too -- and never copies a
 * filesystem instance: one mount is one vnode cache, one open
 * transaction and one device, and a second instance of those over the
 * same disk is not isolation but corruption.
 */

#ifndef KERNEL_MOUNTNS_H
#define KERNEL_MOUNTNS_H

#include <kernel/list.h>
#include <kernel/mutex.h>
#include <kernel/types.h>
#include <kernel/vfs.h>   /* VFS_PATH_MAX */

struct mount;

/*
 * One mount in one namespace, and where it is attached there: each
 * namespace has its own, so that a mount can be moved, or made the root,
 * in one of them and stay where it was in the others. On three lists,
 * because each is walked: the mount's, the namespace's and that of the
 * directory it covers.
 */
struct mount_ns_ref {
    struct mount *mnt;
    struct mount_ns *ns;
    struct vnode *at;            /* what it covers, referenced; NULL: it is the namespace's root, or an old root off the tree */
    /*
     * Where this namespace holds this mount. Recorded rather than
     * derived: a path as of the moment the namespace gained the mount,
     * which a later rename of an ancestor does not update, as it does not
     * update a remembered cwd. A label for a human; the id is what a
     * command names.
     */
    char path[VFS_PATH_MAX];
    uint32_t opts;               /* MOUNT_RDONLY, MOUNT_NOEXEC...: what is refused through it here. Under the mount's `lock` */
    struct list_node mnt_link;   /* on mount->ns_refs, under the mount's `lock`, which `at` is read under */
    struct list_node cover_link; /* on at->covers, under at's lock */
    /* On mount_ns->mounts, under g_mounts_lock, and also under
     * g_mount_list_lock while the namespace is visible (vfs_internal.h). */
    struct list_node ns_link;
};

struct mount_ns {
    uint64_t id;                 /* 0 is the namespace the system boots in */
    /* Processes holding it. Atomic rather than under g_mounts_lock,
     * because a child inherits its parent's namespace while the
     * parent's spinlock is held and a mutex may not be taken there. */
    uint32_t refs;
    uint32_t root_opts;          /* as mount_ns_ref's, for the system's root, which has none */
    struct mount *root;          /* pivot_root's; NULL: the system's (g_root_mount). Under both list locks */
    struct list_node mounts;     /* struct mount_ns_ref, oldest first */
};

/* The namespace the system boots in. Never freed. */
struct mount_ns *mountns_initial(void);

/* The caller's namespace: its process's, or the initial one for a
 * kernel thread and for anything running before there are processes.
 * Borrowed -- valid because the caller is running in it. */
struct mount_ns *mountns_current(void);

/*
 * A new namespace holding exactly what `parent` can see. Either it is
 * built completely or nothing is left behind: a failure part-way undoes
 * the refs it added, since a half-copied view is a view of a filesystem
 * set nobody chose.
 */
int mountns_create(struct mount_ns *parent, struct mount_ns **out);

struct mount_ns *mountns_get(struct mount_ns *ns);

/*
 * Drop a reference. The last one takes the namespace's mounts with it,
 * newest first so a nested mount goes before the one holding its
 * mountpoint, and unmounts each that no other namespace can see. May
 * block: it commits filesystems.
 */
void mountns_put(struct mount_ns *ns);

/* Whether `ns` can see `mnt`; its root answers true without a ref. */
bool mountns_sees(struct mount_ns *ns, struct mount *mnt);

/* The mount that is `ns`'s root. */
struct mount *mountns_root(const struct mount_ns *ns);

#endif /* KERNEL_MOUNTNS_H */
