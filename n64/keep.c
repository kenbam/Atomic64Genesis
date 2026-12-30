#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "../save.h"
#include "../state.h"
#include "../jit68/jit68.h"
#include "keep.h"
#include "picture.h"
#include "sound_out.h"

enum { ROOM = 0x30000 };
static uint8_t *place;
static uint32_t at;
bool kept;

void keep_start(uint8_t *after, uint32_t room) { place = room >= ROOM ? after : jit68_lend(ROOM); }

static void out(void *from, uint32_t n) { assertf(at + n <= ROOM - 2 * VIEW_W * VIEW_H, "no room for the state"); memcpy(place + at, from, n); at += (n + 7) & ~7; }
static void in(void *to, uint32_t n) { memcpy(to, place + at, n); at += (n + 7) & ~7; }
static void all(state_part part) {
    at = 0;
    md_parts(part); cpu68_parts(part); save_parts(part); fit_parts(part); sound_parts(part);
}
uint16_t *keep_view(void) { return (uint16_t *)(place + ROOM) - VIEW_W * VIEW_H; }
void keep(void) { all(out); kept = true; }
void go_back(void) {
    if (!kept) return;
    all(in);
    md_restored(); cpu68_restored();
    picture_new();
}

