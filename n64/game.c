/* The game: a plain Genesis ROM at 0x200000 of the cartridge, where the menu puts it. Nothing is written to the cartridge. */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "game.h"
#include "picture.h"

#define GAME 0x200000
#define PI ((volatile uint32_t *)0xA4600000)
/* Without the RDK's queue, which needs interrupts */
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
/* One page of text, then the end. A line has at most 34 characters */
static __attribute__((noreturn)) void refuse(const char *title, const char *const *lines) {
    display_init(RESOLUTION_320x240, DEPTH_16_BPP, 2, GAMMA_NONE, FILTERS_RESAMPLE);
    surface_t *d = display_get();
    graphics_fill_screen(d, graphics_make_color(16, 18, 24, 255));
    graphics_set_color(graphics_make_color(150, 200, 120, 255), 0); graphics_draw_text(d, 24, 40, "Atomic64 Genesis");
    graphics_set_color(graphics_make_color(255, 255, 255, 255), 0); graphics_draw_text(d, 24, 64, title);
    graphics_set_color(graphics_make_color(200, 200, 205, 255), 0);
    for (int y = 88; *lines; lines++, y += 12) graphics_draw_text(d, 24, y, *lines);
    display_show(d);
    debugf("REFUSED: %s\n", title);
    while (1) {}
}
#define REFUSE(title, ...) refuse(title, (const char *const[]){__VA_ARGS__, 0})

/* The .smd form: 512 bytes, then blocks of 16 KB with the odd bytes first */
static void smd(uint8_t *rom) {
    static uint8_t block[0x4000] __attribute__((aligned(16)));
    for (uint32_t at = 0; at < GAME_MOST; at += sizeof block) {
        load(block, GAME + 0x200 + at, sizeof block);
        for (int i = 0; i < 0x2000; i++) rom[at + 2 * i + 1] = block[i], rom[at + 2 * i] = block[0x2000 + i];
    }
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

void game_load(uint8_t *rom, uint8_t *start) {
    load(rom, GAME, 0x4000);
    bool empty = true;
    for (int i = 1; i < 0x400; i++) empty &= rom[i] == rom[0];
    if (empty) REFUSE("There is no game", "This is only the emulator.", "Start a Genesis game in the menu.");
    /* The size isn't passed on, and about one header in twenty has it wrong. So all of the 2 MB is loaded, whatever the header says */
    if (rom[8] == 0xAA && rom[9] == 0xBB && !memcmp(rom + 0x280, "EA", 2)) smd(rom);       /* "SEGA", every other byte */
    else load(rom, GAME, GAME_MOST);

    bool named = false;
    for (int i = 0x100; i < 0x10D; i++) named |= !memcmp(rom + i, "SEGA", 4);
    uint32_t stack = be32(rom), first = be32(rom + 4);
    if (!named && ((first & 1) || first < 8 || first >= GAME_MOST || (stack && stack >> 16 != 0xFF && stack != 0x1000000)))
        REFUSE("This isn't a Genesis game", "The file may be damaged, or it is", "for another console.");
    uint32_t end = be32(rom + 0x1A4);
    if (named && !be32(rom + 0x1A0) && end >= GAME_MOST && end < 0x1000000)
        REFUSE("This game is too large", "It has more than 2 MB. That is all", "this emulator has room for.");

    /* As at power on. An export console, or a Japanese one for a game that is for Japan only */
    uint32_t w[START_WORDS] = {0};
    const uint8_t *region = rom + 0x1F0;
    bool japan = named && (region[0] == 'J' || region[0] == '1') && region[1] <= ' ' && region[2] <= ' ';
    w[4 + 15] = stack; w[20] = first; w[21] = 0x2700;
    w[100] = japan ? 0x20 : 0xA0;
    memset(start, 0, START_SIZE);
    memcpy(start, w, sizeof w);
}
