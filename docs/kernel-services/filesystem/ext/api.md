# ext2, ext3 and ext4 volumes: API

`mount("/dev/sdb2", "/media", "ext4", 0)` for a Linux program,
`mount("sdb2", "/media", "ext4", 0)` for a native one. The mount is read-only
with or without the flag. `ext4`, `ext3` and `ext2` are three names for one
reader: each mounts any of the three.

| Answer | When |
| --- | --- |
| `EINVAL` | no device, sectors larger than the volume's blocks, or a description that no volume the reader can use has: a feature it does not know is one such |
| `EIO` | the device failed; an inode, a directory or a map that cannot be one; a journal that could not be read |
| `ENOMEM` | no memory for a window, a vnode, the mount, or what its journal holds |
| `ENOTSUP`, `ENOKEY` | a file or directory kept whole in its inode (`inline_data`), or encrypted |
| `ENXIO` | a device file on the volume was opened |
| `EROFS` | any write, from the VFS |

`/proc/filesystems` names the types, which is how `mount` without `-t` finds
one. `statfs`: `f_type` 0xef53 and the volume's own counts.
