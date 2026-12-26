# GNU make, built for the architecture in hand (ports/make/README.md): the
# `make` package. Static against the musl sysroot the BusyBox port builds,
# through its cc wrapper. The source archive is pinned by version and SHA-256
# and fetched once into $(PORTS_CACHE) through scripts/fetch-pinned.py.

GMAKE_VERSION := 4.4.1
GMAKE_SHA256  := 3b16b00ea1079af9f8096bbc71ff7cc00c249fc6a862003da3c42308a0adb0fe
GMAKE_FILE    := make-dfsg_$(GMAKE_VERSION).orig.tar.xz
GMAKE_URL     := http://archive.ubuntu.com/ubuntu/pool/main/m/make-dfsg/$(GMAKE_FILE)
GMAKE_TAR     := $(PORTS_CACHE)/$(GMAKE_FILE)

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in a source directory named by its version. GMAKE_STAGE is the
# install the package takes its files from (ports/make/package).
GMAKE_DIR   ?= $(dir $(OUT))make-$(ARCH)
GMAKE_SRC   := $(GMAKE_DIR)/src-$(GMAKE_VERSION)
GMAKE_STAGE := $(GMAKE_DIR)/stage
GMAKE_ELF   := $(GMAKE_STAGE)/usr/bin/make

$(GMAKE_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(GMAKE_SHA256) $(GMAKE_URL) $(PINNED_MIRROR)/$(notdir $(GMAKE_TAR))

# configure for the musl target with BusyBox's compiler wrapper (a static
# link): no Guile, no loadable objects (a static program loads none), messages
# in English. The archive has no manual (ports/make/README.md), and configure
# wants a Makefile where that was. This make's own MAKEFLAGS are kept from the one it builds.
# -ffile-prefix-map keeps the build directory out of the binary (make
# reproducible).
$(GMAKE_ELF): $(GMAKE_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/make/make.mk
	$(call log,GNUMAKE,$(GMAKE_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(GMAKE_SRC) $(GMAKE_STAGE)/usr/bin
	$(Q)tar -xJf $(GMAKE_TAR) -C $(GMAKE_SRC) --strip-components=1
	$(Q)mkdir -p $(GMAKE_SRC)/doc && echo 'all:' > $(GMAKE_SRC)/doc/Makefile.in
	$(Q)cd $(GMAKE_SRC) && env -u MAKEFLAGS -u MAKELEVEL ./configure --host=$(BB_TARGET) \
		--build=$$(sh build-aux/config.guess) CC=$(BB_CC) AR="$(AR)" RANLIB="$(AR) s" \
		CFLAGS="-O2 -ffile-prefix-map=$(GMAKE_DIR)=make" --prefix=/usr --disable-nls --disable-load \
		--without-guile --disable-dependency-tracking \
		> $(GMAKE_DIR)/configure.log 2>&1 || { tail -40 $(GMAKE_DIR)/configure.log; exit 1; }
	$(Q)env -u MAKEFLAGS -u MAKELEVEL sh -c '$(MAKE) -s -C $(GMAKE_SRC)/lib && $(MAKE) -s -C $(GMAKE_SRC) make' \
		> $(GMAKE_DIR)/build.log 2>&1 || { tail -40 $(GMAKE_DIR)/build.log; exit 1; }
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(GMAKE_SRC)/make $@

.PHONY: gmake
gmake: $(GMAKE_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/make/package=$(GMAKE_STAGE)
SERVER_PACKAGE_DEPS += $(GMAKE_ELF) $(ROOT)/ports/make/package
