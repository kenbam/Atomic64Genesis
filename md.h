/* The Genesis around its two processors: memory, picture chip port with DMA, sound chip timers, controllers and the order of a frame.
   No picture and no sound: what they would need is noted down. Time is in master clocks since the start: 7 for the 68000, 15 for the
   Z80, 3420 a line, 262 lines. A frame starts with vertical blank, line 224. */
#ifndef MD_H
#define MD_H
#include <stdint.h>
#include <stdbool.h>
#include "n64z80.h"

#define LINE 3420u
#define FRAME (262 * LINE)
#define START_WORDS 128
#define START_EMPTY (START_WORDS - 1)     /* this word set: only the words are there, all memories are empty, as at power on */
#define START_SIZE (4 * START_WORDS + 0x10000 + 0x2000 + 0x10000 + 0x80 + 0x80)

enum { SOUND_MAX = 1024 };
typedef struct {
    /* First, because trap.S reads them */
    uint32_t z_from;            /* time = z_from + 15 * z.cyc */
    uint32_t fm_busy, fm_status;
    uint32_t fm_quiet;          /* no timer runs out up to here */
    uint8_t *rom, *ram, *vram;  /* 16-bit words in the order of the machine this runs on */
    const uint8_t *rom8;        /* the game as the Z80 sees it, byte by byte */
    uint8_t zram[0x2000] __attribute__((aligned(64)));
    uint8_t place1[0x700 - 0x40];       /* the places come from place.sh, and are for the N64's data cache */
    uint8_t reg[32] __attribute__((aligned(16)));
    uint32_t rom_size;
    uint32_t frame_at, frame;
    uint32_t addr, latch, code;
    bool second, fill, vint, hint, f_flag, before_vint;
    uint32_t dma_until;
    int hcount;
    z80 z;
    uint8_t place2[0x660];
    uintptr_t rmap[256], place3[(0x1960 - 0x400) / 4], wmap[256], rheld[256];
    uint16_t cram[64], vsram[64], color[64];
    uint8_t tile_new[2048] __attribute__((aligned(8)));
    uint32_t bank, mapped;
    uint32_t bus_until;         /* a DMA from the 68000's side holds the bus: the Z80 waits when it wants the cartridge */
    bool held;
    uint8_t zstate;             /* 1 out of reset, 2 bus taken by the 68000 */
    uint32_t fm_at;
    int ta, ta_from, tb, tb_from, fm_mode, fm_reg;
    uint8_t io[16];
    uint16_t pads;              /* what md_frame got */
    /* For the picture and the sound to come, and for comparing */
    uint8_t place4[0x2300];     /* what follows isn't where the 68000's registers are in the data cache */
    uint32_t free;
    /* What this frame's sound is made from, sorted by time, in master clocks from the start of the frame. `lost`: more than fit, ever */
    uint32_t *samples, sample_n;                /* the sixth voice's converter: time << 8 | value */
    uint32_t *notes, note_n, lost;              /* all else: time / 32 << 17 | register << 8 | value. Register 0x1FF is the PSG */
    uint16_t line_vs[224][2];   /* the vertical scroll of each line of the picture */
    int lines_done;
    uint32_t sound_hash, dac_writes, port_writes, dma_words, status_reads, mixed;
} md_t;
extern md_t md;

/* Lines of the picture up to `to`, after the band before, that have the same colors and registers. The last band isn't in the list:
   it ends at line 224 and has what is in md now. When more changes come than fit, the last band takes them all. */
enum { BANDS = 32 };
typedef struct { uint16_t color[64]; uint8_t reg[20]; int to; } band_t;
extern band_t md_band[BANDS];
extern int md_bands;
extern bool md_cut;             /* the 68000's run ends here, before its time */
extern uint16_t md_table[320];     /* the sprite table that the lines before md_table_to had, if the game wrote another in the middle of the picture */
extern int md_table_to;
extern uint16_t md_columns[40];    /* the vertical scroll of each column at the end of the picture: plane A, plane B */

/* The 68000, one version for each machine */
uint32_t cpu68_time(void);              /* now, also from inside an access */
void cpu68_run(uint32_t until);
int cpu68_lines(uint32_t f, int line, uint32_t stop);
void cpu68_irq(int level);              /* sets the line, 0 for none */
void cpu68_irq_late(int level);         /* the same after one more instruction */
void md_irq(void);                      /* sets the line again */
void cpu68_save_window(bool open);       /* the save memory is in front of the ROM at 200000 from now on, or behind it */
void cpu68_shift(uint32_t clocks);       /* the clock went back, a multiple of 20160 */
void cpu68_break(void);                  /* from inside an access: the run stops after this instruction and looks again */
void cpu68_stall(uint32_t clocks);      /* from inside an access: the picture chip holds the bus */
void cpu68_start(const uint32_t *w);    /* D0-7, A0-7, PC, SR, the other stack pointer, time */

void md_start(const uint8_t *start, uint8_t *rom, const uint8_t *rom8, uint32_t rom_size, uint8_t *ram, uint8_t *vram);
void md_frame(uint16_t pads);             /* the second controller, and the first above it: up down left right B C A start */
void md_68_done(void);          /* the player's: called when only the Z80 has a part of the frame left */
void md_sound_check(void);
void md_poll(void);                        /* only with SOUND: called during md_frame, 56 lines apart at most */
uint32_t md_read(uint32_t a, int size);
bool md_same(uint32_t a, uint32_t bits, uint32_t t0, uint32_t t1);
uint32_t md_change(uint32_t a, uint32_t bits, uint32_t t);
void md_write(uint32_t a, uint32_t v, int size);
bool md_late(const uint32_t *queued);
bool md_late_register(uint32_t v);
int md_irq_ack(int level);
uint8_t md_z80_read(uint16_t a);
extern bool md_mix;                     /* only to see the lower bound: Contra's sample loop in C */
#endif
