#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "../sound/ring.h"
#include "picture.h"
#include "sound_out.h"

sound_times_t sound_times;
enum { WAITING = 2 };                           /* frames that may be without room in the ring, see lists in md.c */
static struct { uint32_t *samples, *notes; int sample_n, note_n; } frames[WAITING + 1];
static int first, waiting;
static bool runs;
static uint32_t since;

void sound_begin(void) { ring_init(53184); }    /* 888.93 samples a frame, 59.83 frames a second */

void sound_new(void) {
    int at = (first + waiting++) % (WAITING + 1);
    frames[at].samples = md.samples; frames[at].sample_n = md.sample_n; frames[at].notes = md.notes; frames[at].note_n = md.note_n;
    sound_times.cpu = sound_times.full = 0;
}
bool sound_runs(void) {
    uint32_t t = TICKS_READ();
    bool busy = !(*(volatile uint32_t *)0xA4040010 & 1), now = ring_run();
    if (runs && !busy) { runs = false; sound_times.rsp = t - since; }       /* the last job, up to the look that found it done */
    if (now && !busy) { runs = true; since = t; }
    if (now != busy) sound_times.cpu += TICKS_READ() - t;
    return now;
}
void sound_let_in(void) {
    while (waiting) {
        uint32_t t = TICKS_READ();
        if (!ring_add(frames[first].samples, frames[first].sample_n, frames[first].notes, frames[first].note_n)) { sound_times.full++; return; }
        first = (first + 1) % (WAITING + 1); waiting--;
        sound_times.cpu += TICKS_READ() - t;
    }
}
void sound_end(void) {
    sound_let_in();
    md_poll();
    if (waiting <= WAITING) return;
    /* The game is far ahead of the sound: the oldest frame is left out, and its register writes go to the start of the next one */
    int old = first, next = (first + 1) % (WAITING + 1);
    uint32_t *a = frames[old].notes, *b = frames[next].notes;
    int n = frames[old].note_n, m = frames[next].note_n;
    if (n + m > SOUND_MAX) { md.lost += n + m - SOUND_MAX; m = SOUND_MAX - n; }
    memmove(b + n, b, 4 * m);
    for (int i = 0; i < n; i++) b[i] = a[i] & 0x1FFFF;
    frames[next].note_n = n + m;
    first = next; waiting--;
    sound_times.left_out++;
}
static bool full;
void sound_rest(void) {
    WAIT((sound_let_in(), ring_last(), sound_runs() || waiting || ring_ahead()), "the sound", waiting, ring_ahead());
    ring_feed();
    full = false;
}
bool sound_short(void) {
    int ahead = ring_ahead();
    if (ahead >= RING_AHEAD) full = true;
    return full && ahead < 2;
}
#ifdef PACE
void sound_look(void) {
    for (uint32_t i = 0; i < md.note_n; i++) {
        uint32_t w = md.notes[i], r = w >> 8 & 0x1FF;
        if ((r & 0xF0) == 0x90 && w & 8) sound_times.shapes++;
        if (r == 0x27 && (w & 0xC0) == 0x80) sound_times.csm++;
    }
}
#endif
