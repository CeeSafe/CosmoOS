# drivers

Device drivers built on the Device/Driver/Bus/Resource/DMA/Interrupt
framework in `kernel/device/`. Drivers contain no generic bus logic.

- `include/drivers/`: headers drivers and modules share (`pci.h`,
  `virtio.h`); on the kernel and module include paths.
- `acpi/`: static ACPI tables (RSDP, XSDT, MADT, MCFG lookup), in the
  kernel image.
- `pci/`: the PCI core (kernel image; drivers are modules and need the
  bus first). `docs/drivers/pci/`.
- `virtio/`: the `virtio` module and the `virtio_blk`, `virtio_rng`
  (in CeeSafe), `virtio_console` driver modules, built by `build/module.mk` and loaded
  from the boot archive. `docs/drivers/virtio/`.
- `ceesafe/`, `ceesafe-template/`: the device API and floor that driver
  modules written in CeeSafe share, and the template a new one starts
  from (roadmap 2.0 SA4). `ceesafe/README.md`.
- `nvme/`: the `nvme` module (milestone 9). `docs/drivers/nvme/`.
- `network/`: the `e1000e` module, the first NIC that is not virtio
  (`docs/drivers/e1000e/`), and in CeeSafe two gigabit cards, `alx` (Killer
  E2200) and `rtl8168` (Realtek), Realtek's 2.5-gigabit `rtl8125`, Intel's server and 2.5-gigabit adapters,
  `igb`, VMware's own, `vmxnet3`, Amazon's, `ena`, and Google's, `gve`; and the first Wi-Fi adapter's, `iwm` (Intel 3160).
  `network/README.md`.
- `audio/`: the `hda` module, Intel High Definition Audio, in CeeSafe. `docs/drivers/audio/`.
- `usb/`: the `xhci` module (USB core and controller driver) and the modules of its class drivers, `usb_storage`, `usb_hid` (keyboards and mice), `usb_hub` and `usb_ether` (network adapters): the first bus whose devices arrive, leave and have a parent. `docs/drivers/usb/`.
- `vmbus/`: Hyper-V's VMBus, its SCSI disks (storvsc) and its network
  adapters (netvsc), in CeeSafe, in the kernel image; `vmbus_init` runs at `bootfs_disks_ready`. `docs/drivers/vmbus/`.
- `storage/`: the `ahci` module: SATA disks through an AHCI host bus adapter, one blkdev per port (`ahci0p1`), the controller as the DMA device. `docs/drivers/ahci/`.
