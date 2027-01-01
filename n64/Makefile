# The player. Built by the Makefile in the folder above.
.DEFAULT_GOAL := all
BUILD_DIR = build
N64_ROM_ELFCOMPRESS = 0
include $(N64_INST)/include/n64.mk
OPTS = -DN64 -DM64K_CONFIG_TIMING_ACCURACY=1 -DM64K_CONFIG_BROKEN_TAS=1 -DM64K_FASTPATHS -DFASTTRAP -DZ80JIT -DJIT68 -DPICTURE -DSOUND
N64_CFLAGS += -ffunction-sections $(OPTS) -O2 -Wno-error -I../z80 -I../m64k
N64_ASFLAGS += $(OPTS) -I../z80 -I../m64k
VPATH = .. ../z80 ../m64k ../jit ../jit68 ../sound ../sound/rsp
OBJ = $(addprefix $(BUILD_DIR)/,play.o game.o save_cart.o cpu68.o md.o save.o n64z80.o m64k.o tlb.o trap.o m64k_asm.o pad.o n64z80_asm.o jit.o z80jit.o jit68.o picture.o rsp_cells.o keep.o card.o to_menu.o panel.o sound_out.o ring.o fit.o sound.o rsp.o)
# The functions that run most go first, each at the address it was measured at in code_order.ld. One that grows too large stops the link
N64_LDFLAGS := $(subst -Tn64.ld,-T$(CURDIR)/order.ld,$(N64_LDFLAGS))
$(BUILD_DIR)/atomic64genesis.elf: order.ld
# The small variables lay 8 KB behind the registers of the 68000, so each pushed the other out of the data cache. The constants begin where
# they were measured, or each change of the program moves them too
order.ld: code_order.ld
	sed -e '/^\. +=/d' -e 's|^\. = ALIGN(32); \(.*\) /\* at \(0x[0-9A-F]*\) \*/|. = \2 - 0x80000400; &|; s|; \. = ALIGN(32);|;|' code_order.ld > placed.ld
	sed -e 's|^ *\*(\.text)$$|INCLUDE placed.ld\n&|' -e 's|^ *\*(\.fini)$$|&\n*(last_text)|' -e 's|^ *\.sbss .*|. = (. \& ~0x1FFF) + 0x1810;\n&|' -e 's|^ *\.rodata : {|. = ((. + 0x1B27) \& ~0x1FFF) + 0x4D8;\n&|' $(N64_INST)/mips64-elf/lib/n64.ld > $@
all: atomic64genesis.z64
$(BUILD_DIR)/atomic64genesis.elf: $(OBJ)
atomic64genesis.z64: N64_ROM_TITLE = "Atomic64 Genesis"
atomic64genesis.z64: N64_ROM_SAVETYPE = sram256k
.PHONY: all
