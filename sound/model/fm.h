// The YM2612's six voices in the arithmetic of the RSP program, bit for bit, with the decoding of the registers.
// S4 runs one sample behind the others, as on the RSP. Written from the chip's published behavior.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace fm {

static inline int clamp16(int64_t x) { return x < -32768 ? -32768 : x > 32767 ? 32767 : int(x); }
static inline int mulf(int a, int b) { return clamp16((int64_t(a) * b * 2 + 0x8000) >> 16); }
static inline int mulf2(int a, int b, int c, int d) { return clamp16((int64_t(a) * b * 2 + 0x8000 + int64_t(c) * d * 2) >> 16); }

// 2 ^ (-x / 64) for an attenuation given in 1/32
static inline int gain(int x) {
    int b = mulf2(32767, 7575, x, -1298);
    b = mulf2(32767, -22662, x, b);
    b = mulf2(32767, 32767, x, b);
    for (int i = 0; i < 4; i++) b = mulf(b, b);
    return b;
}
// The phase is a quarter turn behind, so this is a cosine. The chip's loudest value is 8168 of 8192, so all are 0.3 % lower.
static inline int sine(uint16_t phase, int volume) {
    const int x = int16_t(phase), b = std::min(std::abs(x), 32767), a = clamp16(32767 - 2 * b), s = mulf(a, a);
    const int c = mulf2(s, mulf2(32767, -10510, s, 1188), 32767, 25663);
    return mulf(mulf(a, volume), c);
}

// The same as the chip does it, with its tables: a sine as a logarithm of 256 steps an octave, and back. For tests only: it
// tells differences in the arithmetic from faults in all the rest.
struct Tables {
    int log[256], power[256];
    Tables() {
        for (int i = 0; i < 256; i++) log[i] = int(std::lround(-std::log2(std::sin((2 * i + 1) * M_PI / 1024)) * 256)), power[i] = int(std::lround((std::exp2((255 - i) / 256.0) - 1) * 1024));
    }
    int sine(uint16_t phase, int attenuation) const {
        const int p = uint16_t(phase + 0x4000) >> 6, i = p & 256 ? ~p & 255 : p & 255, t = log[i] + (attenuation << 2);
        const int x = ((power[t & 255] | 0x400) << 2) >> (t >> 8);
        return (p & 512 ? -x : x) * 2;
    }
};

enum { ATTACK, DECAY, SUSTAIN, RELEASE };
struct Operator {
    uint32_t step = 0, phase = 0xC0000;     // 20 bits
    int env = 1023, state = RELEASE, last = 0, volume = 0, volume_before = 0, loss[2] = {1023, 1023};
    int rate[4] = {}, sl = 0, tl = 0;
    bool on = false, turned = false;        // turned: the key changed right before a step, which still goes the old way
    void key() {
        state = on ? ATTACK : RELEASE; turned = false;
        if (on && rate[ATTACK] >= 62) env = 0;
        if (on && env == 0) state = sl ? DECAY : SUSTAIN;
    }
};
struct Voice {
    Operator op[4];
    int y1[2] = {}, y2[2] = {}, y3[1] = {};  // [0] is the newest
    int algorithm = 0, feedback = 0;
    bool left = false, right = false;
};

static const uint8_t into2[8] = {1, 0, 0, 1, 1, 1, 1, 0}, into3[8] = {2, 3, 2, 0, 0, 1, 0, 0}, into4[8] = {4, 4, 5, 6, 4, 1, 0, 0}, heard[8] = {0, 0, 0, 0, 2, 6, 6, 7};
static const uint8_t row_of[4] = {0, 2, 1, 3};       // the registers have the operators in the order S1 S3 S2 S4

static inline int increment(int rate, int count) {
    static const uint8_t slow[4][8] = {{0,1,0,1,0,1,0,1}, {0,1,0,1,1,1,0,1}, {0,1,1,1,0,1,1,1}, {0,1,1,1,1,1,1,1}};
    static const uint8_t fast[4][8] = {{1,1,1,1,1,1,1,1}, {2,1,1,1,2,1,1,1}, {2,1,2,1,2,1,2,1}, {2,2,2,1,2,2,2,1}};
    const int shift = rate < 44 ? 11 - (rate >> 2) : 0;
    if (rate < 2 || count & ((1 << shift) - 1)) return 0;
    const int at = count >> shift & 7;
    return rate < 48 ? slow[rate & 3][at] : rate < 60 ? fast[rate & 3][at] << ((rate >> 2) - 12) : 8;
}

struct Chip {
    Voice v[6];
    int count = 0;
    const Tables* tables = nullptr;         // not null: with the chip's own arithmetic
    int nudge = 0;                          // for tests: all volumes lower by so many 32nds of a step, 0.03 % each
    uint8_t reg[512] = {}, high[2] = {}, high3[2] = {};
    bool dac_on = false, due = false;       // due: the next sample begins with a step
    int dac = 0;
    static constexpr int late[4] = {0, 0, 0, 1};    // samples the rows S1 to S4 run behind

    static int next(int count) { return count == 4095 ? 1 : count + 1; }
    void advance(Operator& o, int count) {
        const int inc = increment(o.rate[o.state], count);
        o.env = std::clamp(o.state == ATTACK ? o.env + (~o.env * inc >> 4) : o.env + inc, 0, 1023);
        if (o.state == ATTACK && o.env == 0) o.state = o.sl ? DECAY : SUSTAIN; else if (o.state == DECAY && o.env >= o.sl) o.state = SUSTAIN;
    }
    // One step of the envelopes, for three samples
    void step() {
        count = next(count);
        if (!tables) for (auto& x : v) for (auto& o : x.op) {
            // S1 is one sample ahead of the others with its steps, so its next one is made already here and heard from sample 2 on.
            // Until then it has its old envelope, but a new key or total level counts at once.
            const bool first = &o == x.op;
            if (first && o.turned) o.key();
            const int old = o.env;
            advance(o, first ? next(count) : count);
            if (o.turned) o.key();
            auto level = [&](int env) { return gain(std::min(32767, env * 32 + o.tl * 32 + nudge)); };
            o.volume_before = first ? level(old) : o.volume;
            o.volume = level(o.env);
        }
    }
    // Sample n (0 to 2) of a step. out: the voices as the converter gives them, one sample late
    void sample(int n, int out[6]) {
        for (int i = 0; i < 6; i++) {
            Voice& x = v[i];
            int y[4];
            if (tables) for (int row = 0; row < 4; row++) {
                Operator& o = x.op[row];
                // S1 has its turn one sample before the others. A key is seen by the next sample, the decay after it by the one after that.
                if (n == (row ? 0 : 2)) advance(o, row ? count : next(count));
                else if (o.state == ATTACK && o.env == 0) o.state = o.sl ? DECAY : SUSTAIN;
                else if (o.state == DECAY && o.env >= o.sl) o.state = SUSTAIN;
                if (o.turned) { o.key(); if (o.on) o.state = ATTACK; }
                o.loss[1] = o.loss[0];
                o.loss[0] = std::min(1023, o.env + o.tl);
            }
            // The phase counts in 1024ths of a turn, 64 here
            auto phase = [&](int row) { Operator& o = x.op[row]; o.phase = (o.phase + o.step) & 0xFFFFF; return int(o.phase >> 4) & (tables ? ~63 : ~0); };
            auto wave = [&](int p, int row) {
                static const int turn[4] = {2, 0, 0, 1};        // the first sample with the new volume
                const Operator& o = x.op[row];
                return tables ? tables->sine(p, o.loss[late[row]]) : sine((p & ~63) | 32, n < turn[row] ? o.volume_before : o.volume);
            };
            // y1[k] and so on: what the operator gave k + 1 samples ago. S4 runs one sample behind and gets S3 from the same sample,
            // S1 and S2 from the one before. S3 gets S1 from two samples before, all others from one.
            const int from4 = into4[x.algorithm], from3 = into3[x.algorithm], ears = heard[x.algorithm];
            int p = phase(3);
            if (from4 & 1) p += x.y1[1] * 16;
            if (from4 & 2) p += x.y2[1] * 16;
            if (from4 & 4) p += x.y3[0] * 16;
            y[3] = wave(p, 3);
            // The converter has nine bits. Each operator is cut to that before the sum, and tiny negative ones count as 0.
            int sum = (y[3] + 1) & ~63;
            if (ears & 1) sum += (x.y1[1] + 1) & ~63;
            if (ears & 2) sum += (x.y2[0] + 1) & ~63;
            if (ears & 4) sum += (x.y3[0] + 1) & ~63;
            out[i] = clamp16(sum * 2) & ~127;
            p = phase(2);
            if (from3 & 1) p += x.y1[1] * 16;
            if (from3 & 2) p += x.y2[0] * 16;
            y[2] = wave(p, 2);
            p = phase(1);
            if (into2[x.algorithm] & 1) p += x.y1[0] * 16;
            y[1] = wave(p, 1);
            p = phase(0);
            if (x.feedback && tables) p += ((x.y1[0] + x.y1[1]) / 2 >> (10 - x.feedback)) * 64;
            else if (x.feedback) { const int f = x.feedback == 7 ? 0xFFFF : 1 << (x.feedback + 9); p += int((int64_t(x.y1[0]) * f + int64_t(x.y1[1]) * f) >> 16) * 4 & ~63; }
            y[0] = wave(p, 0);
            x.y1[1] = x.y1[0]; x.y2[1] = x.y2[0];
            x.y1[0] = y[0]; x.y2[0] = y[1]; x.y3[0] = y[2];
        }
    }

    // ---- registers ----
    static int key_code(int fnum, int block) {
        const int a = fnum >> 10 & 1, b = fnum >> 9 & 1, c = fnum >> 8 & 1, d = fnum >> 7 & 1;
        return block << 2 | a << 1 | (a ? b | c | d : b & c & d);
    }
    void tune(int i) {
        static const uint8_t detune[32][4] = {{0,0,1,2}, {0,0,1,2}, {0,0,1,2}, {0,0,1,2}, {0,1,2,2}, {0,1,2,3}, {0,1,2,3}, {0,1,2,3}, {0,1,2,4}, {0,1,3,4}, {0,1,3,4}, {0,1,3,5},
            {0,2,4,5}, {0,2,4,6}, {0,2,4,6}, {0,2,5,7}, {0,2,5,8}, {0,3,6,8}, {0,3,6,9}, {0,3,7,10}, {0,4,8,11}, {0,4,8,12}, {0,4,9,13}, {0,5,10,14},
            {0,5,11,16}, {0,6,12,17}, {0,6,13,19}, {0,7,14,20}, {0,8,16,22}, {0,8,16,22}, {0,8,16,22}, {0,8,16,22}};
        const int bank = i / 3 * 256, c = i % 3;
        for (int slot = 0; slot < 4; slot++) {
            const int row = row_of[slot], at = bank + c + slot * 4;
            Operator& o = v[i].op[row];
            int lo = reg[bank + 0xA0 + c], hi = reg[bank + 0xA4 + c];
            if (i == 2 && reg[0x27] & 0xC0 && row < 3) {        // voice 3 with a pitch for each operator

                const int k = row == 0 ? 1 : row == 1 ? 2 : 0;
                lo = reg[0xA8 + k]; hi = reg[0xAC + k];
            }
            const int fnum = lo | (hi & 7) << 8, block = hi >> 3 & 7, key = key_code(fnum, block);
            const int dt = reg[at + 0x30] >> 4 & 7, mul = reg[at + 0x30] & 15;
            uint32_t s = uint32_t(fnum << block) >> 1;
            s = (dt & 4 ? s - detune[key][dt & 3] : s + detune[key][dt & 3]) & 0x1FFFF;
            s = (mul ? s * mul : s >> 1) & 0xFFFFF;
            // A row that runs behind is so many samples short of its next one
            o.phase = (o.phase + late[row] * (o.step - s)) & 0xFFFFF;
            o.step = s;
            const int scale = key >> (3 - (reg[at + 0x50] >> 6));
            auto rate = [&](int r) { return r ? std::min(63, 2 * r + scale) : 0; };
            o.rate[ATTACK] = rate(reg[at + 0x50] & 31); o.rate[DECAY] = rate(reg[at + 0x60] & 31); o.rate[SUSTAIN] = rate(reg[at + 0x70] & 31);
            o.rate[RELEASE] = rate((reg[at + 0x80] & 15) * 2 + 1);
        }
    }
    void write(int r, int x) {
        const int bank = r >> 8, c = r & 3, i = bank * 3 + c;
        if (r < 0x100) switch (r) {
        case 0x27: reg[r] = x; tune(2); return;
        case 0x28: {
            if ((x & 3) == 3) return;
            Voice& w = v[(x & 3) + (x & 4 ? 3 : 0)];
            static const uint8_t bit[4] = {4, 5, 6, 7};         // S1 S2 S3 S4
            for (int row = 0; row < 4; row++) {
                Operator& o = w.op[row];
                const bool on = x >> bit[row] & 1;
                if (on == o.on) continue;
                if (on) o.phase = (0xC0000 - (late[row] + 1) * o.step) & 0xFFFFF;
                o.on = on;
                if (due || tables) o.turned = true; else o.key();
            }
            return;
        }
        case 0x2A: dac = x; return;
        case 0x2B: dac_on = x >> 7; return;
        }
        if ((r & 0xFF) < 0x30 || c == 3) return;
        if ((r & 0xFC) == 0xA4) { high[bank] = x; return; }     // counts with the next write of the low part
        if ((r & 0xFC) == 0xAC) { high3[0] = x; return; }
        reg[r] = x;
        const int row = row_of[r >> 2 & 3];
        switch (r & 0xF0) {
        case 0x30: case 0x50: case 0x60: case 0x70: tune(i); break;
        case 0x40: v[i].op[row].tl = (x & 127) << 3; break;
        case 0x80: v[i].op[row].sl = (x >> 4) == 15 ? 31 << 5 : (x >> 4) << 5; tune(i); break;
        case 0xA0:
            if ((r & 0xFC) == 0xA0) reg[r + 4] = high[bank], tune(i);
            else if ((r & 0xFC) == 0xA8 && !bank) reg[r + 4] = high3[0], tune(2);
            break;
        case 0xB0:
            if ((r & 0xFC) == 0xB0) v[i].algorithm = x & 7, v[i].feedback = x >> 3 & 7;
            else if ((r & 0xFC) == 0xB4) v[i].left = x >> 7, v[i].right = x >> 6 & 1;
            break;
        }
    }
};

}
