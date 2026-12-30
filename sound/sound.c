#include "sound.h"
#include "../state.h"
#include <string.h>

static int32_t base;                    // from the next job's start to the frame's, in eight master clocks
enum { FRAME_TIME = 112005, BLOCK_TIME = 3024 };

static void half(uint8_t *p, int x) { p[0] = x >> 8; p[1] = x; }
static void words(uint8_t *p, const uint32_t *from, int n) { for (; n--; p += 4) half(p, *from >> 16), half(p + 2, *from++ & 0xFFFF); }
static void word(uint8_t *p, uint32_t x) { words(p, &x, 1); }

void sound_prepare(uint8_t *block, int start, int count) {
    memset(block, 0, R_BYTES);
    base = -start * 126;
    fit_reset();
    words(block + R_CODE, sound_code, 3 * PART_BYTES / 4);
    // The voices, silent
    for (int n = 0; n < 32; n++) {
        const int at = n * 2;
        half(block + L_END + at, 0x7FFF); half(block + L_DIR + at, 1); half(block + L_DD + at, 1); half(block + L_MUL + at, 0x4000 >> 11); half(block + L_KK + at, 1);
        if ((n & 7) < 6) half(block + L_ENV + at, 1023), block[L_STATE + n] = 3;
    }
    half(block + L_PANL + 12, 0x7FFF); half(block + L_PANR + 12, 0x7FFF);
    half(block + L_COUNT, count);
    // rsp/decode.c and the constants for it and rsp/fm.S. The offsets are of the data memory.
    uint8_t *d = block + R_DECODE - 0x250;
    words(d + 0x250, sound_constants, 12); words(d + 0x900, sound_patterns, 16); words(d + 0xB20, sound_tables, 72);
    for (int n = 0; n < 48; n++) half(d + D_PHASE_H + n * 2, 0xC);
    word(d + 0x770, 0xC40); word(d + 0x774, 0x940); word(d + 0x778, 0xC40 + EV_MOST);       // its lists are empty
    // rsp/samples.c
    d = block + R_SAMPLES - 0x280;
    for (int i = 0; i < 4; i++) word(d + 0x280 + i * 20 + 4, 1);                // periods
    word(d + 0x368, 0x8000);                                                    // the noise's shift register
    words(d + 0x390, sound_volume, 8); words(d + 0x3F0, sound_pairs, 36);
}

const uint32_t *sound_list(const uint32_t *notes, int *note_n, uint32_t own[FIT_MOST + 16]) {
    return fit(base, (uint32_t)(base + FRAME_TIME) / BLOCK_TIME, notes, note_n, own);
}
int sound_job(uint32_t job[8], uint32_t ram, uint32_t samples, int sample_n, uint32_t notes, int note_n, uint32_t out) {
    const int blocks = (uint32_t)(base + FRAME_TIME) / BLOCK_TIME;
    job[0] = ram; job[1] = out; job[2] = notes; job[3] = note_n; job[4] = samples; job[5] = sample_n; job[6] = blocks; job[7] = base;
    base += FRAME_TIME - blocks * BLOCK_TIME;
    return blocks * 24;
}

#ifdef __mips__
#define SP ((volatile uint32_t *)0xA4000000)
#define SP_STATUS_ (*(volatile uint32_t *)0xA4040010)
#define SP_PC_ (*(volatile uint32_t *)0xA4080000)
static uint8_t block[R_BYTES] __attribute__((aligned(16)));

static void write_back(const void *p, int bytes) {
    for (const char *at = p, *end = at + bytes; at < end; at += 16) __asm__ volatile("cache 0x19, (%0)" : : "r"(at));
    __asm__ volatile("" : : : "memory");
}
static uint32_t physical(const void *p) { return (uint32_t)p & 0x1FFFFFFF; }

void sound_init(void) {
    sound_prepare(block, 0, 1);
    write_back(block, sizeof block);
    for (int i = 0; i < PART_BYTES / 4; i++) SP[(0x1000 + PART_FIRST) / 4 + i] = sound_code[i];
    for (int i = 0; i < 4; i++) SP[(0x1000 + PART_LOADER) / 4 + i] = sound_loader[i];
}
void sound_ready(sound_job_t *job, const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n, uint32_t *out) {
    notes = sound_list(notes, &note_n, job->own);
    write_back(samples, sample_n * 4); write_back(notes, note_n * 4);
    job->n = sound_job(job->words, physical(block), physical(samples), sample_n, physical(notes), note_n, physical(out));
}
void sound_start(const sound_job_t *job) {
    for (int i = 0; i < 8; i++) SP[H_RAM / 4 + i] = job->words[i];
    SP_PC_ = PART_START;
    SP_STATUS_ = 1 << 0 | 1 << 2 | 1 << 3 | 1 << 5;     // clears halt, broke, interrupt and single step
}
// The RSP writes the block, so it is never taken from the CPU's cache. The rest of it is made new in each job
void sound_parts(state_part part) {
    uint8_t *b = (uint8_t *)(physical(block) | 0xA0000000);
    part(&base, sizeof base);
    part(b, R_CODE); part(b + R_SAMPLES, R_INPUT - R_SAMPLES); part(b + R_TAIL, R_EVENTS - R_TAIL);
}
int sound_frame(const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n, uint32_t *out) {
    static sound_job_t job;
    sound_ready(&job, samples, sample_n, notes, note_n, out);
    sound_start(&job);
    return job.n;
}
#endif
