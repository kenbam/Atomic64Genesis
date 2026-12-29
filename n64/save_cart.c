/* The save memory of the N64 cartridge, 32 KB of SRAM. The menu copies it from the card and back. */
#include <rdk.h>
#include <string.h>
#include "../save.h"
#include "picture.h"
#include "save_cart.h"

#define PI ((volatile uint32_t *)0xA4600000)
#define SRAM 0x08000000
enum { QUIET = 30, LONGEST = 300 };     /* frames: without a change, and since the first one */

static void start(int to_cart, uint32_t at, uint32_t n) {
    WAIT(PI[4] & 3, "the save memory", at, PI[4]);
    PI[0] = PhysicalAddr(save_ram + at); PI[1] = SRAM + at;
    PI[to_cart ? 2 : 3] = n - 1;
}
void save_load(void) {
    PI[9] = 5; PI[10] = 12; PI[11] = 13; PI[12] = 2;        /* the speed of SRAM */
    data_cache_hit_writeback_invalidate(save_ram, SAVE_SIZE);
    start(0, 0, SAVE_SIZE);
    WAIT(PI[4] & 3, "the save memory", 0, PI[4]);
    PI[4] = 2;
    bool used = false;
    for (int i = 0; i < SAVE_SIZE; i++) used |= save_ram[i] != 0;
    if (!used) memset(save_ram, 0xFF, SAVE_SIZE);       /* a new save. Real memory isn't empty, and some games were made for that */
}
void save_frame(void) {
    static int quiet, since;
    static uint32_t seen;
    if (!save_changed) { since = 0; return; }
    quiet = save_writes == seen ? quiet + 1 : 0;
    seen = save_writes; since++;
    if ((quiet < QUIET && since < LONGEST) || (PI[4] & 3)) return;
    int b = __builtin_ctzll(save_changed);          /* one block a frame */
    save_changed &= save_changed - 1;
    data_cache_hit_writeback(save_ram + b * SAVE_BLOCK, SAVE_BLOCK);
    PI[4] = 2;
    start(1, b * SAVE_BLOCK, SAVE_BLOCK);
#ifdef PRINT
    if (!save_changed) { uint32_t h = 0; for (int i = 0; i < SAVE_SIZE; i++) h = h * 31 + save_ram[i]; debugf("SAVED %08lx, %lu bytes changed\n", h, save_writes);
        for (int i = 0; i < 512; i += 32) { debugf("SAVE %3d ", i); for (int k = 0; k < 32; k++) debugf("%02x", save_ram[i + k]); debugf("\n"); } }
#endif
}
