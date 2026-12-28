// What rsp/decode.c and rsp/samples.c do, written another way: turns the writes of a frame into events for model/voices.h. For the
// tests on the PC. Its lists begin with their size and go upward, first the one for the envelopes, then the one for the voices.
#ifndef DECODE_H
#define DECODE_H
#include <stdint.h>
#include "../layout.h"

enum { SOUND_CLOCKS = 1008, SOUND_BLOCK = 24, SOUND_BLOCKS = 40, SOUND_EVENTS = SOUND_BLOCKS * EV_MOST / 4, SOUND_LATER = 2048, SOUND_OFF = 1 };

typedef struct {
    uint32_t step, phase;               // 20 bits. phase: at sample `at`, a quarter turn behind
    int32_t at;
    uint16_t sl, tl;
    uint8_t rate[4], on, key;           // key: the pitch's key code, for the rates
} sound_operator_t;

typedef struct { int32_t next; int period, volume, level, high; } sound_square_t;        // next: time of its next edge

typedef struct {
    uint8_t state[4096] __attribute__((aligned(16)));       // the RSP's data memory between two jobs
    uint32_t events[SOUND_EVENTS] __attribute__((aligned(16)));
    // A sample each: the PSG, and the sample channel, which replaces voice 6 unless it is SOUND_OFF. The last ones are of the next job.
    int16_t psg[SOUND_BLOCKS * SOUND_BLOCK] __attribute__((aligned(16))), dac[SOUND_BLOCKS * SOUND_BLOCK + 32] __attribute__((aligned(16)));
    int blocks, count;                  // of the job: blocks of 24 samples, and the counter of the envelopes at its start
    int event_n;
    uint32_t first, *size;              // bytes of the first block's list, and where those of the next one go
    // From here on only for decode.c
    sound_operator_t op[24];            // voice * 4 + row, S1 to S4
    uint8_t reg[512], high[2], high3;
    int slow;                           // step of the oscillator for vibrato and tremolo, 0 to 127
    int sliding;                        // the pitch changes by vibrato
    int32_t slow_next;                  // sample of its next one
    int32_t base;                       // clocks from the job's first sample to the start of the frame
    uint32_t envelopes[EV_MOST / 4], behind[EV_MOST / 4], voices[EV_MOST / 4];     // events of the block, and those behind the step
    int envelope_n, behind_n, voice_n, block, step;
    uint32_t later[SOUND_LATER][2];     // for the next job: clocks, register << 8 | value, or see keep_back
    int later_n, lost;
    int dac_n, dac_value, dac_on;       // samples written so far, the last value
    // For psg.c
    sound_square_t square[4];           // the last is the noise
    int tone[4], latch, noise, shift, sum;
    int32_t edges[SOUND_BLOCKS * SOUND_BLOCK + 32];
} sound_t;

// start: sample of the first job at which the chip's envelopes have their first step, 0 to -2
void sound_reset(sound_t *s, int start, int count);
// Before the writes of a frame of so many master clocks, then the writes in their order, then the end.
void sound_begin(sound_t *s, uint32_t clocks);
void sound_write(sound_t *s, uint32_t time, int reg, int value);
void sound_end(sound_t *s, uint32_t clocks);
// The PSG, called by the above: reg 0x1FF of sound_write
void sound_psg_reset(sound_t *s);
void sound_psg(sound_t *s, uint32_t time, int value);
void sound_psg_end(sound_t *s);
#endif
