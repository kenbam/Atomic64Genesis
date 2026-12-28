// Made-up music for the tests, plain C: all voices with changing patches, vibrato, sample channel and PSG. The same on each machine.
// Needs SONG_WRITE(time, register, value).
#pragma once
#include <stdint.h>

typedef struct { uint32_t x; } dice_t;
static uint32_t roll(dice_t *d, uint32_t n) { d->x ^= d->x << 13; d->x ^= d->x >> 17; d->x ^= d->x << 5; return (d->x >> 8) % n; }

static void song_patch(dice_t *d, uint32_t *t, int v) {
    const int bank = v / 3 * 256, c = v % 3;
    static const uint8_t low[7] = {0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90};
    #define PUT(r, x) (SONG_WRITE(*t, r, x), *t += 300 + roll(d, 600))
    for (int k = 0; k < 6; k++) for (int slot = 0; slot < 4; slot++) {
        static const uint8_t base[6] = {0, 0, 8, 4, 0, 0x11}, span[6] = {128, 60, 24, 28, 16, 0xEE};
        PUT(bank + low[k] + c + slot * 4, (int)(base[k] + roll(d, span[k])) | (k == 2 ? (int)roll(d, 4) << 6 : 0) | (k == 3 ? (int)roll(d, 2) << 7 : 0));
    }
    PUT(bank + 0xB0 + c, roll(d, 64)); PUT(bank + 0xB4 + c, (1 + roll(d, 3)) << 6 | roll(d, 4) << 4 | roll(d, 8));
}
static void song_pitch(dice_t *d, uint32_t *t, int v) {
    const int bank = v / 3 * 256, c = v % 3;
    PUT(bank + 0xA4 + c, (2 + roll(d, 5)) << 3 | (1 + roll(d, 6))); PUT(bank + 0xA0 + c, roll(d, 256));
}
// The writes of one frame of 896,040 clocks. extra: 1 sample channel, 2 PSG, 4 vibrato and voice 3 with four pitches,
// 8 more than 600 writes in some frames
static void song_frame(dice_t *d, int frame, int extra) {
    uint32_t now = roll(d, 20000), *t = &now;
    if (!frame) {
        for (int v = 0; v < 6; v++) song_patch(d, t, v);
        PUT(0x2B, extra & 1 ? 0x80 : 0);
    }
    if (extra & 4 && frame % 16 == 0) { PUT(0x22, roll(d, 16)); PUT(0x27, roll(d, 2) << 6); }
    if (extra & 4) { const int k = roll(d, 3); PUT(0xAC + k, (2 + roll(d, 5)) << 3 | (1 + roll(d, 6))); PUT(0xA8 + k, roll(d, 256)); }
    if (extra & 8 && frame % 4 == 1) { now += 450000; for (int i = 0; i < 24; i++) song_patch(d, t, i % 6); }
    for (int v = 0; v < 6; v++) {
        const int key = v + (v > 2);
        if (roll(d, 40) == 0) song_patch(d, t, v);
        if (roll(d, 8) == 0) { PUT(0x28, key); song_pitch(d, t, v); PUT(0x28, 0xF0 | key); }
        else if (roll(d, 3) == 0) song_pitch(d, t, v);
        if (roll(d, 30) == 0) PUT(0x28, key);
        if (roll(d, 6) == 0) PUT(v / 3 * 256 + 0x4C + v % 3, roll(d, 50));
    }
    if (extra & 2) for (int i = 0; i < 4; i++) {
        PUT(0x1FF, 0x90 | i << 5 | roll(d, 16));
        if (i < 3) { PUT(0x1FF, 0x80 | i << 5 | roll(d, 16)); PUT(0x1FF, roll(d, 32)); } else if (roll(d, 4) == 0) PUT(0x1FF, 0xE0 | roll(d, 8));
    }
    if (extra & 1) for (uint32_t u = roll(d, 6000); u < 896040; u += 5500 + roll(d, 2000)) SONG_WRITE(u, 0x2A, 128 + (int)roll(d, 200) - 100);
}
