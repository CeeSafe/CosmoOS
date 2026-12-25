# FAT and exFAT volumes: API

`mount("/dev/sda1", "/media", "vfat", 0)` for a Linux program,
`mount("sda1", "/media", "vfat", 0)` for a native one; `"exfat"` for exFAT. The mount is
read-only with or without the flag.

| Answer | When |
| --- | --- |
| `EINVAL` | no device, or a first sector that describes no volume of that kind that the reader can use |
| `EIO` | the device failed; a file or directory whose place on the volume is wrong, when it is opened or read |
| `ENOMEM` | no memory for a window, a vnode or the mount |
| `EROFS` | any write, from the VFS |

`/proc/filesystems` names both types, which is how `mount` without `-t` finds
it. `statfs`: `f_type` 0x4d44, or 0x2011bab0 for exFAT, Linux's; the
block size is the cluster's; the free blocks are counted from a FAT12 or FAT16
volume's table, taken from a FAT32 volume's own count, 0 when it has none that
can be true, and worked out from an exFAT volume's percentage in use.

The partition table a stick has is read by `kernel/block/mbr.cee`
(`docs/kernel/device/design.md`, "Partitions").
