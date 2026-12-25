# The native C library (docs/libc/). Built with the user flags into a
# static archive plus the program entry object; userland.mk links every
# program as crt0.o objects libc.a.

LIBC_A    := $(OUT)/libc/libc.a
LIBC_CRT0 := $(OUT)/libc/src/arch/$(ARCH)/crt0.o

# User programs may use the floating-point and vector registers: the
# kernel saves and restores them per thread (arch/fpu.h) and a signal
# frame carries them. The kernel itself still may not, which is a
# separate flag and a build check (scripts/check-fpregs.sh).
USER_CFLAGS := \
	--target=$(KERNEL_TARGET) \
	$(COMMON_CFLAGS) \
	-fpie -fdirect-access-external-data \
	-Wno-missing-prototypes \
	-I$(ROOT)/libc/include \
	-I$(ROOT)/kernel/include

USER_LDFLAGS := \
	-nostdlib -static -pie --no-dynamic-linker -z text \
	-z max-page-size=0x1000 -z noexecstack -z separate-code \
	--build-id=none --gc-sections

# string.c must not have its loops turned into calls to itself.
LIBC_STRING_CFLAGS := $(USER_CFLAGS) -fno-builtin

LIBC_SRCS := \
	libc/src/errno.c \
	libc/src/tcb.c \
	libc/src/auxv.c \
	libc/src/tlsscan.c \
	libc/src/thread.c \
	libc/src/ctype.c \
	libc/src/malloc.c \
	libc/src/stdlib.c \
	libc/src/conv.c \
	libc/src/printf.c \
	libc/src/stdio.c \
	libc/src/unistd.c \
	libc/src/dirent.c \
	libc/src/process.c \
	libc/src/signal.c \
	libc/src/termios.c \
	libc/src/socket.c \
	libc/src/cosmo.c

# In CeeSafe (scripts/cee-gen.py's PORTS): <math.h>, and the conversions between doubles and text. They are exact only
# as written, so nothing is contracted into a fused multiply-add, and no loop or rounding becomes a call to the very
# function it is in.
LIBC_FLOAT_SRCS := libc/src/math.c libc/src/fpconv.c
LIBC_FLOAT_CFLAGS = $(USER_CFLAGS) $(CEE_CFLAGS) -ffp-contract=off -fno-builtin -fno-math-errno

# What code generated from CeeSafe needs in a program: its runtime, built for user mode apart from the kernel's object
# of the same source, and the panic hook. A program that has its own is linked with that (pkg), since the linker looks
# in the archive last.
LIBC_CEE_RT := $(OUT)/userland/cee/ceesafe_rt_core.o
LIBC_CEE_PANIC := $(OUT)/userland/lib/ceesafe_panic.o
USER_CEE_CFLAGS = $(USER_CFLAGS) $(CEE_CFLAGS)

LIBC_OBJS := $(call objs_of,$(LIBC_SRCS) $(LIBC_FLOAT_SRCS)) $(OUT)/libc/src/string.o $(LIBC_CEE_RT) $(LIBC_CEE_PANIC)

$(eval $(call compile_rules,$(call objs_of,$(LIBC_SRCS)),USER_CFLAGS))
$(eval $(call compile_rules,$(call objs_of,$(LIBC_FLOAT_SRCS)),LIBC_FLOAT_CFLAGS))
$(eval $(call compile_rules,$(LIBC_CEE_PANIC),USER_CEE_CFLAGS))
$(LIBC_CEE_RT): $(CEE_GEN)/kernel/ceesafe/ceesafe_rt_core.c $(OUT)/gen/USER_CEE_CFLAGS.flags | $(CEE_STAMP)
	$(call log,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(USER_CEE_CFLAGS) -MMD -MP -c $< -o $@
$(eval $(call compile_rules,$(OUT)/libc/src/string.o,LIBC_STRING_CFLAGS))
$(eval $(call assemble_rules,$(LIBC_CRT0),USER_CFLAGS))

$(LIBC_A): $(LIBC_OBJS)
	$(call log,AR,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)rm -f $@
	$(Q)$(AR) rcsD $@ $(LIBC_OBJS)

.PHONY: libc
libc: $(LIBC_A) $(LIBC_CRT0)

-include $(LIBC_OBJS:.o=.d) $(LIBC_CRT0:.o=.d)
