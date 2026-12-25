# FAT volumes: API

`mount("/dev/sda1", "/media", "vfat", 0)` for a Linux program,
`mount("sda1", "/media", "vfat", 0)` for a native one. The mount is
read-only with or without the flag.

| Answer | When |
| --- | --- |
| `EINVAL` | no device, or a first sector that describes no FAT volume the reader can use |
| `EIO` | the device failed; a file or directory whose place on the volume is wrong, when it is opened or read |
| `ENOMEM` | no memory for a window, a vnode or the mount |
| `EROFS` | any write, from the VFS |

`/proc/filesystems` names the type, which is how `mount` without `-t` finds
it. `statfs`: `f_type` 0x4d44, Linux's; the block size is the cluster's; the
free blocks are counted from a FAT12 or FAT16 volume's table and taken from a
FAT32 volume's own count, 0 when it has none that can be true.

The partition table a stick has is read by `kernel/block/mbr.cee`
(`docs/kernel/device/design.md`, "Partitions").
