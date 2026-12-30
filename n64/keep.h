/* One place in the game, kept in memory */
#ifndef KEEP_H
#define KEEP_H
#include <stdint.h>
#include <stdbool.h>
enum { VIEW_W = 96, VIEW_H = 72 };
extern bool kept;
void keep_start(uint8_t *after, uint32_t room);  /* the memory behind the game, if there is any left */
/* Both between two frames, after sound_rest() */
void keep(void);
void go_back(void);
uint16_t *keep_view(void);      /* a small picture of it, for the panel */
#endif
