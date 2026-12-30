# Kernel module build rules (Phase 5). See docs/kernel/module/.
#
# A module is an ET_REL object: its sources are compiled with the kernel
# flags (same code model, same freestanding rules, plus -DCOSMO_MODULE_BUILD),
# merged with `ld.lld -r`, and signed by scripts/modsign.py with
# $(MODSIGN_KEY) (build/config.mk: the per-machine developer key, or the
# release key). The archive entries below name where each module goes
# in the boot archive: modules/ entries load at boot in this order,
# tests/ entries are loaded by the self-tests only.
#
# To add a module: list its sources in MODULE_<name>_SRCS, add <name> to
# MODULES, and add its archive entry.

MODULE_CFLAGS := $(KERNEL_CFLAGS) -DCOSMO_MODULE_BUILD=1
MODULE_LDFLAGS := -r --no-dynamic-linker -z noexecstack --build-id=none
MODULE_OUT := $(OUT)/modules

MODSIGN := $(PYTHON) $(ROOT)/scripts/modsign.py

# SIGNING=dev: the key pair appears on first use, outside the tree. Both
# files come from one keygen run, so one rule makes both.
ifeq ($(SIGNING),dev)
$(MODSIGN_KEY) $(SIGNING_PUB) &: $(ROOT)/scripts/devkey.sh $(ROOT)/scripts/modsign.py
	$(Q)PYTHON=$(PYTHON) $(ROOT)/scripts/devkey.sh ensure $(COSMO_KEYDIR)
$(COSMO_KEYDIR)/secureboot.key $(COSMO_KEYDIR)/secureboot.cer &: $(ROOT)/scripts/devkey.sh $(ROOT)/scripts/efisign.py
	$(Q)PYTHON=$(PYTHON) $(ROOT)/scripts/devkey.sh ensure-secureboot $(COSMO_KEYDIR)
endif

MODULES := hello virtio virtio_blk virtio_scsi virtio_rng virtio_console virtio_net virtio_gpu nvme e1000e alx rtl8168 rtl8125 vmxnet3 igb ena gve iwm hda xhci usb_storage usb_hub usb_audio usb_ether usb_hid ahci cosmotest cosmotest_dep cosmotest_fail

MODULE_hello_SRCS          := modules/hello/hello.c
MODULE_virtio_SRCS         := drivers/virtio/virtio.c drivers/virtio/virtqueue.c drivers/virtio/virtq_used.c drivers/virtio/virtio_pci.c
MODULE_virtio_blk_SRCS     := drivers/virtio/virtio_blk.c
MODULE_virtio_scsi_SRCS    := drivers/virtio/virtio_scsi.c   # generated from virtio_scsi.cee (scripts/cee-gen.py)
MODULE_virtio_rng_SRCS     := drivers/virtio/virtio_rng.c   # generated from virtio_rng.cee (scripts/cee-gen.py)
MODULE_virtio_console_SRCS := drivers/virtio/virtio_console.c
MODULE_virtio_net_SRCS     := drivers/virtio/virtio_net.c
MODULE_virtio_gpu_SRCS     := drivers/virtio/virtio_gpu.c
MODULE_nvme_SRCS           := drivers/nvme/nvme.c
MODULE_e1000e_SRCS         := drivers/network/e1000e.c
MODULE_alx_SRCS            := drivers/network/alx.c   # generated from alx.cee (scripts/cee-gen.py)
MODULE_rtl8168_SRCS        := drivers/network/rtl8168.c   # generated from rtl8168.cee (scripts/cee-gen.py)
MODULE_rtl8125_SRCS        := drivers/network/rtl8125.c   # generated from rtl8125.cee (scripts/cee-gen.py)
MODULE_vmxnet3_SRCS        := drivers/network/vmxnet3.c   # generated from vmxnet3.cee (scripts/cee-gen.py)
MODULE_igb_SRCS            := drivers/network/igb.c   # generated from igb.cee (scripts/cee-gen.py)
MODULE_hda_SRCS            := drivers/audio/hda.c   # generated from hda.cee
MODULE_ena_SRCS            := drivers/network/ena.c   # generated from ena.cee (scripts/cee-gen.py)
MODULE_gve_SRCS            := drivers/network/gve.c   # generated from gve.cee (scripts/cee-gen.py)
MODULE_iwm_SRCS            := drivers/network/iwm.c   # generated from iwm.cee (scripts/cee-gen.py)
MODULE_xhci_SRCS           := drivers/usb/usb.c drivers/usb/usb_config.c drivers/usb/usb_desc.c drivers/usb/xhci.c drivers/usb/xhci_ep.c drivers/usb/xhci_handoff.c
MODULE_usb_storage_SRCS    := drivers/usb/usb_storage.c
MODULE_usb_hid_SRCS        := drivers/usb/usb_hid.c   # generated from usb_hid.cee (scripts/cee-gen.py)
MODULE_usb_hub_SRCS        := drivers/usb/usb_hub.c
MODULE_usb_audio_SRCS      := drivers/usb/usb_audio.c   # generated from usb_audio.cee (scripts/cee-gen.py)
MODULE_usb_ether_SRCS      := drivers/usb/usb_ether.c   # generated from usb_ether.cee (scripts/cee-gen.py)
MODULE_ahci_SRCS           := drivers/storage/ahci.c
MODULE_cosmotest_SRCS      := tests/modules/cosmotest.c
MODULE_cosmotest_dep_SRCS  := tests/modules/cosmotest_dep.c
MODULE_cosmotest_fail_SRCS := tests/modules/cosmotest_fail.c

# Boot order is dependency order: virtio before its device drivers.
MODULE_ARCHIVE_ENTRIES := \
	modules/hello.ko=$(MODULE_OUT)/hello.ko \
	modules/virtio.ko=$(MODULE_OUT)/virtio.ko \
	modules/virtio_blk.ko=$(MODULE_OUT)/virtio_blk.ko \
	modules/virtio_scsi.ko=$(MODULE_OUT)/virtio_scsi.ko \
	modules/virtio_rng.ko=$(MODULE_OUT)/virtio_rng.ko \
	modules/virtio_console.ko=$(MODULE_OUT)/virtio_console.ko \
	modules/virtio_net.ko=$(MODULE_OUT)/virtio_net.ko \
	modules/virtio_gpu.ko=$(MODULE_OUT)/virtio_gpu.ko \
	modules/nvme.ko=$(MODULE_OUT)/nvme.ko \
	modules/e1000e.ko=$(MODULE_OUT)/e1000e.ko \
	modules/alx.ko=$(MODULE_OUT)/alx.ko \
	modules/rtl8168.ko=$(MODULE_OUT)/rtl8168.ko \
	modules/rtl8125.ko=$(MODULE_OUT)/rtl8125.ko \
	modules/vmxnet3.ko=$(MODULE_OUT)/vmxnet3.ko \
	modules/igb.ko=$(MODULE_OUT)/igb.ko \
	modules/hda.ko=$(MODULE_OUT)/hda.ko \
	modules/ena.ko=$(MODULE_OUT)/ena.ko \
	modules/gve.ko=$(MODULE_OUT)/gve.ko \
	modules/iwm.ko=$(MODULE_OUT)/iwm.ko \
	modules/xhci.ko=$(MODULE_OUT)/xhci.ko \
	modules/usb_storage.ko=$(MODULE_OUT)/usb_storage.ko \
	modules/usb_hub.ko=$(MODULE_OUT)/usb_hub.ko \
	modules/usb_audio.ko=$(MODULE_OUT)/usb_audio.ko \
	modules/usb_ether.ko=$(MODULE_OUT)/usb_ether.ko \
	modules/usb_hid.ko=$(MODULE_OUT)/usb_hid.ko \
	modules/ahci.ko=$(MODULE_OUT)/ahci.ko \
	tests/cosmotest.ko=$(MODULE_OUT)/cosmotest.ko \
	tests/cosmotest_dep.ko=$(MODULE_OUT)/cosmotest_dep.ko \
	tests/cosmotest_fail.ko=$(MODULE_OUT)/cosmotest_fail.ko

# Driver modules written in CeeSafe (roadmap 2.0 SA4; drivers/ceesafe/README.md): their C is generated
# (scripts/cee-gen.py's MODULES), and each also links CeeSafe's runtime and the driver floor, compiled once here with
# the module flags.
CEE_MODULES := virtio_rng virtio_scsi alx rtl8168 rtl8125 vmxnet3 igb ena gve iwm hda usb_audio usb_ether usb_hid
CEE_MODULE_COMMON_OBJS := $(call objs_of,drivers/ceesafe/ceesafe_rt_core.c drivers/ceesafe/driver_floor.c)
$(eval $(call compile_rules,$(CEE_MODULE_COMMON_OBJS),MODULE_CFLAGS))
$(foreach m,$(CEE_MODULES),$(eval MODULE_$(m)_LINK := $(CEE_MODULE_COMMON_OBJS)))
# C modules with a CeeSafe part (roadmap 2.0 SA5's decoders: virtio's virtq_used.cee, xhci's usb_config.cee and usb_desc.cee) link the
# same runtime and floor.
MODULE_virtio_LINK := $(CEE_MODULE_COMMON_OBJS)
MODULE_xhci_LINK := $(CEE_MODULE_COMMON_OBJS)
# The disks' identity decoders (drivers/storage/diskid.cee, kernel/diskid.h), compiled once and linked into the three
# disk drivers with the same runtime and floor.
DISKID_OBJS := $(call objs_of,drivers/storage/diskid.c)
$(eval $(call compile_rules,$(DISKID_OBJS),MODULE_CFLAGS))
MODULE_ahci_LINK := $(DISKID_OBJS) $(CEE_MODULE_COMMON_OBJS)
MODULE_nvme_LINK := $(DISKID_OBJS) $(CEE_MODULE_COMMON_OBJS)
MODULE_usb_storage_LINK := $(DISKID_OBJS) $(CEE_MODULE_COMMON_OBJS)

# $(1) module name. The debug sections stay behind in NAME.ko.unsigned, as a program's do (scripts/mkbootarchive.py).
define module_rules
MODULE_$(1)_OBJS := $$(call objs_of,$$(MODULE_$(1)_SRCS))
$$(eval $$(call compile_rules,$$(MODULE_$(1)_OBJS),MODULE_CFLAGS))
$$(MODULE_OUT)/$(1).ko: $$(MODULE_$(1)_OBJS) $$(MODULE_$(1)_LINK) $$(ROOT)/scripts/modsign.py $$(MODSIGN_KEY) $$(SIGNING_STAMP)
	$$(call log,MODLD,$$@)
	$$(Q)mkdir -p $$(dir $$@)
	$$(Q)$$(LD) $$(MODULE_LDFLAGS) -o $$@.unsigned $$(MODULE_$(1)_OBJS) $$(MODULE_$(1)_LINK)
	$$(Q)$$(OBJCOPY) --strip-debug $$@.unsigned $$@.ship
	$$(Q)$$(MODSIGN) sign --key $$(MODSIGN_KEY) --in $$@.ship --out $$@
	$$(Q)$$(PYTHON) $$(ROOT)/scripts/check-module-elf.py $$@ $$(ARCH)
MODULE_KOS += $$(MODULE_OUT)/$(1).ko
MODULE_ANALYZE += $$(patsubst %.o,%.analyzed,$$(MODULE_$(1)_OBJS))
MODULE_ALL_OBJS += $$(MODULE_$(1)_OBJS)
endef

MODULE_KOS :=
MODULE_ANALYZE :=
MODULE_ALL_OBJS := $(CEE_MODULE_COMMON_OBJS) $(DISKID_OBJS)
MODULE_ANALYZE += $(patsubst %.o,%.analyzed,$(CEE_MODULE_COMMON_OBJS) $(DISKID_OBJS))
$(foreach m,$(MODULES),$(eval $(call module_rules,$(m))))

.PHONY: modules
modules: $(MODULE_KOS)

-include $(MODULE_ALL_OBJS:.o=.d)
