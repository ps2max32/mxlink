# mxlink's EE side, the app (mx OS step 2e-4): a service on the kernel's
# interface, an MXOS program (libmxk, VM).
#
#   make    build/apps/mxlink/mxlink.elf (on the card: MXOS/MXLINK.ELF)

all:

PS2MAX ?= $(abspath $(CURDIR)/../../..)
OUT    ?= $(PS2MAX)/build/apps/mxlink

# its own libmx, for size: its core stays in memory beside every program
MAXSDK_OUT = $(OUT)/maxsdk
export EXTRA_CFLAGS = -Os -ffunction-sections -fdata-sections
# an MXOS program with VM: it stays beside every program in front, in an address
# space of its own (the kernel's VM programs side by side, mx OS plan 3a)
MX_TARGET = mxos
include $(PS2MAX)/libs/maxsdk/mk/maxsdk.mk

SRCS = main.c
# ps2client's commands, the standalone loader's too (../common)
OBJS = $(SRCS:%.c=$(OUT)/obj/ee/%.o) $(OUT)/obj/ee/pko.o

all: $(OUT)/mxlink.elf $(OUT)/mxlink-status.elf

$(OUT)/obj/ee/%.o: %.c ../common/pko.h $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/obj/ee/pko.o: ../common/pko.c ../common/pko.h $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# libmxk: the kernel's services
LIB = $(MAXSDK_OUT)/libmxk.a
$(LIB): $(MX_LIB)
# a main stack of 16 KiB (the default is 128): its main thread only waits for the
# kernel's events, and a process's stacks stay resident beside (mx OS plan step 6)
$(OUT)/mxlink.elf: $(OBJS) $(LIB) $(MX_CRT0) $(MX_LD)
	$(call link,$@,--defsym=__mx_stack_size=0x4000 $(MX_CRT0) $(OBJS) $(LIB))

# a program to run in front of it (tests/status.c)
$(OUT)/obj/ee/tests/%.o: tests/%.c $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/mxlink-status.elf: $(OUT)/obj/ee/tests/status.o $(LIB) $(MX_CRT0) $(MX_LD)
	$(call link,$@,$(MX_CRT0) $< $(LIB))
