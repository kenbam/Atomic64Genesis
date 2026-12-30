/* The panel over the game, for keeping a place and going back to it */
#ifndef PANEL_H
#define PANEL_H
#include <stdint.h>
/* After sound_rest(). buttons: reads the controller. now: sixtieths of a second that were played, for "2 min ago" */
void panel(uint32_t (*buttons)(void), uint32_t now);
#endif
