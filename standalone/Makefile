# mxlink standalone: the host link as a loader on the BIOS, as ps2link is
# (README.md, "Standalone"); the same IOP module (../iop, ps2link.irx) and
# ps2client's commands (../common) as the app.
#
#   make     $(OUT)/MXLINK/MXLINK.ELF at 0x94000, as ps2link (below the
#            programs: they return to it), and its IOP modules beside it: a
#            folder for a memory card or USB drive (mxboot, uLaunchELF);
#            $(OUT)/mxlink-high.elf at 0x1E00000, for tests (in the programs'
#            memory: they do not return to it)
#   make MODULE_DIR=mc0:/MXLINK/ KERNEL_PATH=mc0:/MXOS/MXKERNEL.ELF
#            where it looks for its modules when they are not beside its
#            ELF (default: the kernel's folder, mc0:/MXOS/), and the kernel
#            that runs MXOS programs
#   make SHOT=1 (PCSX2): the screen to host:mxlink.tga where the start stops
#   make emu  the test on PCSX2 ($(BUILD)/standalone-emu): mxlink.elf with
#            PCSX2's IOP (no network), which starts the programs
#            host:mxlink-list.txt lists, and tests/ret.c (mxlink-ret.elf)

all:

PS2MAX ?= $(abspath $(CURDIR)/../../..)
BUILD  ?= $(PS2MAX)/build/apps/mxlink
OUT    ?= $(BUILD)/standalone
# ps2sdk's prebuilt IOP modules: from the Makefile above (maxsdk's iop.mk's
# PS2MAX_IOP_SDK) or envsetup.sh
ifndef PS2MAX_IRX
$(error PS2MAX_IRX is not set: build with make -C .. standalone, or source envsetup.sh)
endif
MAXSDK_IRX     = $(PS2MAX)/build/libs/maxsdk/iop
# the kernel's chime (apps/mxos), when it is built: the SPU2's voices off at
# each IOP reset
CHIME_IRX      = $(wildcard $(PS2MAX)/build/apps/mxos/iop/chime.irx)

# its own libmx, built for size and with a section per function and
# variable, so the link keeps only what mxlink uses (it has to fit below
# 1 MiB)
MAXSDK_OUT = $(OUT)/maxsdk
export EXTRA_CFLAGS = -Os -ffunction-sections -fdata-sections
# started by the BIOS: a standalone ELF (libmx)
MX_TARGET = standalone
include $(PS2MAX)/libs/maxsdk/mk/maxsdk.mk

CFLAGS += $(if $(SHOT),-DMXLINK_SHOT)
CFLAGS += $(if $(EMU),-DMXLINK_EMU)
CFLAGS += $(if $(MODULE_DIR),-DMODULE_DIR='"$(MODULE_DIR)"')
CFLAGS += $(if $(KERNEL_PATH),-DKERNEL_PATH='"$(KERNEL_PATH)"')

SRCS = main.c cmd.c exec.c con.c font.c
OBJS = $(SRCS:%.c=$(OUT)/obj/%.o) $(OUT)/obj/pko.o $(OUT)/obj/hook.o

# the modules in the order main.c loads them; chime.irx only when built
SDK_MODULES    = poweroff ioptrap sio2man mcserv padman
MAXSDK_MODULES = mxdev9 mxeth mxnet mxfast mxmc
FOLDER = $(OUT)/MXLINK
FOLDER_FILES = $(FOLDER)/MXLINK.ELF $(FOLDER)/ps2link.irx \
               $(SDK_MODULES:%=$(FOLDER)/%.irx) $(MAXSDK_MODULES:%=$(FOLDER)/%.irx) \
               $(if $(CHIME_IRX),$(FOLDER)/chime.irx)

# resident below the programs' memory, as ps2link: 0x94000 up to the 2 KiB
# where ps2link.irx writes the host's commands (0xFF800)
LOW_LDFLAGS  = --defsym=__mx_base=0x94000 --defsym=__mx_top=0xFF800 --defsym=__mx_stack_size=0x4000
HIGH_LDFLAGS = --defsym=__mx_base=0x1E00000 --defsym=__mx_top=0x1F00000 --defsym=__mx_stack_size=0x4000

all: $(FOLDER_FILES) $(OUT)/mxlink-high.elf

emu:
	$(MAKE) EMU=1 OUT=$(BUILD)/standalone-emu KERNEL_PATH=host:mxlink-kernel.elf \
	  $(BUILD)/standalone-emu/mxlink.elf $(BUILD)/standalone-emu/mxlink-ret.elf

# the test program, a standalone ELF
$(OUT)/obj/tests/%.o: tests/%.c $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/mxlink-ret.elf: $(OUT)/obj/tests/ret.o $(MX_LIB) $(MX_CRT0) $(MX_LD)
	$(call link,$@,$(MX_CRT0) $< $(MX_LIB))

$(OUT)/obj/%.o: %.c mxlink.h ../common/pko.h $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/obj/pko.o: ../common/pko.c ../common/pko.h $(MX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/obj/hook.o: hook.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/mxlink.elf: $(OBJS) $(MX_LIB) $(MX_CRT0) $(MX_LD)
	$(call link,$@,$(LOW_LDFLAGS) $(MX_CRT0) $(OBJS) $(MX_LIB))

$(OUT)/mxlink-high.elf: $(OBJS) $(MX_LIB) $(MX_CRT0) $(MX_LD)
	$(call link,$@,$(HIGH_LDFLAGS) $(MX_CRT0) $(OBJS) $(MX_LIB))

$(FOLDER)/MXLINK.ELF: $(OUT)/mxlink.elf
	@mkdir -p $(dir $@)
	$(LLVM)/llvm-strip -o $@ $<

$(FOLDER)/ps2link.irx: $(BUILD)/ps2link.irx
	@mkdir -p $(dir $@)
	cp $< $@

$(SDK_MODULES:%=$(FOLDER)/%.irx): $(FOLDER)/%.irx: $(PS2MAX_IRX)/%.irx
	@mkdir -p $(dir $@)
	cp $< $@

$(MAXSDK_MODULES:%=$(FOLDER)/%.irx): maxsdk-iop
	@mkdir -p $(dir $@)
	cp $(MAXSDK_IRX)/$(notdir $@) $@
maxsdk-iop:
	$(MAKE) -C $(PS2MAX)/libs/maxsdk/iop EXTRA_CFLAGS= OUT=$(MAXSDK_IRX)

$(FOLDER)/chime.irx: $(CHIME_IRX)
	@mkdir -p $(dir $@)
	cp $< $@

clean:
	rm -rf $(OUT)

.PHONY: all emu clean maxsdk-iop
