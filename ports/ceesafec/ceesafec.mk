# ceesafec, the CeeSafe compiler, built for the architecture in hand
# (ports/ceesafec/README.md): the `ceesafec` package. Static against the musl
# sysroot the BusyBox port builds, through its cc wrapper, from the C that the
# compiler makes of itself, which its release has as an archive. The archive is
# pinned by version and SHA-256 and fetched once into $(PORTS_CACHE) through
# scripts/fetch-pinned.py.

# The version that builds CosmoOS (scripts/cee-gen.py's CEESAFEC_VERSION; ci's is a
# binary, of another digest): they move together, and test-ports compares
# what the two make of the kernel's own sources.
CSC_VERSION := 0.95.132
CSC_SHA256  := 915ee1af4033103c1ea3696da86d109d75d252da1feb1ad2cfe56604b917e8a3
CSC_FILE    := ceesafec-$(CSC_VERSION)-seed.tar.gz
CSC_URL     := https://github.com/CeeSafe/CeeSafe/releases/download/v$(CSC_VERSION)/$(CSC_FILE)
CSC_TAR     := $(PORTS_CACHE)/$(CSC_FILE)

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in a source directory named by its version. CSC_STAGE is the
# install the package takes its files from (ports/ceesafec/package).
CSC_DIR     ?= $(dir $(OUT))ceesafec-$(ARCH)
CSC_SRC     := $(CSC_DIR)/src-$(CSC_VERSION)
CSC_STAGE   := $(CSC_DIR)/stage
CSC_ELF     := $(CSC_STAGE)/usr/bin/ceesafec
CSC_INCLUDE := $(ROOT)/ports/ceesafec/include

$(CSC_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(CSC_SHA256) $(CSC_URL) $(PINNED_MIRROR)/$(notdir $(CSC_TAR))

# The flags are those of the archive's own README. main.c is the compiler (50
# MB of C, two minutes and 1.6 GB of memory); the rest is its runtime.
$(CSC_ELF): $(CSC_TAR) $(CSC_INCLUDE)/linux/vm_sockets.h $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/ceesafec/ceesafec.mk
	$(call log,CEESAFEC,$(CSC_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(CSC_SRC) $(CSC_STAGE)/usr/bin $(CSC_STAGE)/usr/include/linux
	$(Q)tar -xzf $(CSC_TAR) -C $(CSC_SRC) --strip-components=1
	$(Q)cd $(CSC_SRC) && $(BB_CC) -std=c11 -O2 -ffp-contract=off -fno-math-errno \
		-ffile-prefix-map=$(CSC_SRC)=ceesafec -I $(CSC_INCLUDE) -I . *.c -o ../ceesafec -lm -lpthread \
		> $(CSC_DIR)/build.log 2>&1 || { tail -40 $(CSC_DIR)/build.log; exit 1; }
	$(Q)cp $(CSC_INCLUDE)/linux/vm_sockets.h $(CSC_STAGE)/usr/include/linux/
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(CSC_DIR)/ceesafec $@

.PHONY: ceesafec
ceesafec: $(CSC_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/ceesafec/package=$(CSC_STAGE)
SERVER_PACKAGE_DEPS += $(CSC_ELF) $(ROOT)/ports/ceesafec/package
