# ISO 9660 volumes: API

`mount("/dev/sdb", "/media", "iso9660", 0)` for a Linux program,
`mount("sdb", "/media", "iso9660", 0)` for a native one. The mount is
read-only with or without the flag.

| Answer | When |
| --- | --- |
| `EINVAL` | no device, sectors larger than 2,048 bytes, no volume there, or a description that no volume the reader can use has |
| `EIO` | the device failed; a directory or a record that cannot be one; a file that would lie past the disc's end |
| `ENOMEM` | no memory for a window, a vnode, the mount, or a file's pieces |
| `ENOTSUP` | a read of a file that is compressed (`ZF`) or laid in stripes with another; the rest of the disc is read |
| `ENXIO` | a device file on the volume was opened |
| `EROFS` | any write, from the VFS |

`/proc/filesystems` names the type, which is how `mount` without `-t` finds
it. `statfs`: `f_type` 0x9660, blocks of 2,048 bytes, none of them free.
