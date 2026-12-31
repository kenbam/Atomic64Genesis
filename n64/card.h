/* The game's kept place on the SD card. The menu makes a file for it and leaves a note in the memory of the cartridge, see docs/place-file.md of Atomic64Menu.
   Without the note, or without an SC64, there is no file, and the place is only in memory. */
#ifndef CARD_H
#define CARD_H
#include <stdint.h>
#include <stdbool.h>
enum { PLACE_SIZE = 0x30000 };
/* Reads the note. rom: to know the game again */
void card_open(const uint8_t *rom, uint32_t size);
bool card_wanted(void);                 /* the player wants to go there at once */
/* The last place, if it is of this game and has this layout. age: in seconds, 0 if nobody knows */
bool card_load(uint8_t *to, uint32_t layout, uint32_t *age);
/* Takes a moment. False: the place before is still there. seconds: since card_open(). view: where the small picture is, view_size: its width << 16 | its height */
bool card_store(uint8_t *from, uint32_t layout, uint32_t seconds, uint32_t view, uint32_t view_size);
#endif
