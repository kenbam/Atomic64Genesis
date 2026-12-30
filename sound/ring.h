// Sound ahead of the picture: jobs that wait for the RSP, a ring of finished frames, and the console's audio output.
// Each emulated frame: ring_steer() at its start, ring_add() at its end. Whenever the RSP may be free: ring_run(). In the audio interrupt, or at least twice a frame: ring_feed().
#pragma once
#include "sound.h"

enum {
    RING_AHEAD = 3,                     // frames before the output starts, and what the rate aims at
    RING_MOST = RING_AHEAD + 1,
    RING_LISTS = 3                      // sets of lists the emulator has
};
typedef struct {
    uint32_t gaps;                      // times the output ran dry
    uint32_t lowest;                    // fewest frames ahead at a refill
    uint32_t late;                      // times a job was added behind another that wasn't finished
    uint32_t turns;                     // times the output's rate changed, always by one step of 0.22 %
    int32_t least, most;                // the furthest that it went from the middle, in steps
    uint32_t blinks;                    // times the output looked empty between two buffers and wasn't
} ring_counts_t;
extern volatile ring_counts_t ring_counts;

// rate: samples a second the emulator makes, 888.93 times its frames a second
void ring_init(int hz);
// The console's clocks and the emulator's never match. Call this at the start of each frame that begins on time, and not in a late
// one: it compares the samples ahead at that moment and lets the output play a little faster or slower.
void ring_steer(void);
// Takes a frame's writes, see sound_frame. The lists must stay as they are until their job is finished: use RING_LISTS sets in turn.
// 0: too many frames ahead or lists in use. Call ring_run() and try again.
int ring_add(const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n);
// Starts the next job if there is one. 0: the RSP is free for something else.
int ring_run(void);
void ring_feed(void);
void ring_last(void);                   // instead of it when no more frames come: plays also fewer than RING_AHEAD
int ring_ahead(void);                   // finished frames, with the ones in the output
