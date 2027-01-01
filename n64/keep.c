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
static bool lent;               /* `place` is taken from the room for code, which a large game needs. It has it back unless this is the only copy */
static uint16_t small[VIEW_W * VIEW_H];
static uint32_t at, layout;
bool kept, kept_on_card;
uint32_t kept_at;

static void out(void *from, uint32_t n) { assertf(at + n <= VIEW_AT, "no room for the state"); memcpy(place + at, from, n); at += (n + 7) & ~7; }
static void in(void *to, uint32_t n) { memcpy(to, place + at, n); at += (n + 7) & ~7; }
static void give_back(void) { if (lent && (kept_on_card || !kept)) jit68_lend(0); }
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
    if (kept) memcpy(small, place + VIEW_AT, sizeof small);
    give_back();
    kept_at = !kept ? 0 : age ? -60 * (age < 800 * 86400 ? age : 800 * 86400) : KEPT_ONCE;
}
uint16_t *keep_view(void) { return small; }
void keep(const uint16_t *view, uint32_t now) {
    if (lent) jit68_lend(ROOM);
    all(out);
    memcpy(small, view, sizeof small);
    memcpy(place + VIEW_AT, view, sizeof small);
    kept = true; kept_at = now;
    kept_on_card = card_store(place, layout, now / 60, VIEW_AT, VIEW_W << 16 | VIEW_H);
    give_back();
}
void go_back(void) {
    if (!kept) return;
    if (lent && kept_on_card) {
        jit68_lend(ROOM);
        uint32_t age;
        if (!card_load(place, layout, &age) && !card_load(place, layout, &age)) kept = kept_on_card = false;       /* the game goes on */
    }
    if (kept) {
        all(in);
        md_restored(); cpu68_restored();
    }
    give_back();
    picture_new();
}
