// The constants of rsp/decode.c and rsp/samples.c, at TABLES of the data memory while they run.
#pragma once
#include "part.h"

#define TABLES  0xB20
#define DETUNE  AT(const uint8_t, TABLES)          // [key code * 4 + detune]
#define SWAY    AT(const uint8_t, TABLES + 0x80)        // [depth * 8 + step in the quarter]: vibrato, in 1/64 of the pitch's upper seven bits
#define SLOW    AT(const uint8_t, TABLES + 0xC0)        // [speed * 2]: samples to the oscillator's next step, and steps at once
#define ROUTE   AT(const uint16_t, TABLES + 0xD0)       // [algorithm]: a bit for each of the switches from L_R21 to L_C3
#define WHERE   AT(const uint16_t, TABLES + 0xE0)       // [operator]: its registers, less 30, in REG. The first six are also the voices'
#define VOLUME  AT(const int16_t, 0x390)         // [attenuation] of the PSG
// [time of the first * 16 + shift register & 7]: what two edges of the noise ten apart add to UNITS of their sample, 8 on to the next one's
#define PAIRS   AT(const int8_t, 0x3E0)          // times 1 to 9
#define PAIRS_END 0x480
