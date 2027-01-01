/* The player: picture, sound with SOUND=1, and controls. Games with a battery save, see save.c. The menu puts the game behind it, see game.c. It starts like after
   power on. A: C, B: B, Z, L or R: A. */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "cpu68.h"
#ifdef PRINT
#include "../m64k/m64k.h"
extern m64k_t m64k;
#endif
#include "game.h"
#include "picture.h"
#include "../save.h"
#include "save_cart.h"
#include "card.h"
#include "keep.h"
#include "panel.h"
#ifdef SOUND
#include "sound_out.h"
#include "../sound/ring.h"
#endif


static uint8_t rom[GAME_MOST] __attribute__((aligned(GAME_PAGE)));
static uint8_t ram[0x10000] __attribute__((aligned(0x10000)));
static uint8_t vram[0x10000] __attribute__((aligned(0x10000)));
static uint32_t start[START_WORDS];

/* The first two controllers, without interrupts: ask after one frame, look at the answer after the next */
#define SI ((volatile uint32_t *)0xA4800000)
static uint32_t block[16] __attribute__((aligned(16)));
static bool fetching;
static void si_wait(void) { WAIT(SI[6] & 3, "the controller", SI[6], 0); }
static void pad_ask(void) {
    volatile uint32_t *b = UncachedAddr(block);
    si_wait();
    for (int i = 0; i < 16; i++) b[i] = 0;
    b[0] = b[2] = 0xFF010401; b[1] = b[3] = 0xFFFFFFFF; b[4] = 0xFE000000; b[15] = 1;
    SI[0] = PhysicalAddr(block); SI[4] = 0x1FC007C0;
    fetching = false;
}
static void pad_fetch(void) {
    if (fetching) return;
    si_wait();
    SI[0] = PhysicalAddr(block); SI[1] = 0x1FC007C0;
    fetching = true;
}
/* The answer takes a millisecond. When there will be no time to wait for it, it comes while the picture is made, or, when there may be none,
   while the Z80 does its last part of the frame */
static uint32_t due;                /* when this frame began, if all is in time */
static bool asked;
static __attribute__((noinline)) void pad_early(void) { if ((int32_t)(TICKS_READ() - due) > FIELD / 2) pad_fetch(); }
void md_68_done(void) {
    if ((int32_t)(TICKS_READ() - due) < FIELD * 3 / 4) return;
    pad_ask(); pad_fetch();
    asked = true;
}
static uint32_t pad_get(int port) {
    volatile uint32_t *b = UncachedAddr(block);
    si_wait();
    return b[2 * port] >> 8 & 0xC0 ? 0 : b[2 * port + 1];         /* 0: there is none */
}
static uint32_t pad_now(void) { pad_ask(); pad_fetch(); return pad_get(0); }
enum { PANEL = 0x3010, HELD = 30 };     /* Z, Start and R, for half a second */
/* Asked once in each frame. The game doesn't see the three buttons. true: the panel was open */
static __attribute__((noinline)) bool asks_panel(uint32_t *pressed) {
    static uint32_t fields;             /* since the start, whatever the game's own clock says */
    static int held;
    fields++;
    if ((*pressed >> 16 & PANEL) != PANEL) { held = 0; return false; }
    *pressed = 0;
    if (++held != HELD) return false;
    sound_rest();
    panel(pad_now, fields);
    pad_ask();
    return true;
}
/* The menu's "Continue" */
static __attribute__((noinline)) void go_there(void) {
    if (!card_wanted()) return;
    if (kept) { go_back(); return; }
    game_tell("Your place can't be used", (const char *const[]){"It is damaged, of another version of", "this emulator, or of another version", "of this game.", "", "A: Start from the beginning", 0});
    while (!(pad_now() >> 16 & 0x8000)) wait_ms(16);
    while (pad_now() >> 16 & 0x8000) wait_ms(16);
    pad_ask();
}
static uint8_t genesis(uint32_t w) {
    int x = (int8_t)(w >> 8), y = (int8_t)w, k = w >> 16;
    return ((k & 0x0800) || y > 40 ? 1 : 0) | ((k & 0x0400) || y < -40 ? 2 : 0) | ((k & 0x0200) || x < -40 ? 4 : 0) | ((k & 0x0100) || x > 40 ? 8 : 0)
        | (k & 0x4000 ? 16 : 0) | (k & 0x8000 ? 32 : 0) | (k & 0x2030 ? 64 : 0) | (k & 0x1000 ? 128 : 0);
}

int main(void) {
    /* The games have their stacks at the end of the work RAM. Ours began at the same place of the data cache */
    uint8_t *lower = __builtin_alloca(0xC80);
    __asm__ volatile("" :: "r"(lower));
#ifdef PRINT
    debug_init_isviewer();
#endif
    uint32_t size = game_load(rom, start);
    card_open(rom, size);
    picture_start();
#ifdef SOUND
    sound_begin();
#endif
#ifdef TEST
    void picture_test(void);
    debug_init_isviewer();
    picture_test();
#endif
    md_start((const uint8_t *)start, rom, rom, size, ram, vram);
    md_mix = false;
    keep_start(rom + size, GAME_MOST - size);
    if (save_find(rom, size)) save_load();
    cpu68_save_start();
    picture_new();
    picture_interrupt();
    pad_ask();
    go_there();
    due = TICKS_READ();
    while (1) {
        pad_fetch();
        uint32_t pressed = pad_get(0);
        if (asks_panel(&pressed)) {
            due = TICKS_READ();
            continue;
        }
        md_frame(genesis(pressed) << 8 | genesis(pad_get(1)));
        if (!asked) pad_ask();
        asked = false;
        save_frame();
        /* When the console is too slow the game goes on at its speed, and up to two pictures in a row are left out */
        pad_early();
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
            debugf("%lu: %d pictures left out, %lu unseen, phase %ld, %ld us late, 68000 at %06lx sr %04lx, Z80 at %04x state %d halted %d, vdp %02x %02x, hint %d vint %d, dma until %ld, bus until %ld, code %lx, second %d\n", md.frame, left_out, picture_unseen, picture_phase() / 47, (int32_t)(TICKS_READ() - due) / 47, pc, sr, md.z.pc, md.zstate, md.z.halted, md.reg[0], md.reg[1], md.hint, md.vint,
                (int32_t)(md.dma_until - md.frame_at), (int32_t)(md.bus_until - md.frame_at), md.code, md.second);
        }
#endif
        due += FIELD;              /* one field, 59.83 a second */
        if ((int32_t)(TICKS_READ() - due) > 4 * FIELD) due = TICKS_READ();     /* too far behind to catch up */
        const bool on_time = (int32_t)(TICKS_READ() - due) < 0;
        while ((int32_t)(TICKS_READ() - due) < 0) md_poll();
        if (on_time) due -= picture_phase() / 16;       /* the frames end in the gap between two fields of the screen */
#ifdef SOUND
        if (on_time) ring_steer();
#endif
    }
}
