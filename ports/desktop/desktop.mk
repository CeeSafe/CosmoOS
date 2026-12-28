# The desktop (desktop/, docs/desktop/) as a package (ports/desktop/README.md): the desktop itself, its three
# programs, and the two typefaces they draw with. The programs are this tree's own, in CeeSafe, built by the pinned
# ceesafec (scripts/cee-gen.py) as hosted packages: static, against the musl sysroot and compiler-rt builtins the
# BusyBox port builds, through its cc wrapper. CeeUI, which draws them, and the typefaces are pinned by commit or tag
# and SHA-256, and fetched once into $(PORTS_CACHE) through scripts/fetch-pinned.py, from GitHub, then from this
# repository's pinned-sources release.

CEEUI_COMMIT  := f61cbee01b08f0ea5d00eb064842f9107d68b5b6
CEEUI_SHA256  := 493400a56eacfa255c8dd336a5c7863184a9787734d1b75fc94c85a7db78f082
CEEUI_URL     := https://github.com/CeeSafe/ceeui/archive/$(CEEUI_COMMIT).tar.gz
CEEUI_TAR     := $(PORTS_CACHE)/ceeui-$(CEEUI_COMMIT).tar.gz
# The packages of desktop/ name CeeUI by the path out/desktop/ceeui (their ceesafe.toml), whatever OUT is.
CEEUI_ROOT    := $(ROOT)/out/desktop
CEEUI_SRC     := $(CEEUI_ROOT)/ceeui-$(CEEUI_COMMIT)
CEEUI_STAMP   := $(CEEUI_ROOT)/.ceeui-$(CEEUI_COMMIT)

INTER_SHA256  := 4989b125924991b90d05b2d16e0e388c48f7d5bb8b30539bbf9c755278d0ccaf
INTER_URL     := https://raw.githubusercontent.com/rsms/inter/v4.1/docs/font-files/InterVariable.ttf
INTER_TTF     := $(PORTS_CACHE)/InterVariable-4.1.ttf
INTER_L_SHA256 := 262481e844521b326f5ecd053e59b98c8b2da78c8ee1bdbb6e8174305e54935a
INTER_L_URL   := https://raw.githubusercontent.com/rsms/inter/v4.1/LICENSE.txt
INTER_L       := $(PORTS_CACHE)/InterVariable-4.1-LICENSE.txt

JBMONO_SHA256 := 662a196d58f1183bf2d77428b6d5283fe3f45161ab021bea4036bc98e5cac016
JBMONO_URL    := https://raw.githubusercontent.com/JetBrains/JetBrainsMono/v2.304/fonts/variable/JetBrainsMono%5Bwght%5D.ttf
JBMONO_TTF    := $(PORTS_CACHE)/JetBrainsMono-2.304.ttf
JBMONO_L_SHA256 := 30f0c136e3c88e422d0791acd97238870f9054a9729bc34cf2ff0d4ed8cac4ad
JBMONO_L_URL  := https://raw.githubusercontent.com/JetBrains/JetBrainsMono/v2.304/OFL.txt
JBMONO_L      := $(PORTS_CACHE)/JetBrainsMono-2.304-OFL.txt

# One build per architecture beside $(OUT), shared by the build variants.
DESKTOP_DIR      ?= $(dir $(OUT))desktop-$(ARCH)
DESKTOP_STAGE    := $(DESKTOP_DIR)/stage
DESKTOP_SHARE    := $(DESKTOP_STAGE)/usr/share
DESKTOP_SOURCES  := $(wildcard $(ROOT)/desktop/*/ceesafe.* $(ROOT)/desktop/*/src/*.cee)
DESKTOP_PROGRAMS := $(addprefix $(DESKTOP_DIR)/cosmo-,desktop files settings terminal)
DESKTOP_FILES    := $(addprefix $(ROOT)/ports/desktop/,package files.desktop settings.desktop terminal.desktop)

$(CEEUI_TAR):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(CEEUI_SHA256) $(CEEUI_URL) $(PINNED_MIRROR)/$(notdir $@)

$(INTER_TTF):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(INTER_SHA256) $(INTER_URL) $(PINNED_MIRROR)/$(notdir $@)

$(INTER_L):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(INTER_L_SHA256) $(INTER_L_URL) $(PINNED_MIRROR)/$(notdir $@)

$(JBMONO_TTF):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(JBMONO_SHA256) $(JBMONO_URL) $(PINNED_MIRROR)/$(notdir $@)

$(JBMONO_L):
	$(Q)$(PYTHON) $(ROOT)/scripts/fetch-pinned.py $@ $(JBMONO_L_SHA256) $(JBMONO_L_URL) $(PINNED_MIRROR)/$(notdir $@)

# Into a new directory first and then in its place, so that two builds, one for each architecture, can come here at the
# same time: the second finds the first one's there and leaves it.
$(CEEUI_STAMP): $(CEEUI_TAR)
	$(Q)mkdir -p $(CEEUI_ROOT)
	$(Q)t=$$(mktemp -d $(CEEUI_ROOT)/new.XXXXXX) && tar -xzf $(CEEUI_TAR) -C $$t --strip-components=1 && chmod 755 $$t && \
		{ [ -d $(CEEUI_SRC) ] || mv -T $$t $(CEEUI_SRC) || [ -d $(CEEUI_SRC) ]; }
	$(Q)ln -sfn $(notdir $(CEEUI_SRC))/ceeui $(CEEUI_ROOT)/ceeui
	$(Q)touch $@

# The C of each program, once for both architectures: the pinned ceesafec makes it, and a `make dist` tree (.cee-dist)
# has it beside the sources and no ceesafec, as with the kernel's (build/cee.mk). The desktop is the package
# desktop/session; each other program's package has its name. It is made in a new directory and each file then moved to its place, so
# that two builds, one for each architecture, can come here at the same time.
ifneq ($(wildcard $(ROOT)/.cee-dist),)
DESKTOP_C := $(ROOT)/desktop/c
else
DESKTOP_C := $(CEEUI_ROOT)/c

$(DESKTOP_C)/%/main.c: $(DESKTOP_SOURCES) $(CEEUI_STAMP) $(ROOT)/scripts/cee-gen.py
	$(call log,CEE,cosmo-$*)
	$(Q)mkdir -p $(DESKTOP_C)/$*/ceesafe
	$(Q)new=$$(mktemp -d $(CEEUI_ROOT)/new.XXXXXX) && cd $(ROOT)/desktop/$(if $(filter desktop,$*),session,$*) && \
		{ $(or $(CEESAFEC),ceesafec) build --offline --emit c -o $$new > $$new/log 2>&1 || { tail -40 $$new/log; exit 1; }; } && \
		mv $$new/ceesafe/*.h $(DESKTOP_C)/$*/ceesafe/ && mv $$new/*.h $$new/*.c $(DESKTOP_C)/$*/
endif

# What scripts/dist.py puts into its tree.
.PHONY: desktop-c
desktop-c: $(foreach p,$(DESKTOP_PROGRAMS),$(DESKTOP_C)/$(patsubst cosmo-%,%,$(notdir $(p)))/main.c)

# The C compiler's flags are those that ceesafec gives it. The map keeps this tree's place out of the programs
# (make reproducible).
$(DESKTOP_DIR)/cosmo-%: $(DESKTOP_C)/%/main.c $(BB_LIBC) $(BB_BUILTINS) $(BB_CC) $(ROOT)/ports/desktop/desktop.mk
	$(call log,DESKTOP,$* $(BB_TARGET))
	$(Q)mkdir -p $(DESKTOP_DIR)
	$(Q)$(BB_CC) -std=c11 -O2 -ffp-contract=off -fno-math-errno -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-ffile-prefix-map=$(DESKTOP_C)=desktop -I$(ROOT)/ports/ceesafec/include -I$(DESKTOP_C)/$* $(DESKTOP_C)/$*/*.c -o $@ \
		> $(DESKTOP_DIR)/$*.log 2>&1 || { tail -40 $(DESKTOP_DIR)/$*.log; exit 1; }

$(DESKTOP_STAGE)/.stamp: $(DESKTOP_PROGRAMS) $(CEEUI_STAMP) $(INTER_TTF) $(INTER_L) $(JBMONO_TTF) $(JBMONO_L) $(DESKTOP_FILES)
	$(Q)mkdir -p $(DESKTOP_STAGE)/usr/bin $(DESKTOP_SHARE)/applications $(DESKTOP_SHARE)/fonts/cosmo $(DESKTOP_SHARE)/doc/desktop
	$(Q)for p in $(notdir $(DESKTOP_PROGRAMS)); do \
		$(OBJCOPY) --strip-all --remove-section=.note --remove-section=.comment $(DESKTOP_DIR)/$$p $(DESKTOP_STAGE)/usr/bin/$$p || exit 1; \
	done
	$(Q)cp $(ROOT)/ports/desktop/*.desktop $(DESKTOP_SHARE)/applications/
	$(Q)cp $(INTER_TTF) $(DESKTOP_SHARE)/fonts/cosmo/Inter.ttf
	$(Q)cp $(INTER_L) $(DESKTOP_SHARE)/fonts/cosmo/Inter-LICENSE.txt
	$(Q)cp $(JBMONO_TTF) $(DESKTOP_SHARE)/fonts/cosmo/JetBrainsMono.ttf
	$(Q)cp $(JBMONO_L) $(DESKTOP_SHARE)/fonts/cosmo/JetBrainsMono-OFL.txt
	$(Q)cp $(CEEUI_SRC)/LICENSE $(DESKTOP_SHARE)/doc/desktop/CeeUI-LICENSE
	$(Q)cp $(CEEUI_SRC)/THIRD_PARTY_NOTICES.md $(DESKTOP_SHARE)/doc/desktop/CeeUI-NOTICES.md
	$(Q)touch $@

.PHONY: desktop
desktop: $(DESKTOP_STAGE)/.stamp

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/desktop/package=$(DESKTOP_STAGE)
SERVER_PACKAGE_DEPS += $(DESKTOP_STAGE)/.stamp $(ROOT)/ports/desktop/package

# A repository with this package alone, for the desktop's test (tests/boot/desktop_test.py): one for each version, so that
# none holds an older one.
DESKTOP_REPO := $(OUT)/desktop-repo-$(shell sed -n 's/^version: //p' $(ROOT)/ports/desktop/package)

$(DESKTOP_REPO)/INDEX: $(DESKTOP_STAGE)/.stamp $(ROOT)/ports/desktop/package $(ROOT)/tools/pkgbuild.py $(PKGSIGN_KEY)
	$(Q)mkdir -p $(DESKTOP_REPO)
	$(Q)$(PKGBUILD) pack --package $(ROOT)/ports/desktop/package --root $(DESKTOP_STAGE) --sign-key $(PKGSIGN_KEY) --out $(DESKTOP_REPO)
	$(Q)$(PKGBUILD) index --repo $(DESKTOP_REPO) --sign-key $(PKGSIGN_KEY)
