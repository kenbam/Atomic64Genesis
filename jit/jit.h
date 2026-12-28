/* Memory for translated code, shared by the translators of the two processors: blocks, their exits, links between them, and what happens
   when the program writes over its own code. Nothing here knows an instruction of either processor. */
#ifndef JIT_H
#define JIT_H
#include <stdint.h>
#include <stdbool.h>
#include "mips.h"

#define JIT_SPANS 6
/* A place from which a block can be left between its own exits, found by the return address of the call there */
typedef struct {
    uint32_t ra, pc;
    int16_t cycles, value;      /* cycles to add; the second operand of open flags if it is a number, or -1 */
    uint8_t n, kind, arg, back; /* instructions to add; how to get the flags; the instruction has to be done again */
} jit_site;
typedef struct {
    uint32_t pc;
    uint32_t *code;
    struct { uint16_t from, to; } span[JIT_SPANS];      /* the program's own memory it was made from */
    uint32_t stores;            /* a bit for each page of the program's memory it stores to without looking whether there is code */
    uint8_t spans;
    bool dead;
} jit_block;
typedef struct {
    uint32_t **table;           /* address in the program -> code, 0 for none. Or 0: the translator finds its blocks itself, and its program never changes */
    uint8_t *kind;              /* for each byte of the program's memory: 0 no code, 1 a number that is read when it is needed, 2 code */
    uint8_t *live;              /* 1: this number was written to before, so read it when it is needed */
    uint8_t *hits;              /* writes over an instruction; at JIT_GIVE_UP it is left to the interpreter */
    uint32_t *code, *end, *next;
    jit_site *sites; int site_n, site_max;
    jit_block *blocks; int block_n, block_max;
    const void *gone;           /* where the old start of a removed block jumps to, with its address in t0 */
    void (*cleared)(void);
    uint32_t size, made, removed, clears;
} jit_t;
#define JIT_GIVE_UP 8

void jit_clear(jit_t *j);                                       /* forget all blocks; the tables have to be empty at the start */
bool jit_room(jit_t *j);                                        /* makes room for one more block; false if everything had to be cleared */
void jit_begin(jit_t *j);
void jit_site_add(jit_t *j, const uint32_t *ra, jit_site s);
const jit_site *jit_site_find(const jit_t *j, uint32_t ra);
uint32_t *jit_end(jit_t *j, jit_block b);                       /* the block is ready: known in the table, visible to the processor */
void jit_link(jit_t *j, uint32_t *from, const uint32_t *to);    /* the call at `from` becomes a jump to a block */
void jit_wrote(jit_t *j, uint32_t at, bool number);             /* a byte of kind 2 changed; `number`: it belongs to the operand of an instruction */
void jit_drop(jit_t *j, uint32_t pages);                        /* there is code in these pages now: forget the blocks that store there directly */
void jit_visible(uint32_t *from, uint32_t *to);
#endif
