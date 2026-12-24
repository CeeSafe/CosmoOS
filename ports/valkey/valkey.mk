# Valkey, built for the architecture in hand (ports/valkey/README.md): the
# `valkey` package, the BSD-licensed server that speaks Redis's protocol, with
# its command line. Static against the musl sysroot the BusyBox port builds,
# through its cc wrapper; its own dependencies come with its source. The
# source archive is pinned by version and SHA-256 and fetched once into
# $(PORTS_CACHE) through scripts/fetch-pinned.py.

VALKEY_VERSION := 9.2.2
VALKEY_SHA256  := 3f9c5968701a17f16497f77396e2d1ea658c65533a455a0584d7d93fb6c072c8
VALKEY_URL     := https://github.com/valkey-io/valkey/archive/refs/tags/$(VALKEY_VERSION).tar.gz
VALKEY_TAR     := $(PORTS_CACHE)/valkey-$(VALKEY_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in a source directory named by its version. VALKEY_STAGE is
# the install the package takes its files from (ports/valkey/package).
VALKEY_DIR   ?= $(dir $(OUT))valkey-$(ARCH)
VALKEY_SRC   := $(VALKEY_DIR)/src-$(VALKEY_VERSION)
VALKEY_STAGE := $(VALKEY_DIR)/stage
VALKEY_ELF   := $(VALKEY_STAGE)/usr/bin/valkey-server

$(VALKEY_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(VALKEY_SHA256) $(VALKEY_URL) $(PINNED_MIRROR)/$(notdir $(VALKEY_TAR))

# Valkey's own Makefile, no configure: the target named by uname_S and
# uname_M, the compiler BusyBox's wrapper (a static link), musl's allocator
# in place of jemalloc, Lua built in (static-lua.patch finds it without a
# dynamic loader), no TLS (an ssh tunnel until there is an OpenSSL here) and
# no systemd. SOURCE_DATE_EPOCH, -ffile-prefix-map and GIT_CEILING_DIRECTORIES
# keep the time, the build directory and this repository's commit out of the
# binary (make reproducible).
VALKEY_MAKE_FLAGS = CC=$(BB_CC) AR="$(AR)" RANLIB="$(AR) s" uname_S=Linux uname_M=$(ARCH) MALLOC=libc \
	USE_SYSTEMD=no BUILD_TLS=no BUILD_RDMA=no PKG_CONFIG=false OPTIMIZATION=-O2 V=1

$(VALKEY_ELF): $(VALKEY_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/valkey/valkey.mk \
		$(ROOT)/ports/valkey/valkey.conf $(ROOT)/ports/valkey/valkey.svc $(ROOT)/ports/valkey/start \
		$(ROOT)/ports/valkey/static-lua.patch
	$(call log,VALKEY,$(VALKEY_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(VALKEY_SRC) $(VALKEY_STAGE)/usr/bin $(VALKEY_STAGE)/etc $(VALKEY_STAGE)/usr/share/svc
	$(Q)tar -xzf $(VALKEY_TAR) -C $(VALKEY_SRC) --strip-components=1
	$(Q)cd $(VALKEY_SRC) && GIT_CEILING_DIRECTORIES=$(VALKEY_DIR) git apply $(ROOT)/ports/valkey/static-lua.patch
	$(Q)env -u MAKEFLAGS SOURCE_DATE_EPOCH=0 GIT_CEILING_DIRECTORIES=$(VALKEY_DIR) \
		CFLAGS="-ffile-prefix-map=$(VALKEY_DIR)=valkey" \
		$(MAKE) -s -C $(VALKEY_SRC)/src $(VALKEY_MAKE_FLAGS) valkey-server valkey-cli valkey-benchmark \
		> $(VALKEY_DIR)/build.log 2>&1 || { tail -40 $(VALKEY_DIR)/build.log; exit 1; }
	$(Q)cp $(ROOT)/ports/valkey/valkey.conf $(VALKEY_STAGE)/etc/valkey.conf
	$(Q)cp $(ROOT)/ports/valkey/start $(VALKEY_STAGE)/etc/valkey-start
	$(Q)cp $(ROOT)/ports/valkey/valkey.svc $(VALKEY_STAGE)/usr/share/svc/valkey
	$(Q)for f in valkey-cli valkey-benchmark valkey-server; do \
		$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(VALKEY_SRC)/src/$$f \
			$(VALKEY_STAGE)/usr/bin/$$f || exit 1; \
	done

.PHONY: valkey
valkey: $(VALKEY_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/valkey/package=$(VALKEY_STAGE)
SERVER_PACKAGE_DEPS += $(VALKEY_ELF) $(ROOT)/ports/valkey/package
