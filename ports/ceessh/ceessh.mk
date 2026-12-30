# ceessh, the ssh server written in CeeSafe (https://github.com/CeeSafe/ceessh;
# ports/ceessh/README.md), as a package. Its source archive carries the C
# that ceesafec generates, because the kernel's pinned ceesafec
# (scripts/cee-gen.py) was too old for ceessh when the port was made, so
# this build is a C build, as the other ports' are: static against the musl
# sysroot and compiler-rt builtins the BusyBox port builds, through its cc
# wrapper. It links nothing else: the cryptography is CeeSafe's too. The
# source archive is pinned by version and SHA-256 and fetched once into
# $(PORTS_CACHE) through scripts/fetch-pinned.py, from `dist/` in ceessh's
# repository, then from this repository's pinned-sources release.

CEESSH_VERSION := 0.1.10
CEESSH_SHA256  := 188b3362ec82bcb5a302294326570bfc613d2faf58e405b04115a516c940aced
CEESSH_URL     := https://raw.githubusercontent.com/CeeSafe/ceessh/a6231229b090f083ec7c46328ccb6e5e3bd29fc1/dist/ceessh-$(CEESSH_VERSION).tar.gz
CEESSH_TAR     := $(PORTS_CACHE)/ceessh-$(CEESSH_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants.
CEESSH_DIR     ?= $(dir $(OUT))ceessh-$(ARCH)
CEESSH_STAGE   := $(CEESSH_DIR)/stage
CEESSH_ELF     := $(CEESSH_STAGE)/usr/sbin/ceesshd
CEESSH_FILES   := $(addprefix $(ROOT)/ports/ceessh/,package ceesshd.svc ceesshd_config start)

$(CEESSH_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(CEESSH_SHA256) $(CEESSH_URL) \
		$(PINNED_MIRROR)/$(notdir $(CEESSH_TAR))

# -ffile-prefix-map keeps the build directory out of the binary (make
# reproducible).
$(CEESSH_ELF): $(CEESSH_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/ceessh/ceessh.mk $(CEESSH_FILES)
	$(call log,CEESSH,$(CEESSH_VERSION) $(BB_TARGET))
	$(Q)rm -rf $(CEESSH_DIR)/src $(CEESSH_STAGE)
	$(Q)mkdir -p $(CEESSH_DIR)/src
	$(Q)tar -xzf $(CEESSH_TAR) -C $(CEESSH_DIR)/src --strip-components=1
	$(Q)$(MAKE) -s -C $(CEESSH_DIR)/src CC=$(BB_CC) CFLAGS="-O2 -ffile-prefix-map=$(CEESSH_DIR)=ceessh" ceesshd \
		> $(CEESSH_DIR)/build.log 2>&1 || { tail -40 $(CEESSH_DIR)/build.log; exit 1; }
	$(Q)mkdir -p $(CEESSH_STAGE)/usr/sbin $(CEESSH_STAGE)/etc/ssh $(CEESSH_STAGE)/etc/svc
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(CEESSH_DIR)/src/ceesshd $(CEESSH_ELF)
	$(Q)cp $(ROOT)/ports/ceessh/ceesshd_config $(CEESSH_STAGE)/etc/ssh/ceesshd_config
	$(Q)cp $(ROOT)/ports/ceessh/start $(CEESSH_STAGE)/etc/ssh/ceesshd-start
	$(Q)cp $(ROOT)/ports/ceessh/ceesshd.svc $(CEESSH_STAGE)/etc/svc/ceesshd

.PHONY: ceessh
ceessh: $(CEESSH_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/ceessh/package=$(CEESSH_STAGE)
SERVER_PACKAGE_DEPS += $(CEESSH_ELF) $(ROOT)/ports/ceessh/package
