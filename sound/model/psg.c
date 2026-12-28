// The Genesis' second sound chip, an SN76489 in the picture chip: three square waves and a noise. Each sample is the mean of
// its time, from the edges alone. Written from the chip's published behavior and comparisons with it. See README.md.
#include "decode.h"

// Times count in 48 master clocks: 5 of them are the chip's step, 21 a sample
enum { STEP = 5, SAMPLE = 21, CLOCKS = 48 };
// 2 dB a step. The top is 4200 of a voice's 8192, times 5461 for the voices' share, by 64 / 21
static const int16_t volume[16] = {8533, 6778, 5384, 4277, 3397, 2698, 2143, 1703, 1352, 1074, 853, 678, 538, 428, 340, 0};

static inline void edge(sound_t *s, int32_t at, int change) {
    const uint32_t n = (uint32_t)at / SAMPLE, in = at - n * SAMPLE;
    s->edges[n] += change * (int)(SAMPLE - in); s->edges[n + 1] += change * (int)in;
}
static void level(sound_t *s, sound_square_t *c, int32_t at, int value) {
    if (value != c->level) { edge(s, at, value - c->level); c->level = value; }
}
// The noise's clock has two halves like a square wave and moves on at the end of the second
static inline int32_t noise_half(const sound_t *s) { return ((s->noise & 3) == 3 ? s->square[2].period : 16 << (s->noise & 3)) * STEP; }

static void run(sound_t *s, int32_t to) {
    for (int i = 0; i < 3; i++) {
        sound_square_t *c = &s->square[i];
        const int32_t half = c->period * STEP;
        if (c->period < 6 || !c->volume) {              // too high to hear: the mean of both levels. Silent: only the time goes on
            if (c->next < to) { const uint32_t n = (uint32_t)(to - c->next + half - 1) / half; c->next += n * half; c->high ^= n & 1; }
            continue;
        }
        int32_t at = c->next; int now = c->level;
        const int both = c->volume;                     // its two levels are 0 and this
        for (; at < to; at += half) { edge(s, at, both - now - now); now = both - now; }
        c->next = at; c->level = now; c->high = now != 0;
    }
    sound_square_t *c = &s->square[3];
    const int32_t both = 2 * noise_half(s);
    if (!c->volume) { while (c->next < to) c->next += both; return; }       // silent: it stands still
    while (c->next < to) {
        const int bit = s->shift & 1;
        s->shift = s->shift >> 1 | (s->noise & 4 ? bit ^ (s->shift >> 3 & 1) : bit) << 15;
        c->high = s->shift & 1;
        level(s, c, c->next, c->high ? c->volume : 0);
        c->next += both;
    }
}
static void settle(sound_t *s, int32_t at) {            // the levels after a write
    for (int i = 0; i < 4; i++) {
        sound_square_t *c = &s->square[i];
        level(s, c, at, i < 3 && c->period < 6 ? c->volume / 2 : c->high ? c->volume : 0);
    }
}

void sound_psg_reset(sound_t *s) {
    for (int i = 0; i < 4; i++) s->square[i].period = 1, s->square[i].next = 0;
    s->shift = 0x8000;
}
void sound_psg(sound_t *s, uint32_t time, int x) {
    int32_t at = (uint32_t)(s->base + (int32_t)time + CLOCKS - 1) / CLOCKS;
    at += ((s->square[0].next - at) % STEP + STEP) % STEP;          // it counts from the chip's next step on
    run(s, at);
    if (x & 0x80) s->latch = x >> 4 & 7;
    const int r = s->latch;
    sound_square_t *c = &s->square[r >> 1], *noise = &s->square[3];
    const int32_t half = noise_half(s), middle = noise->next - half;
    if (r & 1) c->volume = volume[x & 15];
    else if (r == 6) { s->noise = x & 7; s->shift = 0x8000; c->high = 0; }
    else {
        s->tone[r >> 1] = x & 0x80 ? (s->tone[r >> 1] & 0x3F0) | (x & 15) : (s->tone[r >> 1] & 15) | (x & 63) << 4;
        c->period = s->tone[r >> 1] ? s->tone[r >> 1] : 1;
    }
    if (middle >= at) noise->next = middle + noise_half(s);         // a new length counts from the next half on
    settle(s, at);
}
void sound_psg_end(sound_t *s) {
    const int n = s->blocks * SOUND_BLOCK;
    run(s, n * SAMPLE);
    int sum = s->sum;
    for (int i = 0; i < n; i++) { sum += s->edges[i]; s->edges[i] = 0; s->psg[i] = sum >> 6; }
    s->sum = sum;
    for (int i = 0; i < 32; i++) { const int x = s->edges[n + i]; s->edges[n + i] = 0; s->edges[i] = x; }
    for (int i = 0; i < 4; i++) s->square[i].next -= n * SAMPLE;
}
