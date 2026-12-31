#include <rdk.h>
#include <string.h>
#include "keep.h"
#include "panel.h"
#include "../save.h"
#include "save_cart.h"
#include "to_menu.h"
#include "picture.h"

/* The CPU draws all of it into the pages that the picture doesn't use now. Colors are RGBA5551, shares go up to 32 */
typedef struct { const uint8_t *bits; uint8_t wide, step; struct { uint16_t at; uint8_t top, lines; } one[95]; } letters_t;
#include "letters.h"

enum { WIDE = 320, HIGH = 240, W = 264, H = 136, X = (WIDE - W) / 2, Y = (HIGH - H) / 2, ROUND = 10 };
enum { ROW = 28, ROWS_X = X + 12, ROWS_Y = Y + 12, ROW_W = 128, VIEW_X = X + W - 14 - VIEW_W, VIEW_Y = Y + 14 };
static uint16_t *to;
static uint16_t accent, on_accent;
static const uint16_t white = 0xFFFF, grey = 0xAD6B, faint = 0x6319, glass = 0x1085;

static inline uint32_t spread(uint32_t c) { return (c | c << 16) & 0x07C0F83E; }
static inline uint16_t mix(uint32_t under, uint32_t over, uint32_t share) {
    const uint32_t v = (spread(under) * (32 - share) + spread(over) * share) >> 5 & 0x07C0F83E;
    return v | v >> 16 | 1;
}
static uint16_t rgb(int r, int g, int b) { return r << 11 | g << 6 | b << 1 | 1; }

/* How much of a pixel is inside a rounded box, 0 to 32 */
static int inside(int x, int y, int w, int h, int r) {
    const int dx = x < r ? r - x : x >= w - r ? x - (w - r - 1) : 0, dy = y < r ? r - y : y >= h - r ? y - (h - r - 1) : 0;
    if (!dx || !dy) return 32;
    const int over = (dx * dx + dy * dy - r * r) * 16 / r;      /* about 32 for each pixel */
    return over <= -16 ? 32 : over >= 16 ? 0 : 16 - over;
}
static void box(int x, int y, int w, int h, int r, uint16_t color, int share) {
    for (int j = 0; j < h; j++) {
        uint16_t *o = to + (y + j) * WIDE + x;
        const bool round = j < r || j >= h - r;
        for (int i = 0; i < w; i++) {
            const int s = round && (i < r || i >= w - r) ? share * inside(i, j, w, h, r) >> 5 : share;
            o[i] = s == 32 ? color : mix(o[i], color, s);
        }
    }
}
static int text(const letters_t *f, int x, int y, const char *s, uint16_t color, int share) {
    for (; *s; s++, x += f->step) {
        const int c = *s - 32;
        const uint8_t *b = f->bits + f->one[c].at;
        for (int j = 0; j < f->one[c].lines; j++) {
            uint16_t *o = to + (y + f->one[c].top + j) * WIDE + x - 1;
            for (int i = 0; i < f->wide; i += 2, b++) {
                if (*b >> 4) o[i] = mix(o[i], color, (*b >> 4) * share * 137 >> 11);
                if (*b & 15) o[i + 1] = mix(o[i + 1], color, (*b & 15) * share * 137 >> 11);
            }
        }
    }
    return x;
}
static void view(const uint16_t *from, int x, int y) {
    for (int j = 0; j < VIEW_H; j++) {
        int in = 0;
        while (in < 5 && inside(in, j, VIEW_W, VIEW_H, 5) < 16) in++;
        memcpy(to + (y + j) * WIDE + x + in, from + j * VIEW_W + in, 2 * (VIEW_W - 2 * in));
    }
}

/* The game's strongest color, made as bright as a light. Without one the green of the picture's own colors */
static void find_accent(const uint16_t *page) {
    static struct { uint32_t r, g, b, much; } hue[12];
    memset(hue, 0, sizeof hue);
    for (int i = 0; i < WIDE * HIGH; i += 7) {
        const int c = page[i], r = c >> 11, g = c >> 6 & 31, b = c >> 1 & 31;
        const int most = r > g ? r > b ? r : b : g > b ? g : b, least = r < g ? r < b ? r : b : g < b ? g : b, d = most - least;
        if (d < 8) continue;
        const int k = (most == r ? 12 + 2 * (g - b) / d : most == g ? 4 + 2 * (b - r) / d : 8 + 2 * (r - g) / d) % 12;
        hue[k].r += r * d; hue[k].g += g * d; hue[k].b += b * d; hue[k].much += d;
    }
    int k = 0;
    for (int i = 1; i < 12; i++) if (hue[i].much > hue[k].much) k = i;
    int r = 19, g = 26, b = 15;
    if (hue[k].much > 6000) {
        r = hue[k].r / hue[k].much; g = hue[k].g / hue[k].much; b = hue[k].b / hue[k].much;
        const int most = r > g ? r > b ? r : b : g > b ? g : b;
        r = r * 30 / most; g = g * 30 / most; b = b * 30 / most;
        while (2 * r + 5 * g + b < 120) { r += (31 - r + 7) / 8; g += (31 - g + 7) / 8; b += (31 - b + 7) / 8; }     /* a pure blue is too dark */
    }
    accent = rgb(r, g, b);
    on_accent = 2 * r + 5 * g + b > 105 ? rgb(1, 1, 3) : white;
}
/* The last picture, 320 wide, darker, and a small one of it */
static uint16_t now_view[VIEW_W * VIEW_H];
static void take(uint16_t *dim) {
    const uint16_t *page = picture_last();
    data_cache_hit_writeback_invalidate((void *)page, 2 * WIDE * HIGH);        /* the RDP drew it */
    const bool narrow = picture_narrow();
    for (int y = 0; y < HIGH; y++) for (int x = 0; x < WIDE; x++) dim[y * WIDE + x] = page[y * WIDE + (narrow ? x * 4 / 5 : x)];
    find_accent(dim);
    for (int y = 0; y < VIEW_H; y++) for (int x = 0; x < VIEW_W; x++) {
        const uint16_t *p = &dim[(8 + y * 224 / VIEW_H) * WIDE + x * WIDE / VIEW_W];
        now_view[y * VIEW_W + x] = mix(mix(p[0], p[1], 16), mix(p[WIDE], p[WIDE + 1], 16), 16);
    }
    for (int i = 0; i < WIDE * HIGH; i++) dim[i] = mix(dim[i], glass, 17);
}

static const char *ago(uint32_t fields) {
    static char s[24];
    const uint32_t t = fields / 60;
    if (t < 10) return "just now";
    if (t < 60) sprintf(s, "%lu sec ago", t / 10 * 10); else if (t < 3600) sprintf(s, "%lu min ago", t / 60); else if (t < 86400) sprintf(s, "%lu h ago", t / 3600);
    else sprintf(s, t < 2 * 86400 ? "%lu day ago" : "%lu days ago", t / 86400);
    return s;
}

static bool can_exit, stayed;           /* stayed: it couldn't leave */
static bool there(int row) { return row == 2 ? kept : row < 3 || can_exit; }
static void leave_for_menu(void) {
    for (int i = 0; save_changed && i < 1000; i++) { save_frame(); wait_ms(2); }
    wait_ms(2);
    to_menu();
    stayed = true;
}
enum { A = 0x8000, B = 0x4000, UP = 0x0800, DOWN = 0x0400 };
static uint32_t keys(uint32_t w) { const int y = (int8_t)w; return w >> 16 | (y > 40 ? UP : 0) | (y < -40 ? DOWN : 0); }

static const char *const names[] = {"Continue", "Save here", "Go back", "Exit"};
/* The smoked glass over the dark picture, which shows through */
static void glaze(const uint16_t *dim) {
    memcpy(to, dim, 2 * WIDE * HIGH);
    box(X, Y, W, H, ROUND, mix(glass, accent, 12), 32);                 /* its edge */
    const uint16_t dark = mix(rgb(1, 1, 3), accent, 3);
    for (int j = 1; j < H - 1; j++) for (int i = 1; i < W - 1; i++) {
        const int at = (Y + j) * WIDE + X + i;
        if (inside(i - 1, j - 1, W - 2, H - 2, ROUND - 1) > 16) to[at] = mix(dim[at], dark, j == 1 ? 18 : 26);
    }
}
enum { RISE = 24 };
/* whole: the page holds something else. slides: the panel was lower on it. rise: how far it still has to come up. bar: where the light is, in 16ths of a row. done: the place was just kept */
static void draw(const uint16_t *dim, const uint16_t *glazed, bool whole, bool slides, int rise, int bar, int chosen, uint32_t now, bool done) {
    if (whole) memcpy(to, dim, 2 * WIDE * HIGH);
    else if (slides) for (int y = Y; y < Y + H + RISE; y++) {           /* what the panel left behind, and its corners */
        if (y == Y + rise + ROUND) y += H - 2 * ROUND;
        memcpy(to + y * WIDE + X, dim + y * WIDE + X, 2 * W);
    }
    uint16_t *const page = to;
    to += rise * WIDE;
    for (int j = 0; j < H; j++) {
        int in = 0;
        while (in < ROUND && inside(in, j, W, H, ROUND) < 16) in++;
        memcpy(to + (Y + j) * WIDE + X + in, glazed + (Y + j) * WIDE + X + in, 2 * (W - 2 * in));
    }
    box(ROWS_X, ROWS_Y + bar * ROW / 16, ROW_W, ROW - 4, 7, accent, 32);
    for (int i = 0; i < (can_exit ? 4 : 3); i++) {
        /* The letters turn dark while the light passes them */
        int off = bar - 16 * i; if (off < 0) off = -off;
        const uint16_t color = i == 2 && !kept ? faint : off < 8 ? on_accent : white;
        text(&large, ROWS_X + 12, ROWS_Y + i * ROW + 2, i == 1 && done ? "Saved" : names[i], color, 32);
    }
    /* What it is about: this moment, or the one to go back to */
    const bool here = chosen == 1 && !done;
    box(VIEW_X - 1, VIEW_Y - 1, VIEW_W + 2, VIEW_H + 2, 6, here || kept ? mix(glass, accent, chosen ? 32 : 14) : faint, 32);
    if (here || kept) view(here ? now_view : keep_view(), VIEW_X, VIEW_Y); else box(VIEW_X, VIEW_Y, VIEW_W, VIEW_H, 5, rgb(2, 2, 3), 32);
    const char *say = chosen == 3 ? stayed ? "try again" : kept_on_card ? "place is kept" : kept ? "place is lost" : "no place kept" : here ? kept ? "replaces old" : "this moment" : done ? kept_on_card ? "on the card" : "until power off" : kept ? kept_at == KEPT_ONCE ? "last time" : ago(now - kept_at) : "nothing saved";
    text(&small, VIEW_X + (VIEW_W - (int)strlen(say) * small.step) / 2, VIEW_Y + VIEW_H + 6, say, here || kept ? white : grey, 32);
    to = page;
}

void panel(uint32_t (*buttons)(void), uint32_t now) {
    picture_settle();
    can_exit = to_menu_can(); stayed = false;
    /* The page on the screen, one that is only the dark picture, and one to draw into. The first and the last change places */
    uint16_t *dim = picture_spare(2);
    take(dim);
    to = picture_fourth();
    const uint16_t *glazed = to;
    glaze(dim);
    int shown = 0, chosen = 0, bar = 0, rise = RISE, next = 1, done = 0, drawn = 0, still = 0;
    uint32_t before = ~0u;              /* what is held already doesn't count */
    bool leave = false, back = false;
    while (!leave) {
        const uint32_t pressed = keys(buttons()), new = pressed & ~before;
        before = pressed;
        if (!done) {
            if (new & UP) do chosen = (chosen + 3) % 4; while (!there(chosen));
            if (new & DOWN) do chosen = (chosen + 1) % 4; while (!there(chosen));
            if (new & B) leave = true;
            if (new & A) {
                if (chosen == 1) { keep(now_view, now); done = shown = kept_on_card ? 40 : 100; }
                else if (chosen == 3) leave_for_menu();
                else { leave = true; back = chosen == 2; }
            }
        } else if (!--done || new) leave = true;
        const int aim = 16 * chosen, way = aim - bar;
        bar += way > 2 || way < -2 ? way / 3 + (way > 0) - (way < 0) : way;
        rise -= (rise + 3) / 4;
        /* Both pages have to be as they stay */
        still = way || rise || new || done == shown ? 0 : still + 1;
        if (still > 2) { wait_ms(12); continue; }
        to = picture_spare(next);
        draw(dim, glazed, drawn < 2, drawn < 16, rise, bar, chosen, now, done);
        drawn++;
        picture_turn(next);
        next = next == 1 ? 2 : 1;
    }
    if (back) go_back();
    while (keys(buttons()) & 0xFFFF) wait_ms(16);       /* the game doesn't see these presses */
}
