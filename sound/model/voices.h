// rsp/fm.S on the PC: the same jobs, the same data memory, the same samples bit for bit.
#pragma once
#include "../layout.h"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>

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
// Its phase has 1024 steps, each with the value of its middle.
static inline int sine(int phase, int volume) {
    const int x = int16_t((phase & ~63) | 32), a = clamp16(32767 - 2 * std::abs(x)), s = mulf(a, a);
    const int c = mulf2(s, mulf2(32767, -10510, s, 1188), 32767, 25663);
    return mulf(mulf(a, volume), c);
}

struct Voices {
    uint8_t m[4096];                        // as the data memory of the RSP
    int gains[9][4][8];                     // [0] is the last step of the block before
    int first[9][8];                        // S1's volume in the first two samples of a step. An event may change it
    int voice[6][24];                       // the block's voices as the converter gives them
    const uint32_t* event;
    std::function<void(const int*)> tap;    // for tests: gets the six voices of every sample

    int half(int at) const { return int16_t(m[at] << 8 | m[at + 1]); }
    int word(int at) const { return m[at] << 8 | m[at + 1]; }
    void put(int at, int x) { m[at] = x >> 8; m[at + 1] = x; }

    // An operator comes into a state: attack, decay, sustain, release
    void enter(int n, int state) {
        const int at = n * 2;
        if (state == 1 && !half(L_SL + at)) state = 2;          // nothing to decay
        m[L_STATE + n] = state;
        put(L_AA + at, state ? 0 : 0x1000); put(L_DD + at, state != 0); put(L_DIR + at, state ? 1 : -1);
        put(L_END + at, state == 0 ? 0 : state == 1 ? half(L_SL + at) : 0x7FFF);
        const int rate = m[L_RATES + n * 4 + state], group = rate >> 2, low = rate & 3;
        static const int pattern[2][4][3] = {{{1, 1, 1}, {7, 13107, 0x8001}, {3, 1, 3}, {7, 1, 7}}, {{0, 1, 1}, {3, 1, 3}, {1, 1, 1}, {3, 13107, 0x8000}}};
        put(L_MUL + at, 0x4000 >> std::max(0, 11 - group));
        const int* p = pattern[group >= 12][low];
        put(L_NN + at, p[0]); put(L_KK + at, p[1]); put(L_MM + at, p[2]);
        const int one = group < 12 ? 1 : 1 << (group - 12);
        put(L_I0 + at, group < 12 ? 0 : low && group < 15 ? one * 2 : one); put(L_I1 + at, rate < 2 ? 0 : one);
    }
    bool events(int when) {
        bool any = false;
        for (; *event && int(*event >> 28) == when; event++) {
            any = true;
            const int at = *event >> 16 & 0xFFF, x = *event & 0xFFFF;
            if (!(at & 1)) { put(at, x); continue; }
            const int n = x & 31;
            int state = x >> 8;
            if (x & EV_LOUD) put(L_ENV + n * 2, 0);
            if (state == EV_KEEP) state = m[L_STATE + n];
            else if (!state && !half(L_ENV + n * 2)) state = 1;
            enter(n, state);
        }
        return any;
    }
    void regain(int row, int* to) { for (int i = 0; i < 8; i++) { const int at = row * 16 + i * 2; to[i] = gain(clamp16(half(L_ENV + at) * 32 + half(L_TLA + at))); } }

    void envelopes(int step, int count) {
        if (events(step)) regain(0, first[step]);
        bool ends[32] = {};
        for (int row = 0; row < 4; row++) for (int i = 0; i < 8; i++) {
            const int at = row * 16 + i * 2;
            const uint32_t x = uint32_t((row ? count : count == 4095 ? 1 : count + 1) * 4) * half(L_MUL + at);
            const int hit = ((x >> 16 & half(L_NN + at)) * word(L_KK + at)) & word(L_MM + at);
            const int inc = x & 0xFFFF ? 0 : half((hit ? L_I1 : L_I0) + at), env = half(L_ENV + at);
            const int now = std::min(1023, clamp16(env + ((~env * (inc * half(L_AA + at))) >> 16) + inc * half(L_DD + at)));
            put(L_ENV + at, now);
            ends[row * 8 + i] = clamp16(now * half(L_DIR + at)) >= half(L_END + at);
        }
        for (int row = 0; row < 4; row++) regain(row, gains[step + 1][row]);
        std::copy(gains[step + 1][0], gains[step + 1][0] + 8, first[step + 1]);
        for (int n = 0; n < 32; n++) if (ends[n]) enter(n, m[L_STATE + n] + 1);
        if (events(step + 8)) for (int row = 1; row < 4; row++) regain(row, gains[step + 1][row]);
    }
    int advance(int row, int i) {
        const int at = row * 16 + i * 2;
        const uint32_t p = uint32_t(word(L_PHH + at) << 16 | word(L_PHL + at)) + uint32_t(word(L_INH + at) << 16 | word(L_INL + at));
        put(L_PHH + at, p >> 16); put(L_PHL + at, p);
        return p >> 16;
    }
    // y1a, y2a: S1 and S2 of the sample before, y1b, y2b: of the one before that. y3: S3 of the sample before.
    void sample(int step, int n, int i) {
        const int turn = (step * 3 + n) % 3, l = i * 2;
        const int y1new = L_YS + turn * 16 + l, y1a = L_YS + (turn + 2) % 3 * 16 + l, y1b = L_YS + (turn + 1) % 3 * 16 + l;
        const int y2new = y1new + 48, y2a = y1a + 48, y2b = y1b + 48, y3 = L_YS + 96 + l;
        auto wave = [&](int phase, int row, bool now) { return sine(phase, now ? gains[step + 1][row][i] : row ? gains[step][row][i] : first[step][i]); };     // now: with the volume of this step
        auto cut = [](int y) { return (y + 1) & ~63; };        // the converter has nine bits
        const int s4 = wave(advance(3, i) + half(y1b) * half(L_R41 + l) + half(y2b) * half(L_R42 + l) + half(y3) * half(L_R43 + l), 3, n > 0);
        int sum = cut(s4) + (cut(half(y3)) & half(L_C3 + l)) + (cut(half(y2a)) & half(L_C2 + l)) + (cut(half(y1b)) & half(L_C1 + l));
        voice[i][step * 3 + n] = clamp16(sum * 2) & ~127;
        const int f = word(L_FB + l), back = int((int64_t(half(y1a)) * f + int64_t(half(y1b)) * f) >> 16) * 4 & ~63;
        const int s3 = wave(advance(2, i) + half(y1b) * half(L_R31 + l) + half(y2a) * half(L_R32 + l), 2, true);
        const int s2 = wave(advance(1, i) + half(y1a) * half(L_R21 + l), 1, true);
        const int s1 = wave(advance(0, i) + back, 0, n == 2);
        put(y1new, s1); put(y2new, s2); put(y3, s3);
    }
    // psg, dac: a value for each sample of the job, dac 1: voice 6 sounds. out: left and right.
    void job(const uint32_t* events_, int blocks, int count, const int16_t* psg, const int16_t* dac, int16_t* out) {
        event = events_;
        for (int i = 0; i < 8; i++) gains[0][3][i] = half(L_GAIN4 + i * 2), first[0][i] = half(L_GAIN1 + i * 2);
        for (; blocks--; psg += 24, dac += 24) {
            const uint32_t* const list = event;
            event++;
            for (int k = 0; k < 8; k++) { count = count == 4095 ? 1 : count + 1; envelopes(k, count); }
            event++;
            for (int k = 0; k < 8; k++) { events(k); for (int n = 0; n < 3; n++) for (int i = 0; i < 6; i++) sample(k, n, i); }
            event++;
            if ((event - list) & 1) event++;
            if (tap) for (int n = 0; n < 24; n++) { int y[6]; for (int i = 0; i < 6; i++) y[i] = i == 5 && dac[n] != 1 ? dac[n] : voice[i][n]; tap(y); }
            for (int n = 0; n < 24; n++) for (int side : {L_PANL, L_PANR}) {
                int64_t a = 0x8000 + int64_t(psg[n]) * half(side + 12) * 2;
                for (int i = 0; i < 6; i++) a += int64_t(i == 5 && dac[n] != 1 ? dac[n] : voice[i][n]) * half(side + i * 2) * 2;
                *out++ = clamp16(a >> 16);
            }
            std::copy(gains[8][3], gains[8][3] + 8, gains[0][3]); std::copy(first[8], first[8] + 8, first[0]);
        }
        for (int i = 0; i < 8; i++) put(L_GAIN4 + i * 2, gains[0][3][i]), put(L_GAIN1 + i * 2, first[0][i]);
    }
};

}
