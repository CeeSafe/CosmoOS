# tmux, built for the architecture in hand (ports/tmux/README.md): the `tmux`
# package. Static against the musl sysroot the BusyBox port builds, through its
# cc wrapper, with libevent (ports/libevent/) and ncurses (ports/ncurses/)
# linked in. The source archive is pinned by version and SHA-256 and fetched
# once into $(PORTS_CACHE) through scripts/fetch-pinned.py.

TMUX_VERSION := 3.8a
TMUX_SHA256  := fabf29af2d69e2760f3d07aed912f281907290a25ec4459e31e4b8cff154d0c9
TMUX_URL     := https://github.com/tmux/tmux/releases/download/$(TMUX_VERSION)/tmux-$(TMUX_VERSION).tar.gz
TMUX_TAR     := $(PORTS_CACHE)/tmux-$(TMUX_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in a source directory named by its version. TMUX_STAGE is the
# install the package takes its files from (ports/tmux/package).
TMUX_DIR   ?= $(dir $(OUT))tmux-$(ARCH)
TMUX_SRC   := $(TMUX_DIR)/src-$(TMUX_VERSION)
TMUX_STAGE := $(TMUX_DIR)/stage
TMUX_ELF   := $(TMUX_STAGE)/usr/bin/tmux

$(TMUX_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(TMUX_SHA256) $(TMUX_URL) $(PINNED_MIRROR)/$(notdir $(TMUX_TAR))

# configure for the musl target with BusyBox's compiler wrapper (a static
# link), the two libraries given by their flags. TERM inside tmux is
# tmux-256color, one of the terminals ncurses knows here
# (ports/ncurses/ncurses.mk). No systemd, utempter or sixel.
# -ffile-prefix-map keeps the build directory out of the binary (make
# reproducible).
# The archive has the parser that yacc makes, but configure asks for a yacc and
# `make clean` removes the parser: YACC is a program that is there, and fails, and
# the parser is taken from the archive again.
$(TMUX_ELF): $(TMUX_TAR) $(LIBEVENT_A) $(NCURSES_A) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/tmux/tmux.mk
	$(call log,TMUX,$(TMUX_VERSION) $(BB_TARGET))
	$(Q)mkdir -p $(TMUX_SRC) $(TMUX_STAGE)/usr/bin
	$(Q)tar -xzf $(TMUX_TAR) -C $(TMUX_SRC) --strip-components=1
	$(Q)cd $(TMUX_SRC) && ./configure --host=$(BB_TARGET) --build=$$(./etc/config.guess) \
		CC=$(BB_CC) AR="$(AR)" CFLAGS="-O2 -ffile-prefix-map=$(TMUX_DIR)=tmux" \
		LIBEVENT_CORE_CFLAGS="-I$(LIBEVENT_PREFIX)/include" LIBEVENT_CORE_LIBS="$(LIBEVENT_A)" \
		LIBTINFOW_CFLAGS="-I$(NCURSES_PREFIX)/include/ncursesw -I$(NCURSES_PREFIX)/include" \
		LIBTINFOW_LIBS="$(NCURSES_A)" PKG_CONFIG=/bin/true YACC=false \
		--prefix=/usr --sysconfdir=/etc --disable-utf8proc --disable-systemd --disable-utempter \
		--with-TERM=tmux-256color > $(TMUX_DIR)/configure.log 2>&1 || { tail -40 $(TMUX_DIR)/configure.log; exit 1; }
	$(Q)$(MAKE) -s -C $(TMUX_SRC) clean > /dev/null
	$(Q)tar -xzf $(TMUX_TAR) -C $(TMUX_SRC) --strip-components=1 tmux-$(TMUX_VERSION)/cmd-parse.c
	$(Q)$(MAKE) -s -C $(TMUX_SRC) tmux > $(TMUX_DIR)/build.log 2>&1 || { tail -40 $(TMUX_DIR)/build.log; exit 1; }
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(TMUX_SRC)/tmux $@

.PHONY: tmux
tmux: $(TMUX_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/tmux/package=$(TMUX_STAGE)
SERVER_PACKAGE_DEPS += $(TMUX_ELF) $(ROOT)/ports/tmux/package
