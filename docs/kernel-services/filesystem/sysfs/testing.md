# /sys: testing

- **`test_sysfs`** (host, ASan and UBSan). A machine of the test's: three
  processors of which one is off, two interfaces, two disks with three
  partitions, two PCI devices. `texts` holds files of every kind to the byte,
  `walk` goes through the whole tree (Y3) and reads each file whole and in
  pieces, `gone` takes devices away from under open files, `dmi` is a machine whose
  firmware says something of it and one whose does not, `tpm` the same of a TPM, and `memory` fails
  each allocation in turn.
- **`lxsysfs`**, in every boot test and on Linux: the processors, `lo`'s files, a
  file read from the middle, a write refused, a listing, and what the firmware says the
  machine is, with its tables kept from everyone but the superuser.
- **`make test-tpm`** reads the TPM's registers and holds them against the chip's own
  answer and the image's files.
