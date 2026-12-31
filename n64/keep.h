/* One place in the game, kept in memory and, if the menu made a file for it, on the card */
#ifndef KEEP_H
#define KEEP_H
#include <stdint.h>
#include <stdbool.h>
enum { VIEW_W = 96, VIEW_H = 72 };
extern bool kept, kept_on_card;
extern uint32_t kept_at;        /* in sixtieths of a second since the start of the player */
#define KEPT_ONCE 0x80000000    /* nobody knows when */
void keep_start(uint8_t *after, uint32_t room);  /* the memory behind the game, if there is any left. After card_open() */
/* Both between two frames, after sound_rest() */
void keep(const uint16_t *view, uint32_t now);    /* view: a small picture of it, for the panel */
void go_back(void);
uint16_t *keep_view(void);
#endif
