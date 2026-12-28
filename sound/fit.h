// The RSP takes a limited number of changes in each 24 samples and passes the rest on, but only up to the end of its job. This
// counts them ahead, never too few, and keeps back the writes that a job has no room for. They come first in the next one.
#pragma once
#include <stdint.h>

enum { FIT_MOST = 1024, FIT_LATE = 16384 };     // writes in a list made here, and those that can wait

extern uint32_t fit_waits, fit_lost;            // writes that waited, and those that found no room even here

void fit_reset(void);
// The writes for a job, in their order: `notes` itself with a smaller count, or `own`, which has room for FIT_MOST + 16.
// base: from the job's start to the frame's, in eight master clocks. blocks: of 24 samples in the job
const uint32_t *fit(int base, int blocks, const uint32_t *notes, int *count, uint32_t *own);
