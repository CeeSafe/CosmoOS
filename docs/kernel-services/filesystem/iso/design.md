# ISO 9660 volumes: design

CDs, most DVDs, and the images that systems are installed from hold an
ISO 9660 volume, on a disc or written to a USB stick as it is.
`kernel-services/filesystem/iso/iso.cee` reads them. It was written from
ECMA-119, the drafts of SUSP and Rock Ridge (IEEE P1281 and P1282) and
Microsoft's Joliet.

## Which names

A disc can have its files' names three ways, and most have two of them. The
reader takes the best that a disc has:

1. **Rock Ridge**, what Unix systems add: names as they were, modes, owners,
   links, devices, times. It is there when a field that only it has is in the
   root's own record.
2. **Joliet**, what Windows adds: a second tree of directories with the names
   in Unicode.
3. **The plain names**, in capitals with a version (`README.TXT;1`), which are
   given in small letters without it, as Linux gives them.

With the last two, a file may be read, and run, by everyone, and its owner is
root.

## What is read

- **The descriptions**, from block 16 on, 64 at the most. The blocks have to
  be 2,048 bytes, which every disc has; the device's sectors may be smaller.
- **Directories**, a record at a time from the beginning. The table of all
  directories that a volume also has is not used.
- **Files**, a page at a time into the page cache, straight from the device. A
  file larger than 4 GiB is in several pieces, each with a record of its own
  under the same name; there may be 1,024 of them.
- **Rock Ridge's fields**, in the record and in the places that it says they
  go on in, 32 at the most. A name or a link's text may be cut up over many.
- **Directories that were moved.** A volume may be eight directories deep, and
  what is deeper is put elsewhere, with a file in its place that says where.
  The directory is shown where it belongs, `..` leads back there, and it is
  left out where it lies.

A mount keeps no window and no lock: each operation reads the directory into
its own four kilobytes.

## Owners, modes and devices

They are the volume's, by number. As on a disk of [ext4](../ext/design.md),
set-user-ID and set-group-ID count for nothing, and a device file cannot be
opened.

A directory is one because its record says so. Programs that make discs leave
other fields of it at nothing, and genisoimage does.

## A volume made wrong

Each directory's vnode keeps how deep it was found, and a step up must come
out in a directory less deep, or at the root, or fail. A field that says
something impossible ends the fields, and what came before it counts, because
real discs have such; a field that cannot be read is an error, because the
file would otherwise have another name. The bytes are somebody else's:
`test_iso` and `fuzz_ext` are the evidence that none of them is trusted
([testing](testing.md)).

## Drives

A drive on USB is a read-only disk with sectors of 2,048 bytes
(`drivers/usb/usb_storage.c`), as a virtual machine's on a virtio SCSI host
is (`drivers/virtio/virtio_scsi.cee`). A SATA drive is not driven (backlog
DRV-35).
