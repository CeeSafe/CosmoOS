# libevent, built for the architecture in hand (ports/libevent/README.md): the
# event library tmux links. It is not a package of its own. Static against the
# musl sysroot the BusyBox port builds, through its cc wrapper. The source
# archive is pinned by version and SHA-256 and fetched once into $(PORTS_CACHE)
# through scripts/fetch-pinned.py.

LIBEVENT_VERSION := 2.1.13
LIBEVENT_SHA256  := f7e9383b8c0baa81b687e5b5eecc01beefaf1b19b64151d95ed61647fe7a315c
LIBEVENT_URL     := https://github.com/libevent/libevent/releases/download/release-$(LIBEVENT_VERSION)-stable/libevent-$(LIBEVENT_VERSION)-stable.tar.gz
LIBEVENT_TAR     := $(PORTS_CACHE)/libevent-$(LIBEVENT_VERSION)-stable.tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in a source directory named by its version. LIBEVENT_PREFIX
# holds include/ and lib/ for the port that links it.
LIBEVENT_DIR    ?= $(dir $(OUT))libevent-$(ARCH)
LIBEVENT_SRC    := $(LIBEVENT_DIR)/src-$(LIBEVENT_VERSION)
LIBEVENT_PREFIX := $(LIBEVENT_DIR)/prefix-$(LIBEVENT_VERSION)
LIBEVENT_A      := $(LIBEVENT_PREFIX)/lib/libevent_core.a

$(LIBEVENT_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(LIBEVENT_SHA256) $(LIBEVENT_URL) \
		$(PINNED_MIRROR)/$(notdir $(LIBEVENT_TAR))

# The library alone: no OpenSSL, samples or regression tests, and no shared
# library. -ffile-prefix-map keeps the build directory out of the objects
# (make reproducible).
$(LIBEVENT_A): $(LIBEVENT_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/libevent/libevent.mk
	$(call log,LIBEVENT,$(LIBEVENT_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(LIBEVENT_SRC)
	$(Q)tar -xzf $(LIBEVENT_TAR) -C $(LIBEVENT_SRC) --strip-components=1
	$(Q)cd $(LIBEVENT_SRC) && ./configure --host=$(BB_TARGET) --build=$$(./build-aux/config.guess) \
		CC=$(BB_CC) AR="$(AR)" RANLIB="$(AR) s" CFLAGS="-O2 -ffile-prefix-map=$(LIBEVENT_DIR)=libevent" \
		PKG_CONFIG=false --prefix=$(LIBEVENT_PREFIX) --disable-shared --enable-static --disable-openssl \
		--disable-samples --disable-libevent-regress --disable-debug-mode --disable-doxygen-html \
		> $(LIBEVENT_DIR)/configure.log 2>&1 || { tail -40 $(LIBEVENT_DIR)/configure.log; exit 1; }
	$(Q)$(MAKE) -s -C $(LIBEVENT_SRC) clean > /dev/null
	$(Q)$(MAKE) -s -C $(LIBEVENT_SRC) install > $(LIBEVENT_DIR)/build.log 2>&1 \
		|| { tail -40 $(LIBEVENT_DIR)/build.log; exit 1; }
	$(Q)touch $@
