# SQLite, built for the architecture in hand (ports/sqlite/README.md): the
# `sqlite` package, the sqlite3 command. Static against the musl sysroot the
# BusyBox port builds, through its cc wrapper. The source archive is pinned by
# version and SHA-256 and fetched once into $(PORTS_CACHE) through
# scripts/fetch-pinned.py.

SQLITE_VERSION := 3.55.0
SQLITE_SHA256  := 6ad9c4e99734c201fb92f59d8866dfd912ec9159c5cb61b07aa9b1c0608e2ec7
SQLITE_URL     := https://github.com/sqlite/sqlite/archive/refs/tags/version-$(SQLITE_VERSION).tar.gz
SQLITE_TAR     := $(PORTS_CACHE)/sqlite-$(SQLITE_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in directories named by its version. SQLITE_STAGE is the
# install the package takes its files from (ports/sqlite/package).
SQLITE_DIR   ?= $(dir $(OUT))sqlite-$(ARCH)
SQLITE_SRC   := $(SQLITE_DIR)/src-$(SQLITE_VERSION)
SQLITE_BUILD := $(SQLITE_DIR)/build-$(SQLITE_VERSION)
SQLITE_STAGE := $(SQLITE_DIR)/stage
SQLITE_ELF   := $(SQLITE_STAGE)/usr/bin/sqlite3
# What a program links (ports/python/).
SQLITE_PREFIX := $(SQLITE_DIR)/prefix
SQLITE_A      := $(SQLITE_PREFIX)/lib/libsqlite3.a

$(SQLITE_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(SQLITE_SHA256) $(SQLITE_URL) $(PINNED_MIRROR)/$(notdir $(SQLITE_TAR))

# The options of sqlite.org's own command line, less what needs a library
# (readline, zlib) and loading extensions, which a static program cannot.
SQLITE_OPTIONS := -DSQLITE_THREADSAFE=1 -DSQLITE_DQS=0 -DSQLITE_ENABLE_FTS4 -DSQLITE_ENABLE_FTS5 \
	-DSQLITE_ENABLE_RTREE -DSQLITE_ENABLE_GEOPOLY -DSQLITE_ENABLE_MATH_FUNCTIONS -DSQLITE_ENABLE_EXPLAIN_COMMENTS \
	-DSQLITE_ENABLE_DBPAGE_VTAB -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_STMTVTAB -DSQLITE_ENABLE_BYTECODE_VTAB \
	-DSQLITE_OMIT_LOAD_EXTENSION -DHAVE_USLEEP=1 -DHAVE_FDATASYNC=1

# Two steps. The build host makes the amalgamation (sqlite3.c and shell.c)
# with SQLite's own bundled Tcl; then BusyBox's compiler wrapper compiles the
# two files (a static link). -ffile-prefix-map keeps the build directory out
# of the binary (make reproducible).
$(SQLITE_ELF) $(SQLITE_A) &: $(SQLITE_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/sqlite/sqlite.mk
	$(call log,SQLITE,$(SQLITE_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(SQLITE_SRC) $(SQLITE_BUILD) $(SQLITE_STAGE)/usr/bin $(SQLITE_PREFIX)/lib $(SQLITE_PREFIX)/include
	$(Q)tar -xzf $(SQLITE_TAR) -C $(SQLITE_SRC) --strip-components=1
	$(Q)cd $(SQLITE_BUILD) && env -u CFLAGS CC=cc $(SQLITE_SRC)/configure --disable-readline --disable-tcl \
		> $(SQLITE_DIR)/configure.log 2>&1 || { tail -40 $(SQLITE_DIR)/configure.log; exit 1; }
	$(Q)env -u CC -u CFLAGS $(MAKE) -s -C $(SQLITE_BUILD) sqlite3.c shell.c > $(SQLITE_DIR)/build.log 2>&1 \
		|| { tail -40 $(SQLITE_DIR)/build.log; exit 1; }
	$(Q)$(BB_CC) -O2 -ffile-prefix-map=$(SQLITE_DIR)=sqlite $(SQLITE_OPTIONS) -c $(SQLITE_BUILD)/sqlite3.c \
		-o $(SQLITE_BUILD)/sqlite3.o >> $(SQLITE_DIR)/build.log 2>&1 \
		&& $(BB_CC) -O2 -ffile-prefix-map=$(SQLITE_DIR)=sqlite $(SQLITE_OPTIONS) -I$(SQLITE_BUILD) \
			$(SQLITE_BUILD)/shell.c $(SQLITE_BUILD)/sqlite3.o -o $(SQLITE_BUILD)/sqlite3.elf \
			>> $(SQLITE_DIR)/build.log 2>&1 || { tail -40 $(SQLITE_DIR)/build.log; exit 1; }
	$(Q)cp $(SQLITE_BUILD)/sqlite3.h $(SQLITE_PREFIX)/include/ && $(AR) rcD $(SQLITE_A) $(SQLITE_BUILD)/sqlite3.o
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(SQLITE_BUILD)/sqlite3.elf $(SQLITE_ELF)

.PHONY: sqlite
sqlite: $(SQLITE_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/sqlite/package=$(SQLITE_STAGE)
SERVER_PACKAGE_DEPS += $(SQLITE_ELF) $(ROOT)/ports/sqlite/package
