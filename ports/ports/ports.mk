# The ports that this system builds itself (ports/ports/README.md; docs/pkg/design.md, "Built on the system"): the
# `ports` package, the recipes that `pkg build` finds under /usr/share/ports by their names. tree/ has those that only
# it can build, from a source archive; the others are the first ports of this directory, which `make ports` builds too.
PORTS_STAGE  := $(OUT)/ports-tree
PORTS_SHARED := hello fortune fortunes libdemo
PORTS_SRCS   := $(wildcard $(ROOT)/ports/ports/tree/*/*) \
	$(foreach p,$(PORTS_SHARED),$(wildcard $(ROOT)/ports/$(p)/port $(ROOT)/ports/$(p)/*/*))

$(PORTS_STAGE)/.stamp: $(PORTS_SRCS) $(ROOT)/ports/ports/ports.mk
	$(Q)rm -rf $(PORTS_STAGE)
	$(Q)mkdir -p $(PORTS_STAGE)/usr/share/ports
	$(Q)cp -R $(ROOT)/ports/ports/tree/. $(foreach p,$(PORTS_SHARED),$(ROOT)/ports/$(p)) $(PORTS_STAGE)/usr/share/ports/
	$(Q)touch $@

# The package (pkg/pkg.mk's server-ports): its file and the stage it reads.
SERVER_PACKAGES     += $(ROOT)/ports/ports/package=$(PORTS_STAGE)
SERVER_PACKAGE_DEPS += $(PORTS_STAGE)/.stamp $(ROOT)/ports/ports/package
