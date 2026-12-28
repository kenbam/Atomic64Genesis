// Where the RSP program keeps the voices in its data memory. For rsp/fm.S, decode.c and the model.
// Most are four rows, S1 to S4, of eight halfwords, one for each voice. The last two of a row are unused.
#ifndef LAYOUT_H
#define LAYOUT_H

#define L_R21   0x280           // 16 where S1 goes into S2, and so on
#define L_R31   0x290
#define L_R32   0x2A0
#define L_R41   0x2B0
#define L_R42   0x2C0
#define L_R43   0x2D0
#define L_FB    0x2E0           // feedback
#define L_C1    0x2F0           // 0xFFC0 where S1 is heard
#define L_C2    0x300
#define L_C3    0x310
#define L_PANL  0x320           // volume of the voices, then of the PSG
#define L_PANR  0x330
#define L_YS    0x340           // what the operators gave last, seven vectors
#define L_GAIN4 0x420           // volume of S4 in the last step of the block before
#define L_GAIN1 0x430           // volume of S1 for the first two samples of the next step
#define L_RATES 0xB20           // for each operator the rate in attack, decay, sustain and release, a byte each
#define L_SL    0xBA0           // where decay ends
#define L_STATE 0xBE0           // 0 to 3, a byte each

#define L_ENV   0xC00           // attenuation, 0 to 1023
#define L_MUL   0xC40           // 0x4000 >> shift of the rate
#define L_NN    0xC80           // step in the pattern of the rate: (x & NN) * KK & MM
#define L_KK    0xCC0
#define L_MM    0xD00
#define L_I0    0xD40           // increment where that is 0, and where not
#define L_I1    0xD80
#define L_AA    0xDC0           // 0x1000 in attack
#define L_DD    0xE00           // 1 everywhere else
#define L_DIR   0xE40           // the state ends when ENV * DIR >= END
#define L_END   0xE80
#define L_TLA   0xEC0           // total level, times 32
#define L_INH   0xF00           // step of the phase
#define L_INL   0xF40
#define L_PHH   0xF80
#define L_PHL   0xFC0

// Events: when << 28 | address << 16 | value stores a halfword before a step (when: 0 to 7) or, for the envelopes, also behind
// it (8 to 15), in their order. An odd address is a command for an operator: value = operator | EV_LOUD | state << 8. A block has
// EV_MOST bytes: the list for the envelopes from the start upward, the one for the voices from the end downward, each with a 0
// behind its last.
#define EV_COMMAND 1
#define EV_LOUD    0x80         // the envelope starts at full volume
#define EV_KEEP    4            // as the state: the same as before, with new rates
#define EV_MOST    0x1E0        // bytes of a block

// The job in the RSP's data memory, written by the CPU
#define H_RAM     0x230         // the block in main memory
#define H_OUT     0x234
#define H_NOTES   0x238         // register writes: time in 32 master clocks << 17 | register << 8 | value, 1FF for the PSG
#define H_NOTE_N  0x23C
#define H_SAMPLES 0x240         // writes to register 2A: time in master clocks << 8 | value
#define H_SAMPLE_N 0x244
#define H_BLOCKS  0x248
#define H_BASE    0x24C         // from the job's start to the frame's, in eight clocks
// The same places, from rsp/samples.c to rsp/decode.c
#define H_EVENTS  0x238         // where they go in main memory
#define H_WRITE_N 0x23C         // in R_WRITES
#define H_STEPS   0x240         // steps of three samples, and samples, in the job
#define H_LAST    0x244

// The block in main memory
#define R_STATE   0x0000        // the voices, at the same offsets as here
#define R_DECODE  0x1000        // what rsp/decode.c keeps, with the constants for it and rsp/fm.S, from 0x250 of the data memory on
#define R_SAMPLES 0x4C00        // the same for rsp/samples.c, from 0x280 on
#define R_CODE    0x2000        // the three programs, PART_BYTES each
#define R_INPUT   0x5000        // for each block 24 halfwords of the PSG, then 24 of the sample channel
#define R_TAIL    0x6000        // writes for the next job
#define R_DAC_TAIL 0x6480
#define R_EVENTS  0x6900
#define R_WRITES  0xB400        // those for the voices: sample + 1 << 17 | register << 8 | value
#define R_BYTES   0xD000

#define L_COUNT   0xBAC         // counter of the envelopes, in an unused place of the state

// Between rsp/decode.c and rsp/part.S. For each voice eight halfwords, of which the first four are its operators, S1 to S4
#define D_STEP_H  0x480
#define D_STEP_L  0x4E0
#define D_PHASE_H 0x540
#define D_PHASE_L 0x5A0
#define D_SINCE   0x600
#define D_WORK    0x7B0         // of one voice, see retune in rsp/part.S

// Between rsp/samples.c and rsp/part.S
#define S_EDGES_H 0x2E0
#define S_EDGES_L 0x320
#define S_UNITS   0x3B0
#define S_PSG     0x4E0
#define S_DAC     0x510

#define PART_FIRST 0x228        // each program goes here
#define PART_BYTES 0xDC8        // up to PART_LOADER, which stays and starts the next program when it is there
#define PART_LOADER 0xFF0
#define PART_START 0x240        // of the first program: before it is the end of the job

#endif
