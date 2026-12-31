#ifndef GAME_H
#define GAME_H
#include <stdint.h>
#define GAME_MOST 0x400000      /* 4 MB, all there is room for */
#define GAME_LEAST 0x200000     /* the rest of a smaller game is empty */
#define GAME_PAGE 0x40000       /* the alignment that cpu68_start() needs */
/* Reads the plain Genesis ROM at 0x200000 of the cartridge and makes the START_WORDS words of the state at power on, for md_start(). Returns its size. Comes back only with a game: anything
   else gets a page that says what is wrong. Before picture_start(). */
uint32_t game_load(uint8_t *rom, uint32_t *w);
void game_tell(const char *title, const char *const *lines);     /* a page of text, the last line is 0 */
#endif
