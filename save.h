/* The battery memory of a cartridge. It lies above the game, where the 68000 has no memory otherwise, or in front of the ROM at 200000 in games of more than 2 MB. */
#ifndef SAVE_H
#define SAVE_H
#include <stdint.h>
#include <stdbool.h>
enum { SAVE_SIZE = 0x8000, SAVE_BLOCK = 512 };
extern uint8_t save_ram[SAVE_SIZE];     /* without the gaps of games that only have every other byte */
extern uint64_t save_changed;           /* a bit for each block */
extern uint32_t save_writes;
extern bool save_in_rom;                /* it shares the 64 KB at 200000 with the ROM */
extern bool save_open;                  /* and is in front of it now */
/* Looks into the game. False: it has none. `save_ram` stays as it is */
bool save_find(const uint8_t *rom, uint32_t rom_size);
uint32_t save_read(uint32_t a, int size);
/* These two return true if `save_open` has changed. save_switch: the game wrote v to A130F1 */
bool save_write(uint32_t a, uint32_t v, int size);
bool save_switch(uint32_t v);
#endif
