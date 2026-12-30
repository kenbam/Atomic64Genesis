#include "fit.h"
#include "../state.h"
#include "layout.h"
#include <string.h>

enum { SAMPLE = 126, BLOCK = 24 * SAMPLE, NOTES_MOST = 1500, TAIL_MOST = 250 };    // the RSP keeps up to 1791 writes, and 256 for the next job

uint32_t fit_waits, fit_lost;
static uint32_t late[FIT_LATE];
static uint32_t late_at, late_n;
static uint8_t reg[512], keys[8];               // as rsp/decode.c has them
static int block, used;                         // the block that rsp/decode.c is in at the latest, and the most that it can hold by then
static int slow, slow_at, slow_on, sways;       // the slow oscillator. sways: the voices that it changes
static const uint8_t speed[8][2] = {{108, 1}, {77, 1}, {71, 1}, {67, 1}, {62, 1}, {44, 1}, {24, 3}, {25, 5}};

void fit_reset(void) {
    memset(reg, 0, sizeof reg); memset(keys, 0, sizeof keys);
    block = used = slow = slow_at = slow_on = sways = 0;
    late_at = late_n = fit_waits = fit_lost = 0;
}

// rsp/decode.c goes to the next block when it finds more than this in one
static inline void put(int events) {
    if (used > EV_MOST / 4 - 48) { block++; used = 0; }
    used += events;
}
static void moved(int pitches) {
    for (int v = 0; v < 6; v++) if (sways >> v & 1) {
        const uint8_t x = reg[v < 3 ? 0xB4 + v : 0x1B1 + v];
        const int events = (x & 0x30 ? 4 : 0) + (pitches && x & 7 ? 8 : 0);
        if (events) put(events);
    }
}
static void run_slow(int time) {
    while (slow_at <= time) {
        const uint8_t *s = speed[reg[0x22] & 7];
        const int from = slow;
        slow = (from + s[1]) & 127; slow_at += s[0] * SAMPLE;
        if (sways) moved((from ^ slow) & ~3);
    }
}
// The most events that a write can give. 0 for one that changes nothing
static inline int events(int r, int x) {
    const int low = r & 0xFF;
    static const uint8_t most[16] = {[3] = 4, [4] = 1, [5] = 3, [6] = 4, [7] = 3, [8] = 5};
    if (low >= 0xA0 && low < 0xB0) {
        if (low & 4) return 0;
        return reg[r] != x || reg[r + 4] != reg[r | 7] ? 28 : 0;
    }
    if (low == 0x28) { const int change = keys[x & 7] ^ x >> 4; return ((change & 1) + (change >> 1 & 1) + (change >> 2 & 1) + (change >> 3)) * 3; }
    if (reg[r] == x) return 0;
    if (low < 0x90) return low == 0x27 && (reg[r] ^ x) & 0xC0 ? 28 : most[low >> 4];
    return low < 0xB0 ? 0 : low < 0xB4 ? 10 : 22;
}
static inline void set(int r, int x, int time) {
    const int low = r & 0xFF;
    if (low == 0x28) { keys[x & 7] = x >> 4; return; }
    if ((low & 0xF4) == 0xA4) { reg[r | 3] = x; return; }
    const int old = reg[r];
    reg[r] = x;
    if (low >= 0xA0 && low < 0xB0) reg[r + 4] = reg[r | 7];
    else if (low >= 0xB4 && low < 0xB7) { const int v = low - 0xB4 + (r >> 8) * 3; sways = (sways & ~(1 << v)) | (x & 0x37 ? 1 << v : 0); }
    else if (low == 0x22) {
        slow_on = x & 8;
        if (!slow_on) { if (slow) moved(1); slow = 0; }
        else if (!(old & 8)) slow_at = (time / SAMPLE + speed[x & 7][0]) * SAMPLE;
    }
}
// Does a write fit into this job? Counts it if so. tail: how many are behind the job's end
static inline int take(uint32_t w, int time, int blocks, int *tail) {
    const int r = w >> 8 & 0x1FF, x = w & 0xFF, behind = time >= blocks * BLOCK;
    if (behind && *tail >= TAIL_MOST) return 0;
    if (r != 0x1FF && ((r & 0xFF) >= 0x30 ? (r & 3) != 3 : r == 0x22 || r == 0x27 || (r == 0x28 && (x & 3) != 3))) {
        if (slow_on) run_slow(time);
        const int now = (time + SAMPLE) / BLOCK;
        if (now > block) { block = now; used = 0; }
        const int n = events(r, x), off = r == 0x22 && slow && !(x & 8) && sways;
        // Turning the oscillator off can go on into another block. Behind the end there is all of the next job for it.
        if (!behind && block + (off ? used > 0 : used > EV_MOST / 4 - 48) > blocks) return 0;
        put(n);         // also with 0: the RSP looks for room before it looks at the register
        if (r >= 0x28 || r == 0x22 || r == 0x27) set(r, x, time);
    }
    *tail += behind;
    return 1;
}

const uint32_t *fit(int base, int blocks, const uint32_t *notes, int *count, uint32_t *own) {
    const int n = *count;
    int tail = 0, out = 0, i = 0, room = 1;
    if (!late_n) {
        for (; i < n && i < NOTES_MOST && (room = take(notes[i], base + (int)(notes[i] >> 17 << 2), blocks, &tail)); i++) {}
        *count = i;
        own = 0;
    } else {
        while (late_n && out < FIT_MOST && (room = take(late[late_at], base, blocks, &tail))) { own[out++] = late[late_at] & 0x1FFFF; late_at = (late_at + 1) % FIT_LATE; late_n--; }
        if (!late_n) for (; i < n && out < FIT_MOST && (room = take(notes[i], base + (int)(notes[i] >> 17 << 2), blocks, &tail)); i++) own[out++] = notes[i];
        *count = out;
    }
    // Once one waits, all behind it do
    for (; i < n; i++) if (late_n < FIT_LATE) { late[(late_at + late_n++) % FIT_LATE] = notes[i]; fit_waits++; } else fit_lost++;
    if (slow_on) { run_slow(blocks * BLOCK - 1); slow_at -= blocks * BLOCK; }
    block -= blocks;
    if (block < 0) block = used = 0;
    return own ? own : notes;
}

void fit_parts(state_part part) {
    part(&late_at, sizeof late_at); part(&late_n, sizeof late_n);
    for (uint32_t i = 0; i < late_n; i++) part(&late[(late_at + i) % FIT_LATE], 4);
    part(reg, sizeof reg); part(keys, sizeof keys);
    part(&block, sizeof block); part(&used, sizeof used);
    part(&slow, sizeof slow); part(&slow_at, sizeof slow_at); part(&slow_on, sizeof slow_on); part(&sways, sizeof sways);
}
