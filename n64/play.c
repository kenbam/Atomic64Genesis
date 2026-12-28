/* The player: picture, sound with SOUND=1, and controls. Nothing is saved. The game lies behind the program in the same file, packed by tools/mkrom.py.
   It starts like after power on. A: C, B: B, Z, L or R: A. */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "cpu68.h"
#ifdef PRINT
#include "../m64k/m64k.h"
extern m64k_t m64k;
#endif
#include "picture.h"
#ifdef SOUND
#include "sound_out.h"
#include "../sound/ring.h"
#endif

static uint8_t rom[0x200000] __attribute__((aligned(0x100000)));
static uint8_t ram[0x10000] __attribute__((aligned(0x10000)));
static uint8_t vram[0x10000] __attribute__((aligned(0x10000)));
static uint8_t scene[0x24000] __attribute__((aligned(16)));

/* Without the RDK's queue, which needs interrupts */
#define PI ((volatile uint32_t *)0xA4600000)
static void load(void *to, uint32_t from, uint32_t n) {
    data_cache_hit_writeback_invalidate(to, n);
    for (uint32_t i = 0; i < n; i += 0x10000) {
        WAIT(PI[4] & 3, "the cartridge", from + i, PI[4]);
        PI[0] = PhysicalAddr((uint8_t *)to + i); PI[1] = 0x10000000 + from + i;
        PI[3] = (n - i < 0x10000 ? n - i : 0x10000) - 1;
        WAIT(PI[4] & 3, "the cartridge", from + i, PI[4]);
        PI[4] = 2;                      /* clear its interrupt */
    }
}

/* The first controller, without interrupts: ask after one frame, look at the answer after the next */
#define SI ((volatile uint32_t *)0xA4800000)
static uint32_t block[16] __attribute__((aligned(16)));
static void si_wait(void) { WAIT(SI[6] & 3, "the controller", SI[6], 0); }
static void pad_ask(void) {
    volatile uint32_t *b = UncachedAddr(block);
    si_wait();
    for (int i = 0; i < 16; i++) b[i] = 0;
    b[0] = 0xFF010401; b[1] = 0xFFFFFFFF; b[2] = 0xFE000000; b[15] = 1;
    SI[0] = PhysicalAddr(block); SI[4] = 0x1FC007C0;
}
static void pad_fetch(void) { si_wait(); SI[0] = PhysicalAddr(block); SI[1] = 0x1FC007C0; }
static uint32_t pad_get(void) {
    volatile uint32_t *b = UncachedAddr(block);
    si_wait();
    return b[0] >> 8 & 0xC0 ? 0 : b[1];
}
static uint8_t genesis(uint32_t w) {
    int x = (int8_t)(w >> 8), y = (int8_t)w, k = w >> 16;
    return ((k & 0x0800) || y > 40 ? 1 : 0) | ((k & 0x0400) || y < -40 ? 2 : 0) | ((k & 0x0200) || x < -40 ? 4 : 0) | ((k & 0x0100) || x > 40 ? 8 : 0)
        | (k & 0x4000 ? 16 : 0) | (k & 0x8000 ? 32 : 0) | (k & 0x2030 ? 64 : 0) | (k & 0x1000 ? 128 : 0);
}

int main(void) {
#ifdef PRINT
    debug_init_isviewer();
#endif
    static uint32_t head[8] __attribute__((aligned(16)));
    load(head, 0x200000, 32);
    assertf(head[0] == 0x47454E50, "Atomic64 Genesis: the game is missing in this file");
    load(rom, 0x300000, head[4]);
    picture_start();
#ifdef SOUND
    sound_begin();
#endif
#ifdef TEST
    void picture_test(void);
    debug_init_isviewer();
    picture_test();
#endif
    load(scene, 0x200020, head[2]);
    md_start(scene, rom, rom, head[4], ram, vram);
    md_mix = false;
    picture_new();
    pad_ask();
    uint32_t due = TICKS_READ();
    while (1) {
        pad_fetch();
        md_frame(genesis(pad_get()));
        pad_ask();
        /* When the console is too slow the game goes on at its speed, and up to two pictures in a row are left out */
        static int skipped, left_out;
        bool late = (int32_t)(TICKS_READ() - due) > FIELD;
#ifdef SOUND
        sound_new();
        const bool gap = sound_short();
        late |= gap;
        const int most = gap ? 4 : 2;       /* a gap in the sound is worse than a tenth of a second without a new picture */
#else
        const int most = 2;
#endif
        if (late && skipped < most) { skipped++; left_out++; picture_show(); }
        else if (picture()) skipped = 0;
        else left_out++;
#ifdef SOUND
        sound_end();
#endif
#ifdef PRINT
        /* Where the processors are, once a second */
        if (md.frame % 60 == 0) {
            uint32_t pc, sr; pc = m64k.pc; sr = m64k.sr;
            debugf("%lu: %d pictures left out, %ld us late, 68000 at %06lx sr %04lx, Z80 at %04x state %d halted %d, vdp %02x %02x, hint %d vint %d, dma until %ld, bus until %ld, code %lx, second %d\n", md.frame, left_out, (int32_t)(TICKS_READ() - due) / 47, pc, sr, md.z.pc, md.zstate, md.z.halted, md.reg[0], md.reg[1], md.hint, md.vint,
                (int32_t)(md.dma_until - md.frame_at), (int32_t)(md.bus_until - md.frame_at), md.code, md.second);
        }
#endif
        due += FIELD;              /* one field, 59.83 a second */
        if ((int32_t)(TICKS_READ() - due) > 4 * FIELD) due = TICKS_READ();     /* too far behind to catch up */
        const bool on_time = (int32_t)(TICKS_READ() - due) < 0;
        while ((int32_t)(TICKS_READ() - due) < 0) md_poll();
#ifdef SOUND
        if (on_time) ring_steer();
#endif
    }
}
