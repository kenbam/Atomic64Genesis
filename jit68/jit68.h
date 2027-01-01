/* Turns the 68000's program in the cartridge into MIPS code. m64k stays the reference: a block ends in the same state, at the same cycle,
   as if m64k had run its instructions, and m64k goes on wherever there is no block. Code in the work RAM is left to m64k. */
#ifndef JIT68_H
#define JIT68_H
#include <stdint.h>
#include <stdbool.h>
#include "../jit/jit.h"
#ifndef COLD68
#define COLD68 40               /* how often a place is jumped to before it is translated */
#endif
#ifndef JIT68_TICKS
#define JIT68_TICKS 46000       /* no new block in a frame that has spent this on translating, about 1 ms */
#endif
#define JIT68_TEST 0x3F0000     /* the lab's own programs */

typedef struct { uint32_t pc, *code; } jit68_place;     /* pc as m64k has it, with FF on top */
extern jit_t jit68;
extern uint32_t jit68_ticks, jit68_longest, jit68_frame;        /* spent on translating: ever, for one block, in this frame */
extern uint32_t jit68_calls;     /* how often the core found no block in the table */
extern const uint8_t *jit68_program;    /* the lab's program at JIT68_TEST */
void jit68_init(void);
uint8_t *jit68_lend(uint32_t bytes);     /* the end of the room for code, for something else until the next call. Only between two frames */
void jit68_more(uint8_t *from, uint8_t *to);            /* use this memory for the code instead, if it is larger */
bool jit68_wait(uint32_t pc);           /* a loop that waits for a variable to change begins here; m64k skips its turns */
bool jit68_inside(uint32_t at);         /* is this an address in translated code? */
typedef struct { uint32_t bits; int reg; bool two; } jit68_poll;      /* the bits of the answer it looks at, 0 if it is no such loop; the register that gets the answer, or -1; asks twice a turn */
int jit68_turn(uint32_t *path);         /* the 68000 is in a loop that changes nothing: the instructions of a turn and a number for the way they take, or 0 */
jit68_poll jit68_polls(uint32_t at, const uint32_t *aregs);
/* For the lab: the block at pc, made if there is none yet, or 0 */
uint32_t *jit68_get(uint32_t pc);
#endif
