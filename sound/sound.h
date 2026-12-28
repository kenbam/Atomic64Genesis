// The Genesis' sound chips on the RSP. The CPU only passes on the lists of writes and starts the job.
#ifndef SOUND_H
#define SOUND_H
#include <stdint.h>
#include "layout.h"
#include "fit.h"

enum { SOUND_RATE = 53267, SOUND_MOST = 40 * 24 };              // samples a second, and the most of a frame

extern const uint32_t sound_code[], sound_loader[4], sound_constants[12], sound_patterns[16], sound_tables[72], sound_volume[8], sound_pairs[36];

// Fills the block in main memory, R_BYTES, for a console that was just switched on. start: sample of the first job at which the
// envelopes have their first step, 0 to -2; count: their counter. Normally 0 and 1.
void sound_prepare(uint8_t *block, int start, int count);
// Its writes to the voices and the PSG: the frame's or, seldom, others in `own`, see fit.h. Call it before sound_job.
const uint32_t *sound_list(const uint32_t *notes, int *note_n, uint32_t own[FIT_MOST + 16]);
// The job of the next frame: eight words for H_RAM and up. Returns how many samples it makes. ram: the block's physical address
int sound_job(uint32_t job[8], uint32_t ram, uint32_t samples, int sample_n, uint32_t notes, int note_n, uint32_t out);

typedef struct { uint32_t own[FIT_MOST + 16] __attribute__((aligned(16))); uint32_t words[8]; int n; } sound_job_t;       // n: stereo samples

// For the console only. The RSP must be still for all but sound_ready.
void sound_init(void);
// Starts the job and returns how many stereo samples it makes. All addresses are multiples of 16, the lists as in layout.h under
// H_SAMPLES and H_NOTES, with up to 64 bytes behind them that may be read. `out` must not be in the CPU's cache. The RSP's program
// memory from PART_FIRST on stays as the job leaves it.
int sound_frame(const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n, uint32_t *out);
// The same in two steps. The jobs must start in the order in which they were made ready.
void sound_ready(sound_job_t *job, const uint32_t *samples, int sample_n, const uint32_t *notes, int note_n, uint32_t *out);
void sound_start(const sound_job_t *job);
#endif
