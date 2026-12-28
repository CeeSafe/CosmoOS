# VFS and storage: design

## Data structures

The fsctl result-per-open self-test owns its two file references and two
result buffers until one common cleanup path, including when allocation
or an assertion fails. A reported test failure does not transfer ownership
to the self-test runner. The analyzer probe exercises the original early
returns and verifies both result buffers are accounted for after the repair.

### VFS core (`kernel/include/kernel/vfs.h`)

```c
enum vnode_type { VNODE_REG, VNODE_DIR, VNODE_CHR, VNODE_LNK, VNODE_SOCK, VNODE_FIFO };

struct vnode {
    struct kobject obj;             /* vnode_type; release() is the eviction path */
    struct mount *mnt;
    uint64_t ino;
    enum vnode_type type;
    uint32_t mode;                  /* permission bits, enforced by vfs_permission */
    uint32_t uid, gid;
    uint32_t nlink;
    uint64_t size;
    uint64_t mtime_ns, ctime_ns;
    const struct vnode_ops *ops;
    void *fs_priv;
    struct pagecache pc;            /* regular files */
    struct mutex lock;              /* size, links, directory contents, fs_priv */
    struct list_node covers;        /* the mounts on this directory or file, at most one per namespace (mount_ns_ref) */
    struct vnode *real;             /* a bind's: the file it stands for ("Binds") */
    struct list_node hash_link;     /* mount->vnodes[ino % VNODE_HASH] */
    unsigned flags;                 /* VNODE_PINNED (fs holds a reference), VNODE_DEAD */
};

struct vnode_ops {
    int  (*lookup)(struct vnode *dir, const char *name, size_t len, struct vnode **out);   /* referenced */
    int  (*create)(struct vnode *dir, const char *name, size_t len, uint32_t mode, struct vnode **out);
    int  (*mkdir)(struct vnode *dir, const char *name, size_t len, uint32_t mode, struct vnode **out);
    int  (*unlink)(struct vnode *dir, const char *name, size_t len, struct vnode *victim);
    int  (*link)(struct vnode *dir, const char *name, size_t len, struct vnode *target);   /* optional (VFS-4) */
    int  (*rmdir)(struct vnode *dir, const char *name, size_t len, struct vnode *victim);
    int  (*rename)(struct vnode *odir, const char *oname, size_t olen, struct vnode *victim,
                   struct vnode *ndir, const char *nname, size_t nlen, struct vnode *replaced);
    int  (*readdir)(struct vnode *dir, uint64_t *pos, vfs_dirent_cb cb, void *arg);
    int  (*readpage)(struct vnode *vn, uint64_t index, void *buf);     /* 4 KiB, zero-fills holes */
    int  (*writepage)(struct vnode *vn, uint64_t index, const void *buf);
    int  (*truncate)(struct vnode *vn, uint64_t size);
    int64_t (*read)(struct vnode *vn, uint64_t off, void *buf, size_t len);    /* CHR only */
    int64_t (*write)(struct vnode *vn, uint64_t off, const void *buf, size_t len);
    int  (*sync)(struct vnode *vn);
    void (*evict)(struct vnode *vn);          /* last reference gone; free fs_priv, frees blocks if nlink==0 */
};

struct fs_type {
    const char *name;
    int  (*mount)(struct fs_type *fs, struct blkdev *bdev, unsigned flags, struct mount *mnt);  /* sets mnt->root */
    int  (*unmount)(struct mount *mnt);       /* root still alive; commit or discard, drop pins */
    int  (*sync)(struct mount *mnt);          /* commit */
    struct list_node link;
};

struct mount {
    struct kobject obj;
    struct fs_type *fs;
    struct vnode *root;                       /* referenced */
    struct vnode *mountpoint;                 /* referenced directory in the parent, NULL for / */
    struct mount *parent;
    struct blkdev *bdev;                      /* referenced, or NULL */
    void *fs_priv;
    unsigned flags;                           /* MOUNT_RDONLY */
    struct list_node vnodes[VNODE_HASH];      /* 64 buckets; cached vnodes by ino */
    struct list_node cover_link;              /* mountpoint->covers */
    struct mutex lock;                        /* the hash */
    struct list_node link;                    /* g_mounts */
    unsigned nr_vnodes;
    uint64_t next_ino;                        /* for filesystems that number in memory */
};

struct file {
    struct kobject obj;                       /* file_type, a kobject_io_type */
    struct vnode *vn;                         /* referenced */
    uint64_t pos;
    unsigned flags;                           /* O_RDONLY/O_WRONLY/O_RDWR/O_APPEND/O_DIRECTORY */
    struct mutex lock;                        /* pos */
};
```

Path resolution (`vfs_walk`): start at the process's root (the global
root in this phase), take one component at a time under the parent's
`lock`, call `ops->lookup`, then follow `covers` to a mount's root
(and `..` at a mount root back to the mountpoint's parent). Every step
holds a reference to the current vnode and drops the previous one, so
an unmount cannot free a directory under a walker (unmount fails with
`-EBUSY` while any vnode of the mount is referenced beyond what the
filesystem itself holds: a pinned vnode's pin, the mount's reference on
its root). A path ending in a slash requires its last component to be a
directory (`-ENOTDIR` otherwise; `vfs_open` treats it as
`O_DIRECTORY`). Components
are limited to `VFS_NAME_MAX` (255) bytes and paths to `VFS_PATH_MAX`
(1024); a walk through a dead vnode fails. How many components a path has,
and how deep directories nest, has no limit of its own: `rename` climbs all
the way up to see that a directory does not go into itself, and `ramfs`
releases a tree at unmount without a call per level.
Symbolic links are followed by the walk (`docs/audit/next-subsystem-symlink.md`).

A mountpoint carries the mounts covering it on a list, `vnode.covers`:
a directory can be a mountpoint in one mount namespace and an ordinary
directory in another, and one pointer cannot say that.

Mount namespaces (`kernel-services/vfs/mountns.cee`, CeeSafe since SA7,
`docs/kernel/security/design.md` §1d). A `struct mount_ns` is a set of
mounts a process can see; `process->mntns` names it, children inherit
it, and `COSMO_SPAWN_NEWMOUNTNS` starts a new one that begins as a copy
of the parent's view. The copy is of the *view*: a `struct mount_ns_ref`
per (mount, namespace) pair, one on the mount's `ns_refs` and one on the
namespace's `mounts`. The filesystem instance is never duplicated --
one mount, one vnode cache, one transaction, however many namespaces
show it.

`covering_mount_ns(dir, ns)` walks `covers` and returns the first mount
that `ns` can see, which is what `follow_mount` and `vfs_mount`'s
no-stacking check use. `covering_mount(dir)` answers the weaker "in any
namespace", which is what `remove_entry` and `rename` use: a mount is
attached to the vnode rather than the path, so a namespace that cannot
see one has no basis to remove the directory under it.

A `ns_refs` list is protected by the mount's own mountpoint lock -- the
same lock as `cover_link`, since where a mount is attached and who can
see it are one question -- so `follow_mount`, already holding that lock
as `dir->lock`, reads both without reaching for `g_mounts_lock` and
inverting the order. The root mount is outside the machinery entirely:
every namespace has it, none may unmount it.

`vfs_umount` in a namespace that is not the last one to see a mount only
removes that namespace's ref: nothing is committed and no busy check
runs, because the filesystem stays. The last one out does the unmount
that exists today. A namespace whose last reference goes drops its refs
in reverse order, newest first, so a nested mount is gone before the one
holding its mountpoint, and unmounts whatever that leaves unreachable.

The lock discipline is deliberately unchanged, since it is the part that
is easy to get wrong: the list is protected by the mountpoint vnode's
own lock, exactly as the pointer was. `follow_mount` reads it under that
lock and `vfs_umount` removes from it under the same lock, so a walker
either already holds the mounted root or is turned away by the
`unmounting` flag. Which accessor a caller uses is decided by what it
already holds: `covering_mount` when it holds the vnode's own lock
(`remove_entry`, on the victim); `is_mountpoint_child` when it holds
only the parent, which takes the lock as a child in the V7 order; and
`entry_is_mountpoint(vn, held1, held2)` in `rename`, which holds both
parents and can look up an entry that *is* one of them -- renaming a
directory onto its own parent, `/a/b` -> `/a`, returns the locked `/a`
as the replaced entry -- so it compares against the two vnodes it holds
rather than asking the mutex who owns it.

Mount and unmount: `vfs_mount` refuses a target that is already covered
by a mount, is itself a mount's root, or is `/` (`-EBUSY`): mounts do
not stack. `vfs_umount` resolves the path to a mount root (`-EINVAL`
otherwise, `-EBUSY` for the root filesystem), checks the busy rule
above, commits through `fs->sync` while the mount is still whole (a
failed commit returns the error and leaves the mount in place, so no
data is lost and the caller can retry), uncovers the mountpoint, and
then calls `fs->unmount` **with the root still alive** so the
filesystem can drop its state and release its own pins; only afterwards
does the VFS drop the root reference, so a filesystem's `evict` must
tolerate `mnt->fs_priv` already being NULL. cosmofs treats a mutation
that fails after its namespace change was published (a metadata
write-through hitting ENOSPC or I/O error) by abandoning the open
transaction (`cfs_fail`): commits refuse from then on, and unmount drops
the transaction, so the on-disk state stays at the last committed root.
The crash-test hook makes `fs->sync` a no-op so unmount drops the
transaction the same way, and `vfs_umount2(path, VFS_UMOUNT_FORCE)`
(user space: `umount` with `COSMO_UMOUNT_FORCE`, uid 0) skips the
commit on purpose so an abandoned transaction can be dropped and the
device released.

Vnode cache: `vnode_lookup_cached(mnt, ino)` returns a referenced vnode
if one is hashed; a filesystem's `lookup` calls it before instantiating.
The cache holds **no** reference, but a hashed vnode always has one:
`vnode_put` drops through `kobject_put_and_lock`, which decrements
without the lock while the count is above one and takes the mount's hash
spinlock only for the drop that reaches zero; the unhash happens in that
same hold, and only then does the release run -- so it takes no mount
lock and only syncs dirty pages (`pagecache_sync`), drops the cache,
calls `evict`, and frees. A lookup under the hash lock may therefore
take a plain reference: the count reaches zero only under that lock, and
an object at zero has already left the hash.

The first version of this read the count, decided it was the last
holder, and then dropped -- three steps, and two holders dropping from 2
each read 2, neither unhashed, and the second drop reached zero with the
vnode still hashed. `vfs-concurrency` caught it on aarch64 as the
release assertion, once in many runs; `vfs-put-race` reproduces it on
demand by dropping the last references of one vnode from every CPU at
once. It is the audit's `pmm_page_put` finding again, in the cache that
was written to close a neighbouring one. ramfs
pins its vnodes (`VNODE_PINNED`: the fs holds a reference while
`nlink > 0`) because the page cache is its only copy of the data;
cosmofs vnodes are re-read from disk after eviction. Directory vnodes
that are mountpoints are pinned by the mount's reference.

Locking: `g_mounts_lock` (mutex) for the mount table and `fs_type`
registry; `mount->lock` (a spinlock, a leaf) for the vnode hash;
`mount->rename_lock` (mutex) serialises renames on a mount;
`mount->sync_lock` (mutex) orders `fs->sync` against `fs->unmount`;
`vnode->lock` for contents and size; `file->lock` for the position;
`pagecache.lock` inside `vnode->lock`. Directory operations lock the
parent, then a child (`mutex_lock_nested(..., VNODE_NESTED_CHILD)`); a
child is never locked while holding only the child. `rename` takes the
mount's `rename_lock`, then decides the parent order from the ancestry
(stable under that lock: only rename changes a parent): the ancestor
first, or address order for two unrelated directories, the second parent
annotated `VNODE_NESTED_PARENT2`; the "directory under itself" walk runs
under `rename_lock` with no parent locked. Order: `g_mounts_lock` →
`rename_lock` → `vnode->lock` (parent, second parent, child) →
`pagecache.lock` → filesystem private locks → block layer; `mount->lock`
is a spinlock leaf under any of them, and so is `g_mount_list_lock`, under
which a visible namespace's mount list and `g_root_mount` also change, so
that `/proc/mounts` can read them from a lookup holding a vnode lock; `file->lock` is taken alone before
`vnode->lock`; `sync_lock` is taken alone before filesystem locks. The
debug-build lock-order checker (`docs/kernel/lockdep/`) verifies this on
every boot. `vfs_sync` no longer holds `g_mounts_lock` across a commit: it
takes each mount by position with a reference and syncs it under its
`sync_lock`.

### Page cache (`kernel/include/kernel/pagecache.h`)

```c
struct pc_entry { uint64_t index; struct page *page; bool dirty, on_lru; struct pc_entry *next;
                  struct vnode *vn; struct list_node lru; };
struct pagecache { struct pc_entry *buckets[PC_HASH]; /* 32 */ unsigned nr_pages, nr_dirty; struct mutex lock; };

int  pagecache_read(struct vnode *vn, uint64_t off, void *buf, size_t len);      /* bounded by vn->size */
int  pagecache_write(struct vnode *vn, uint64_t off, const void *buf, size_t len); /* grows vn->size */
int  pagecache_sync(struct vnode *vn);                                             /* writepage every dirty page */
void pagecache_truncate(struct vnode *vn, uint64_t size);                          /* drop pages past size, zero tail */
void pagecache_drop(struct vnode *vn);                                             /* free every page (clean) */
```

A miss checks the mount's page budget (`mount.cache_limit_pages`;
`-ENOSPC` at or above it, nothing allocated), allocates a frame
(`pmm_alloc_page`, NORMAL zone), calls `readpage` for pages inside the
file's block-aligned size (holes zero), inserts, counts the page on the
mount, and links it on the global LRU when the mount's pages can be
rebuilt (no `MOUNT_CACHE_IS_STORE`). Writes mark pages dirty and take
them off the LRU; nothing reaches the filesystem until `pagecache_sync`
(called by `vfs_sync`, `fs->sync`, and eviction), which writes the
dirty pages in ascending index order and puts them back on the LRU.
Before a read, write or page get/put locks a cache,
`reclaim_if_needed` evicts clean LRU-tail pages while the global count
is at or above `pagecache_limit()` (a quarter of RAM at boot;
`docs/kernel/security/design.md` §3). Both of the victim's holds, a
reference to its vnode and its cache's lock, are tried under the LRU's
spinlock: a page leaves the LRU before it is dirtied or freed, and that
takes the cache's lock, so the victim cannot change between being found
and being taken. An eviction costs the same however many pages are cached
(MEM-16: it looked the victim up on the whole LRU). The frame is
addressed through the direct map. Memory: 48 bytes of entry per cached page plus the page.

**Mapped into user space (the file-regions unit,
`docs/kernel/memory/design.md` §7).** A cache frame carries
`PG_PAGECACHE` and may be installed in user address spaces by a
`VM_REGION_FILE` region; each installation takes one reference to it
under `pc->lock` (`pagecache_fault_page`), so `refcount == 1 + the PTEs
mapping it`, and the mapping puts the reference after its PTE is gone.
The cache keeps `mappings`, the list of `struct vm_file_map` records
(one per `mmap`, linked under `pc->lock`), and walks it in two places:
`pagecache_truncate` unmaps every record's pages from the dropped index
on *before* it frees them, and `pagecache_sync` lowers every present
writable PTE of a run *before* it reads the run for the disk, so a
write landing after that faults and dirties the page again. Reclaim
leaves a frame whose count is not one alone (`pinned_skips`). The
cache also keeps `trim_bound`: both filesystems trim the cache before
they lower `vn->size`, and a fault installs only below
`min(vn->size, trim_bound)` so that window cannot install a page past
the new end; a `pagecache_write` that grows the file lifts it. The
install itself happens under `pc->lock`, which is what serialises it
against a truncate or a write-back on the same file (invariant V33).

### Symbolic links and the walk

A fourth vnode type, `VNODE_LNK` (`COSMO_DT_LNK`, 6). The walk expands a
link the moment it meets one, because a link rewrites *the rest of the
path*: `walk_parent` replaces the path being walked with the target
followed by the remainder, and goes round its own loop.

- **The budget.** `VFS_MAX_SYMLINKS` (8) expansions per resolution, and
  the component count that already bounded the walk. Both answer
  `ELOOP`, which is what Linux answers for both. `resolve()` -- the
  whole-path form behind `vfs_lookup` -- carries the same budget to the
  last component, so a chain ending in a link cannot outrun it.
- **The buffers.** Two `VFS_PATH_MAX` halves of one allocation, taken on
  the first expansion and never by a walk that meets no link. They
  ping-pong: the target is read into the half that is not the current
  path and the remainder appended there, so the copy never overlaps the
  string it reads. An expansion that would exceed `VFS_PATH_MAX` is
  `ENAMETOOLONG`; nothing after the link is ever dropped.
- **Where a target resolves.** A relative target resolves against the
  directory the link was found in -- `step()` consumes the caller's
  reference to that directory, so the walk holds a second one across the
  step and releases it as soon as the child turns out not to be a link.
  An absolute target restarts at `vfs_current_root()`, the *calling
  process's* root: a link is bounded by the root a leading slash is
  bounded by, and a process confined to a subtree cannot be handed one
  out of it.
- **`..` after an expansion** names the target's parent, because the
  expansion is textual and happens before the component is stepped.

- **A link that is more than its text.** `/proc/PID/fd/N`, `cwd`,
  `root` and those of `ns` read as a name, and lead to the thing itself,
  which may have no name any more. Such a link has the operation
  `follow`, which gives the vnode, and the walk goes on from that one,
  counting it against the budget as any other. A directory it leads to has
  to be inside the walk's root (`-EACCES`), the rule for a directory
  handle that was passed in; the walk's name goes on from what the link
  reads as, while a file goes by the link's own name.

**The last component is the caller's decision.** `vfs_open` is a loop:
when the last component is a link it re-enters with the target path, so
`O_CREAT` creates the target of a dangling link, `O_TRUNC` truncates the
target and the permission checks are the target's. `O_NOFOLLOW` makes a
link named last `ELOOP` and says nothing about links in between;
`O_CREAT|O_EXCL` on an existing link is `EEXIST`, since that branch runs
before the expansion. `lstat` and `readlink` never follow; `unlink`,
`rmdir` and `rename` name an entry in a parent and never did.

### Binds

`mount --bind` shows a directory, or one file, at a second place
(`kernel-services/vfs/bind.cee`). A bind is a mount of its own, with an id
and options of its own, and its vnodes stand for another mount's: each
has the file it stands for in `real`, and nothing of what that file holds.
So

- `..` from a bind's root leads to where the bind is, and a mount made on
  one of its directories is on that one alone;
- a file has one set of pages, locks, sockets and watchers, however it
  was reached;
- what is refused through a mount (writing, running programs) is asked of
  the vnode the file was reached by, and everything else is done to the
  real one (`vnode_real`, `vnode_settle`). An open file keeps both:
  `vn`, the real one, and `via`, which `fchmod` and `fchown` ask.

The walk looks a name up in the real directory, with that one's lock
alone, and wraps what it finds; a mount's hash has each wrapper once. No
lock of a bind's vnode is ever held with a real one's, so there is no order
between them to keep.

A bind holds the mount it is of, which cannot be unmounted under it. A
bind of a bind is of the first one's real directory and depends on
nothing in between. With `MS_REC` the mounts below the source are
mounted again too, each at its place, and only those there were before the
bind, so a directory bound inside itself does not grow without end. They
are found by the directories that they are on, not by their names: one that
another mount hides, or whose directory has been renamed since, is copied
like the rest. A mount on a single file is the exception where only a part
of a file system is bound, since a file does not know its directory: the
name that it was mounted by decides.

A directory renamed out of what a bind shows has no parent there. `..`
from it is asked by climbing the real tree until the bind's top, and is
`-ENOENT` when the climb does not meet it: otherwise a program that waits
in a directory while another moves it out of the container would climb
through all of the filesystem.

A walk that `chroot` confines has the same question at each `..`, and asks
it the same way: is where it leads still inside its root? If not, the walk
is `-EACCES`, as one that starts outside is (Linux's `chroot` lets it out;
its `openat2(RESOLVE_IN_ROOT)` does not).

Two counts say when that need not be asked, which is nearly always: how
many moves of a directory to another parent, or of a mount to another
place, have begun, over all mounts, and how many have ended
(`vfs_dir_moving`). While both are what they were when the walk, or the
directory of a bind, was last seen inside, it is inside still. Otherwise
the tree is climbed, and what the climb found counts only if nothing began
to move before it was done; else it is climbed again. While something
moves nobody can say, and the walk waits, a second at most, after which it
is `-EAGAIN`. One count, raised after the move, would leave a moment in
which `..` already leads out and nothing says so.

### A namespace's own root

`pivot_root(new, old)` makes the mount at `new` the root of the
caller's mount namespace and puts the old root on `old`, below it (or on
the new root itself, `pivot_root(".", ".")`, which container programs use
to need no directory for it); `umount2(old, MNT_DETACH)` then lets the
machine's files go. Unlike `chroot` there is nothing above the new root in
that namespace to climb to, and it is changed for every process of the
namespace that has no root of its own. A process whose own root or working
directory is the old root itself goes along to the new one, as on Linux
(`view_follow` in `kernel/process/view.cee`), so a `chroot("/")` leaves nobody behind.

The initial namespace refuses it: its root is what `vfs_switch_root`
gave the system. `new` must be a mount's root, so a program binds a
directory on itself first.

Where a mount is attached is the record of one mount in one namespace
(`struct mount_ns_ref`: the directory it covers, its name, its options),
so all of this, and `MS_MOVE` and `MS_REMOUNT|MS_BIND`, leave every other
namespace as it was. `MNT_DETACH` takes a mount and everything on it out
of the caller's namespace at once; what no other namespace has waits as
an orphan until nothing uses it.

### Namespaces as files

`/proc/PID/ns` has a link for each kind of namespace that the process is
in, and what each leads to is a file (`kernel-services/vfs/nsfs.cee`)
that holds that namespace for as long as it is open, or mounted on a
name (`mount --bind /proc/PID/ns/uts /run/name`). There is nothing in
it. A mount namespace's file is mounted only in a namespace older than
that one, and is left out of a new namespace's copy, as on Linux: two that
held each other, or one that held itself, would never go. Two such files are of the same namespace when their device and
inode numbers are equal, and the numbers of the machine's own are
Linux's. `setns` takes one (`docs/compat/linux/design.md`, "Namespaces").

They are on a mount of their own that no namespace shows. Each open
makes a vnode of its own, which is not hashed, because what it holds is
all that there is to it. `user` and `net` are there too, of the machine's
one each; a `cgroup` namespace is the control group that it starts at.

### Over a file system that keeps no nodes

`/proc` and `/sys` make a node anew at each lookup, so a mount on the node
that one lookup made would be passed by every other. What is mounted on
goes into its file system's hash of nodes (`mountns_place`), and a walk
that is given a node of such a file system asks the hash for the one with
its number before it looks for a mount on it (`followMount`). Only a mount
that has nodes in its hash is asked, so `/proc` with nothing mounted in it
pays one comparison. A container hides `/proc/kcore` and the like so. A
namespace that has no mount there goes on with the node that it was given,
whose text is new, and not with the one that is kept. (A bind of one file
of `/proc` shows the text of the moment it was made: backlog VFS-5.)

### Overlays

`vfs_overlay_at` (`overlay.cee`) shows up to 126 directories as one tree on a
mount point, the topmost over the rest: what the images of containers need,
which are layers of files that many containers share and none may change.
Its layers are directories of any mounted file systems. The topmost, and a
work directory of the same mount, are given when the tree is to be written
in; without them it can only be read.

- **A file is a vnode that stands for a layer's**, as a bind's does
  (`vnode_real`). Nothing is kept twice: whoever reads or maps it has the
  layer's own pages.
- **A directory is a vnode of the overlay's own**, which knows the directory
  of each layer that it is made of. A listing goes through them, topmost
  first, and tells each name at the lowest layer that has it, as what the
  highest has there: what is copied up meanwhile is then neither left out nor
  told twice. A place in a listing says which layer in its top bits; one that
  a program made up, with none there, is the first layer's beginning.
- **What is about to change is copied up first** (`vfs_lift`): the
  directories on the way, then the file, whole, into the work directory, and
  from there by a rename to its name, so no one ever sees half of it. The
  vnode stands for the copy after that. Opening for writing, truncating, a
  change of mode, owner or time, a link and a rename lift; opening a pipe,
  whose bytes are in no file, does not. A file that is open to be read when it
  is copied reads the copy from then on (`file_vnode`), as on Linux; a mapping
  of before keeps the lower file's pages. Its locks, its watchers and a bind of
  it go by the overlay's vnode (`vnode_unbound`), which stays the same.
- **A file of the topmost layer is one vnode, whatever names it has**, so a
  lock taken by one name is seen by the others, and it lives until its last
  name goes. A lower layer's file is known by its name until it is copied up.
  The node's own number, by which watches and binds know it, is the topmost
  layer's, or for a lower one's made from its name: two layers may have files
  of one number. `stat` tells the layer's own.
- **A new thing takes a whiteout's place when it is whole**: it is made in the
  work directory and comes by a rename, and a rename whose old name needs a
  whiteout has that ready first. What fails on the way is put back, so nothing
  that was hidden comes to light for want of room. A directory and a whiteout
  cannot take each other's place at once: there a crash between two renames
  leaves the name as the lower layer has it.
- **The work directory** is in none of the overlay's own and has none in it
  (`-EINVAL`). Names in it are never the same twice, so two overlays may be
  given one. What a crash or a lack of memory left there goes at the next
  mount, unless another overlay works there then.
- **A layer that cannot be read is not an empty one**: a look that fails for
  another reason than that nothing is there fails the call.
- **What is taken away and is in a lower layer** leaves a whiteout in the
  topmost: a symbolic link to a text that no program would write. A walk does
  not follow one, and opening one is `-ENXIO`, so in the layer itself it is a
  thing of its own as Linux's device 0:0 is. Linux programs make it as that
  device and see it as one (`lxdir.cee`, `lxstat.cee`).
- **A directory made where a lower layer has something** is opaque
  (`VNODE_OPAQUE`): nothing is shown through it. The mark is kept with the
  directory, by the file systems that can (`keeps_opaque`: ramfs and cosmofs,
  in a word of the inode that was reserved and that older kernels leave as it
  is). On another such a directory cannot be made (`-EOPNOTSUPP`).
- **A directory of a lower layer cannot be renamed** (`-EXDEV`, as on Linux,
  where `mv` then copies). Its inode number is made from its name, so it is
  the same before and after it is copied and at each look.
- **Its count of links is 1**, which tells `find` that the directories in it
  cannot be counted from it.

**Whose rights.** The VFS asks of the overlay's own vnode whether the caller
may do a thing. What the overlay then does in the layers it does as the
kernel: `cred_current` gives the kernel's credentials while the thread's
`fsacts` is set, which is only inside `overlay.cee`. The layers may be outside
the caller's root.

**Locks.** An overlay's vnodes, its rename lock and its tree lock have lock
classes of their own, all taken before any lock of a layer. Under the tree lock
what the overlay is made of stands still. The bytes of a large file are copied
before it is taken. An overlay cannot be a layer of another (`-EINVAL`), since
their locks would be of the same kind.

### Unmounting a filesystem somebody is walking

A maintenance pass (`docs/audit/next-subsystem-fsctl.md`) walks a whole
filesystem while holding its lock. Nothing pinned a mount before:
`vfs_umount` infers busyness by scanning the vnode hash for references
beyond the ones the filesystem itself holds, and a walk holding a
kobject reference does not appear there. Tearing the buffers down under
a walk is a crash rather than a wrong answer, so the mount carries
`passes_running` and unmount **drains** it.

The handshake, and it needs no claim about who takes which lock first:

- `vfs_umount_at` (and `vfs_umount2`, its NULL-start form) refuses
  `-EBUSY` if `mnt->unmounting` is already set -- one unmount at a time,
  because the drain below drops `g_mounts_lock` and a second caller in
  that gap would remove the namespace links the first is removing. Only
  a path from inside the mount reaches it then (`follow_mount` refuses an
  unmounting mount to anyone crossing its mountpoint); `vfs-umount-once`
  fires it that way.
- `vfs_umount2` sets `mnt->unmounting` before anything else it decides,
  to turn new walkers away. `vfs_mount_acquire` is one of the things it
  turns away, so from that moment the count can only fall.
- The drain then waits for zero, **dropping `g_mounts_lock` across the
  wait** -- the thread that will decrement needs it, and waiting with it
  held is waiting for a thread that cannot run.
- No wakeup is lost: `wait_event` queues the waiter and marks it BLOCKED
  *before* it evaluates the condition, so a release landing in the gap
  wakes one that is already there. The release wakes on the falling edge
  only.

**The wait is bounded**, which is why it is a wait rather than `-EBUSY`:
a pass is a call the kernel makes and returns from, never a userland
round trip, so the longest wait is one pass over one filesystem. A
forced unmount waits on the same drain, because `VFS_UMOUNT_FORCE` is
about references held by files, not a kernel call in flight.

**Every decision taken before the drain is a decision about a
filesystem that may have changed.** `vfs_umount2` works out whether it
is the last namespace that can see the mount, and only then drains; a
namespace created during the wait copies its parent's view and takes a
reference, so that answer stops being true. The unmount counts again
after the drain and steps down to "this namespace forgets it" if anyone
else can now see the mount. Refusing to copy a dying mount would be the
wrong fix: an unmount can fail and be restored, and the child namespace
would then be permanently short a mount its parent has.

Dropping that lock mid-unmount opens a window the code never had, and
the first thing through it would be a second unmount: `g_mounts_lock`
used to be held unbroken from the namespace scan to the teardown, so two
unmounts of one mount serialised on it and nothing tested `unmounting`.
One does now. In practice `follow_mount` already refuses to walk to a
mount that is unmounting, so a second unmount by path fails before it
gets there; the guard is for the relative path resolved from inside the
mount, which does not traverse the mountpoint.

### ramfs (`kernel-services/vfs/ramfs.cee`)

`ramfs_node` = the vnode plus, for directories, a list of
`ramfs_dirent { name, len, struct vnode *child (referenced) }`. Regular
file data lives in the vnode's page cache (`readpage` zero-fills,
`writepage` is a no-op that leaves the page resident). Inode numbers
come from a per-mount counter. Every node is pinned while linked;
`unlink` drops the pin so an open file survives until its last handle
closes. `rename` moves the dirent, replacing an existing target of the
same type (a non-empty directory target is refused).

### Storage pool (`kernel/include/kernel/storage.h`)

`struct spool` is the only thing cosmofs addresses: members
(`pool_add_member`), each a mirror of up to `POOL_MAX_COPIES` copies
(`pool_add_copy`, `pool_attach_copy`, `pool_detach_copy`), spares, the
durable `epoch` and a `state_seq` that advances at every copy state
change. Reads and writes take a device-virtual address (`pool_read`,
`pool_write`, `pool_read_copy`, `pool_write_copy`); copy states,
resilvering and the region map of missed writes live in
`kernel-services/storage/pool.cee`. The header is the API reference; the
design (members, device-virtual addresses, mirrors, resilvering) is in
`docs/kernel-services/filesystem/cosmofs/design.md`.

### cosmofs (`kernel-services/filesystem/cosmofs/`)

The on-disk format (`cosmofs_format.h`: structure version
`CFS_VERSION` 15, format `CFS_FORMAT_VERSION` 11), transactions and
commit, snapshots, clones, rollback, scrub, repair, mirrors and
encryption are described in
`docs/kernel-services/filesystem/cosmofs/design.md`, which is
authoritative. This document once carried a summary of the first
format; it went stale (superblock version 1, a 264-extent bound, 48-byte
names, a single-device pool) and was removed rather than kept in step.
What the VFS relies on: cosmofs registers an `fs_type` and implements
the vnode operations (`link` included), with file data through the page
cache's `readpage`/`writepage`.

**Links in ramfs.** The target is a bounded string in the node, freed at
evict, and `ramfs_lnk_ops` has no `readpage` or `writepage`: a link is
never a page, which matters here because for ramfs the page cache *is*
the store.

### System calls (`uapi/cosmo/syscall.h`)

```text
11 open(path, flags, mode) -> h      12 stat(path, struct cosmo_stat *)    13 fstat(h, stat *)
14 lseek(h, off, whence) -> pos       15 mkdir(path, mode)                 16 unlink(path)
17 rmdir(path)                        18 rename(old, new)                  19 getdents(h, buf, len) -> bytes
20 sync()                             21 mount(source, target, fstype, flags) 22 umount(target)
```

`O_RDONLY 0`, `O_WRONLY 1`, `O_RDWR 2`, `O_CREAT 0x40`, `O_EXCL 0x80`,
`O_TRUNC 0x200`, `O_APPEND 0x400`, `O_NONBLOCK 0x800` (the named-pipes
unit: a FIFO's open rules and the open's mode; a regular file ignores
it), `O_DIRECTORY 0x10000`. `mknod(path, mode, type)` is 100 (the
named-pipes unit; `type` is `COSMO_DT_FIFO`).
`struct cosmo_stat { ino, type, mode, nlink, uid, gid, dev, size, mtime_ns, ctime_ns }` (`dev`: the mount's id);
`struct cosmo_dirent { ino, type, reclen, name[] }` records packed into
the `getdents` buffer (at least `sizeof(struct cosmo_dirent) + 2` bytes;
`-EINVAL` only when the very next entry does not fit). Paths are copied
with `strncpy_from_user` (1024
max); `open` installs the file with `HANDLE_RIGHT_READ`/`WRITE` from the
access mode, so `read`/`write`/`close` need no change. `mount` names a
block device (`vda`) and requires uid 0.

A listing's position belongs to an entry, not to a count of them: a
program may remove what it was told and go on (`rm -r` does, a buffer at
a time). On disk it is the entry's slot. In `ramfs` each entry gets the
next number of its directory when it is added (`Dirent.at`) and keeps it,
also when it is renamed there, so that a reader that renames what it is
told comes to an end (V42).

## Hard links

Roadmap 1.2 A2 (VFS-4): `vfs_link(ostart, oldpath, nstart, newpath,
follow)` gives a file another name, as `link(2)`, `linkat(2)` and the
native `SYS_link` ask.

- **What may be linked.** Anything but a directory (`-EPERM`: the tree
  stays a tree, and `..` stays one name). A final symbolic link is linked
  itself unless `follow` (Linux's `AT_SYMLINK_FOLLOW`; POSIX `link` and
  `SYS_link` do not follow). A file whose last name is gone (`VNODE_DEAD`)
  is `-ENOENT`. At `VFS_LINK_MAX` (65000) names, `-EMLINK`.
- **Where.** On the target's mount only: two mounts are `-EXDEV`, checked
  before the new name's directory is: as Linux, a link across mounts is
  refused whatever the permissions there. Then the directory as any
  creation takes it: a writable mount (`-EROFS`), write and search
  permission, `-EEXIST` for a name that exists. A filesystem without a
  `link` operation is `-EPERM` (procfs). Within cosmofs a snapshot is
  read-only both ways, and a clone and the live tree are two trees
  (`-EXDEV`), as for rename.
- **Locks.** The new name's directory, then the target under it as a
  child is taken under its parent (V7).
- **The last name decides death.** `VNODE_DEAD` ("no new lookups") is set
  by an unlink or a rename's replace only when the victim's `nlink` has
  reached zero, or the victim is a directory. A file with another name is
  still reached through it, and an open file keeps reading after its last.
- **ramfs** keeps one pin per file, not one per name: `link` adds an entry
  and a link, an unlink drops the pin with the last name, and so does the
  unmount's teardown, which meets a file once per name. The unmount's busy
  check, which counts one pin, holds for a file with many names.

## Boot composition

Roadmap M2 moved two decisions out of the VFS (`vfs_*.cee` name no
filesystem): which filesystems exist, and which is the root. Both are
made in `kernel/core/bootfs.cee`, called from `kernel_main`:

1. `vfs_init` -- the VFS alone.
2. `bootfs_init` -- register ramfs, procfs, cosmofs; `vfs_mount_root
   ("ramfs")`; a detached ramfs for anonymous files; `ramfs_populate_boot`
   (the boot archive as `/boot`, `/bin`, `/sbin`, `/etc`); a ramfs on
   `/dev`; procfs on `/proc` (both move to a disk root, "Switching the
   root").
3. after the boot modules, `bootfs_disks_ready` -- partition scan of
   every disk, then `root=` resolved against what is registered.

The kernel always starts on the ramfs root: every boot is first a "live"
boot. A disk root named by `root=` (`docs/boot/design.md`, "The command
line") is mounted and switched to by init, never by the kernel, so a
root that cannot be mounted leaves a working live system and a message
rather than a panic. The sysctls `kernel.cmdline`, `kernel.root` and
`kernel.rootdev` are what init reads; `kernel.rootdev` resolves at the
read.

## Switching the root

Roadmap M2, decision 4: every boot starts on the live ramfs root, and
init switches to a disk root named by `root=`. Two things in boot
composition make that possible without the VFS naming a filesystem:

- **`/dev` is a ramfs mount of its own** (`bootfs_init`), so the device
  nodes the kernel creates there (`/dev/console`, `/dev/tty`, `/dev/vmm`,
  `/dev/net/tap`, `/dev/fsctl`, `/dev/blkctl`) are not in the tree that
  is released; it moves like `/proc`.
- **Anonymous files live on a detached ramfs** (`vfs_mount_internal`,
  `ramfs_set_anon_mount`): a mount on no list and no mountpoint, so a
  memfd or a SysV segment outlives the root it was created under. It used
  to be "the first ramfs mounted", which was the root.

`vfs_switch_root(start, path, &old)` makes the mount whose root `path`
names (M) the root mount, in three passes:

1. Under `g_mounts_lock`: M must be a mount root, not the root, mounted
   on a directory of the current root (R), not being unmounted. Every
   other mount must be under M (it comes along), attached to R at its
   top level, which is read from its one initial-namespace reference
   (`/proc`, `/dev`), or nested in such a top-level mount -- `/dev/pts`
   in `/dev` since roadmap M4 -- whose mountpoint is a directory of that
   mount, so it moves with it unchanged; anything else is `-EBUSY` -- it
   would be left hanging off the tree being released -- and nothing has
   changed.
2. Without the lock (a lookup is filesystem I/O): each such name must be
   a directory in M that nothing covers.
3. Under the lock again: the mount count, the root and every mountpoint
   are as pass 1 saw them, then the commit, which cannot fail: each top-
   level mount moves to its directory in M (covers list, `mountpoint`,
   `parent`); M leaves its mountpoint and drops its namespace references
   (the root mount has none, V28); `g_root_mount = M`; R, reachable from
   nowhere, is marked `unmounting`.

The system call (`SYS_switch_root`) admits init alone, privileged,
unconfined (no per-process root, the initial namespace), and only while
it is the only process -- nothing else can hold a directory, an open file
or a mapping in R, or be part-way through a walk in it. It switches,
moves init's directory to `/`, then `vfs_release_old_root(R)`: the same
reference scan as an unmount, and if nothing beyond the filesystem's own
pins is held, R leaves the mount list and ramfs releases its tree (log:
`vfs: the old root (ramfs) is released: N vnodes`); otherwise R is kept
with a warning, which is memory, not an error.

Init (`docs/userland/design.md`, "The disk root") mounts the device at
`/sysroot`, switches, mounts a fresh ramfs on `/tmp` (decision 6), and
syncs before it exits, because the boot ends with init and cosmofs
commits only at sync and unmount.

## The block-device channel (`/dev/blkctl`)

Roadmap M2. What an installer needs from the kernel to put a system on a
blank disk, and nothing that interprets what is written
(`kernel-services/vfs/blkctl.cee`, `uapi/cosmo/blkctl.h`). Like
`/dev/fsctl`: 0600 and `PRIV_SYS_ADMIN` at open and at every write; a
command is one `struct cosmo_blkctl` written whole (a WRITE is the struct
and its data in the same write, at most `COSMO_BLKCTL_IO_MAX` = 256 KiB);
the result is read back from the same open file, whole or not at all,
and a failed command leaves none.

| Op | Does | Result |
|---|---|---|
| `LIST` | every registered block device | header, then `struct cosmo_blkctl_dev` each: name, sectors, sector size, flags `PART`, `RDONLY`, `BOOT` (the partition whose GUID the loader reported), `MOUNTED`; for a partition its disk, entry number, start, unique and type GUIDs |
| `READ` | `count` sectors at `sector` into kmalloc memory (DMA-able) | the bytes |
| `WRITE` | `count` sectors at `sector`; `-EBUSY` while `vfs_bdev_mounted` | none |
| `FLUSH` | `blk_flush` | none |
| `RESCAN` | `blk_part_scan` (`-EBUSY` while a partition is in use) | `struct cosmo_blkctl_rescan` |
| `FORMAT` | `vfs_format(fstype, device, label)`: `fs_type.format`, refused (`-EBUSY`) while mounted. The data after the struct, if any, is the label (S6): at most `COSMO_BLKCTL_LABEL` (16) bytes of printable ASCII with no blank, `"` or `\`, else `-EINVAL`. A whole disk with registered partitions is `-EBUSY` (`blk_part_any`): the format would leave them registered over the new filesystem, and the backup table at the disk's end would register them again at the next boot | none |
| `FORMAT_MIRROR` | `vfs_format_mirror` over the device and the one named after the struct, then optionally a label (roadmap 1.2 B2, B3) | none |
| `FORMAT_KEYED` | `vfs_format_keyed` (roadmap 1.2 B5): exactly one `struct cosmo_blkctl_keyed` after the struct -- the second device of a mirror or `""`, the label (FORMAT's rules), the pool's uuid (the slots' associated data names it, so user space chooses it), the 32-byte master key and the eight slots user space sealed it in -- through `fs_type.format_keyed`; the same refusals as FORMAT and FORMAT_MIRROR. The kernel's copy of the command is wiped before the answer; the filesystem keeps the key in its key table so the new pool mounts | none |

It sits in the VFS rather than the block layer because two of its
answers are about mounts (D8). `vfs_bdev_mounted` answers for the device,
the disk it is a partition of, and its partitions; a cosmofs pool member
other than a mount's named device is not seen (the installer does not
make multi-device pools). cosmofs's `format` is `cosmofs_format_label`: a
single-device, unencrypted pool, named or not.

## Disks as files (`disknodes.cee`)

Every disk and partition the block layer has is a file in `/dev` by its name
(`/dev/vda`, `/dev/vda1`), for the programs that read and write a disk that way:
`mkswap`, `blockdev`, `dd`, a Linux `mkfs`. Linux calls it a block device and so
does `stat` (`VNODE_BLK`, `COSMO_DT_BLK`). The mode is 0600, and opening one uses
`PRIV_SYS_ADMIN`, as `/dev/blkctl` does.

**Who makes them.** One thread, `devnodes`, compares `/dev` with the block layer's
registry each time that has changed (`blk_on_change`) and makes and removes what
differs. A driver registers its disk while the device model's lock is held, and no
lock of a filesystem may be taken under that one, so it only wakes the thread. A
caller whose user goes on to open a node (a rescan of a disk's partitions, by
`/dev/blkctl` or `BLKRRPART`) waits for it with `disk_nodes_settle`.

**What a node holds: a name.** An open looks the disk up by it and holds what it
finds. So a disk's driver can be unloaded while nobody has the disk open, and a
file opened before another disk took the name never reaches that one: it gets
`-ENODEV`.

**Reads and writes** go to the disk, in whole sectors, 64 KiB at most at once,
through a buffer of the kernel's. Nothing is cached: a write that returned is with
the disk, and `fsync` flushes the disk's own cache. A write that begins or ends
inside a sector reads the sector first; one lock for each name keeps two such
writes apart. The file has a position and an end: a read there is 0 bytes, a write
is `-ENOSPC`.

**A write is refused** (`-EBUSY`) while the disk, the disk it is a part of or a
partition of it is mounted or swapped to, by the rule and with the exception that
`/dev/blkctl` has: it is asked for each piece, and a mount made at that very moment
is not seen. Linux allows such writes; here nothing needs them, and they destroy a
filesystem.

**Numbers.** `st_rdev` is Linux's 259 for disks with no major number of their own,
and the node's inode number as the minor; a loop device has Linux's 7 and its
number. `/sys/block/*/dev` and `/proc/partitions` say the same
(`disk_nodes_number`).

## Device numbers (`devnum.cee`)

A device of bytes is a node that its driver makes in `/dev`, and CosmoOS's
own programs need no number for it. Linux's do: they know `/dev/null` by
major 1 and minor 3, whoever starts a container makes the nodes of its
`/dev` by number, and a control group's program is asked about numbers.

So a node has the number that Linux gives the device of its name, and
`stat` tells it to a Linux program: `null`, `zero`, `full`, `random`,
`urandom`, `tty`, `console`, `ptmx` and `loop-control`, and 136 with the
slave's number for a pseudo-terminal. Any other gets major 240, which Linux
keeps for local use. Disks have theirs from `disknodes.cee`.

`mknod` finds a device again by its number, on a ramfs alone, and with
Linux's `CAP_MKNOD`. A number that no device has makes a node whose open is
`ENXIO`, as on Linux. That goes for a device whose node carries something of
its driver's own, too (a terminal's, every `ptmx`'s, which is one file system
of terminals'), since only the driver can make it: a container gets those from
a `devpts` of its own, and one made by number would have led to the machine's.
An overlay that copies a device's node keeps its number. A disk's node is
`EPERM`, because it has to go when the disk goes.

An open asks the control group's programs
([devices](../../kernel/process/cgroups.md)) before the driver, and so do
`mount` and `swapon` of a disk.

## Files as disks (`loopdev.cee`)

A file can be a disk, `/dev/loop0` and on: what `mount -o loop` and `losetup` do
with an ISO image or a disk image. They are BusyBox's, or any Linux program's; the
requests are those of `linux/loop.h`, made of `/dev/loop-control` (which number is
free, one more, one less) and of the number's own file in `/dev`
(`LOOP_CONFIGURE`, `LOOP_SET_FD`, `LOOP_SET_STATUS64`, `LOOP_GET_STATUS64`,
`LOOP_SET_CAPACITY`, `LOOP_CLR_FD`). There are 64 numbers.

**A number and a disk.** A disk is registered with the block layer when a file is
put behind a number, and unregistered when it is taken away, so every registered
disk has a size and nothing else in the kernel knows of disks that are none. The
number's file in `/dev` is there from the moment somebody asked for it, because the
requests that attach are made of it, and an open file of it reaches whatever the
number is now (a file of any other disk holds the disk it opened).

**A thread for each disk.** The block layer hands over a request with the locks held
that the filesystem on the disk holds. So `submit` only queues it, and the disk's
thread, which holds nothing, reads and writes the file as a program would. The two
filesystems never nest, whichever they are, and a file on a mounted loop device can
be a disk in its turn. The transfers go through the file's page cache; a flush is
the file's `fsync`, so what a filesystem on the disk believes safe is safe.

**Memory.** Writers wait when too much is unwritten, and those they wait for may be
waiting for this thread. It does not wait with them: at the bound it writes its own
file back and goes on. For the same reason a loop device cannot be swapped to
(`-EINVAL`): its thread needs memory to write the file.

**Going away.** `LOOP_CLR_FD` on a disk that is mounted, or that somebody else has
open, makes it go when neither is so any more, and so does `LO_FLAGS_AUTOCLEAR`,
which `mount -o loop` sets: the unmount (`loop_unused`) and the last close
(`loop_opened`) look. A partition of it that is mounted or open counts as the disk
itself (`loop_whole`). While the file is a disk it is open, so its own filesystem
is busy. A file cut short under its disk gives `-EIO` where it ends.

**What differs from Linux.** A file too small for one sector is `-EINVAL`, not a disk
of no size; only regular files; `LOOP_SET_STATUS64` that would move or resize a
mounted disk is `-EBUSY`; no direct I/O, no encryption, no `LOOP_CHANGE_FD`; the
32-bit `LOOP_SET_STATUS` and `LOOP_GET_STATUS` are not there.

## Per-open character devices

A character device may keep state per open, not just per node: `chrdev_ops`
(and the underlying `vnode_ops`) carry optional `open`, `release`,
`read_file` and `write_file`. `open` runs on each open of the node and may
refuse (`-EBUSY`, `-ENOSPC`); it sets `struct file`'s `priv` to the device's
per-open instance. `read_file`/`write_file`, preferred over `read`/`write` by
`file_pread`/`pwrite`, carry the `struct file` so the device reaches `priv`.
A regular file whose filesystem gives it either hook is served by it too, with
the file's position and no page cache: `/proc/<pid>/mem`, and writes to `comm`.
`release` runs exactly once, when the last reference to that `struct file`
drops — the file is a `kobject`, so "last close" is a defined moment. A
refused `open` drops the file without running `release` (the `dev_open` flag
gates it), since `open` never succeeded. The invariant: a device's per-open
state lives and dies with its `struct file`, never with the vnode. Devices
that set none of the hooks (console, tty, `/dev/vmm`) behave exactly as
before; `/dev/net/tap` uses them to give each opener its own tap.

## File locks

Advisory locks on ranges of a regular file's bytes (`vfs_file_lock`,
`SYS_file_lock`; `kernel-services/vfs/vfs_file.cee`). A shared lock
coexists with other shared locks; an exclusive lock excludes every other
owner's lock on any of its bytes. Nothing reads or writes differently
for a lock: the programs that take them agree to.

- **The owner is the open file** (`struct file`), as with Linux's
  open-file-description locks, not the process: every handle that names one
  open file (a duplicate, for one) holds its locks together, and a
  second open of the same file is another owner, in the same process
  too. A process therefore cannot lose a lock
  by closing some other handle of the file, which is the trap of POSIX's
  process-owned record locks.
- **A lock ends** with an unlock of its bytes or with the file's last
  put (`vfs_file_release`): a process that dies holds nothing once its
  handles are closed. There is no lock that outlives its open file.
- **Ranges.** `start` and `length` in bytes, a length of 0 for "to the
  largest offset" (2^63 - 1); bytes past the file's end can be locked. A
  lock by an owner replaces that owner's locks on those bytes (shared
  made exclusive and back, in place and atomically: either the whole
  range is had or nothing changes), and an unlock inside a lock cuts it
  in two. One owner's records never overlap.
- **Waiting.** A call with `FILE_LOCK_WAIT` sleeps until no other
  owner's lock is in the way and takes its lock in the same step. It is
  woken by every call that took any of its owner's locks off a byte (an
  unlock, or a lock laid over an older one) and by every file release
  that gave locks up, and ends with `-EINTR` when its process is killed or has a signal to take. Deadlock is
  not detected: two owners that each wait for the other wait until one
  is killed. Waiters are not queued in order, so a stream of shared
  locks can starve an exclusive waiter.
- **A test** (`FILE_LOCK_TEST`) answers whether the lock would have to
  wait and for which kind of lock (exclusive if any in the way is, else
  shared), and changes nothing. The asker's own locks never count.
- **Rights.** The system call wants a handle open for reading for a
  shared lock and one open for writing for an exclusive lock; unlocking
  and testing need neither.

- **For the Linux personality** (`vfs_file_lock_as`;
  `docs/compat/linux/design.md`, "File locks") a lock can have a process
  for its owner, named by the address of its handle table: POSIX's rule,
  whose locks on a file end when the process closes any handle of it
  (`handle_close` gives the file's flush its table). And a lock with
  `FILE_LOCK_WHOLE` is `flock`'s: on the whole file, of any kind, and never
  in the way of the locks on ranges. A test can say which lock is in the
  way: its bytes, its kind and the process that asked for it.

The rules are safe CeeSafe over borrowed records: what stands in the way
of a lock (`lockInTheWay`), what taking bytes off one record does to it
(`lockCarveOne`: untouched, trimmed, split or gone), and which operations
and ranges a call may name (`lockOpKnown`, `lockLast`). The `unsafe`
functions around them walk and relink the list and call C.

The records are one list for the whole system under one spinlock
(`file-locks`), a leaf: nothing is taken and nothing is allocated or
freed under it. A lock call allocates the two records it can need (the
new lock, and the far part of a lock it cuts in two) before it takes the
spinlock. A file's release looks at the list only when a counter says
any lock exists. The list is walked whole by every call: locks are few
and long-held (a lock file per service or per virtual machine); an index
by vnode is the change to make when that stops being true.

Not there: the Linux personality's `flock` and `fcntl` locks (classic
`F_SETLK` locks are owned by the process, which these are not; backlog
USR-10), mandatory locking, and locks on directories, devices and pipes
(`-EINVAL`).

## Watching files

`kernel-services/vfs/notify.cee`: what the Linux personality's `inotify`
reaches (LX-37). A watcher is an object (`notify_open`) with watches
(`notify_add`) and a queue of events, 16,384 at most and then one that says
others were lost.

- **A watch names its file by mount and inode number** and holds no
  reference: a watched file leaves the vnode cache as any other, and a
  watched filesystem unmounts, which ends its watches (`notify_unmount`).
  A file's watches end when it has no name and no open left
  (`notify_gone`; `struct vnode.opens` counts the open files), so a reader
  of a deleted file is still told what is written to it.
- **The hooks** are where the VFS has done the thing: the open, the read,
  the write, the last close; truncation and attributes; an entry made,
  moved, removed. While nothing is watched each is one atomic load.
- **Names.** A directory's watchers are told what happens to the files in
  it, by name, and a file here knows no name of its own. So the vnode keeps
  the one it was opened by last or renamed to (`notify_name`), with the
  directory's inode number; while anything is watched a walk records the
  names it passes as well. A file with two names is told by one of them.
- **One spinlock** guards the watches, the events and the recorded names;
  only the heap's nests inside it, so a hook may run under a vnode's lock.
  All watchers wait on one queue, woken after the lock is given up: no
  waker needs a reference to a watcher that may be going away.

Not told: what a program writes through a mapping (as on Linux), and what
the kernel does without an open file, such as reading a program to run it.

## Ownership and lifetime

Mounts hold their root and mountpoint; a mount is freed at `umount`
after every other vnode of it is gone. Vnodes are freed by the last
`vnode_put` (see above). Files hold their vnode; handle tables hold
files. Page frames belong to the page cache entry and are freed by
`pagecache_drop`. `cfs_buf`s belong to the filesystem's buffer LRU;
`struct cfs` is freed at unmount. The pool holds a reference on the
block device.

## Concurrency

Described under "Locking" above. Filesystem callbacks run with the
vnode locks the VFS took; cosmofs adds `cfs->lock` beneath them. Page
cache writeback runs under `vnode->lock` and calls `writepage`, which
takes `cfs->lock`: the order `vnode->lock → pagecache.lock → cfs->lock →
blk` holds everywhere. Since the file-regions unit `pagecache.lock →
vm_space.lock` as well: a FILE fault installs its page under the cache
mutex with the space's spinlock nested inside, and truncate and
write-back take each mapping's space lock the same way, while the space
lock is never held when the mutex is taken (a region's record is
unlinked from the cache after the lock is released). `bio_complete`
runs in interrupt context and only completes a `completion`.

## Memory

Vnode ~400 bytes plus page cache entries; ramfs stores every file page
resident; cosmofs keeps 64 metadata buffers (256 KiB) and a bitmap of
`nblocks/8` bytes (256 bytes for the 8 MiB test disk) per mount.

**A freed vnode is poisoned in debug builds** (`vnode_release` fills it
with `0x5a` before `kfree`), as the pmm already poisons freed frames. The
slab poisons nothing, so without this a vnode freed under a walk kept
looking like a directory until its memory was reused, and the cwd-ref
unit's use-after-free test passed on a broken kernel every time
(`docs/audit/next-subsystem-cwd-hold.md`, "Measured"). With it the same
test caught the bug in one boot of five; the held-walk seam below is
what makes it every boot.

## Socket and FIFO nodes

A unix socket's name in the filesystem is a `VNODE_SOCK` (the
unix-sockets unit, `docs/kernel/ipc/design.md`): a node with no contents
and no operations of its own, made by `bind` through the optional
`mknod` vnode operation (`vfs_mknod`, the same parent rules as
`create`), owned by the caller, mode 0755. The node is a name and an
access control -- `connect` needs write permission on it -- and not the
socket: the socket keeps a reference to the node from bind to release
and a registry in `kernel/ipc/unix.c` maps the node to it; `unlink`
removes the name and leaves the socket and its connections alone;
`open` of the node is `-ENXIO`. ramfs implements `mknod`; cosmofs has no
on-disk type for a socket and leaves it NULL, so `bind` on a cosmofs
path is `-EOPNOTSUPP` -- socket names live under the ramfs root, which
is where Unix keeps them too.

A named pipe is a `VNODE_FIFO` (the named-pipes unit,
`docs/kernel/ipc/design.md`, "Named pipes"), made by `SYS_mknod`
through the same `mknod` operation, owned by the caller, mode as given.
Unlike a socket's name it is opened: `vfs_open` applies the file's
permission checks and the node's per-open hooks (`open` waits for the
other side by POSIX's rules or refuses `-ENXIO`, `release` takes the
open's count back), `file_pread`/`file_pwrite` route to `read_file`/
`write_file` as for a character device (no vnode lock across the ring,
no position, `lseek` `-ESPIPE`), and the file's readiness comes from
the vnode's optional `ready`/`poll_wq`/`set_nonblock` -- three
operations `struct vnode_ops` and `chrdev_ops` gained in that unit,
which the file kobject type delegates to when present (a file without
them is always ready, never changes and cannot be made non-blocking,
as before). `open` keeps `COSMO_O_NONBLOCK` in `file->flags`. ramfs
allocates the node's `struct fifo` at `mknod` and frees it at evict;
cosmofs and procfs refuse the type as they refuse a socket's.

## Error handling

Every VFS entry validates before calling into a filesystem
(`-ENOENT`, `-ENOTDIR`, `-EISDIR`, `-EEXIST`, `-ENOTEMPTY`, `-EXDEV`,
`-EROFS`, `-ENAMETOOLONG`, `-EBADF`, `-EINVAL`). cosmofs reports `-EIO`
for any checksum, magic, kind or block-number mismatch and `-ENOSPC`
when the bitmap is exhausted; a failed operation inside a transaction
leaves the in-memory state consistent (allocation is the last
fallible step of every mutation, done before pointers are rewritten)
and the on-disk state untouched until commit.

## Write-back errors

The unit `docs/audit/next-subsystem-file-path.md`. Dirty pages are
written back at `fsync`, at `sync`, at a file's `close`, at a file's
last reference and at a vnode's last reference. The rule for a failure,
in three parts:

1. **The page cache remembers.** `pagecache_sync` stops at the first
   `writepage`/`writepages` error, leaves the failed pages dirty for the
   next attempt, and records the error where it is seen: `pc->wb_err`
   and `pc->wb_seq` (incremented per recording) under `pc->lock`, the one
   lock every write-back passes through. No caller records, and no
   caller's locking matters: `vnode_release` holds nothing, cosmofs's
   `sync` (which `vfs_sync` reaches through `mnt->fs->sync`) holds
   `vn->lock` per vnode, `file_sync` and `file_flush` hold `f->lock`
   then `vn->lock`. (`file_pread` and `file_pwrite` hold `vn->lock` for
   the regular-file path only: the character-device path runs with no
   filesystem lock, invariant V32.) `pagecache_error_since(pc, seen, &err, &now)` reads
   the pair under the same lock.
2. **Each open file hears once.** `file.wb_seq_seen` is set at open to
   the current sequence (a failure before the open is not this file's).
   `file_sync` (`fsync`) and `file_flush` (`close`) run the write-back
   and then consult the record: a failure recorded after `wb_seq_seen`
   -- this attempt's own or a neighbour's since -- is returned once, and
   `wb_seq_seen` advances to the current sequence as it is reported, so
   the next successful call returns 0. Linux's `errseq_t` contract
   without the wrapping arithmetic.
3. **`close` asks before it lets go.** `struct kobject_io_type` has an
   optional `flush`; `handle_close` calls it on the object it is about to
   put, before the put and outside the table lock, and returns its result
   -- the handle is closed regardless (POSIX allows `close` to fail with
   `EIO`; the descriptor is gone). The file's `flush` is `file_flush`.
   An exiting process's `handle_table_destroy` and a `dup2` over an open
   slot discard the result: nobody is there to read it. `file_release`
   keeps its last-reference write-back for a file that reached zero some
   other way, and `pagecache_sync` records its failure like any other.

**What there is to write is what the cache holds**, not what the file's length
says: a file can be one large hole. `pagecache_sync` goes from page to page,
and once it has met as many without a dirty one as its table is wide, it asks
the table for the next 32.

**What the vnode's release does.** A named file's (`nlink > 0`) dirty
pages get one last attempt; what is then dropped is data lost with no
file left to tell, counted in `pagecache_stats.dropped_dirty` and said
once per event (`vfs: N dirty page(s) of inode I on FS lost: write-back
failed (E)`). An unlinked file's pages have no reader left: they are
neither written back (the audit's 8.2 LOW, which the release used to
do) nor counted. The `cosmofs-reserve` self-test is the case the rule
was written against: it fills a disk on purpose, and its last file's
sixteen pages -- accepted into the page cache before the bitmap ran out
-- fail at the release with `-ENOSPC`. That file is named, so the run
says so (`16 dirty page(s) of inode 16 on cosmofs lost: write-back
failed (-28)`): the one loss the suite makes, silent before this unit.
The test itself learns the `-ENOSPC` from its `fsync`.

### Refused at the write (CFS-32, invariant V39)

A failure the filesystem can know before the page is dirty is refused
then, not found at write-back. The vnode operation `dirty_check(vn,
index, dirty)` is asked before a clean page becomes dirty, with the
vnode's dirty pages so far; a filesystem without one is never asked. Its
refusal is the write's error before a byte is copied. `pagecache_write`
holds the vnode lock, so a refusal of `-EFBIG` while the vnode has dirty
pages first writes those back once and asks again -- a filesystem charges
a dirty page for the worst its write-back can cost, and writing them
turns the charge into what they did cost. A write fault holds only the
cache lock, so it cannot, and a refusal there is the fault's `SIGBUS`. A
write the refusal cuts short returns what it took.

cosmofs charges for its run bound (cosmofs `design.md`, "The run bound,
charged at the write"), for a snapshot's tree (its write-back is
`-EROFS`) and for an abandoned transaction (`-EIO`). The loss the release
rule above reports is then a write-back that failed for a reason the
filesystem could not have known when the page was dirtied: a device
error, and until MEM-9 an `-ENOSPC`.

Nothing in cosmofs's transaction model moves: a data-page refusal is a
returned error, not a poisoned mount (`cfs_fail` is reached only from
rename's recovery and the commit's post-superblock failure).

A refusal of `-ENOSPC` (cosmofs's space charge, MEM-9) is first
treated as `-EFBIG` is, the vnode's pages written once and the page
asked about again, and then gets one more chance in `file_pwrite`: with
the vnode lock still held, as `file_sync` does, it writes the vnode's
pages, commits through the vnode's `sync`, and writes once more, since
blocks the open transaction replaced are free only once it commits. A
second refusal is the writer's `ENOSPC`.

### Dirty pages, bounded (MEM-9, invariant V40)

Dirty pages of reclaimable mounts (every mount but ramfs's, whose pages
are its store) are counted machine-wide, `pagecache_dirty_pages()`, and
bounded: at most `pagecache_limit() / PAGECACHE_DIRTY_DIVISOR`, half the
cache limit, so an eighth of RAM (32 MiB on a 256 MiB guest). The
fraction is chosen once here and is not a test's to tune. A writer that
finds the count at the bound is throttled in `pagecache_throttle`: it
writes back its own file (`pagecache_sync` under the vnode lock, the
order `file_sync` uses), and while the count is still at the bound it
sleeps on the `pagecache-dirty` wait queue, holding no lock, until a page
cleaned anywhere takes the count under it or 100 ms pass, at most fifty
times (5 s). Its own pages are the ones it can always clean; the rest
are a write-back thread's (cosmofs commits a mount whose dirty pages
pass `CFS_WB_DIRTY_PAGES`), so the sleep is bounded for a mount that has
none. Under the bound the throttle is one load.

Where it is called is the rule. `file_write` and `aio`'s write call
`file_throttle` before they take the open file's lock, and `file_pwrite`
calls it at its top; `file_pwrite_held` is the write for a caller that
holds `f->lock` and throttled first. An AIO `PWRITE` has no size cap and
holds `f->lock` across its pieces, so it also asks `pagecache_dirty_over`
(one load) once per `IO_BOUNCE_MAX` (64 KiB) of the request, as often as
a `write` is throttled, and over the bound lets the lock go between two
pieces to be throttled. The open file's lock is held across
write-back (`file_sync` takes it, then the vnode lock, then writes), so a
writer asleep under it would be waiting on a wake that lock can hold up.
The sleep is a lockdep completion class (`pagecache-dirty`; L21): each
wake, from a page cleaned under its cache lock, records the locks its
waker holds, and a wait with any of them held is reported as a cycle.

A shared mapping's write fault dirties pages without the throttle: it
holds the address space's locks and cannot sleep on write-back there. Its
pages are counted and bound the next `write`.

## Performance

Not a goal in this phase: linear directories, one lock per filesystem,
synchronous commit, no read-ahead. The structures (extents, a
buffer LRU, a page cache with per-vnode locks) are the ones a later
phase optimises.

## Security

Paths from user space are length-checked copies; the kernel never
follows user pointers during a walk. Every field read from disk is
bounds-checked (block numbers below `nblocks`, extent counts, inode
numbers below `next_ino`, directory entry lengths) before use, and
metadata is checksummed; corrupt or hostile images yield `-EIO`, not a
wild pointer. `mount`/`umount` need `PRIV_MOUNT` (roadmap M5). ramfs limits a
mount to `RAMFS_MAX_PAGES` (16 K pages, enforced by the page cache's
per-mount budget since audit milestone 6) so a user program cannot
exhaust RAM through `/tmp`. The mount that no path leads to, whose files
are every program's shared memory (memfd, System V segments, shared
anonymous mappings), has half of the machine's memory instead, as a
tmpfs on Linux may take: a desktop's windows are there. What counts is
the pages that were written, not how long a file is (at most
`RAMFS_MAX_FILE`, 2^47 bytes, all that a program can map): a hole is read
without a page made for it, and `vfs_punch` makes one again in a file's
middle and frees its frames, taken out of every mapping first as a
truncation does, though a private mapping's own copies stay
(docs/audit/2026-12-28-memory-files-report.md). The cache as a whole is
bounded by `pagecache_limit()` with reclaim of clean pages
(`docs/kernel/security/design.md` §3).

### Permissions

Discretionary access control is one function, `vfs_permission(vn, mask)`
with `VFS_MAY_READ/WRITE/EXEC`, judged with the caller's credentials
(`cred_current()`, `kernel/cred.h`: the process's, or the kernel's for
boot-time work): the owner bits when the effective uid matches `vn->uid`,
the group bits when the effective or a supplementary gid matches
`vn->gid`, else the other bits. A caller holding `PRIV_SYS_ADMIN` (since
roadmap M5; euid 0 alone does not) passes every
check except executing a regular file that has no x bit at all. The
checks sit where POSIX puts them: `step` needs search (`VFS_MAY_EXEC`) on
every directory it enters, including `.` and `..`; `vfs_open` needs
search on the last directory, write on it to create, and then read
and/or write on the file per the access mode, except for the file it
just created; `parent_for_mutation` (mkdir, unlink, rmdir, both parents
of rename) needs write and search; `process_chdir` needs search on the
target; `spawn` needs execute on the program (and no read: the kernel
reads it on its own authority through `vfs_open_vnode`). New vnodes are
owned by their creator's effective ids (`ramfs_new`, `cfs_create_common`;
cosmofs persists them in the inode). `/tmp` is 01777: in a directory with
the sticky bit (01000) an entry is removed, renamed or replaced only by
the owner of the entry, the owner of the directory, or a privileged
caller (`sticky_denies`). Moving a directory to another parent also
needs write permission on the directory itself (its `..` changes).

**Modes and times (roadmap M3).** `vfs_setattr(vn, what, mode, mtime)`
changes a node's permission bits (`VFS_SET_MODE`) and modification time
(`VFS_SET_MTIME`, or `VFS_SET_MTIME_NOW`); the change time becomes now.
The owner or a `PRIV_SYS_ADMIN` caller may do either; setting the time to now
is also allowed to a caller who may write the node; a read-only mount
is `-EROFS`. The fields change under `vn->lock`, and a filesystem that
stores them takes them through the optional `setattr` vnode operation:
cosmofs's is `inode_sync` (directories and files; a symbolic link's
mode and time stay in the vnode, since `inode_sync` writes one of those
two types), ramfs has none. There is no access time. File times are the
VFS's clock, `clock_now_ns`, since boot -- not the wall clock (the
inventory records it) -- so a time a caller sets explicitly and one the
VFS stamps are on different bases.

**`mkdir` of `.` or `..`** is `-EEXIST`, as Linux says (every other
mutation of a dot name stays `-EINVAL`): BusyBox tar makes `./` for an
archive that names it.

**`/dev/null` and `/dev/zero`** (`kernel-services/vfs/memdev.cee`, roadmap
M3; CeeSafe since SA7) are character devices on the ramfs `/dev`, made at boot after the
terminal's: null reads end-of-file and swallows writes, zero reads zeros
and swallows writes.

**Devices without a driver** (`devnodes.cee`, 2026-12-23): `/dev/random`
waits until the generator is seeded and then reads as `getrandom` gives,
`/dev/urandom` never waits, and what is written to either is mixed in with
no credit; `/dev/full` reads zeros and answers a write `-ENOSPC`. Beside
them `/dev/shm`, a directory like `/tmp` that a libc's `shm_open` keeps its
files in (they are the ramfs's: in memory, and gone at the reboot), and the
links `/dev/fd`, `/dev/stdin`, `/dev/stdout` and `/dev/stderr` to the
reader's own `/proc/self/fd`.

**`vfs_reopen`** opens a vnode again with the checks a walk that ended at it
would make. The Linux personality's `open` uses it for a name under
`/dev/fd` or `/proc/self/fd` whose file has no path to walk
(`docs/compat/linux/design.md`, "A descriptor by its name").

## Testing strategy

Self-tests: `vfs-ramfs` (create, write, read, stat, mkdir, readdir,
rename, unlink, rmdir, open-unlinked-file survives, errors), `pagecache`
(hole reads zero, cross-page writes, truncate, dirty counts), `pool`
(read/write/flush a block on `vda`), `cosmofs-format` (format the
scratch disk, mount, superblock fields, empty root), `cosmofs-ops`
(files across extents and the indirect block, directories, rename,
unlink frees blocks, remount shows the same tree and data, free-block
accounting returns to baseline), `cosmofs-crash` (mutate, drop the
transaction without commit, remount, the previous state is intact; a
corrupted superblock slot is ignored in favour of the other). Host
tests: CRC32C vectors, inode/dirent layout sizes, extent mapping
arithmetic. Init: every new system call on ramfs, then `mount("vda",
"/mnt", "cosmofs")` and a read of the file the kernel test left.

**The held-walk seam** (`docs/audit/next-subsystem-cwd-hold.md`;
`CONFIG_DEBUG` only, every entry point a no-op otherwise). The fix for
the cwd use-after-free -- a reference taken under the process lock for
the length of the walk (P29) -- has a window a few instructions wide
against a whole path walk, and a racer lands in it in some boots and not
others. The seam makes the interleaving certain. Armed by
`vfs_test_cwd_hold_arm(name)` for a process *name*, it holds the next
relative walk made by a process of that name at the one line every
relative walk from every caller shares -- `walk_parent`'s relative
branch, before `vnode_get(cur)`, with the pointer read and nothing yet
taken -- until that process's `chdir` has published its new directory
and put the old one. The order is enforced here, not arranged by the
test: `process_chdir` registers as the swapper before its own lookup
(so the seam never holds the thread that releases), waits for the hold
after the lookup and **before** it publishes (a swapper that reaches
`chdir` first must not install the new directory under a walk that has
yet to capture the old one), records the old directory's count before
the put, and releases after it. The walk on resume checks the directory
is live -- `VNODE_DIR`, count nonzero, count not the poison word;
`VNODE_DEAD` is recorded, not judged, because an unlinked directory a
walk still references is exactly what the proof produces. That the put
preceded the release is read by the **releasing** side at the instant it
releases -- the count one below what it read before its put -- because
a walk woken before the put loses the race to it every time, and a count
read on resume cannot tell the two orders apart (the release-before-put
mutation survived that derivation). Both waits are killable and bounded
(five and two seconds); a timeout is recorded and fails the test by name.
One arm serves one hold. A `chdir` in a single-threaded process registers
no swapper: there is no other thread whose walk it could pull from under.
`debug.cwd_hold` reads the state (0 idle, 1 armed, 2 held, 3 released,
4 armed with the swapper waiting inside `chdir`) -- the last is what lets
a racer start its walker only once the swapper is provably ahead of it.

## Future extensibility

- Snapshots: the superblock's `snap_root` points at a block listing
  immutable roots; taking one is recording the current root before the
  next commit and excluding its blocks from `pending_free`.
- Data checksums: `csum_root` → a tree keyed by block number.
- Multiple pool members and allocation groups behind `pool_*`.
- Hard links, the sticky bit (`chmod` and `utimensat` since roadmap M3,
  `chown` since shell completeness S4: `vfs_chown`), memory-pressure
  eviction of *mapped* pages, a dentry cache, a host `mkfs`. Symbolic
  links are built (this document, "Symbolic links and the walk");
  `mmap` of files is built, over the frames the cache already owned
  (the file-regions unit, "Page cache" above).
