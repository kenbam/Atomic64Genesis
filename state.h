/* A place in the game that is kept in memory. Each file with something to keep names its parts to `part`, always the same ones in the same order. */
#ifndef STATE_H
#define STATE_H
#include <stdint.h>
typedef void (*state_part)(void *at, uint32_t bytes);
void md_parts(state_part part);
void md_restored(void);         /* after new contents: what was made from the old ones goes */
void cpu68_parts(state_part part);
void cpu68_restored(void);
void save_parts(state_part part);   /* how the game is wired to its battery memory, without what is in it */
void fit_parts(state_part part);
void sound_parts(state_part part);
#endif
