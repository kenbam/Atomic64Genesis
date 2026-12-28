// Second part of the job: turns the frame's register writes into events for the voices, two lists for each block of 24 samples,
// and runs the slow oscillator for vibrato and tremolo.
// Written from the YM2612's published behavior and comparisons with it. See ../README.md.
#include "tables.h"

// An operator's number n is row * 8 + voice, rows S1 to S4.
// Kept between jobs
#define KEPT      0x280
#define REG       AT(uint8_t, 0x280)    // the registers. At A7 and 1A7 the high part of a pitch that waits for the low one, at AF that of voice 3's others
#define STEP_H    AT(uint16_t, D_STEP_H)        // [voice * 8 + row]: of the phase. Bits above 20 don't count, nor in the phase
#define STEP_L    AT(uint16_t, D_STEP_L)
#define PHASE_H   AT(uint16_t, D_PHASE_H)       // before the step at sample SINCE, a quarter turn behind
#define PHASE_L   AT(uint16_t, D_PHASE_L)
#define SINCE     AT(int16_t, D_SINCE)
#define RATE      AT(uint32_t, 0x660)   // attack, decay, sustain and release, a byte each
#define LEVEL     AT(uint16_t, 0x6E0)
#define KEY       AT(uint8_t, 0x720)    // key code, for the rates
#define ON        AT(uint8_t, 0x740)
#define slow      WORD(0x760)           // step of the oscillator, 0 to 127
#define slow_on   WORD(0x764)
#define slow_next WORD(0x768)           // sample of its next one
#define LISTS     AT(int32_t, 0x770)    // env, behind and voices between jobs
#define DEPENDS   AT(uint8_t, 0x780)    // [voice]: what the slow oscillator changes, LEVELS and PITCHES
#define USED      AT(uint8_t, 0x788)    // [block]: its lists in main memory are not empty
#define BEHIND    0x940                 // events of the envelopes that come behind the step
// The constants of this part and the next lie between and are loaded with it
#define LIST      0xC40                 // the block's lists. At the end what already belongs to the next job.
#define LIST_END  (LIST + EV_MOST)
#define KEPT_END  LIST_END

// Only for this job
#define WRITES    AT(uint32_t, 0x850)
#define steps     WORD(H_STEPS)
#define last      WORD(H_LAST)
#define events    WORD(H_EVENTS)        // the block's lists in main memory
#define now       WORD(0x890)           // the first sample of `step`
#define sliding   WORD(0x894)           // the pitch changes by vibrato, which may begin at `now`
register int step __asm__("gp");        // step of three samples in the job, at which the voices hear of a write
register int when __asm__("s7");        // sample from which it counts
register int third __asm__("$30");       // (when + 1) % 3
register int env __asm__("k0");         // the next free places in the lists
register int voices __asm__("k1");
register int behind __asm__("s6");

enum { LEVELS = 1, PITCHES = 2 };

int retune(int at, int work, int heard);// both in part.S. Reads `when`, too
void next_job(int samples);

// ---- events ----
static LINE void voice(int where, int value) {
    uint16_t *e = AT(uint16_t, voices -= 4);
    e[0] = (step & 7) << 12 | where; e[1] = value;
}
static LINE void envelope(int late, int where, int value) {
    uint16_t *e = AT(uint16_t, env);
    where |= (step & 7) << 12;
    if (late) { e = AT(uint16_t, behind); behind += 4; where |= 0x8000; } else env += 4;
    e[0] = where; e[1] = value;
}
static LINE void end_step(void) {
    uint32_t *to = AT(uint32_t, env);
    for (int from = BEHIND; from != behind; from += 4) *to++ = WORD(from);
    env = (int)to; behind = BEHIND;
}
static LINE void end_block(void) {
    end_step();
    const int now_used = env - LIST + LIST_END - voices, k = step >> 3;
    if (now_used | USED[k]) {
        USED[k] = now_used != 0;
        WORD(env) = 0; WORD(voices - 4) = 0;
        push(LIST, events, env + 4 - LIST);
        const int low = (voices - 4) & ~7;
        push(low, events + low - LIST, LIST_END - low);
        env = LIST; voices = LIST_END;
        dma_wait();
    }
    events += EV_MOST;
    step = (step | 7) + 1;
}
// Goes to the step nearest to sample `at`, which may be the first of the next job, and makes room for events there. 0: there is none.
static LINE int arrive(int at) {
    int to = mul(at + 1, 21846) >> 16;
    when = at; third = at + 1 - 3 * to;
    if (to < step) to = step;
    while ((to ^ step) >> 3) end_block();
    if (env + behind - voices > LIST + BEHIND - LIST_END + EV_MOST - 48 * 4) {      // full: the rest waits for the next block
        if (step == steps) return 0;
        end_block();
        to = step;
    }
    if (to != step) { end_step(); step = to; }
    now = 3 * to;
    return 1;
}

// ---- operators ----
// An operator's registers from 30 on, or those of its voice
static inline uint8_t *regs(int n) { return REG + WHERE[n]; }
// Total level and tremolo. The latter is at its most while the oscillator is off.
static LINE void level(int n) {
    const uint8_t *r = regs(n);
    int x = (r[0x40] & 127) << 3;
    if (r[0x60] & 0x80) x += ((slow < 64 ? ~slow : slow) & 63) * 2 >> (0x0138 >> (regs(n & 7)[0xB4] >> 2 & 12) & 15);
    if (x > 1023) x = 1023;
    if (x != LEVEL[n]) { LEVEL[n] = x; envelope(0, L_TLA + 2 * n, x << 5); }
}
// For S2 to S4 it comes behind the step if that is a sample earlier
static LINE void rate_event(int n, int where, int value) { envelope(third == 2 && n >= 8, where, value); }
// The envelope goes on in its state, with another rate or sustain level
static LINE void keep(int n) { rate_event(n, EV_COMMAND, n | EV_KEEP << 8); }
static LINE void rates(int n) {
    const uint8_t *r = regs(n) + 0x50;
    const int scale = KEY[n] >> (3 - (r[0] >> 6));
    uint32_t all = 0;
    for (int k = 0; k < 4; k++, r += 16) {
        int x = k < 3 ? r[0] & 31 : (r[0] & 15) * 2 + 1;
        if (x) x = 2 * x + scale;
        if (x > 63) x = 63;
        all = all << 8 | x;
    }
    if (all == RATE[n]) return;
    RATE[n] = all;
    rate_event(n, L_RATES + n * 4, all >> 16);
    rate_event(n, L_RATES + n * 4 + 2, all);
    keep(n);
}
#define WORK(row) AT(int16_t, D_WORK + (row) * 2)       // [k * 8]
// Pitches of a voice's operators: new steps, with the phases to match
static LINE void tune(int v) {
    const uint8_t *const own = regs(v), *was = 0;
    int base = 0, key = 0;
    for (int row = 0; row < 4; row++) {
        const int n = row * 8 + v;
        const uint8_t *r = own;
        if (v == 2 && REG[0x27] & 0xC0 && row < 3) r = REG + 8 + (row == 2 ? 0 : row + 1);        // voice 3 with a pitch for each operator
        if (r != was) {
            was = r;
            const int fnum = r[0xA0] | (r[0xA4] & 7) << 8, block = r[0xA4] >> 3 & 7, depth = own[0xB4] & 7;
            key = block << 2 | (0xFFFE4000 >> (fnum >> 7) * 2 & 3);         // 0 up to 6, 1 for 7, 2 for 8, 3 from 9 on
            int d = 0;
            if (depth) {
                int at = slow >> 2;
                if (at & 8) at ^= 7;
                d = mul(fnum >> 4, SWAY[depth * 8 + (at & 7)]) >> 6;
                if (at & 16) d = -d;
            }
            base = ((2 * fnum + d) & 0xFFF) << block >> 2;
        }
        const int tuned = regs(n)[0x30];
        int d = DETUNE[key * 4 + (tuned >> 4 & 3)], times = tuned & 15;
        if (tuned & 0x40) d = -d;
        uint32_t x = (base + d) << 15;                      // 17 bits
        __asm__("" : "+r"(x));                              // without this gcc keeps a mask in a register
        x >>= 15;
        if (!times) times = 1, x >>= 1;
        int16_t *const w = WORK(row);
        w[0] = x; w[8] = x >> 16; w[16] = times;
        if (key != KEY[n]) { KEY[n] = key; rates(n); }
    }
    int bits = retune(v * 16, D_WORK, now);
    for (int at = 0; bits; at += 2, bits >>= 1) if (bits & 1)
        for (int k = 0; k < (sliding ? 32 : 64); k += 16) voice(L_INH + 2 * v + 8 * at + 4 * k, *AT(uint16_t, D_WORK + 0x30 + at + k));
}
static LINE void change(int v, int what) {
    if (what & LEVELS) for (int n = v; n < 32; n += 8) level(n);
    if (what & PITCHES) tune(v);
}

static inline void keys(int n, int bits) {
    for (; n < 32; n += 8, bits >>= 1) {
        const int on = bits & 1;
        if (on == ON[n]) continue;
        ON[n] = on;
        int event = n | 3 << 8, late = third;
        if (on) {
            event = n;
            if (RATE[n] >> 24 >= 62) event |= EV_LOUD, late = 1;
            const int i = (n & 7) * 8 + (n >> 3), step20 = STEP_H[i] << 16 | STEP_L[i];
            int p = 0xC0000 - step20;
            PHASE_H[i] = p >> 16; PHASE_L[i] = p; SINCE[i] = when;
            p += mul(now - (n >= 24) - when, step20);
            voice(L_PHH + 2 * n, p >> 4); voice(L_PHL + 2 * n, p << 12);
        }
        // S1 has its step one sample before the others. A step that comes with the key or before it is still the old one's.
        // At full volume the first step does nothing if it comes in the sample after the key.
        envelope(n >= 8 && late, EV_COMMAND, event);
    }
}
static inline void connect(int v, int x) {
    const int f = x >> 3;
    int bits = ROUTE[x & 7];
    for (int at = L_R21 + v * 2; at < L_PANL; at += 16, bits >>= 1) {
        int value = at < L_FB ? 16 : 0xFFC0;
        if (!(bits & 1)) value = 0;
        if (at >> 4 == L_FB >> 4) value = !f ? 0 : f == 7 ? 0xFFFF : 0x200 << f;
        voice(at, value);
    }
}
// The slow oscillator is at another step: changes what depends on it
static LINE void moved(int at, int from) {
    const int moves = (from ^ slow) & ~3 ? LEVELS | PITCHES : LEVELS;       // a pitch only every fourth step
    sliding = 1;
    for (int v = 0; v < 6; v++) {
        const int what = DEPENDS[v] & moves;
        if (what && arrive(at)) { when = now; change(v, what); }    // vibrato begins where the voices take a new step anyway
    }
    sliding = 0;
}
static LINE void run_slow(int to) {
    while (slow_on && slow_next <= to && slow_next < last - 1) {
        const uint8_t *speed = SLOW + (REG[0x22] & 7) * 2;
        const int from = slow, at = slow_next;
        slow = (from + speed[1]) & 127; slow_next = at + speed[0];
        moved(at, from);
    }
}

// samples.c passes on only registers that do something here
static inline void apply(int number, int x) {
    uint8_t *r = REG + number;
    const int old = *r, bank = number & 0x100;
    number &= 0xFF;
    if (number < 0x30) {
        if (number == 0x28) { keys((x & 3) + (x & 4 ? 3 : 0), x >> 4); return; }
        *r = x;
        if (number == 0x22) {
            const int from = slow;
            slow_on = x & 8;
            if (!slow_on) slow = 0; else if (!(old & 8)) slow_next = when + SLOW[(x & 7) * 2];
            moved(when, from);
        }
        else if ((old ^ x) & 0xC0) tune(2);
        return;
    }
    int n = number & 3;
    if (bank) n += 3;
    const int group = number & 0xFC;
    if ((number & 0xF4) == 0xA4) { *AT(uint8_t, (int)r | 3) = x; return; }      // counts with the next write of the low part
    *r = x;
    if ((number & 0xF4) == 0xA0) { r[4] = *AT(uint8_t, (int)r | 7); tune(number & 8 ? 2 : n); return; }
    if (old == x) return;
    if (group == 0xB0) { connect(n, x & 63); return; }
    if (group == 0xB4) {
        voice(L_PANL + n * 2, -(x >> 7) & 5461); voice(L_PANR + n * 2, -(x >> 6 & 1) & 5461);
        change(n, LEVELS | PITCHES);
        DEPENDS[n] = (x & 0x30 ? LEVELS : 0) | (x & 7 ? PITCHES : 0);
        return;
    }
    n += (number & 4) << 2 | (number & 8);
    number >>= 4;
    if (number == 3) { tune(n & 7); return; }
    if (number == 4 || number == 6) level(n);
    if (number == 8 && (old ^ x) >> 4) {
        rate_event(n, L_SL + 2 * n, (x >> 4 == 15 ? 31 : x >> 4) << 5);
        keep(n);
    }
    if (number != 4) rates(n);
}

void part(void) {
    const int ram = WORD(H_RAM);
    pull(0x250, ram + R_DECODE, KEPT_END - 0x250);
    env = LISTS[0]; behind = LISTS[1]; voices = LISTS[2];
    step = sliding = 0;
    for (int i = 0; i < WORD(H_WRITE_N); i++) {
        if (!(i & 15)) pull((int)WRITES, ram + R_WRITES + i * 4, 64);
        const uint32_t e = WRITES[i & 15];
        const int at = (int)(e >> 17) - 1;
        run_slow(at);
        if (arrive(at)) apply(e >> 8 & 0x1FF, e & 255);
    }
    run_slow(last);
    while (step < steps) end_block();
    slow_next -= last;
    next_job(last);
    LISTS[0] = env; LISTS[1] = behind; LISTS[2] = voices;
    push(KEPT, ram + R_DECODE + KEPT - 0x250, KEPT_END - KEPT);
    next_part(ram + R_CODE + 2 * PART_BYTES);
}
