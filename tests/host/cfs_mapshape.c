// SPDX-License-Identifier: MIT
/*
 * The shape of a file's map, for the host tests that do not link
 * cosmofs_data.cee, where the kernel has these: the runs a list holds,
 * whether the pool can hold a tree, whether an inode's map is one, and what
 * a leaf and an index block take before they split (cosmofs_internal.h).
 * tests/host/test_cfsmap.c runs the real ones.
 */
#include "cosmofs_internal.h"

unsigned cfs_max_extents(const struct cfs *fs)
{
#if CONFIG_SELFTEST
    if (fs->test_max_extents != 0)
        return fs->test_max_extents;
#endif
    (void)fs;
    return CFS_MAX_EXTENTS;
}

bool cfs_map_tree_possible(const struct cfs *fs)
{
#if CONFIG_SELFTEST
    if (fs->test_no_tree)
        return false;
#endif
    return fs->sb.version >= 16 || (fs->sb.version >= 11 && (fs->sb.key_root == 0 || fs->sb.version >= 14));
}

bool cfs_map_is_tree(const struct cfs *fs, const struct cfs_inode *in)
{
    return fs->sb.version >= 16 && in->indirect != 0 && cfs_ext_count(&in->direct[0]) == 0;
}

unsigned cfs_map_leaf_runs(const struct cfs *fs)
{
    (void)fs;
    return CFS_EXTENTS_PER_BLOCK;
}

unsigned cfs_map_index_entries(const struct cfs *fs)
{
    (void)fs;
    return CFS_EXTENTS_PER_BLOCK;
}
