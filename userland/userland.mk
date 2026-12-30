# User programs (docs/userland/). Every program is one or more C files
# linked as crt0.o objects libc.a with the shared user.ld at 4 MiB. The
# program list also generates the boot archive entries: bin/<name> for
# the coreutils and the shell, sbin/<name> for the system tools, etc/ for
# the scripts; init keeps its `init=` entry (the kernel finds it by name).

USER_LD := $(ROOT)/userland/user.ld

# name := directory
USER_BIN_PROGRAMS  := sh echo cat ls cp mv rm mkdir mkfifo rmdir pwd true false sleep sync
USER_SBIN_PROGRAMS := mount umount ps kill dmesg sysctl vmctl vmmtest polltest screentest trunctest locktest hostname svc fsctl cosmo-install cosmo-upgrade cosmo-verify netcfg nft priv ip wifi syslogd \
	lsblk blkid mkfs.cosmofs cosmo-snap fsck.cosmofs cosmo-pool cosmo-key cosmo-tpm cosmo-done cosmo-programs cosmo-grow cosmo-seed cosmo-shrink

PROG_DIR_sh     := shell
PROG_DIR_echo   := coreutils
PROG_DIR_cat    := coreutils
PROG_DIR_ls     := coreutils
PROG_DIR_cp     := coreutils
PROG_DIR_mv     := coreutils
PROG_DIR_rm     := coreutils
PROG_DIR_mkdir  := coreutils
PROG_DIR_mkfifo := coreutils
PROG_DIR_rmdir  := coreutils
PROG_DIR_pwd    := coreutils
PROG_DIR_true   := coreutils
PROG_DIR_false  := coreutils
PROG_DIR_sleep  := coreutils
PROG_DIR_sync   := coreutils
PROG_DIR_mount  := system
PROG_DIR_umount := system
PROG_DIR_ps     := system
PROG_DIR_kill   := system
PROG_DIR_dmesg  := system
PROG_DIR_sysctl := system
PROG_DIR_vmctl  := system
PROG_EXTRA_SRCS_vmctl := tools/fdt/fdt.c tools/fdt/fdt_read.c userland/system/vq.c userland/system/vblk.c userland/system/vnet.c userland/system/vmnet.c
PROG_DIR_hostname := system
PROG_DIR_wifi := system
PROG_DIR_vmmtest := system
PROG_DIR_polltest := system
PROG_DIR_screentest := system
PROG_DIR_trunctest := system
PROG_DIR_locktest := system
PROG_DIR_netcfg := system
PROG_DIR_nft := system
PROG_DIR_ip := system
PROG_DIR_syslogd := system
PROG_DIR_priv := system
PROG_DIR_svc    := system
PROG_DIR_fsctl  := system
PROG_EXTRA_SRCS_fsctl := userland/system/fsreport.c
PROG_DIR_fsck.cosmofs := system
PROG_EXTRA_SRCS_fsck.cosmofs := userland/system/fsreport.c
PROG_DIR_cosmo-snap := system
PROG_DIR_cosmo-pool := system
PROG_DIR_cosmo-key := system
PROG_EXTRA_SRCS_cosmo-key := userland/lib/argon2.c userland/lib/blake2b.c userland/lib/chacha20.c userland/lib/keyslot.c \
	userland/lib/fskey.c userland/lib/rootsnap.c userland/lib/secret.c userland/system/blkdevs.c userland/system/upgrade_fat.c
# An encrypted root whose key the TPM keeps.
PROG_DIR_cosmo-tpm := system
PROG_EXTRA_SRCS_cosmo-tpm := userland/lib/tpm2.c userland/lib/argon2.c userland/lib/blake2b.c userland/lib/chacha20.c \
	userland/lib/keyslot.c userland/lib/fskey.c userland/lib/rootsnap.c userland/lib/secret.c userland/system/espfile.c \
	userland/system/blkdevs.c userland/system/upgrade_fat.c
PROG_DIR_cosmo-done := system
PROG_EXTRA_SRCS_cosmo-done := userland/system/espfile.c userland/system/blkdevs.c userland/system/upgrade_fat.c
PROG_DIR_cosmo-programs := system
PROG_EXTRA_SRCS_cosmo-programs := userland/system/espfile.c userland/system/blkdevs.c userland/system/upgrade_fat.c
PROG_DIR_cosmo-install := system
PROG_EXTRA_SRCS_cosmo-install := userland/system/install_gpt.c userland/system/install_table.c userland/system/install_copy.c \
	userland/system/install_sha512.c \
	userland/system/upgrade_fat.c userland/system/blkdevs.c userland/system/upgrade_be.c \
	userland/lib/argon2.c userland/lib/blake2b.c userland/lib/chacha20.c userland/lib/keyslot.c userland/lib/secret.c \
	userland/lib/signedlists.c
PROG_DIR_cosmo-upgrade := system
PROG_EXTRA_SRCS_cosmo-upgrade := userland/system/upgrade_fat.c userland/system/blkdevs.c userland/system/install_sha512.c \
	userland/system/upgrade_ed25519.c userland/system/relsig.c userland/lib/fetch.c userland/lib/rootsnap.c \
	userland/system/upgrade_be.c userland/system/upgrade_parts.c userland/system/espfile.c \
	userland/system/upgrade_conf.c userland/lib/signedlists.c
# A release file against its signed SHA256SUMS (the upgrading guide).
PROG_DIR_cosmo-verify := system
PROG_EXTRA_SRCS_cosmo-verify := userland/system/install_sha512.c userland/system/upgrade_ed25519.c userland/system/relsig.c
# Shell completeness S6: the block devices through /dev/blkctl.
PROG_DIR_lsblk := system
PROG_EXTRA_SRCS_lsblk := userland/system/blkdevs.c
PROG_DIR_blkid := system
PROG_EXTRA_SRCS_blkid := userland/system/blkdevs.c userland/system/install_gpt.c userland/system/blkid_crc32c.c
PROG_DIR_mkfs.cosmofs := system
# Roadmap 1.3 R2: a copied image fitted to its disk (docs/userland/design.md, "First boot without a console").
PROG_DIR_cosmo-grow := system
PROG_EXTRA_SRCS_cosmo-grow := userland/system/install_gpt.c
# Room beside Windows: an NTFS partition shrunk in place (docs/userland/design.md, "Shrinking an NTFS partition").
PROG_DIR_cosmo-shrink := system
PROG_EXTRA_SRCS_cosmo-shrink := userland/system/ntfs_shrink.c userland/system/install_table.c userland/system/install_gpt.c
# Roadmap 1.3 R2: the SSH key, host name and network from a NoCloud seed, or the key and the name from a cloud.
PROG_DIR_cosmo-seed := system
PROG_EXTRA_SRCS_cosmo-seed := userland/system/seed.c userland/system/metadata.c
PROG_EXTRA_SRCS_mkfs.cosmofs := userland/system/blkdevs.c

# Test-only programs: built and archived under SELFTEST, so a release
# image carries none of them.
USER_TEST_PROGRAMS := thrtest tptest cwdtest mathtest porttest
PROG_DIR_porttest := tests
PROG_DIR_tptest := tests
PROG_DIR_mathtest := tests
PROG_DIR_thrtest := tests
PROG_DIR_cwdtest := tests

# Programs that only another program runs: /usr/lib/pkg/build, which `pkg build` is, and what it packs with.
USER_LIB_PROGRAMS := pkgpack
PROG_DIR_pkgpack := system
PROG_EXTRA_SRCS_pkgpack := userland/system/ed25519sign.c userland/system/install_sha512.c

USER_PROGRAMS := init $(USER_BIN_PROGRAMS) $(USER_SBIN_PROGRAMS) $(USER_LIB_PROGRAMS)
ifeq ($(SELFTEST),1)
USER_PROGRAMS += $(USER_TEST_PROGRAMS)
endif
PROG_DIR_init := init
PROG_EXTRA_SRCS_init := userland/lib/rootsnap.c userland/lib/signedlists.c userland/lib/signedfile.c
PROG_EXTRA_SRCS_svc := userland/lib/signedfile.c

# A program is one file, plus whatever PROG_EXTRA_SRCS_<name> lists. A program written in CeeSafe (its
# userland/<dir>/<name>.cee in scripts/cee-gen.py's PORTS; roadmap 1.3 R2) is the C generated from it; freestanding
# CeeSafe has no main, so it exports cosmo_program_main and the link names that main. CeeSafe's runtime and the
# programs' panic hook are in libc.a (libc/libc.mk), for these and for a C program with a CeeSafe part.
USER_CEE_PROGRAMS := hostname cosmo-tpm cosmo-done cosmo-programs cosmo-grow cosmo-seed cosmo-shrink netcfg nft ip wifi pkgpack sync syslogd vmmtest polltest screentest trunctest \
	locktest mathtest tptest porttest
prog_srcs = userland/$(PROG_DIR_$(1))/$(1).c $(PROG_EXTRA_SRCS_$(1))
prog_ldflags = $(if $(filter $(1),$(USER_CEE_PROGRAMS)),--defsym=main=cosmo_program_main)
prog_elf  = $(OUT)/userland/$(1).elf
prog_objs = $(call objs_of,$(call prog_srcs,$(1)))

USER_SRCS := $(sort $(foreach p,$(USER_PROGRAMS),$(call prog_srcs,$(p))))   # a shared source once
USER_OBJS := $(call objs_of,$(USER_SRCS))
$(eval $(call compile_rules,$(USER_OBJS),USER_CEE_CFLAGS))

define prog_link_rule
$(call prog_elf,$(1)): $(call prog_objs,$(1)) $(LIBC_CRT0) $(LIBC_A) $(USER_LD)
	$$(call log,LD,$$@)
	$$(Q)mkdir -p $$(dir $$@)
	$$(Q)$$(LD) $$(USER_LDFLAGS) $(call prog_ldflags,$(1)) -T $(USER_LD) -o $$@ $(LIBC_CRT0) $(call prog_objs,$(1)) $(LIBC_A)
endef
$(foreach p,$(USER_PROGRAMS),$(eval $(call prog_link_rule,$(p))))

INIT_ELF  := $(call prog_elf,init)
USER_ELFS := $(foreach p,$(USER_PROGRAMS),$(call prog_elf,$(p)))

# A native program whose name a BusyBox applet takes (roadmap M3) is
# installed as /bin/cosmo-<name>: /bin/sh is BusyBox ash, the native
# shell /bin/cosmo-sh (docs/userland/design.md, "BusyBox").
native_bin_name = $(if $(filter $(1),$(BUSYBOX_APPLETS)),cosmo-$(1),$(1))
USER_ARCHIVE_ENTRIES := \
	$(foreach p,$(USER_BIN_PROGRAMS),bin/$(call native_bin_name,$(p))=$(call prog_elf,$(p))) \
	$(foreach p,$(USER_SBIN_PROGRAMS),sbin/$(p)=$(call prog_elf,$(p))) \
	$(foreach p,$(USER_LIB_PROGRAMS),usr/lib/pkg/$(p)=$(call prog_elf,$(p))) usr/lib/pkg/build=$(ROOT)/pkg/build.sh \
	sbin/cosmo-console=$(ROOT)/userland/system/cosmo-console.sh bin/cosmo-welcome=$(ROOT)/userland/system/cosmo-welcome.sh \
	etc/profile=$(ROOT)/userland/etc/profile \
	etc/rc=$(ROOT)/userland/etc/rc \
	etc/fstab=$(ROOT)/userland/etc/fstab \
	etc/passwd=$(ROOT)/userland/etc/passwd \
	etc/group=$(ROOT)/userland/etc/group etc/hosts=$(ROOT)/userland/etc/hosts \
	etc/svc/hello=$(ROOT)/userland/etc/svc/hello \
	etc/svc/greeter=$(ROOT)/userland/etc/svc/greeter \
	etc/svc/syslogd=$(ROOT)/userland/etc/svc/syslogd etc/svc/klogd=$(ROOT)/userland/etc/svc/klogd \
	etc/svc/netcfg=$(ROOT)/userland/etc/svc/netcfg etc/ntp.conf=$(ROOT)/userland/etc/ntp.conf \
	usr/share/svc/dropbear=$(ROOT)/userland/share/svc/dropbear \
	usr/share/svc/ntpd=$(ROOT)/userland/share/svc/ntpd usr/share/svc/crond=$(ROOT)/userland/share/svc/crond \
	usr/share/svc/wifi=$(ROOT)/userland/share/svc/wifi \
	etc/pkg/repos.conf=$(ROOT)/userland/etc/pkg/repos.conf etc/pkg/provides=$(ROOT)/userland/etc/pkg/provides \
	etc/cosmo-release.conf=$(ROOT)/userland/etc/cosmo-release.conf \
	$(foreach k,$(PKG_TRUST_PUBS),etc/pkg/keys/$(notdir $(k))=$(k))
ifeq ($(SELFTEST),1)
USER_ARCHIVE_ENTRIES += etc/rc.test=$(ROOT)/userland/etc/rc.test etc/rc.linux=$(ROOT)/userland/etc/rc.linux \
	$(foreach p,$(USER_TEST_PROGRAMS),tests/native/$(p)=$(call prog_elf,$(p)))
endif
USER_ARCHIVE_DEPS := $(USER_ELFS) $(ROOT)/pkg/build.sh $(ROOT)/userland/etc/rc $(ROOT)/userland/etc/fstab $(ROOT)/userland/etc/rc.test $(ROOT)/userland/etc/rc.linux \
	$(ROOT)/userland/etc/pkg/repos.conf $(ROOT)/userland/etc/pkg/provides $(ROOT)/userland/etc/cosmo-release.conf $(PKG_TRUST_PUBS) $(ROOT)/userland/etc/passwd $(ROOT)/userland/etc/group $(ROOT)/userland/etc/hosts \
	$(ROOT)/userland/etc/svc/hello $(ROOT)/userland/etc/svc/greeter $(ROOT)/userland/etc/svc/syslogd $(ROOT)/userland/etc/svc/klogd \
	$(ROOT)/userland/etc/svc/netcfg $(ROOT)/userland/etc/ntp.conf $(ROOT)/userland/share/svc/ntpd $(ROOT)/userland/share/svc/dropbear $(ROOT)/userland/share/svc/crond $(ROOT)/userland/share/svc/wifi \
	$(ROOT)/userland/system/cosmo-console.sh $(ROOT)/userland/system/cosmo-welcome.sh $(ROOT)/userland/etc/profile

.PHONY: userland
userland: $(USER_ELFS)

-include $(USER_OBJS:.o=.d)

# install_gpt.c includes the GPT code generated from kernel/block/gpt.cee, and CeeSafe's runtime, blkid_crc32c.c the
# CRC-32C from kernel/core/crc32c.cee, and lib/blake2b.c BLAKE2b from kernel/security/blake2b.cee, from where the build
# generated them (build/cee.mk). By a path relative to the file itself each would be found, but under another name in a
# tarball's tree, and `make reproducible` would find the programs different.
$(foreach f,system/install_gpt system/blkid_crc32c lib/blake2b,$(OUT)/userland/$(f).o $(OUT)/userland/$(f).analyzed): EXTRA_CFLAGS += -I$(CEE_GEN) $(CEE_CFLAGS)
# These are generated, so the programs' own headers aren't beside them.
$(foreach f,cosmo-tpm espfile,$(OUT)/userland/system/$(f).o $(OUT)/userland/system/$(f).analyzed): EXTRA_CFLAGS += -I$(ROOT)/userland/lib -I$(ROOT)/userland/system
