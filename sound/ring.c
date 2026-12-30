#include "ring.h"

enum { SLOTS = RING_MOST + 1, FRAME = 889, FILL = 2500, STEP = 64, HOLD = 160, STEPS = 4 };
// The output goes wrong after a buffer that ends at a multiple of 0x2000 bytes. With this alignment none does.
static uint32_t ring[SLOTS][SOUND_MOST] __attribute__((aligned(0x2000)));
_Static_assert(SOUND_MOST == 960, "see above");

#ifdef __mips__
#define AI ((volatile uint32_t *)0xA4500000)
static uint32_t ai_state(void) { return AI[3]; }          // bit 31: one waits, bit 30: one plays
static uint32_t ai_left(void) { return AI[1]; }           // bytes of the one that plays
static void ai_play(const uint32_t *at, int bytes) { AI[0] = (uint32_t)at & 0x1FFFFFFF; AI[2] = 1; AI[1] = bytes; }
static void ai_rate(int divider, int bit) { AI[4] = divider - 1; AI[5] = bit - 1; }
static int rsp_busy(void) { return !(*(volatile uint32_t *)0xA4040010 & 1); }
static void out_of_cache(void) { for (char *at = (char *)ring; at < (char *)ring + sizeof ring; at += 16) __asm__ volatile("cache 0x15, (%0)" : : "r"(at)); }
#else
uint32_t ai_state(void); uint32_t ai_left(void); void ai_play(const uint32_t *at, int bytes); void ai_rate(int divider, int bit); int rsp_busy(void);
static void out_of_cache(void) {}
#endif

static sound_job_t jobs[SLOTS];
static volatile uint32_t added, finished, played;       // frames since the start: by the emulator, by the RSP, given to the output
static int running, started, divider, rate;
static int fill, step;                                  // 16 times the mean number of samples ahead when a frame comes, and the rate's step
volatile ring_counts_t ring_counts;

// Video clocks for a sample, an even number: a console rounds odd ones up. The output needs 66 periods of its bit clock in that time, or it stands still on a console.
static void set_rate(int clocks) {
    if (clocks == rate) return;
    rate = clocks;
    ai_rate(clocks, clocks / 66 > 16 ? 16 : clocks / 66);
}
void ring_init(int hz) {
    sound_init();
    out_of_cache();
    added = finished = played = running = started = 0;
    ring_counts.gaps = ring_counts.late = ring_counts.blinks = ring_counts.turns = ring_counts.least = ring_counts.most = 0; ring_counts.lowest = RING_MOST;
    step = 0;
    divider = (48681818 / hz + 1) / 2 * 2;                          // the video clock of an NTSC console
    rate = 0; set_rate(divider);
}
// How many the output has: one that plays and one that waits. Between two it may look empty for an instant, so that has to last.
static int inside(void) {
    uint32_t state = ai_state();
    if (started && !(state >> 30)) {
        for (int i = 0; i < 100 && !(state >> 30); i++) state = ai_state();
        if (state >> 30) ring_counts.blinks++;
    }
    return (state >> 31) + (state >> 30 & 1);
}
int ring_ahead(void) { return finished - played + inside(); }

// The output's rate follows the samples ahead, one step for each STEP of them above or below FILL. It turns by one step at a time,
// and only when they are HOLD off. With smaller steps the mean, which lags, would pass the next step too, and the rate would swing over three.
void ring_steer(void) {
    if (!started) { fill = 16 * FILL; return; }
    const int in = inside();
    fill += (int)(added - played + (in > 1)) * FRAME + (in ? ai_left() / 4 : 0) - fill / 16;
    const int off = fill / 16 - FILL - step * STEP;
    if (off > HOLD && step < STEPS) step++;
    else if (off < -HOLD && step > -STEPS) step--;
    else return;
    ring_counts.turns++;
    if (step < ring_counts.least) ring_counts.least = step;
    if (step > ring_counts.most) ring_counts.most = step;
    set_rate(divider - 2 * step);
}
int ring_add(const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n) {
    const int waiting = added - finished;
    if (waiting >= RING_LISTS || waiting + ring_ahead() >= RING_MOST) return 0;
    if (waiting) ring_counts.late++;
    const int slot = added % SLOTS;
    sound_ready(&jobs[slot], samples, sample_n, notes, note_n, ring[slot]);
    added++;
    return 1;
}
int ring_run(void) {
    if (rsp_busy()) return 1;
    if (running) { running = 0; finished++; }
    if (added == finished) return 0;
    running = 1;
    sound_start(&jobs[finished % SLOTS]);
    return 1;
}
void ring_feed(void) {
    int in = inside();
    const int ahead = finished - played + in;
    if (!started) { if (ahead < RING_AHEAD) return; started = 1; }
    else {
        if ((uint32_t)ahead < ring_counts.lowest) ring_counts.lowest = ahead;
        if (!in) { ring_counts.gaps++; if (!ahead) { started = 0; return; } }
    }
    for (; played != finished && in < 2; in++) {
        ai_play(ring[played % SLOTS], jobs[played % SLOTS].n * 4);
        played++;
    }
}
void ring_last(void) {
    if (finished != played) started = 1;
    ring_feed();
}
