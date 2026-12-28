// Written from the YM2612's published behavior and comparisons with it. See README.md.
#include "decode.h"
#include <string.h>

// S4 works one sample behind the others
#define LATE(row) ((row) == 3)
static const uint8_t row_of[4] = {0, 2, 1, 3};          // the registers have the operators in the order S1 S3 S2 S4

// ---- events ----
static void flush_step(sound_t *s) {
    memcpy(s->envelopes + s->envelope_n, s->behind, s->behind_n * 4);
    s->envelope_n += s->behind_n; s->behind_n = 0;
}
static void flush_block(sound_t *s) {
    uint32_t *to = s->events + s->event_n, *start = to++;
    if (!(s->envelope_n | s->behind_n | s->voice_n)) {              // nothing new
        start[0] = 16; start[1] = start[2] = start[3] = 0;
        *s->size = 16; s->size = start;
        s->event_n += 4; s->step = 0; s->block++;
        return;
    }
    flush_step(s);
    memcpy(to, s->envelopes, s->envelope_n * 4); to += s->envelope_n; *to++ = 0;
    memcpy(to, s->voices, s->voice_n * 4); to += s->voice_n; *to++ = 0;
    if ((to - start) & 1) *to++ = 0;
    *s->size = (to - start) * 4;                    // the list before says how long this one is
    s->size = start; *start = 16;
    s->event_n = to - s->events;
    s->envelope_n = s->voice_n = s->step = 0;
    s->block++;
}
static inline int used(const sound_t *s) { return s->envelope_n + s->behind_n + s->voice_n; }
static inline void voice(sound_t *s, int at, int value) { s->voices[s->voice_n++] = (uint32_t)s->step << 28 | at << 16 | (value & 0xFFFF); }
static inline void envelope(sound_t *s, int behind, int at, int value) {
    const uint32_t e = (uint32_t)s->step << 28 | at << 16 | (value & 0xFFFF);
    if (behind) s->behind[s->behind_n++] = e | 0x80000000; else s->envelopes[s->envelope_n++] = e;
}

// ---- operators ----
static int key_code(int fnum, int block) {
    const int a = fnum >> 10 & 1, b = fnum >> 9 & 1, c = fnum >> 8 & 1, d = fnum >> 7 & 1;
    return block << 2 | a << 1 | (a ? b | c | d : b & c & d);
}
static const uint8_t detune[32][4] = {{0,0,1,2}, {0,0,1,2}, {0,0,1,2}, {0,0,1,2}, {0,1,2,2}, {0,1,2,3}, {0,1,2,3}, {0,1,2,3}, {0,1,2,4}, {0,1,3,4}, {0,1,3,4}, {0,1,3,5},
    {0,2,4,5}, {0,2,4,6}, {0,2,4,6}, {0,2,5,7}, {0,2,5,8}, {0,3,6,8}, {0,3,6,9}, {0,3,7,10}, {0,4,8,11}, {0,4,8,12}, {0,4,9,13}, {0,5,10,14},
    {0,5,11,16}, {0,6,12,17}, {0,6,13,19}, {0,7,14,20}, {0,8,16,22}, {0,8,16,22}, {0,8,16,22}, {0,8,16,22}};

static inline uint32_t phase_at(const sound_operator_t *o, int32_t sample) { return o->phase + (uint32_t)(sample - o->at) * o->step; }
// The phase as the RSP needs it before the sample at `now`
static void send_phase(sound_t *s, int v, int row, int32_t now) {
    const sound_operator_t *o = &s->op[v * 4 + row];
    const uint32_t p = phase_at(o, now - 1 - LATE(row)) & 0xFFFFF;
    const int at = row * 16 + v * 2;
    voice(s, L_PHH + at, p >> 4); voice(s, L_PHL + at, p << 12);
}
static void send_rates(sound_t *s, int v, int row, int behind) {
    const sound_operator_t *o = &s->op[v * 4 + row];
    const int n = row * 8 + v;
    envelope(s, behind, L_RATES + n * 4, o->rate[0] << 8 | o->rate[1]);
    envelope(s, behind, L_RATES + n * 4 + 2, o->rate[2] << 8 | o->rate[3]);
    envelope(s, behind, EV_COMMAND, n | EV_KEEP << 8);
}

// The slow oscillator for vibrato and tremolo has 128 steps. sway: how far a pitch goes in the first of four quarters, for each
// depth, in 1/64 of the pitch's upper seven bits, where the pitch itself counts in halves.
static const uint8_t slow_length[8] = {108, 77, 71, 67, 62, 44, 24, 25}, slow_by[8] = {1, 1, 1, 1, 1, 1, 3, 5};     // the two fast ones go in larger steps
static const uint8_t sway[8][8] = {{0}, {0, 0, 0, 0, 4, 4, 4, 4}, {0, 0, 0, 4, 4, 4, 8, 8}, {0, 0, 4, 4, 8, 8, 12, 12}, {0, 0, 4, 8, 8, 8, 12, 16},
    {0, 0, 8, 12, 16, 16, 20, 24}, {0, 0, 16, 24, 32, 32, 40, 48}, {0, 0, 32, 48, 64, 64, 80, 96}};
static int swayed(const sound_t *s, int fnum, int depth) {
    const int at = s->slow >> 2, d = (fnum >> 4) * sway[depth][at & 8 ? ~at & 7 : at & 7] >> 6;
    return (2 * fnum + (at & 16 ? -d : d)) & 0xFFF;
}
// Total level and tremolo. The latter is at its most while the oscillator is off.
static void level(sound_t *s, int v, int row) {
    static const uint8_t slot[4] = {0, 8, 4, 12}, less[4] = {8, 3, 1, 0};
    const uint8_t *r = s->reg + v / 3 * 256 + v % 3 + slot[row];
    int x = (r[0x40] & 127) << 3;
    if (r[0x60] & 0x80) x += (s->slow < 64 ? 126 - 2 * s->slow : 2 * s->slow - 128) >> less[s->reg[v / 3 * 256 + 0xB4 + v % 3] >> 4 & 3];
    if (x > 1023) x = 1023;
    sound_operator_t *o = &s->op[v * 4 + row];
    if (x != o->tl) { o->tl = x; envelope(s, 0, L_TLA + row * 16 + v * 2, x << 5); }
}

// What a write changes counts from sample `at` on, the RSP hears of it at `now`. behind: for S2 to S4, their step at `now` came before.
// what: RATES or PITCH or both, for the operators whose registers were written. A new key code changes the rates too.
enum { PITCH = 1, RATES = 2 };
static void tune_row(sound_t *s, int v, int slot, int what, int32_t at, int32_t now, int behind) {
    const int c = v % 3, row = row_of[slot], x = c + slot * 4;
    const uint8_t *r = s->reg + (v < 3 ? 0 : 256);
    sound_operator_t *o = &s->op[v * 4 + row];
    if (what & PITCH) {
        int lo = r[0xA0 + c], hi = r[0xA4 + c];
        if (v == 2 && s->reg[0x27] & 0xC0 && row < 3) {             // voice 3 with a pitch for each operator
            const int k = row == 0 ? 1 : row == 1 ? 2 : 0;
            lo = s->reg[0xA8 + k]; hi = s->reg[0xAC + k];
        }
        const int fnum = lo | (hi & 7) << 8, block = hi >> 3 & 7, key = key_code(fnum, block);
        const int dt = r[x + 0x30] >> 4 & 7, mul = r[x + 0x30] & 15, depth = r[0xB4 + c] & 7;
        uint32_t step = (uint32_t)((depth ? swayed(s, fnum, depth) : 2 * fnum) << block) >> 2;
        step = (dt & 4 ? step - detune[key][dt & 3] : step + detune[key][dt & 3]) & 0x1FFFF;
        step = mul ? step * mul : step >> 1;                        // bits above 20 don't count
        if (step != o->step) {
            const int32_t from = s->sliding ? now : at;     // vibrato begins where the voices take a new step anyway
            o->phase = phase_at(o, from - 1) + step; o->at = from; o->step = step;
            voice(s, L_INH + row * 16 + v * 2, step >> 4); voice(s, L_INL + row * 16 + v * 2, step << 12);
            if (!s->sliding) send_phase(s, v, row, now);
        }
        if (key != o->key) { o->key = key; what |= RATES; }
    }
    if (what & RATES) {
        const int scale = o->key >> (3 - (r[x + 0x50] >> 6));
        const int raw[4] = {r[x + 0x50] & 31, r[x + 0x60] & 31, r[x + 0x70] & 31, (r[x + 0x80] & 15) * 2 + 1};
        int changed = 0;
        for (int k = 0; k < 4; k++) {
            int rate = raw[k] ? 2 * raw[k] + scale : 0;
            if (rate > 63) rate = 63;
            changed |= rate ^ o->rate[k]; o->rate[k] = rate;
        }
        if (changed) send_rates(s, v, row, behind && row);
    }
}
static void tune(sound_t *s, int v, int32_t at, int32_t now, int behind) {
    for (int slot = 0; slot < 4; slot++) tune_row(s, v, slot, PITCH, at, now, behind);
}
static void keys(sound_t *s, int v, int bits, int32_t at, int32_t now, int rest) {
    for (int row = 0; row < 4; row++) {
        sound_operator_t *o = &s->op[v * 4 + row];
        const int on = bits >> row & 1;
        if (on == o->on) continue;
        o->on = on;
        const int loud = on && o->rate[0] >= 62;
        if (on) { o->phase = 0xC0000; o->at = at; send_phase(s, v, row, now); }
        // S1 has its step one sample before the others. A step that comes with the key or before it is still the old one's.
        // At full volume the first step does nothing if it comes in the sample after the key.
        const int behind = row && (rest != 2 || loud);
        envelope(s, behind, EV_COMMAND, (row * 8 + v) | (loud ? EV_LOUD : 0) | (on ? 0 : 3 << 8));
    }
}
static void connect(sound_t *s, int v, int x) {
    // S1 S2 S3 in bits 0 to 2: what goes into S2, S3, S4 and what is heard
    static const uint8_t into2[8] = {1, 0, 0, 1, 1, 1, 1, 0}, into3[8] = {2, 3, 2, 0, 0, 1, 0, 0}, into4[8] = {4, 4, 5, 6, 4, 1, 0, 0}, heard[8] = {0, 0, 0, 0, 2, 6, 6, 7};
    const int a = x & 7, f = x >> 3 & 7;
    voice(s, L_R21 + v * 2, into2[a] & 1 ? 16 : 0);
    voice(s, L_R31 + v * 2, into3[a] & 1 ? 16 : 0);
    voice(s, L_R32 + v * 2, into3[a] & 2 ? 16 : 0);
    for (int k = 0; k < 3; k++) {
        voice(s, L_R41 + k * 16 + v * 2, into4[a] >> k & 1 ? 16 : 0);
        voice(s, L_C1 + k * 16 + v * 2, heard[a] >> k & 1 ? 0xFFC0 : 0);
    }
    voice(s, L_FB + v * 2, f == 0 ? 0 : f == 7 ? 0xFFFF : 1 << (f + 9));
}

// The step of the program nearest to sample `at`, or -1 if that is in the next job. Makes room for events there.
static int32_t arrive(sound_t *s, int32_t at) {
    int32_t now = (at + 1) / 3 * 3;
    const int32_t first = s->block * SOUND_BLOCK + s->step * 3;
    if (now < first) now = first;
    if (now >= s->blocks * SOUND_BLOCK) return -1;
    while (now >= (s->block + 1) * SOUND_BLOCK) flush_block(s);
    if (used(s) > EV_MOST / 4 - 48) {               // full: the rest waits for the next block
        flush_block(s);
        if (s->block == s->blocks) return -1;
        now = s->block * SOUND_BLOCK;
    }
    const int step = (now - s->block * SOUND_BLOCK) / 3;
    if (step != s->step) { flush_step(s); s->step = step; }
    return now;
}
// What finds no room in this job comes first in the next one, with the slow oscillator as it is now
static void keep_back(sound_t *s, int32_t at, uint32_t what) {
    if (s->later_n == SOUND_LATER) { s->lost++; return; }
    s->later[s->later_n][0] = (at + 48) * SOUND_CLOCKS;
    s->later[s->later_n++][1] = 0x80000000 | s->slow << 24 | what;
}
// The slow oscillator is at another step: changes what depends on it. from: the step before
static void moved_from(sound_t *s, int v, int32_t at, int from, int kept) {
    if (s->later_n && !kept) { keep_back(s, at, 1 << 23 | from << 8 | v); return; }
    s->sliding = 1;
    for (; v < 6; v++) {
        const uint8_t *r = s->reg + v / 3 * 256 + v % 3;
        const int trembles = r[0xB4] & 0x30 && (r[0x60] | r[0x64] | r[0x68] | r[0x6C]) & 0x80, sways = r[0xB4] & 7 && (from ^ s->slow) & ~3;
        if (!trembles && !sways) continue;
        if (kept && used(s) > EV_MOST / 4 - 48) break;          // the RSP leaves out what doesn't fit here, the next step brings it
        const int32_t now = arrive(s, at);
        if (now < 0) { keep_back(s, at, 1 << 23 | from << 8 | v); break; }
        if (trembles) for (int row = 0; row < 4; row++) level(s, v, row);
        if (sways) tune(s, v, at, now, (at + 48) % 3 == 1);
    }
    s->sliding = 0;
}
static void moved(sound_t *s, int32_t at, int from) { moved_from(s, 0, at, from, 0); }
// Lets the slow oscillator run up to sample `to`
static void run_slow(sound_t *s, int32_t to) {
    const int length = slow_length[s->reg[0x22] & 7], by = slow_by[s->reg[0x22] & 7];
    while (s->reg[0x22] & 8 && s->slow_next <= to && (s->slow_next + 1) / 3 * 3 < s->blocks * SOUND_BLOCK) {
        const int from = s->slow, at = s->slow_next;
        s->slow = (from + by) & 127; s->slow_next += length;
        moved(s, at, from);
    }
}

static void apply(sound_t *s, int r, int x, int32_t at, int32_t now) {
    const int bank = r >> 8, c = r & 3, v = bank * 3 + c, rest = (at + 48) % 3, behind = rest == 1;
    if (r < 0x100) switch (r) {
    case 0x22: {
        const int from = s->slow, was = s->reg[r];
        s->reg[r] = x;
        if (!(x & 8)) s->slow = 0; else if (!(was & 8)) s->slow_next = at + slow_length[x & 7];
        if (s->slow != from) moved(s, at, from);
        return;
    }
    case 0x27: if ((s->reg[r] ^ x) & 0xC0) { s->reg[r] = x; tune(s, 2, at, now, behind); } return;
    case 0x28:
        if ((x & 3) != 3) keys(s, (x & 3) + (x & 4 ? 3 : 0), x >> 4, at, now, rest);
        return;
    }
    if ((r & 0xFF) < 0x30 || c == 3) return;
    if ((r & 0xFC) == 0xA4) { s->high[bank] = x; return; }         // counts with the next write of the low part
    if ((r & 0xFC) == 0xAC) { s->high3 = x; return; }
    const int same = s->reg[r] == x;
    s->reg[r] = x;
    if ((r & 0xFC) == 0xA0) { s->reg[r + 4] = s->high[bank]; tune(s, v, at, now, behind); return; }
    if ((r & 0xFC) == 0xA8) { if (!bank) { s->reg[r + 4] = s->high3; tune(s, 2, at, now, behind); } return; }
    if (same) return;
    const int slot = r >> 2 & 3, row = row_of[slot];
    sound_operator_t *o = &s->op[v * 4 + row];
    switch (r & 0xF0) {
    case 0x30: tune(s, v, at, now, behind); break;                      // all four: another may still wait for a step that was left out
    case 0x60: level(s, v, row); tune_row(s, v, slot, RATES, at, now, behind); break;
    case 0x50: case 0x70: tune_row(s, v, slot, RATES, at, now, behind); break;
    case 0x40: level(s, v, row); break;
    case 0x80: {
        const int sl = (x >> 4) == 15 ? 31 << 5 : (x >> 4) << 5;
        if (sl != o->sl) { o->sl = sl; envelope(s, behind && row, L_SL + row * 16 + v * 2, sl); envelope(s, behind && row, EV_COMMAND, (row * 8 + v) | EV_KEEP << 8); }
        tune_row(s, v, slot, RATES, at, now, behind);
        break;
    }
    case 0xB0:
        if ((r & 0xFC) == 0xB0) connect(s, v, x);
        else if ((r & 0xFC) == 0xB4) {
            voice(s, L_PANL + v * 2, x & 0x80 ? 5461 : 0); voice(s, L_PANR + v * 2, x & 0x40 ? 5461 : 0);
            for (int k = 0; k < 4; k++) level(s, v, k);
            tune(s, v, at, now, behind);
        }
        break;
    }
}

// ---- jobs ----
void sound_reset(sound_t *s, int start, int count) {
    memset(s, 0, sizeof *s);
    s->base = -start * SOUND_CLOCKS;
    s->count = count;
    #define HALF(at, x) (s->state[at] = (x) >> 8, s->state[(at) + 1] = (uint8_t)(x))
    for (int row = 0; row < 4; row++) for (int i = 0; i < 8; i++) {
        const int n = row * 16 + i * 2;
        HALF(L_END + n, 0x7FFF); HALF(L_DIR + n, 1); HALF(L_DD + n, 1); HALF(L_MUL + n, 0x4000 >> 11); HALF(L_KK + n, 1);
        if (i < 6) { HALF(L_ENV + n, 1023); s->state[L_STATE + row * 8 + i] = 3; }
    }
    sound_psg_reset(s);
    HALF(L_PANL + 12, 0x7FFF); HALF(L_PANR + 12, 0x7FFF);
    #undef HALF
    for (int v = 0; v < 6; v++) for (int k = 0; k < 4; k++) s->op[v * 4 + k].phase = 0xC0000;
}

static void dac(sound_t *s, int32_t at) {               // the sample channel stays as it is up to here
    const int x = s->dac_on ? s->dac_value : SOUND_OFF;
    for (int n = s->dac_n; n < at; n++) s->dac[n] = x;
    if (at > s->dac_n) s->dac_n = at;
}

void sound_write(sound_t *s, uint32_t time, int reg, int value) {
    if (reg == 0x1FF) { sound_psg(s, time, value); return; }
    const int32_t clocks = s->base + (int32_t)time, at = (clocks + 48 * SOUND_CLOCKS) / SOUND_CLOCKS - 48;    // below 0 for one left from the last job
    if (reg == 0x2A) { if (s->dac_on) dac(s, at); s->dac_value = (value - 128) * 256; return; }
    if (reg == 0x2B) { dac(s, at); s->dac_on = value >> 7; return; }
    run_slow(s, at);
    const int32_t now = arrive(s, at);
    if (now < 0 && at >= s->blocks * SOUND_BLOCK) {
        if (s->later_n < SOUND_LATER) { s->later[s->later_n][0] = clocks; s->later[s->later_n++][1] = reg << 8 | value; } else s->lost++;
        return;
    }
    if (now < 0 && reg != 0x22) { keep_back(s, at, reg << 8 | value); return; }
    apply(s, reg, value, at, now);
}

void sound_begin(sound_t *s, uint32_t clocks) {
    const int n = s->later_n, blocks = s->blocks;
    s->count = blocks ? (s->count - 1 + blocks * 8) % 4095 + 1 : s->count;
    s->base -= blocks * SOUND_BLOCK * SOUND_CLOCKS;
    if (blocks) { s->dac_n -= blocks * SOUND_BLOCK; memmove(s->dac, s->dac + blocks * SOUND_BLOCK, s->dac_n * 2); }
    for (int i = 0; i < 24; i++) s->op[i].at -= blocks * SOUND_BLOCK;
    s->slow_next -= blocks * SOUND_BLOCK;
    s->event_n = s->block = s->step = s->later_n = 0;
    s->size = &s->first;
    s->blocks = (s->base + clocks) / (SOUND_BLOCK * SOUND_CLOCKS);
    const uint32_t shift = blocks * SOUND_BLOCK * SOUND_CLOCKS;
    for (int i = 0; i < n; i++) {
        const uint32_t x = s->later[i][1];
        if (x >> 31) {
            const int slow = s->slow, at = (int)(s->later[i][0] / SOUND_CLOCKS) - 48 - blocks * SOUND_BLOCK;
            s->slow = x >> 24 & 127;
            if (x >> 23 & 1) moved_from(s, x & 7, at, x >> 8 & 127, 1);
            else {
                const int32_t now = arrive(s, at);
                if (now < 0) s->lost++; else apply(s, x >> 8 & 511, x & 255, at, now);      // lost only without fit.c
            }
            s->slow = slow;
        } else sound_write(s, s->later[i][0] - shift - s->base, x >> 8, x & 255);
    }
}
void sound_end(sound_t *s, uint32_t clocks) {
    const int n = s->blocks * SOUND_BLOCK;
    run_slow(s, n);
    while (s->block < s->blocks) flush_block(s);
    dac(s, n);
    sound_psg_end(s);
    s->base += clocks;
}
