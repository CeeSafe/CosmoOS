# Python, built for the architecture in hand (ports/python/README.md): the
# `python` package, the interpreter and its standard library. Static against
# the musl sysroot the BusyBox port builds, through its cc wrapper, with zlib
# (ports/zlib/), OpenSSL (ports/openssl/), SQLite (ports/sqlite/) and ncurses
# (ports/ncurses/) linked in. The source archive is pinned by version and
# SHA-256 and fetched once into $(PORTS_CACHE) through
# scripts/fetch-pinned.py.

CPYTHON_VERSION := 3.14.8
CPYTHON_SHA256  := 43b34b293476c1520636c5fdf809db62b29b9f8290cd1cf92770596d78e73320
CPYTHON_URL     := https://github.com/python/cpython/archive/refs/tags/v$(CPYTHON_VERSION).tar.gz
CPYTHON_TAR     := $(PORTS_CACHE)/cpython-$(CPYTHON_VERSION).tar.gz
CPYTHON_SHORT   := $(basename $(CPYTHON_VERSION))

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in directories named by the version, and one for the build
# host (CPYTHON_HOST), which freezes modules for the other and compiles its
# library. CPYTHON_STAGE is the install the package takes its files from.
CPH_DIR       ?= $(dir $(OUT))python-host
CPYTHON_SRC   := $(CPH_DIR)/src-$(CPYTHON_VERSION)
CPH_BUILD     := $(CPH_DIR)/build-$(CPYTHON_VERSION)
CPYTHON_HOST  := $(CPH_BUILD)/python
CP_DIR        ?= $(dir $(OUT))python-$(ARCH)
CP_BUILD      := $(CP_DIR)/build-$(CPYTHON_VERSION)
CP_INSTALL    := $(CP_DIR)/install-$(CPYTHON_VERSION)
CPYTHON_STAGE := $(CP_DIR)/stage-$(CPYTHON_VERSION)
CPYTHON_ELF   := $(CPYTHON_STAGE)/usr/bin/python3
CPYTHON_LIB   := usr/lib/python$(CPYTHON_SHORT)

$(CPYTHON_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(CPYTHON_SHA256) $(CPYTHON_URL) $(PINNED_MIRROR)/$(notdir $(CPYTHON_TAR))

# The build host's own, of the same version: a cross build runs it. The name
# of the file is given (--with-suffix), since macOS would have it python.exe.
$(CPYTHON_HOST): $(CPYTHON_TAR) $(ROOT)/ports/python/python.mk
	$(call log,PYTHON,$(CPYTHON_VERSION) for the build host)
	$(Q)mkdir -p $(CPYTHON_SRC) $(CPH_BUILD)
	$(Q)tar -xzf $(CPYTHON_TAR) -C $(CPYTHON_SRC) --strip-components=1
	$(Q)cd $(CPH_BUILD) && env -u CC -u CFLAGS -u AR $(CPYTHON_SRC)/configure --without-ensurepip \
		--with-suffix= --disable-test-modules > $(CPH_DIR)/configure.log 2>&1 \
		|| { tail -40 $(CPH_DIR)/configure.log; exit 1; }
	$(Q)env -u CC -u CFLAGS -u AR $(MAKE) -s -C $(CPH_BUILD) > $(CPH_DIR)/build.log 2>&1 \
		|| { tail -40 $(CPH_DIR)/build.log; exit 1; }
	$(Q)touch $@

# Every extension module is built in (MODULE_BUILDTYPE=static), since a static
# program loads none. What configure would find out by running a program is
# told to it. Left out are the modules whose library there is not (_ctypes,
# readline, bz2, lzma, zstd, dbm, tkinter, uuid) and the interpreter's own
# tests. Any other module configure finds missing stops the build.
CPYTHON_CONFIGURE = ac_cv_file__dev_ptmx=yes ac_cv_file__dev_ptc=no ac_cv_buggy_getaddrinfo=no \
	MODULE_BUILDTYPE=static LDFLAGS=-static LINKFORSHARED=" " PKG_CONFIG=false \
	ZLIB_CFLAGS="-I$(ZLIB_PREFIX)/include" ZLIB_LIBS="$(ZLIB_A)" \
	LIBSQLITE3_CFLAGS="-I$(SQLITE_PREFIX)/include" LIBSQLITE3_LIBS="-L$(SQLITE_PREFIX)/lib -lsqlite3" \
	CURSES_CFLAGS="-I$(NCURSES_PREFIX)/include/ncursesw -I$(NCURSES_PREFIX)/include" CURSES_LIBS="$(NCURSES_A)" \
	py_cv_module__ctypes=n/a py_cv_module_readline=n/a py_cv_module__bz2=n/a py_cv_module__lzma=n/a \
	py_cv_module__zstd=n/a py_cv_module__dbm=n/a py_cv_module__gdbm=n/a py_cv_module__tkinter=n/a \
	py_cv_module__uuid=n/a py_cv_module__curses_panel=n/a

# The library is installed whole, and stage.py takes from it what the package
# holds, its modules compiled ahead of time and checked by nothing at run
# time: a user who cannot write /usr/lib would compile them at every start.
# It keeps the build's directories out of the package (make reproducible).
$(CPYTHON_ELF): $(CPYTHON_TAR) $(CPYTHON_HOST) $(ZLIB_A) $(OPENSSL_A) $(SQLITE_A) $(NCURSES_A) $(BB_LIBC) \
		$(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/python/python.mk $(ROOT)/ports/python/stage.py
	$(call log,PYTHON,$(CPYTHON_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(CP_BUILD) $(CP_INSTALL) $(CPYTHON_STAGE)/usr/bin $(CPYTHON_STAGE)/usr/lib
	$(Q)cd $(CP_BUILD) && env -u CFLAGS $(CPYTHON_SRC)/configure --host=$(BB_TARGET) \
		--build=$$($(CPYTHON_SRC)/config.guess) --with-build-python=$(CPYTHON_HOST) CC=$(BB_CC) AR="$(AR)" \
		RANLIB="$(AR) s" CFLAGS="-ffile-prefix-map=$(CP_DIR)=python -ffile-prefix-map=$(CPH_DIR)=python" \
		$(CPYTHON_CONFIGURE) --prefix=/usr --disable-shared --disable-test-modules --with-ensurepip=no \
		--with-openssl=$(OPENSSL_PREFIX) --with-openssl-rpath=no --without-static-libpython --enable-ipv6 \
		> $(CP_DIR)/configure.log 2>&1 || { tail -40 $(CP_DIR)/configure.log; exit 1; }
	$(Q)! grep '^checking for stdlib extension module .* missing$$' $(CP_DIR)/configure.log
	$(Q)$(PYTHON) $(ROOT)/ports/python/stage.py --makefile $(CP_BUILD)/Makefile
	$(Q)env -u CC -u CFLAGS -u AR SOURCE_DATE_EPOCH=0 $(MAKE) -s -C $(CP_BUILD) > $(CP_DIR)/build.log 2>&1 \
		|| { tail -40 $(CP_DIR)/build.log; exit 1; }
	$(Q)env -u CC -u CFLAGS -u AR SOURCE_DATE_EPOCH=0 $(MAKE) -s -C $(CP_BUILD) install DESTDIR=$(CP_INSTALL) \
		> $(CP_DIR)/install.log 2>&1 || { tail -40 $(CP_DIR)/install.log; exit 1; }
	$(Q)$(PYTHON) $(ROOT)/ports/python/stage.py --installed $(CP_INSTALL)/$(CPYTHON_LIB) \
		--lib $(CPYTHON_STAGE)/$(CPYTHON_LIB) --python $(CPYTHON_HOST) \
		$(BB_CC)=cc $(CP_DIR)=python $(CPH_DIR)=python $(ZLIB_PREFIX)=zlib $(OPENSSL_PREFIX)=openssl \
		$(SQLITE_PREFIX)=sqlite $(NCURSES_PREFIX)=ncurses
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(CP_BUILD)/python $@

.PHONY: python
python: $(CPYTHON_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/python/package=$(CPYTHON_STAGE)
SERVER_PACKAGE_DEPS += $(CPYTHON_ELF) $(ROOT)/ports/python/package
