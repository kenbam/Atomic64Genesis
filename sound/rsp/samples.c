// First part of the job: the PSG, an SN76489 in the picture chip with three square waves and a noise, and the sample channel, a
// halfword each for every sample. A sample of the PSG is the mean of its time, from the edges alone. The writes for the voices go
// into a list for rsp/decode.c.
// Written from the chips' published behavior and comparisons with them. See ../README.md.
#include "tables.h"
#include "reader.h"

// The PSG's times count in 48 master clocks from the block's start: 5 of them are the chip's step, 21 a sample
enum { TICK = 5, SAMPLE = 21, BLOCK = 24 * SAMPLE, OFF = 1 };
typedef struct { int next, period, volume, level, high; } square_t;     // next: time of its next edge

// Kept between jobs
#define KEPT      0x280
#define SQUARE    AT(square_t, 0x280)   // the last is the noise
#define TONE      AT(int32_t, 0x2D0)
#define EDGES_H   AT(int16_t, S_EDGES_H)        // [32]: change of the sum at each sample, upper and lower halves
#define EDGES_L   AT(uint16_t, S_EDGES_L)
#define latch     WORD(0x360)
#define noise     WORD(0x364)
#define shift     WORD(0x368)
#define sum       WORD(0x36C)
#define grid      WORD(0x370)           // of the chip's first step in the block, 0 to 4
#define dac_value WORD(0x374)
#define dac_on    WORD(0x378)
#define tail_n    WORD(0x37C)
#define note_tail_n WORD(0x380)
#define KEPT_END  0x388

#define notes     (*AT(reader_t, 0x5E0))
#define samples   (*AT(reader_t, 0x650))
#define PSG       AT(int16_t, S_PSG)    // the block
#define DAC       AT(int16_t, S_DAC)
#define TAIL      0x540
#define LIST      AT(uint32_t, 0x580)   // a piece of the writes for the voices
#define UNITS     AT(int16_t, S_UNITS)  // [32]: as EDGES, for a wave between 0 and 1/21
enum { LIST_MOST = (R_BYTES - R_WRITES) / 4 - 1 };
#define V(k)      WORD(0x5C0 + (k) * 4)
#define start     V(0)                  // of the block
#define same      V(1)                  // all of DAC has this value
#define edged     V(2)                  // EDGES has something
#define flat      V(3)                  // all of PSG has the last value
#define begin     V(4)                  // of the block, in the PSG's time, which counts from the job's start

void fill(int value, int16_t *from);    // DAC from there on, in part.S
void add_units(int volume);             // UNITS times this to EDGES, in part.S

static inline int by21(int x) { int y = x * 5; __asm__("" : "+r"(y)); return y * 4 + x; }      // the compiler would multiply
static LINE void set(square_t *c, int at, int value) {
    const int change = value - c->level;
    if (!change) return;
    c->level = value; edged = 1;
    at -= begin;
    int16_t *const u = UNITS + (mul(at, 3121) >> 16);
    at -= by21(u - UNITS);
    u[0] = SAMPLE - at; u[1] = at;
    add_units(change);
}
// The noise's clock has two halves like a square wave and moves on at the end of the second
static LINE int noise_half(void) {
    int x = (noise & 3) == 3 ? SQUARE[2].period : 16 << (noise & 3);
    return x * TICK;
}
// Lets only the time go on
static LINE void pass(square_t *c, int half, int to) {
    int left = to - c->next, k = half;
    if (left <= 0) return;
    while (k < left) k <<= 1;
    for (; k >= half; k >>= 1) if (left > k) { left -= k; c->next += k; if (k == half) c->high ^= 1; }
    c->next += half; c->high ^= 1;
}
// One of the four up to time `to`. idle: also without sound, when it may wait for the next write or the end of the job
static LINE void run(int i, int to, int idle) {
    square_t *const c = &SQUARE[i];
    const int length = i < 3 ? c->period * TICK : 2 * noise_half();
    if (!c->volume || (i < 3 && c->period < 6)) {           // silent, or too high to hear. The noise stands still.
        if (idle) { const int high = c->high; pass(c, length, to); if (i == 3) c->high = high; }
        return;
    }
    int next = c->next, high = c->high;
    if (next >= to) return;
    // First for a wave of height 1, so no edge needs a multiplication
    int in = next - begin;
    int16_t *u = UNITS + (mul(in, 3121) >> 16);
    in -= by21(u - UNITS);
    const int more = mul(length, 3121) >> 16, rest = length - by21(more);
    int white = noise & 4 ? -1 : 0;
    __asm__("" : "+r"(white));                              // the compiler would branch on it for every edge
    int s = shift, pairs = 0;                               // before this time, two of the noise's edges at once
    if (i == 3 && length == 2 * TICK) pairs = to - 2 * TICK;
    while (next < to) {
        if (next < pairs && (uint32_t)(in - 1) < 2 * TICK - 1) {        // both are in this sample
            const int8_t *e = PAIRS + in * 16;
            int carry = *u;
            do {
                const int8_t *const both = e + (s & 7);
                *u++ = carry + both[0]; carry = both[8];
                s = s >> 2 | ((s >> 3 & white ^ s) & 3) << 14;
                e -= 16; next += 4 * TICK;
            } while (--in && next < pairs);
            *u += carry; high = s & 1;
            continue;
        }
        int now = high ^ 1;
        if (i == 3) { s = s >> 1 | ((s >> 3 & white ^ s) & 1) << 15; now = s & 1; }
        if (now != high) {
            int part = in, whole = SAMPLE;
            if (!now) part = -part, whole = -whole;
            u[0] += whole - part; u[1] += part;
            high = now;
        }
        u += more; in += rest; next += length;
        if (in >= SAMPLE) { in -= SAMPLE; u++; }
    }
    if (i == 3) shift = s;
    add_units(c->volume); edged = 1;
    c->level = c->volume & -high;
    c->next = next; c->high = high;
}
static inline void write_psg(int at, int x) {            // at: from the block's start, in eight master clocks
    at = mul(at + 5, 10923) >> 16;
    at = mul(at - grid + TICK - 1, 13108) >> 16;            // it counts from the chip's next step on
    at = begin + at * TICK + grid;
    if (x & 0x80) latch = x >> 4 & 7;
    const int r = latch, k = r >> 1;
    run(k, at, 1);
    if (k == 2) run(3, at, 1);                              // its period can be the noise's
    square_t *const c = &SQUARE[k];
    const int middle = SQUARE[3].next - noise_half();
    if (r & 1) c->volume = VOLUME[x & 15];
    else if (r == 6) { noise = x & 7; shift = 0x8000; c->high = 0; }
    else {
        const int tone = TONE[k] = x & 0x80 ? (TONE[k] & 0x3F0) | (x & 15) : (TONE[k] & 15) | (x & 63) << 4;
        c->period = tone ? tone : 1;
    }
    if (k >= 2 && middle >= at) SQUARE[3].next = middle + noise_half();     // a new length counts from the next half on
    set(c, at, k < 3 && c->period < 6 ? c->volume >> 1 : c->high ? c->volume : 0);
}

static LINE int sample_of(int time) { time -= start; return time < 0 ? 0 : mul(time, 8323) >> 20; }
// The sample channel from `time` on, as it is now
static LINE void dac_from(int time) { fill(dac_on ? dac_value : OFF, DAC + sample_of(time)); same = NEVER; }
// Its writes before `time`
static LINE void dac_to(int time) {
    while (samples.time < time) {
        dac_value = ((int)(samples.word & 255) - 128) << 8;
        if (dac_on) dac_from(samples.time);
        advance(&samples);
    }
}

// Does decode.c have to know of a write?
static inline int counts(int number, int x) {
    const int low = number & 0xFF;
    if (low >= 0x30) x = low; else if (number != 0x22 && number != 0x27 && number != 0x28) return 0;
    return low == 0x22 || low == 0x27 || (x & 3) != 3;
}

void part(void) {
    const int ram = WORD(H_RAM);
    pull(KEPT, ram + R_SAMPLES, PAIRS_END - KEPT);         // UNITS are 0 there
    reader_t *r = &notes;
    r->ram = ram + R_TAIL; r->left = note_tail_n; r->list = WORD(H_NOTES); r->list_n = WORD(H_NOTE_N); r->right = 17; r->up = 2;
    for (;;) {
        r->k = 0;
        r->base = WORD(H_BASE) - FRAME_TIME; r->time = -SAMPLE_TIME;
        if (r == &samples) break;
        r = &samples;
        r->ram = ram + R_DAC_TAIL; r->left = tail_n; r->list = WORD(H_SAMPLES); r->list_n = WORD(H_SAMPLE_N); r->right = 11; r->up = 0;
    }
    advance(&notes); advance(&samples);
    int listed = 0, sample = 0;
    start = begin = 0; same = NEVER; flat = 0;
    int to = ram + R_INPUT;
    const int end = mul(WORD(H_BLOCKS), BLOCK_TIME);
    for (; start < end; start += BLOCK_TIME, sample += 24, begin += BLOCK) {
        const int now = dac_on ? dac_value : OFF;
        if (same != now) { fill(now, DAC); same = now; }
        while (notes.time < start + BLOCK_TIME) {
            const int number = notes.word >> 8 & 0x1FF, x = notes.word & 255, time = notes.time;
            if (number == 0x1FF) write_psg(time < start ? 0 : time - start, x);
            else if (number == 0x2B) { dac_to(time); dac_on = x >> 7; dac_from(time); }
            else if (counts(number, x) && listed < LIST_MOST) {
                LIST[listed & 15] = (sample + sample_of(time) + 1) << 17 | (notes.word & 0x1FFFF);
                if (!(++listed & 15)) { push((int)LIST, ram + R_WRITES + (listed - 16) * 4, 64); dma_wait(); }
            }
            advance(&notes);
        }
        dac_to(start + BLOCK_TIME);
        for (int i = 0; i < 4; i++) if (SQUARE[i].volume) run(i, begin + BLOCK, 0);
        if (edged || !flat) {
            flat = !edged;
            int s = sum;
            for (int i = 0; i < 24; i++) { s += EDGES_H[i] << 16 | EDGES_L[i]; EDGES_H[i] = 0; EDGES_L[i] = 0; PSG[i] = s >> 6; }
            sum = s;
            // What belongs to the next block's first two samples, both at once
            int32_t *const h = (int32_t *)EDGES_H, *const l = (int32_t *)EDGES_L;
            h[0] = h[12]; l[0] = l[12]; h[12] = l[12] = 0;
            edged = h[0] | l[0];
        }
        push(S_PSG, to, 96);
        to += 96;
        if (++grid == TICK) grid = 0;
        dma_wait();
    }
    for (int i = 0; i < 4; i++) { run(i, begin, 1); SQUARE[i].next -= begin; }
    push((int)LIST, ram + R_WRITES + (listed & ~15) * 4, 64);
    WORD(H_WRITE_N) = listed; WORD(H_LAST) = sample; WORD(H_STEPS) = WORD(H_BLOCKS) * 8; WORD(H_EVENTS) = ram + R_EVENTS;
    note_tail_n = keep(&notes, ram + R_TAIL, TAIL);
    tail_n = keep(&samples, ram + R_DAC_TAIL, TAIL);
    push(KEPT, ram + R_SAMPLES, KEPT_END - KEPT);
    next_part(ram + R_CODE + PART_BYTES);
}
