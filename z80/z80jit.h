/* Translates Z80 code in the machine's memory (0000 to 1FFF) into MIPS code, for n64z80_run. Everything it doesn't know is left to
   the interpreter. Registers, flags, WZ, R, cycles and the time of each access are those of the interpreter. */
#ifndef Z80JIT_H
#define Z80JIT_H
#include "n64z80.h"
#include "../jit/jit.h"
#define Z80JIT_SIZE 0x2000

/* `ram`: the 8 KB, less than 32 KB away from `z`. `wmap`: the table given to n64z80_set_wmap. The entries of pages that hold translated
   code are set to 0, so that writes there come to write_byte, which has to store the byte and call z80jit_wrote if it changed. */
void z80jit_init(z80 *z, uint8_t *ram, uintptr_t *wmap);
void z80jit_use(bool on);
extern uint8_t z80jit_kinds[Z80JIT_SIZE];
extern int z80jit_budget;          /* so many blocks may still be made: set it every frame, or a new scene costs a dozen at once */
extern uint32_t z80jit_ticks, z80jit_longest;     /* what translating took */
void z80jit_changed(uint32_t a);
static inline void z80jit_wrote(uint32_t a) { if (z80jit_kinds[a] == 2) z80jit_changed(a); }
extern jit_t z80jit;
#ifdef Z80JIT_CHECK
/* For the lab: translates up to `most` instructions from `pc` without entering them anywhere. 0 if there is nothing to translate. */
uint32_t *z80jit_try(uint32_t pc, int most, int *did);
void z80jit_run_one(z80 *z, const uint32_t *block);     /* runs only this block */
extern uint32_t z80jit_back;                            /* it was left before the end of an instruction, which has to be done again */
#endif
#endif
