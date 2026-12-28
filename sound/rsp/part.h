// For the parts of the job in C. No multiplication or division and no constants in memory: the RSP has neither.
#pragma once
#include <stdint.h>
#include "../layout.h"

enum { SAMPLE_TIME = 126, BLOCK_TIME = 24 * SAMPLE_TIME, FRAME_TIME = 112005, NEVER = 0x7FFFFFFF };     // in eight master clocks

#define AT(type, address) ((type *)(address))
#define WORD(address) (*AT(int32_t, address))
#define LINE __attribute__((noinline))

int mul(int a, uint32_t b);                                     // a: a signed halfword, b: up to 24 bits. In part.S
void next_part(int ram) __attribute__((noreturn));              // the same

void dma_wait(void);
void pull(int here, uint32_t ram, int bytes);                   // a transfer from main memory, waits for its end
void push(int here, uint32_t ram, int bytes);                   // one to it, only starts it
