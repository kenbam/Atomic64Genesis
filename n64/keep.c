#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "../save.h"
#include "../state.h"
#include "../jit68/jit68.h"
#include "card.h"
#include "keep.h"
#include "picture.h"
#include "sound_out.h"

/* One more whenever a part changes what it means but not its size. Places from before can't be used then */
enum { LAYOUT = 1, ROOM = PLACE_SIZE, VIEW_AT = ROOM - 2 * VIEW_W * VIEW_H };
static uint8_t *place;
static bool lent;               /* `place` is room for code that a large game has no place for otherwise. It gets it back while nothing is kept */
static uint32_t at, layout;
bool kept, kept_on_card;
uint32_t kept_at;

static void out(void *from, uint32_t n) { assertf(at + n <= VIEW_AT, "no room for the state"); memcpy(place + at, from, n); at += (n + 7) & ~7; }
static void in(void *to, uint32_t n) { memcpy(to, place + at, n); at += (n + 7) & ~7; }
static void measure(void *part, uint32_t n) { layout = (layout ^ n) * 16777619u; }
static void all(state_part part) {
    at = 0;
    md_parts(part); cpu68_parts(part); save_parts(part); fit_parts(part); sound_parts(part);
}
void keep_start(uint8_t *after, uint32_t room) {
    lent = room < ROOM;
    place = lent ? jit68_lend(ROOM) : after;
    if (room >= ROOM) jit68_more(after + ROOM, after + room);
    layout = LAYOUT;
    all(measure);
    uint32_t age;
    kept = kept_on_card = card_load(place, layout, &age);
    if (lent && !kept) jit68_lend(0);
    kept_at = !kept ? 0 : age ? -60 * (age < 800 * 86400 ? age : 800 * 86400) : KEPT_ONCE;
}
uint16_t *keep_view(void) { return (uint16_t *)(place + VIEW_AT); }
void keep(const uint16_t *view, uint32_t now) {
    if (lent && !kept) jit68_lend(ROOM);
    all(out);
    memcpy(keep_view(), view, 2 * VIEW_W * VIEW_H);
    kept = true; kept_at = now;
    kept_on_card = card_store(place, layout, now / 60, VIEW_AT, VIEW_W << 16 | VIEW_H);
}
void go_back(void) {
    if (!kept) return;
    all(in);
    md_restored(); cpu68_restored();
    picture_new();
}
