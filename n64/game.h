#ifndef GAME_H
#define GAME_H
#include <stdint.h>
#define GAME_MOST 0x200000      /* 2 MB, all there is room for */
/* Reads the plain Genesis ROM at 0x200000 of the cartridge and makes the state at power on, for md_start(). Comes back only with a game: anything
   else gets a page that says what is wrong. Before picture_start(). */
void game_load(uint8_t *rom, uint8_t *start);
#endif
