/* The game: a plain Genesis ROM at 0x200000 of the cartridge, where the menu puts it. Nothing is written to the cartridge. */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "game.h"
#include "picture.h"

#define GAME 0x200000
#define NOTE 0x1FFFF0           /* "GSIZ" and the size of the file, if the menu knows it. Up to here there is room for the player */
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
/* One page of text. A line has at most 34 characters */
void game_tell(const char *title, const char *const *lines) {
    /* Not with display_init(): the heap has no room for its pictures */
    picture_start();
    surface_t page = surface_make_linear(picture_page(), FMT_RGBA16, 320, 240), *d = &page;
    #define COLOR(r, g, b) ((uint32_t)(r << 11 | g << 6 | b << 1 | 1) * 0x10001)        /* 0 to 31; two pixels, as the library wants it */
    graphics_fill_screen(d, COLOR(2, 2, 3));
    graphics_set_color(COLOR(19, 25, 15), 0); graphics_draw_text(d, 24, 40, "Atomic64 Genesis");
    graphics_set_color(COLOR(31, 31, 31), 0); graphics_draw_text(d, 24, 64, title);
    graphics_set_color(COLOR(25, 25, 26), 0);
    for (int y = 88; *lines; lines++, y += 12) graphics_draw_text(d, 24, y, *lines);
}
static __attribute__((noreturn)) void refuse(const char *title, const char *const *lines) {
    game_tell(title, lines);
    debugf("REFUSED: %s\n", title);
    while (1) {}
}
#define REFUSE(title, ...) refuse(title, (const char *const[]){__VA_ARGS__, 0})

/* The .smd form: 512 bytes, then blocks of 16 KB with the odd bytes first */
static void smd(uint8_t *rom, uint32_t size) {
    static uint8_t block[0x4000] __attribute__((aligned(16)));
    for (uint32_t at = 0; at < size; at += sizeof block) {
        load(block, GAME + 0x200 + at, sizeof block);
        for (int i = 0; i < 0x2000; i++) rom[at + 2 * i + 1] = block[i], rom[at + 2 * i] = block[0x2000 + i];
    }
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

uint32_t game_load(uint8_t *rom, uint32_t *w) {
    load(rom, NOTE, 16);
    uint32_t file = memcmp(rom, "GSIZ", 4) ? 0 : be32(rom + 4);
    load(rom, GAME, 0x4000);
    bool empty = true;
    for (int i = 1; i < 0x400; i++) empty &= rom[i] == rom[0];
    if (empty) REFUSE("There is no game", "This is only the emulator.", "Start a Genesis game in the menu.");
    bool blocks = rom[8] == 0xAA && rom[9] == 0xBB && !memcmp(rom + 0x280, "EA", 2);       /* "SEGA", every other byte */
    if (blocks) smd(rom, 0x4000); else load(rom, GAME, 0x4000);
    if (blocks && file) file -= 0x200;

    bool named = false;
    for (int i = 0x100; i < 0x10D; i++) named |= !memcmp(rom + i, "SEGA", 4);
    uint32_t stack = be32(rom), first = be32(rom + 4);
    if (!named && ((first & 1) || first < 8 || first >= GAME_MOST || (stack && stack >> 16 != 0xFF && stack != 0x1000000)))
        REFUSE("This isn't a Genesis game", "The file may be damaged, or it is", "for another console.");
    /* Without the menu's note only the header has the size. About one in twenty is wrong, so at least 2 MB are loaded */
    uint32_t end = be32(rom + 0x1A4), size = file ? file : named && !be32(rom + 0x1A0) && end < 0x1000000 ? end + 1 : 0;
    if (named && !memcmp(rom + 0x100, "SEGA SSF", 8))
        REFUSE("This game can't run yet", "It switches parts of its ROM. This", "emulator doesn't do that.");
    if (size > GAME_MOST)
        REFUSE("This game is too large", "It has more than 4 MB. That is all", "this emulator has room for.");
    size = size < GAME_LEAST ? GAME_LEAST : (size + 0x7FFFF) & ~0x7FFFF;
    if (blocks) smd(rom, size); else load(rom, GAME, size);
    if (file && file < size) { memset(rom + file, 0, size - file); data_cache_hit_writeback_invalidate(rom, size); }

    /* As at power on. An export console, or a Japanese one for a game that is for Japan only */
    memset(w, 0, 4 * START_WORDS);
    const uint8_t *region = rom + 0x1F0;
    bool japan = named && (region[0] == 'J' || region[0] == '1') && region[1] <= ' ' && region[2] <= ' ';
    w[4 + 15] = stack; w[20] = first; w[21] = 0x2700;
    w[100] = japan ? 0x20 : 0xA0;
    w[START_EMPTY] = 1;
    return size;
}
