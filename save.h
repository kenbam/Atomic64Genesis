/* The battery memory of a cartridge, for games of up to 2 MB: it lies above the game, where the 68000 has no memory otherwise. */
#ifndef SAVE_H
#define SAVE_H
#include <stdint.h>
#include <stdbool.h>
enum { SAVE_SIZE = 0x8000, SAVE_BLOCK = 512 };
extern uint8_t save_ram[SAVE_SIZE];     /* without the gaps of games that only have every other byte */
extern uint64_t save_changed;           /* a bit for each block */
extern uint32_t save_writes;
/* Looks into the game's header. False: it has none. `save_ram` stays as it is */
bool save_find(const uint8_t *header, uint32_t rom_size);
uint32_t save_read(uint32_t a, int size);
void save_write(uint32_t a, uint32_t v, int size);
#endif
