# Perl, built for the architecture in hand (ports/perl/README.md): the `perl`
# package, the interpreter and its standard library. Static against the musl
# sysroot the BusyBox port builds, through its cc wrapper. Perl's own
# Configure runs programs on the machine it builds for; perl-cross, a
# configure and makefiles laid over Perl's source, does not. Both archives are
# pinned by version and SHA-256 and fetched once into $(PORTS_CACHE) through
# scripts/fetch-pinned.py.

PERL5_VERSION := 5.40.2
PERL5_SHA256  := a3e4fade1e6ccbc4411d309d2f11bda5d87baa61c0d385e3c88e74894c3a2afb
PERL5_URL     := https://github.com/Perl/perl5/archive/refs/tags/v$(PERL5_VERSION).tar.gz
PERL5_TAR     := $(PORTS_CACHE)/perl5-$(PERL5_VERSION).tar.gz
PCROSS_VERSION := 1.6.2
PCROSS_SHA256  := 131f7496152ee32067dbac2bc9b44b2f582fc778140e545701b3b2faee782f1d
PCROSS_URL     := https://github.com/arsv/perl-cross/releases/download/$(PCROSS_VERSION)/perl-cross-$(PCROSS_VERSION).tar.gz
PCROSS_TAR     := $(PORTS_CACHE)/perl-cross-$(PCROSS_VERSION).tar.gz

# One build per architecture beside $(OUT), shared by the build variants as
# BusyBox's is, in directories named by the version. PERL5_STAGE is the
# install the package takes its files from (ports/perl/package).
PERL5_DIR   ?= $(dir $(OUT))perl-$(ARCH)
PERL5_SRC   := $(PERL5_DIR)/src-$(PERL5_VERSION)
PERL5_INST  := $(PERL5_DIR)/install-$(PERL5_VERSION)
PERL5_STAGE := $(PERL5_DIR)/stage-$(PERL5_VERSION)
PERL5_ELF   := $(PERL5_STAGE)/usr/bin/perl

$(PERL5_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(PERL5_SHA256) $(PERL5_URL) $(PINNED_MIRROR)/$(notdir $(PERL5_TAR))
$(PCROSS_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(PCROSS_SHA256) $(PCROSS_URL) $(PINNED_MIRROR)/$(notdir $(PCROSS_TAR))

# Every extension is linked in, since a static program loads none; the four
# database ones have no library here. perl-cross takes the C library's name
# for all locales at once to be glibc's (LC_CTYPE=...;...): musl's is the
# names in its own order, without the categories. Its patches go on with git
# apply, as BusyBox's do, since the CI image has no patch.
PERL5_CONFIGURE = --mode=cross --target=$(BB_TARGET) --prefix=/usr --all-static --with-cc=$(BB_CC) \
	--with-cpp="$(BB_CC) -E" --with-ar="$(AR)" --with-ranlib="$(AR) s" --with-nm="$(NM)" --with-objdump="$(OBJDUMP)" \
	--with-readelf="$(LLVM_PREFIX)llvm-readelf" --host-cc="$(CC)" --set-osname=linux -Dprivlib=/usr/lib/perl5 -Darchlib=/usr/lib/perl5 \
	-Uusedl -Ddlsrc=dl_none.xs -Doptimize=-O2 \
	-Accflags="-D_GNU_SOURCE -ffile-prefix-map=$(PERL5_DIR)=perl" \
	--disable-mod=cpan/DB_File,ext/GDBM_File,ext/NDBM_File,ext/ODBM_File \
	-Ud_perl_lc_all_uses_name_value_pairs -Dd_perl_lc_all_separator=define '-Dperl_lc_all_separator=";"' \
	-Dd_perl_lc_all_category_positions_init=define \
	'-Dperl_lc_all_category_positions_init={ LC_CTYPE, LC_NUMERIC, LC_TIME, LC_COLLATE, LC_MONETARY, LC_MESSAGES }'
PERL5_ENCODINGS := $(addprefix cpan/Encode/,Byte CN EBCDIC JP KR Symbol TW Unicode)
PERL5_MAKE = env -u MAKEFLAGS -u MAKELEVEL -u CC -u CFLAGS -u AR SOURCE_DATE_EPOCH=0 $(MAKE)

# The `re` extension is a second copy of the regular expression compiler, with
# its debugging in, under the first one's names for a good part: in one program
# they would be mixed. It is made one object that shows only its entry. And
# perl-cross, whose static builds few use, leaves out three things: it does
# not put a linked-in extension's modules into the library; it does not see
# the extensions inside Encode, every encoding but Latin 1 and UTF-8 among
# them; and without DynaLoader's entry, modules take the program for
# miniperl, which has no extensions at all.
$(PERL5_ELF): $(PERL5_TAR) $(PCROSS_TAR) $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/perl/perl.mk \
		$(ROOT)/ports/perl/stage.py
	$(call log,PERL,$(PERL5_VERSION) $(BB_TARGET))
	$(Q)rm -rf $(PERL5_SRC) $(PERL5_INST) $(PERL5_STAGE)
	$(Q)mkdir -p $(PERL5_SRC) $(PERL5_INST) $(PERL5_STAGE)/usr/bin
	$(Q)tar -xzf $(PERL5_TAR) -C $(PERL5_SRC) --strip-components=1
	$(Q)tar -xzf $(PCROSS_TAR) -C $(PERL5_SRC) --strip-components=1
	$(Q)cd $(PERL5_SRC) && for p in cnf/diffs/perl5-$(PERL5_VERSION)/*.patch; do \
		GIT_CEILING_DIRECTORIES=$(PERL5_DIR) git apply --whitespace=nowarn $$p && touch $${p%.patch}.applied || exit 1; done
	$(Q)sed -i.orig 's/LINKTYPE=static static$$/LINKTYPE=static static pm_to_blib/' $(PERL5_SRC)/Makefile
	$(Q)cd $(PERL5_SRC) && env -u MAKEFLAGS ./configure $(PERL5_CONFIGURE) > $(PERL5_DIR)/configure.log 2>&1 \
		|| { tail -40 $(PERL5_DIR)/configure.log; exit 1; }
	$(Q)sed -i.orig -e 's/^dynaloader = *$$/dynaloader = DynaLoader/' -e '/^fullpath_static_ext = /s,$$, $(PERL5_ENCODINGS),' \
		$(PERL5_SRC)/Makefile.config
	$(Q)$(PERL5_MAKE) -C $(PERL5_SRC) extensions > $(PERL5_DIR)/build.log 2>&1 || { tail -40 $(PERL5_DIR)/build.log; exit 1; }
	$(Q)cd $(PERL5_SRC)/ext/re && $(LD) -r -o all.o re.o re_comp*.o re_exec.o && \
		$(OBJCOPY) --keep-global-symbol=boot_re all.o one.o && $(AR) rcs one.a one.o && cp one.a ../../lib/auto/re/re.a
	$(Q)$(PERL5_MAKE) -C $(PERL5_SRC) >> $(PERL5_DIR)/build.log 2>&1 || { tail -40 $(PERL5_DIR)/build.log; exit 1; }
	$(Q)$(PERL5_MAKE) -C $(PERL5_SRC) install DESTDIR=$(PERL5_INST) > $(PERL5_DIR)/install.log 2>&1 \
		|| { tail -40 $(PERL5_DIR)/install.log; exit 1; }
	$(Q)$(PYTHON) $(ROOT)/ports/perl/stage.py --installed $(PERL5_INST) --stage $(PERL5_STAGE)
	$(Q)$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(PERL5_SRC)/perl $@

.PHONY: perl
perl: $(PERL5_ELF)

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/perl/package=$(PERL5_STAGE)
SERVER_PACKAGE_DEPS += $(PERL5_ELF) $(ROOT)/ports/perl/package
