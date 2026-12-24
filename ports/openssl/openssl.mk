# OpenSSL, built for the architecture in hand (ports/openssl/README.md): the
# `openssl` package, its command, and the static libssl and libcrypto that
# Python links (ports/python/). Static against the musl sysroot the BusyBox
# port builds, through its cc wrapper. The source archive is pinned by version
# and SHA-256 and fetched once into $(PORTS_CACHE) through
# scripts/fetch-pinned.py.

OPENSSL_VERSION := 3.5.10
OPENSSL_SHA256  := 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
OPENSSL_URL     := https://github.com/openssl/openssl/releases/download/openssl-$(OPENSSL_VERSION)/openssl-$(OPENSSL_VERSION).tar.gz
OPENSSL_TAR     := $(PORTS_CACHE)/openssl-$(OPENSSL_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in directories named by its version. OPENSSL_PREFIX is what
# a program links; OPENSSL_STAGE what the package takes.
OPENSSL_DIR    ?= $(dir $(OUT))openssl-$(ARCH)
OPENSSL_SRC    := $(OPENSSL_DIR)/src-$(OPENSSL_VERSION)
OPENSSL_PREFIX := $(OPENSSL_DIR)/prefix
OPENSSL_STAGE  := $(OPENSSL_DIR)/stage
OPENSSL_ELF    := $(OPENSSL_STAGE)/usr/bin/openssl
OPENSSL_A      := $(OPENSSL_PREFIX)/lib/libssl.a $(OPENSSL_PREFIX)/lib/libcrypto.a

$(OPENSSL_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(OPENSSL_SHA256) $(OPENSSL_URL) $(PINNED_MIRROR)/$(notdir $(OPENSSL_TAR))

# Its own Configure, for the generic Linux target of the architecture. What a
# static program has no use for is left out (shared libraries, loadable
# modules and engines), and so are the protocols and ciphers that OpenSSL
# itself calls legacy or off by default, the locked heap (it wants a header of
# Linux's that the sysroot has not), and the tests and manual pages. The
# compiler wrapper is what links static: with -static here, OpenSSL's
# Configure would turn threads off, and Python needs them.
# --openssldir is where it looks for its configuration, and for certificate
# authorities, whose file is the base system's bundle and not cert.pem.
# SOURCE_DATE_EPOCH, -ffile-prefix-map and buildinf.patch keep the time and
# the build directory out of the binary (make reproducible).
OPENSSL_TARGET_x86_64  := linux-x86_64
OPENSSL_TARGET_aarch64 := linux-aarch64
OPENSSL_OPTIONS := no-shared no-pic no-dso no-module no-engine no-tests no-docs no-legacy no-ssl3 no-weak-ssl-ciphers \
	no-comp no-afalgeng no-ktls no-async no-quic no-secure-memory

$(OPENSSL_ELF) $(OPENSSL_A) &: $(OPENSSL_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/openssl/openssl.mk \
		$(ROOT)/ports/openssl/cafile.patch $(ROOT)/ports/openssl/buildinf.patch
	$(call log,OPENSSL,$(OPENSSL_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(OPENSSL_SRC) $(OPENSSL_PREFIX)/lib $(OPENSSL_PREFIX)/include/openssl $(OPENSSL_STAGE)/usr/bin \
		$(OPENSSL_STAGE)/etc/ssl
	$(Q)tar -xzf $(OPENSSL_TAR) -C $(OPENSSL_SRC) --strip-components=1
	$(Q)cd $(OPENSSL_SRC) && GIT_CEILING_DIRECTORIES=$(OPENSSL_DIR) git apply \
		$(ROOT)/ports/openssl/cafile.patch $(ROOT)/ports/openssl/buildinf.patch
	$(Q)cd $(OPENSSL_SRC) && env -u CROSS_COMPILE CC=$(BB_CC) AR="$(AR)" RANLIB="$(AR) s" CFLAGS= SOURCE_DATE_EPOCH=0 \
		perl ./Configure $(OPENSSL_TARGET_$(ARCH)) $(OPENSSL_OPTIONS) --prefix=/usr --openssldir=/etc/ssl \
		-O2 -ffile-prefix-map=$(OPENSSL_DIR)=openssl > $(OPENSSL_DIR)/configure.log 2>&1 \
		|| { tail -40 $(OPENSSL_DIR)/configure.log; exit 1; }
	$(Q)env -u CC -u CFLAGS -u AR SOURCE_DATE_EPOCH=0 $(MAKE) -s -C $(OPENSSL_SRC) build_sw \
		> $(OPENSSL_DIR)/build.log 2>&1 || { tail -40 $(OPENSSL_DIR)/build.log; exit 1; }
	$(Q)cp $(OPENSSL_SRC)/include/openssl/*.h $(OPENSSL_PREFIX)/include/openssl/
	$(Q)cp $(OPENSSL_SRC)/libssl.a $(OPENSSL_SRC)/libcrypto.a $(OPENSSL_PREFIX)/lib/
	$(Q)cp $(OPENSSL_SRC)/apps/openssl.cnf $(OPENSSL_STAGE)/etc/ssl/openssl.cnf
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(OPENSSL_SRC)/apps/openssl $(OPENSSL_ELF)

.PHONY: openssl
openssl: $(OPENSSL_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/openssl/package=$(OPENSSL_STAGE)
SERVER_PACKAGE_DEPS += $(OPENSSL_ELF) $(ROOT)/ports/openssl/package
