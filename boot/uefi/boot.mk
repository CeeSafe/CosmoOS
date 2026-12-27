# UEFI loader component build. Produces a PE/COFF EFI application.

LOADER_EFI := $(OUT)/boot/$(LOADER_EFI_NAME)
LOADER_EFI_UNSIGNED := $(OUT)/boot/unsigned/$(LOADER_EFI_NAME)
# The same loader built with VERIFY_BOOT=0, whatever this build's setting:
# make test-security boots it against a tampered image
# (docs/boot/testing.md). Built only when asked for; never in an image
# unless the build itself says VERIFY_BOOT=0.
LOADER_EFI_NOVERIFY := $(OUT)/boot/noverify/$(LOADER_EFI_NAME)

LOADER_SRCS := \
	boot/uefi/main.c \
	boot/uefi/acpi.c \
	boot/uefi/firmware.c \
	boot/uefi/display.c \
	boot/uefi/display_pick.c \
	boot/uefi/load_option.c \
	boot/uefi/boot_entry.c \
	boot/uefi/memory_types.c \
	boot/uefi/ceesafe_panic.c \
	boot/uefi/console.c \
	boot/uefi/string.c \
	boot/uefi/memory.c \
	boot/uefi/elf.c \
	boot/uefi/random.c \
	boot/uefi/boot_file.c \
	boot/uefi/floor.c \
	boot/uefi/programs.c \
	boot/uefi/firmware_info.c \
	boot/uefi/arch/$(ARCH)/cpu.c \
	boot/uefi/arch/$(ARCH)/paging.c \
	boot/uefi/arch/$(ARCH)/serial.c

LOADER_ASM_SRCS :=
ifeq ($(ARCH),aarch64)
LOADER_ASM_SRCS += boot/uefi/arch/aarch64/el2_stub.S
endif

LOADER_OBJS := $(call objs_of,$(LOADER_SRCS))
LOADER_ASM_OBJS := $(call objs_of,$(LOADER_ASM_SRCS))

$(eval $(call compile_rules,$(LOADER_OBJS),LOADER_CFLAGS))

# The loader's CeeSafe (display_pick.cee and memory_types.cee, generated into out/cee) and its runtime: CeeSafe's core built with the
# loader's flags into an object of its own (the kernel's has the kernel's), and the loader's panic hook
# (ceesafe_panic.c). Both, and the generated file, include CeeSafe's ceesafe/rt.h.
LOADER_CEE_RT_OBJ := $(OUT)/boot/cee/ceesafe_rt_core.o
$(OUT)/boot/uefi/display_pick.o $(OUT)/boot/uefi/display_pick.analyzed \
$(OUT)/boot/uefi/memory_types.o $(OUT)/boot/uefi/memory_types.analyzed \
$(OUT)/boot/uefi/load_option.o $(OUT)/boot/uefi/load_option.analyzed \
$(OUT)/boot/uefi/boot_entry.o $(OUT)/boot/uefi/boot_entry.analyzed \
$(OUT)/boot/uefi/elf.o $(OUT)/boot/uefi/elf.analyzed \
$(OUT)/boot/uefi/random.o $(OUT)/boot/uefi/random.analyzed \
$(OUT)/boot/uefi/boot_file.o $(OUT)/boot/uefi/boot_file.analyzed \
$(OUT)/boot/uefi/floor.o $(OUT)/boot/uefi/floor.analyzed \
$(OUT)/boot/uefi/programs.o $(OUT)/boot/uefi/programs.analyzed \
$(OUT)/boot/uefi/firmware_info.o $(OUT)/boot/uefi/firmware_info.analyzed \
$(OUT)/boot/uefi/ceesafe_panic.o $(OUT)/boot/uefi/ceesafe_panic.analyzed: EXTRA_CFLAGS += $(CEE_CFLAGS)
$(LOADER_CEE_RT_OBJ): $(CEE_GEN)/kernel/ceesafe/ceesafe_rt_core.c | $(CEE_STAMP)
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_CFLAGS) $(CEE_CFLAGS) $(CEE_PREFIX_MAP) -MMD -MP -c $< -o $@
$(eval $(call assemble_rules,$(LOADER_ASM_OBJS),LOADER_CFLAGS))

# Verified boot (boot/uefi/verify.c, docs/boot/design.md "Verified boot"):
# the kernel's own SHA-512, Ed25519 and key-ring sources, built freestanding
# for the loader into objects of its own, and the ring generated from
# KEYRING_PUBS (kernel/kernel.mk) -- the keys the kernel trusts for modules
# are the keys the loader trusts for the manifest. The key ring's lookup is
# CeeSafe (kernel/security/keyring.cee): its generated C, the kernel's, built
# with the loader's flags, beside the loader's CeeSafe runtime above.
LOADER_KCFLAGS = $(LOADER_CFLAGS) -I$(ROOT)/kernel/include
LOADER_KCRYPTO_OBJS := $(addprefix $(OUT)/boot/kcrypto/,sha512.o ed25519.o keyring.o keyring_builtin.o)
LOADER_VERIFY_OBJ := $(OUT)/boot/uefi/verify.o
LOADER_NOVERIFY_OBJ := $(OUT)/boot/noverify/verify.o

$(filter-out %/keyring.o %/keyring_builtin.o,$(LOADER_KCRYPTO_OBJS)): $(OUT)/boot/kcrypto/%.o: $(ROOT)/kernel/security/%.c
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) $(EXTRA_CFLAGS) -MMD -MP -c $< -o $@

$(OUT)/boot/kcrypto/keyring.o: $(call src_paths,kernel/security/keyring.c) | $(CEE_STAMP)
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) $(CEE_CFLAGS) $(CEE_PREFIX_MAP) $(EXTRA_CFLAGS) -MMD -MP -c $< -o $@

$(OUT)/boot/kcrypto/keyring_builtin.o: $(KEYRING_SRC)
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) -ffile-prefix-map=$(OUT)=/cosmo/out -c $< -o $@

$(LOADER_VERIFY_OBJ): $(ROOT)/boot/uefi/verify.c
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) -DCONFIG_VERIFY_BOOT=$(VERIFY_BOOT) $(EXTRA_CFLAGS) -MMD -MP -c $< -o $@

$(LOADER_NOVERIFY_OBJ): $(ROOT)/boot/uefi/verify.c
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) -DCONFIG_VERIFY_BOOT=0 $(EXTRA_CFLAGS) -MMD -MP -c $< -o $@

# A VERIFY_BOOT=0 loader links none of the checks. (VERIFY_BOOT has a tree
# of its own, build/config.mk, so one verify.o per tree is right.)
ifeq ($(VERIFY_BOOT),0)
LOADER_VERIFY_LINK := $(LOADER_VERIFY_OBJ)
else
LOADER_VERIFY_LINK := $(LOADER_VERIFY_OBJ) $(LOADER_KCRYPTO_OBJS)
endif

$(OUT)/boot/uefi/verify.analyzed: $(ROOT)/boot/uefi/verify.c analyze-force
	$(call log,ANALYZE,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(LOADER_KCFLAGS) -DCONFIG_VERIFY_BOOT=1 $(EXTRA_CFLAGS) --analyze -Xanalyzer -analyzer-output=plist-multi-file $< -o $@.tmp
	$(Q)mv $@.tmp $@

LOADER_ANALYZE := $(patsubst %.o,%.analyzed,$(LOADER_OBJS)) $(OUT)/boot/uefi/verify.analyzed

# Linked, then signed for UEFI Secure Boot (scripts/efisign.py; build/config.mk
# says with what). Never the loader above: one that checks nothing must not
# start where Secure Boot is on, which goes for the whole image's under VERIFY_BOOT=0 too.
ifeq ($(VERIFY_BOOT),0)
LOADER_SIGNED :=
else
LOADER_SIGNED := $(SBSIGN_KEY)
endif
$(LOADER_EFI): $(LOADER_EFI_UNSIGNED) $(SBSIGN_KEY) $(SBSIGN_CERT) $(SIGNING_STAMP) $(ROOT)/scripts/efisign.py
ifneq ($(LOADER_SIGNED),)
	$(call log,EFISIGN,$@)
	$(Q)$(PYTHON) $(ROOT)/scripts/efisign.py sign --key $(SBSIGN_KEY) --cert $(SBSIGN_CERT) --in $< --out $@
else
	$(call log,COPY,$@ (no Secure Boot key, or no checks: unsigned))
	$(Q)cp $< $@
endif

$(LOADER_EFI_UNSIGNED): $(LOADER_OBJS) $(LOADER_ASM_OBJS) $(LOADER_CEE_RT_OBJ) $(LOADER_VERIFY_LINK)
	$(call log,LINK,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(LDLINK) $(LOADER_LDFLAGS) /out:$@ $(LOADER_OBJS) $(LOADER_ASM_OBJS) $(LOADER_CEE_RT_OBJ) $(LOADER_VERIFY_LINK)

$(LOADER_EFI_NOVERIFY): $(LOADER_OBJS) $(LOADER_ASM_OBJS) $(LOADER_CEE_RT_OBJ) $(LOADER_NOVERIFY_OBJ)
	$(call log,LINK,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(LDLINK) $(LOADER_LDFLAGS) /out:$@ $(LOADER_OBJS) $(LOADER_ASM_OBJS) $(LOADER_CEE_RT_OBJ) $(LOADER_NOVERIFY_OBJ)

boot: $(LOADER_EFI)

-include $(LOADER_OBJS:.o=.d) $(LOADER_CEE_RT_OBJ:.o=.d) $(LOADER_VERIFY_OBJ:.o=.d) $(LOADER_NOVERIFY_OBJ:.o=.d) \
	$(patsubst %.o,%.d,$(filter-out %/keyring_builtin.o,$(LOADER_KCRYPTO_OBJS)))
