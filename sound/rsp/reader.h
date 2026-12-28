#pragma once
#include "part.h"

// Reads the CPU's writes in their order: first those left over from the last frame, then this frame's
typedef struct {
    uint32_t ram, list, word;           // list: main memory of this frame's
    int left, list_n, k;
    int base, time;                     // time of the write in `word`, from the job's start. NEVER behind the last
    int right, up;                      // shifts from a word to its time
    uint32_t buffer[16] __attribute__((aligned(8)));
} reader_t;

static LINE void advance(reader_t *r) {
    while (!r->left) {
        if (!r->list_n) { r->time = NEVER; return; }
        r->ram = r->list; r->left = r->list_n; r->list_n = r->k = 0; r->base += FRAME_TIME;
    }
    const int i = r->k & 15;
    if (!i) { pull((int)r->buffer, r->ram, 64); r->ram += 64; }
    const uint32_t e = r->buffer[i];
    r->word = e; r->k++; r->left--;
    const int t = r->base + (int)(e >> r->right << r->up);
    if (t > r->time) r->time = t;       // never before the one ahead of it
}
// Stores what is left for the next job and returns how many
static LINE int keep(reader_t *r, uint32_t ram, int buffer) {
    int n = 0;
    dma_wait();
    while (r->time != NEVER && n < 256) {
        AT(uint32_t, buffer)[n++ & 15] = r->word;
        if (!(n & 15)) { push(buffer, ram, 64); ram += 64; dma_wait(); }
        advance(r);
    }
    push(buffer, ram, 64);
    return n;
}
