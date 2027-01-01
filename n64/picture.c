/* The two planes and the window are kept as whole pictures, one byte a pixel: priority, palette and color. Only cells whose entry or tile
   changed are drawn again, when they can be seen. The RDP copies them line by line in its fast mode, four lines a load. It goes over them twice: with a table of
   colors in which everything with priority is clear, and with the opposite. Sprites are loaded straight from the video memory, whose
   tiles have the N64's own format of four bits a pixel. */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "picture.h"
#ifdef SOUND
#include "../sound/ring.h"
#include "sound_out.h"
#endif

picture_t pic;
enum { PLANES = 3, CELLS = 4096 };      /* A, B, window */
static uint8_t pixels[PLANES][CELLS * 64] __attribute__((aligned(64)));
static uint16_t seen[PLANES][CELLS] __attribute__((aligned(16)));
/* For each tile the cells that show it, as a list in both directions. A cell's number is plane * CELLS + place */
#define NONE 0xFFFF
static uint16_t users[2048];
static struct { uint16_t next, prev; } user[PLANES * CELLS];
static int width[PLANES], cells_in[PLANES];
static uint8_t high[PLANES][128];       /* cells with priority in each row */
static uint32_t base[PLANES], shape;
static uint32_t owed[PLANES][CELLS / 32];       /* a bit for each cell that changed since it was drawn: that waits until it can be seen */
static int owed_n;
enum { FEW = 250, SPARE = 100 };        /* so many are drawn without asking: that is less work */
static uint32_t sight[PLANES][128];     /* for each row what can be seen of it, a bit for four cells */
static uint16_t frame[3][320 * 240] __attribute__((aligned(64)));
static uint16_t tlut[2][BANDS][192] __attribute__((aligned(16)));      /* 64 clear colors, those of the band, 64 clear ones */
static uint64_t list[16384] __attribute__((aligned(64)));      /* a new one begins when the RDP is done with the last */
enum { ENOUGH = 16384 - 512 - 128 * BANDS };                    /* from here on only what each band needs */
#define FULL (p - (uint64_t *)UncachedAddr(list) > ENOUGH)
static int turn, shown;
static bool narrow[3];                  /* 256 pixels wide: a Genesis shows them as wide as 320 */
static uint64_t *p;
static uint16_t depth[320 * 240] __attribute__((aligned(64)));     /* only for sprites with priority behind one without */
/* Shadow and highlight: SHADED where the picture gets dark, LIT where a cell has priority, even in its clear pixels */
enum { LIT = 0x2000, EDGE = 0x5000, SHADED = 0x7FFF, LIT_Z = 0x1000 /* as it is in the memory */ };
static uint16_t cells_with_priority[128] __attribute__((aligned(16)));      /* a table of colors: clear without priority */
static uint16_t operators[2][BANDS][48] __attribute__((aligned(16)));       /* for sprites: palette 3 without colors 14 and 15, only 15, only 14 */
static bool masking;                    /* the planes go into `shade`, in the mode with depth */
#define SPRITE_MODE (SOM_CYCLE_1 | SOM_TLUT_RGBA16 | SOM_ALPHACOMPARE_THRESHOLD | SOM_TF0_RGB | SOM_TF1_RGB | SOM_RGBDITHER_NONE | SOM_ALPHADITHER_NONE | SOM_COVERAGE_DEST_ZAP)

#define CMD(op, hi, lo) (*p++ = (uint64_t)((uint32_t)(op) << 24 | (uint32_t)(hi)) << 32 | (uint32_t)(lo))
/* Behind all other code, so that it moves none of it to other places in the cache */
#define LAST __attribute__((noinline, section("last_text")))
#define LAST_DATA __attribute__((section(".gnu.linkonce.b.last")))
static inline uint32_t phys(const void *a) { return (uint32_t)a & 0x1FFFFFFF; }
#define DPC(n) ((volatile uint32_t *)0xA4100000)[n]
#define VI(n) ((volatile uint32_t *)0xA4400000)[n]

/* The RSP draws the cells, see rsp_cells.S. It is loaded once and gets a new list each picture */
DEFINE_RSP_UCODE(rsp_cells);
static uint64_t todo[2 * PLANES * CELLS] __attribute__((aligned(64)));
#define shade todo      /* the RSP is done with its list before the RDP starts, and a new one begins after the RDP */
_Static_assert(sizeof todo >= 2 * 320 * 240);
static uint64_t *q, *cells_at;          /* the end of the list, and the first that the RSP hasn't got yet */
static bool drawing;
enum { PORTION = 450 };                 /* cells, less than 4 ms: then the sound gets its turn */
#define SP(n) ((volatile uint32_t *)0xA4040000)[n]
#define SP_PC (*(volatile uint32_t *)0xA4080000)
#define DMEM ((volatile uint32_t *)0xA4000000)
#define IMEM ((volatile uint32_t *)0xA4001000)
static void cells_wait(void) { WAIT(!(SP(4) & 1), "the RSP, which draws the cells", SP(4), SP_PC); }
static void cells_load(void) {
    cells_wait();
    const uint32_t *a = (const uint32_t *)rsp_cells.code, *b = (const uint32_t *)rsp_cells.data;
    for (int i = 0; i < ((uint8_t *)rsp_cells.code_end - rsp_cells.code + 3) / 4; i++) IMEM[i] = a[i];
    for (int i = 0; i < ((uint8_t *)rsp_cells.data_end - (uint8_t *)rsp_cells.data + 3) / 4; i++) DMEM[i] = b[i];
}
/* Goes on with the cells, when the RSP is free and the sound doesn't need it */
static void cells_step(void) {
    if (!(SP(4) & 1)) return;
    if (drawing) {
        drawing = false;
        pic.rsp += DMEM[3] & 0xFFFFFF;          /* the counter has 24 bits */
#ifdef SOUND
        if (cells_at == q || ring_ahead() < 2) sound_let_in();     /* between two portions only if it is short: the picture would wait */
#endif
    }
#ifdef SOUND
    if (sound_runs()) return;
#endif
    uint32_t n = q - cells_at;
    if (!n) return;
    if (n > PORTION) n = PORTION;
    DMEM[0] = phys(md.vram); DMEM[1] = phys(cells_at); DMEM[2] = 8 * n;
    for (int k = 0; k < PLANES; k++) DMEM[4 + k] = (8 * width[k] - 8) << 20 | 7 << 12 | 7;
    cells_at += n;
    drawing = true;
    SP_PC = 0;
    SP(4) = 0x1 | 0x4 | 0x8 | 0x20 | 0x80;      /* go, no single steps, no interrupt at the end */
}
static inline bool cells_left(void) { return drawing || cells_at != q; }
void md_poll(void) {
    cells_step();
#ifdef SOUND
    ring_feed();
#endif
}
static void cells_start(void) {
    pic.cells = q - (uint64_t *)UncachedAddr(todo);
#ifdef SOUND
    if (!pic.cells) sound_let_in();
#endif
#ifdef PRINT
    /* Nothing may be written beside the planes: all eight rows of each cell */
    for (uint64_t *c = UncachedAddr(todo); c < q; c++) {
        uint32_t k = *c >> 48, at = (uint32_t)*c - phys(pixels[k]);
        assertf(k < PLANES && !(at & 7) && at + 7 * 8 * width[k] + 8 <= sizeof pixels[k], "cell of plane %lu at %lx", k, at);
    }
#endif
    cells_step();
}
static inline void draw(int k, int n, uint32_t e) {
    int wide = width[k];
    *q++ = (uint64_t)(k << 16 | e) << 32 | phys(pixels[k] + (n / wide) * 64 * wide + 8 * (n & (wide - 1)));
}
static void leave(uint32_t id, uint32_t tile) {
    uint32_t a = user[id].prev, b = user[id].next;
    if (a == NONE) users[tile] = b; else user[a].next = b;
    if (b != NONE) user[b].prev = a;
}
static void enter(uint32_t id, uint32_t tile) {
    uint32_t b = users[tile];
    user[id].prev = NONE; user[id].next = b; users[tile] = id;
    if (b != NONE) user[b].prev = id;
}

/* So many new cells that making the list takes long: the RSP starts, and the sound's output goes on */
static uint64_t *looked;
static inline void busy(void) { if (q - looked > 1000) { looked = q; md_poll(); } }
/* Many games write the same tiles again in every frame */
static uint32_t sums[2048];             /* of each tile as it was drawn, 0 for none */
static __attribute__((noinline)) void same_tiles(void) {
    const uint64_t *news = (const uint64_t *)md.tile_new;
    for (int i = 0; i < 256; i++) {
        if (!news[i]) continue;
        for (int t = i * 8; t < i * 8 + 8; t++) {
            if (!md.tile_new[t]) continue;
            const uint32_t *w = (const uint32_t *)(md.vram + t * 32);
            uint32_t sum = 0;
            for (int k = 0; k < 8; k++) sum = (sum ^ w[k]) * 0x9E3779B1u, sum ^= sum >> 15;
            sum |= 1;
            if (sum == sums[t]) md.tile_new[t] = 0; else sums[t] = sum;
        }
    }
}
/* Whether any part of the picture shows the window */
static bool window(void) {
    for (int b = 0; b <= md_bands; b++) { const uint8_t *g = b < md_bands ? md_band[b].reg : md.reg; if (g[17] & 0x9F || g[18] & 0x9F) return true; }
    return false;
}
/* A game may show other maps on a part of the picture, like Gunstar Heroes below its letterbox scenes. A and B are the maps of the most lines.
   One more takes the place of the window, in pictures without one */
enum { THIRD_MAP = 2 };                 /* added to its address: the window has another width */
static uint32_t map_of(const uint8_t *reg, int k) { return k ? (reg[4] & 7) << 13 : (reg[2] & 0x38) << 10; }
static int kept_as(const uint8_t *reg, int k) {
    const uint32_t m = map_of(reg, k);
    return base[k] == m ? k : base[!k] == m ? !k : base[2] == (m | THIRD_MAP) ? 2 : k;
}
static const uint8_t *band_regs(int b) { return b < md_bands ? md_band[b].reg : md.reg; }
static __attribute__((noinline)) void find_maps(uint32_t to[PLANES]) {
    const bool windows = window();
    const uint8_t *g = md.reg;
    for (int b = 0, from = 0, most = 0; b <= md_bands; b++) {
        const int end = b < md_bands ? md_band[b].to : 224;
        if (band_regs(b)[1] & 0x40 && end - from > most) { most = end - from; g = band_regs(b); }
        from = end;
    }
    to[0] = map_of(g, 0); to[1] = map_of(g, 1);
    to[2] = windows ? (md.reg[3] & (md.reg[12] & 1 ? 0x3C : 0x3E)) << 10 : 1;
    if (!windows) for (int b = 0; b <= md_bands; b++) if (band_regs(b)[1] & 0x40) for (int k = 0; k < 2; k++) {
        const uint32_t m = map_of(band_regs(b), k);
        if (m != to[0] && m != to[1]) { to[2] = m | THIRD_MAP; return; }
    }
}
static inline void owe(int k, int c) {
    uint32_t *o = &owed[k][c >> 5], bit = 1u << (c & 31);
    if (!(*o & bit)) { *o |= bit; owed_n++; }
}
static void owe_all(int k, int n) {
    for (int i = 0; i < CELLS / 32; i++) { owed_n -= __builtin_popcount(owed[k][i]); owed[k][i] = 32 * i < n ? ~0u : 0; }
    owed_n += n;
}
static uint32_t across(const uint8_t *reg, int k, int l) {
    int kind = reg[11] & 3;
    return *(uint16_t *)(md.vram + ((reg[13] & 0x3F) << 10) + (kind == 3 ? 4 * l : kind == 2 ? 4 * (l & ~7) : 0) + 2 * k);
}
/* False: each column has a scroll of its own, but all have the same. Then a plane can be drawn as a whole, which is many times faster */
static __attribute__((noinline)) bool uneven(const uint8_t *reg, int k, int y0, int y1) {
    const uint32_t v = md_columns[k], edge = md.reg[12] & 1 ? md_columns[38] & md_columns[39] : 0;
    for (int i = 2 + k; i < (md.reg[12] & 1 ? 40 : 32); i += 2) if (md_columns[i] != v) return true;
    if (edge != v) for (int y = y0; y < y1; y++) if (across(reg, k, y) & 15) return true;        /* the part of a column at the left edge, see columns() */
    return false;
}
/* The same way through the picture as behind() and plane(). Lines with the same scroll are one step */
static __attribute__((noinline)) void find_sight(void) {
    static const uint8_t sizes[4] = {32, 64, 64, 128};
    const uint32_t n = sizes[md.reg[16] & 3] / 4, h = sizes[md.reg[16] >> 4 & 3], all = n == 32 ? ~0u : (1u << n) - 1;
    const uint32_t *up = (const uint32_t *)md.line_vs;
    memset(sight, 0, sizeof sight);
    for (int b = 0, from = 0, end; b <= md_bands; b++, from = end) {
        const uint8_t *g = band_regs(b);
        end = b < md_bands ? md_band[b].to : 224;
        if (!(g[1] & 0x40)) continue;
        uint32_t *rows[2] = {sight[kept_as(g, 0)], sight[kept_as(g, 1)]};
        bool all_of[2] = {false, false};
        if (g[11] & 4) for (int k = 0; k < 2; k++) if (uneven(g, k, from, end)) { all_of[k] = true; memset(rows[k], 0xFF, sizeof sight[0]); }
        if (!all_of[0] || !all_of[1]) {
            static const uint8_t each[4] = {0, 0, 0xF8, 0xFF};      /* the lines that have a scroll of their own, see across() */
            const uint32_t *table = (const uint32_t *)(md.vram + ((g[13] & 0x3F) << 10)), which = each[g[11] & 3];
            for (int l = from, to; l < end; l = to) {
                const uint32_t v = up[l], s = table[l & which];
                for (to = l + 1; to < end && up[to] == v && table[to & which] == s; to++) {}
                for (int k = 0; k < 2; k++) if (!all_of[k]) {
                    const uint32_t left = (-(k ? s & 0xFFFF : s >> 16) >> 5) & (n - 1), y = l + (k ? v & 0xFFFF : v >> 16);
                    const uint32_t seen_ = n == 8 ? all : (0x7FF << left | 0x3FF >> (n - 1 - left)) & all;
                    for (uint32_t r = y >> 3; r <= (y + to - l - 1) >> 3; r++) rows[k][r & (h - 1)] |= seen_;
                }
            }
        }
        if (base[2] & THIRD_MAP || base[2] == 1) continue;
        int y = (g[18] & 31) * 8, y0 = from, y1 = end;
        if (y < y0) y = y0;
        if (y > y1) y = y1;
        if (!(g[17] & 0x9F)) { if (g[18] & 0x80) y0 = y; else y1 = y; }     /* no columns beside the whole lines */
        for (int r = y0 >> 3; y0 < y1 && r <= (y1 - 1) >> 3; r++) sight[2][r] = ~0u;
    }
}
static inline void draw_word(int k, int i, uint32_t some) {
    owed[k][i] &= ~some;
    for (; some; some &= some - 1, owed_n--) { const int c = 32 * i + __builtin_ctz(some); draw(k, c, seen[k][c]); }
}
static __attribute__((noinline)) void draw_owed(void) {
    const bool few = owed_n <= FEW;
    const int before = owed_n;
    if (!few) find_sight();
    for (int k = 0; k < PLANES && owed_n; k++) for (int i = 0, per = width[k] / 32, r = 0; i < cells_in[k] / 32; r++) {
        uint32_t see = few ? ~0u : sight[k][r];
        for (int e = i + per; i < e; i++, see >>= 8) {
            if (!owed[k][i] || !(see & 0xFF)) continue;
            uint32_t m = see & 0xFF;
            m = (m | m << 12) & 0x000F000F;
            m = (m | m << 6) & 0x03030303;
            draw_word(k, i, owed[k][i] & ((m | m << 3) & 0x11111111) * 15);
        }
        busy();
    }
    /* With little to do some of the others are drawn as well, until nobody has to ask */
    if (before - owed_n < FEW) for (int k = 0, n = owed_n - SPARE; k < PLANES && owed_n; k++)
        for (int i = 0; i < cells_in[k] / 32 && owed_n > n; i++) if (owed[k][i]) draw_word(k, i, owed[k][i]);
}
static void planes(void) {
    static const uint8_t sizes[4] = {32, 64, 64, 128};
    uint32_t to[PLANES];
    find_maps(to);
    int wide = sizes[md.reg[16] & 3], tall = sizes[md.reg[16] >> 4 & 3];
    if (tall * wide > CELLS) tall = CELLS / wide;
    uint32_t now = md.reg[16] | (md.reg[12] & 1) << 8;
    same_tiles();
    /* The maps */
    for (int k = 0; k < PLANES; k++) {
        if (to[k] == 1) {
            for (int c = 0; c < cells_in[k]; c++) leave(k * CELLS + c, seen[k][c] & 0x7FF);
            if (cells_in[k]) owe_all(k, 0);
            cells_in[k] = 0; base[k] = 1;
            continue;
        }
        const uint16_t *map = (const uint16_t *)(md.vram + (to[k] & ~THIRD_MAP));
        if (base[k] != to[k] || shape != now) {
            for (int c = 0; c < cells_in[k]; c++) leave(k * CELLS + c, seen[k][c] & 0x7FF);
            base[k] = to[k];
            const bool is_window = k == 2 && !(to[k] & THIRD_MAP);
            width[k] = is_window ? md.reg[12] & 1 ? 64 : 32 : wide;
            cells_in[k] = width[k] * (is_window ? 32 : tall);
            memset(high[k], 0, sizeof high[k]);
            for (int c = 0; c < cells_in[k]; c++) {
                uint32_t e = seen[k][c] = map[c];
                high[k][c / width[k]] += e >> 15;
                enter(k * CELLS + c, e & 0x7FF);
            }
            owe_all(k, cells_in[k]);
        } else for (int u = 0; u < cells_in[k] / 16; u++) {
            if (!md.tile_new[(to[k] >> 5) + u]) continue;
            for (int c = u * 16; c < u * 16 + 16; c++) {
                uint32_t e = map[c], old = seen[k][c];
                if (e == old) continue;
                seen[k][c] = e;
                high[k][c / width[k]] += (e >> 15) - (old >> 15);
                if ((e ^ old) & 0x7FF) { leave(k * CELLS + c, old & 0x7FF); enter(k * CELLS + c, e & 0x7FF); }
                owe(k, c);
            }
        }
    }
    shape = now;
    /* The tiles, and the cells that show them */
    uint64_t *news = (uint64_t *)md.tile_new;
    for (int i = 0; i < 256; i++) {
        if (!news[i]) continue;
        for (int t = i * 8; t < i * 8 + 8; t++) if (md.tile_new[t]) {
            data_cache_hit_writeback(md.vram + t * 32, 32);
            pic.tiles++;
            for (uint32_t id = users[t]; id != NONE; id = user[id].next) owe(id / CELLS, id % CELLS);
        }
        news[i] = 0;
    }
    if (owed_n) draw_owed();
}

static void mode(uint64_t bits) { CMD(0x27, 0, 0); *p++ = 0xEFull << 56 | bits; }
static void colors(int band, bool prio) {
    CMD(0x27, 0, 0); CMD(0x28, 0, 0); CMD(0x26, 0, 0);
    CMD(0x3D, 2 << 19, phys(tlut[turn][band] + (prio ? 0 : 64)));
    CMD(0x35, 0x100, 7 << 24);
    CMD(0x30, 0, 7 << 24 | 127 << 14);
}

static __attribute__((noinline)) void load_operators(int band) {
    CMD(0x28, 0, 0); CMD(0x26, 0, 0);
    CMD(0x3D, 2 << 19, phys(operators[turn][band]));
    CMD(0x35, 0x180, 7 << 24);
    CMD(0x30, 0, 7 << 24 | 47 << 14);
}
/* A part of a picture whose texture is loaded. The copy mode draws the last column and line too, and four pixels a step */
static void part(int x0, int x1, int y0, int y1, int s, int t) {
    int last = masking ? 0 : 1;
    CMD(0x24, (x1 - last) << 14 | (y1 - last + 8) << 2, x0 << 14 | (y0 + 8) << 2);
    *p++ = (uint64_t)((uint32_t)s << 21 | (uint32_t)(t << 5 & 0xFFFF)) << 32 | (masking ? 1 : 4) << 26 | 1 << 10;
}
/* Every 16 pixels have a vertical scroll of their own. False: all have the same, or the lines differ too much for a list this long */
static __attribute__((noinline)) bool columns(const uint8_t *reg, int k, int w, int h, int x0, int x1, int y0, int y1, bool prio) {
    if (!uneven(reg, k, y0, y1)) return false;
    const int at = kept_as(reg, k);
    int runs = 1;
    for (int y = y0 + 1; y < y1; y++) runs += across(reg, k, y) != across(reg, k, y - 1);
    if (runs > 10) return false;
    CMD(0x28, 0, 0);
    CMD(0x3D, 2 << 21 | 1 << 19 | (w - 1), phys(pixels[at]));
    CMD(0x35, 2 << 21 | 1 << 19 | 2 << 9, 0);
    for (int y = y0, end; y < y1; y = end) {
        uint32_t s = across(reg, k, y);
        for (end = y + 1; end < y1 && across(reg, k, end) == s; end++) {}
        for (int c = -1; c < 20; c++) {
            int left = (int)(s & 15) + 16 * c, from = left < x0 ? x0 : left, to = left + 16 > x1 ? x1 : left + 16;
            if (from >= to) continue;
            /* The part of a column at the left edge has no scroll of its own */
            uint32_t up = c >= 0 ? md_columns[2 * c + k] : md.reg[12] & 1 ? md_columns[38] & md_columns[39] : 0;
            int u = (left - s) & (w - 1);
            for (int l = y, n; l < end; l += n) {
                int v = (l + up) & (h - 1);
                n = end - l < 128 ? end - l : 128;
                if (n > h - v) n = h - v;
                bool any = !prio;
                for (int r = v >> 3; r <= (v + n - 1) >> 3; r++) any |= high[at][r];
                if (!any || FULL) continue;
                CMD(0x26, 0, 0);
                CMD(0x34, u << 14 | v << 2, (u + 15) << 14 | (v + n - 1) << 2);
                part(from, to, l, l + n, u + from - left, v);
            }
        }
    }
    return true;
}

/* Not in plane(), which has no room to grow in its place in the cache */
static __attribute__((noinline)) int plane_from(const uint8_t *reg, int k, int w) {
    const int at = k < 2 ? kept_as(reg, k) : k;
    CMD(0x28, 0, 0);
    CMD(0x3D, 2 << 21 | 1 << 19 | (w - 1), phys(pixels[at]));
    CMD(0x35, 2 << 21 | 1 << 19 | (w / 8) << 9, 0 << 24 | __builtin_ctz(w) << 4);
    return at;
}
/* Columns x0 to x1 and lines y0 to y1 of a plane that is `w` pixels wide and `h` high */
static void plane(const uint8_t *reg, int k, int w, int h, int x0, int x1, int y0, int y1, bool prio) {
    if (k < 2 && reg[11] & 4 && columns(reg, k, w, h, x0, x1, y0, y1, prio)) return;
    const int at = plane_from(reg, k, w), lines = 2048 / w;
    for (int y = y0; y < y1 && !FULL; ) {
        int v[8], s[8], n = 0;
        for (; n < lines && y + n < y1; n++) {
            int l = y + n;
            if (k == 2) { v[n] = l; s[n] = 0; }
            else {
                v[n] = (l + md.line_vs[l][k]) & (h - 1);
                s[n] = -across(reg, k, l);
            }
            if (n && v[n] != v[0] + n) break;
        }
        if (!prio || high[at][v[0] >> 3] || high[at][v[n - 1] >> 3]) {
            CMD(0x26, 0, 0);
            CMD(0x34, v[0] << 2, (w - 1) << 14 | (v[0] + n - 1) << 2);
            for (int i = 0, j; i < n; i = j) {
                for (j = i + 1; j < n && s[j] == s[i]; j++) {}
                part(x0, x1, y + i, y + j, (s[i] + x0) & (w - 1), v[0] + i);
            }
        }
        y += n;
    }
}

/* Goes through the chain once and finds the lines on which each sprite is seen. A line shows 20 sprites and 320 pixels, 16 and 256 in
   the narrow mode. A sprite at 0 hides the later ones on its lines, if one that is not at 0 came before. The sprite that crosses the
   limit of pixels is drawn whole here. */
static struct { uint8_t at; bool depth; uint8_t kinds; uint32_t lines; } chain[160];     /* kinds: of pixels, in palette 3 of a picture with shadow and highlight */
enum { PLAIN = 1, SHADOW = 2, HIGHLIGHT = 4, OPERATES = SHADOW | HIGHLIGHT };
static int chained, veiled;
static const uint16_t *table;            /* the sprite table. After a change in the middle of the picture a copy: the 80 from before, then the others */
static uint32_t line[224];
static void chain_of(int link, int y0, int y1) {
    enum { ONE = 1 << 10, COUNT = 31 << 10, HIDE = 1 << 15, SEEN = 1 << 16 };
    bool wide = md.reg[12] & 1;
    int first = link, most = wide ? 80 : 64, pixels = wide ? 320 : 256;
    uint32_t count = (wide ? 20 : 16) * ONE;
    for (int i = 0; i < most; i++) {
        const uint16_t *s = table + 4 * link;
        int y = (s[0] & 0x1FF) - 128, h = 8 * ((s[1] >> 8 & 3) + 1), x = s[3] & 0x1FF, w = 8 * ((s[1] >> 10 & 3) + 1);
        uint32_t seen = 0;
        for (int l = y < y0 ? y0 - y : 0; l < h && y + l < y1; l++) {
            uint32_t v = line[y + l];
            if ((v & COUNT) >= count || (v & 1023) >= pixels) continue;
            if (!x && v & SEEN) v |= HIDE;
            if (x) v |= SEEN;
            if (!(v & HIDE)) seen |= 1u << l;
            line[y + l] = v + ONE + w;
        }
        if (seen && x + w > 128 && x < 128 + (wide ? 320 : 256)) chain[chained].at = link, chain[chained].depth = false, chain[chained++].lines = seen;
        link = s[1] & 0x7F;
        if (!link || link >= most) break;
        link += first;
    }
}
static void find_sprites(void) {
    static uint16_t both_tables[640];
    table = (const uint16_t *)(md.vram + ((md.reg[5] & (md.reg[12] & 1 ? 0x7E : 0x7F)) << 9));
    memset(line, 0, sizeof line);
    chained = 0;
    if (md_table_to) {
        memcpy(both_tables, md_table, sizeof md_table); memcpy(both_tables + 320, table, sizeof md_table);
        table = both_tables;
        chain_of(0, 0, md_table_to); chain_of(80, md_table_to, 224);
    } else chain_of(0, 0, 224);
    const uint16_t *t = table;
    /* The front sprite hides the ones behind it even without priority over the planes. It then leaves its depth for them */
    veiled = 0;
    for (int j = 1; j < chained; j++) {
        const uint16_t *b = t + 4 * chain[j].at;
        if (!(b[2] >> 15)) continue;
        int by = b[0] & 0x1FF, bh = 8 * ((b[1] >> 8 & 3) + 1), bx = b[3] & 0x1FF, bw = 8 * ((b[1] >> 10 & 3) + 1);
        for (int i = 0; i < j; i++) {
            const uint16_t *a = t + 4 * chain[i].at;
            int ay = a[0] & 0x1FF, ax = a[3] & 0x1FF;
            if (a[2] >> 15 || ay >= by + bh || by >= ay + 8 * ((a[1] >> 8 & 3) + 1) || ax >= bx + bw || bx >= ax + 8 * ((a[1] >> 10 & 3) + 1)) continue;
            chain[i].depth = chain[j].depth = true; veiled++;
        }
    }
}

/* Color 15 of palette 3 makes a shadow and 14 a highlight. Most sprites have only some of the kinds, and each is drawn on its own */
static LAST void find_kinds(void) {
    for (int n = 0; n < chained; n++) {
        const uint16_t *s = table + 4 * chain[n].at;
        uint32_t plain = 0, shadow = 0, high = 0;
        chain[n].kinds = PLAIN;
        if ((s[2] >> 13 & 3) != 3) continue;
        int same = 0;                   /* one tile often comes several times */
        while (same < n && (((table[4 * chain[same].at + 2] ^ s[2]) & 0x67FF) || ((table[4 * chain[same].at + 1] ^ s[1]) & 0x0F00))) same++;
        if (same < n) { chain[n].kinds = chain[same].kinds; continue; }
        for (int i = 0, all = ((s[1] >> 10 & 3) + 1) * ((s[1] >> 8 & 3) + 1); i < all && !(plain && shadow && high); i++) {
            const uint32_t *t = (const uint32_t *)(md.vram + ((s[2] + i) & 0x7FF) * 32);
            for (int k = 0; k < 8; k++) {
                const uint32_t v = t[k], top = v & v << 1 & v << 2 & 0x88888888;       /* 14 and 15 */
                shadow |= top & v << 3;
                high |= top & ~(v << 3);
                plain |= (v | v << 1 | v << 2 | v << 3) & 0x88888888 & ~top;
            }
        }
        chain[n].kinds = (plain ? PLAIN : 0) | (shadow ? SHADOW : 0) | (high ? HIGHLIGHT : 0);
    }
}

/* Far depth where a sprite may be hidden, still in fill mode */
static void depths(uint32_t picture) {
    if (!veiled) return;
    const uint16_t *t = table;
    CMD(0x27, 0, 0);
    CMD(0x3F, 2 << 19 | 319, phys(depth));
    CMD(0x37, 0, 0xFFFCFFFC);
    for (int n = 0; n < chained; n++) {
        const uint16_t *s = t + 4 * chain[n].at;
        if (!chain[n].depth || !(s[2] >> 15)) continue;
        int y = (s[0] & 0x1FF) - 128, x = (s[3] & 0x1FF) - 128, x1 = x + 8 * ((s[1] >> 10 & 3) + 1), y1 = y + 8 * ((s[1] >> 8 & 3) + 1);
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x1 > 320) x1 = 320;
        if (y1 > 224) y1 = 224;
        CMD(0x36, (x1 - 1) << 14 | (y1 + 7) << 2, x << 14 | (y + 8) << 2);
    }
    CMD(0x27, 0, 0);
    CMD(0x3F, 2 << 19 | 319, picture);
    CMD(0x3E, 0, phys(depth));
}

/* With the palette `colors` of the 16 in the table: a sprite's parts that have the lines `lines` */
static void sprite(const uint16_t *s, uint32_t lines, int colors) {
    uint32_t e = s[2];
    int y = (s[0] & 0x1FF) - 128, x = (s[3] & 0x1FF) - 128, w = (s[1] >> 10 & 3) + 1, h = 8 * ((s[1] >> 8 & 3) + 1);
    CMD(0x27, 0, 0);
    CMD(0x35, 2 << 21 | 0 << 19 | 1 << 9, 2 << 24 | colors << 20);
    CMD(0x32, 0, 2 << 24 | 7 << 14 | (w * h - 1) << 2);
    for (int top = 0, end; lines >> top; top = end) {
        top += __builtin_ctz(lines >> top);
        for (end = top; end < h && lines >> end & 1; end++) {}
        for (int c = 0; c < w; c++) {
            int from = e & 0x800 ? w - 1 - c : c, left = x + 8 * c, cut = left < 0 ? -left : 0;
            if (left >= 320 || cut >= 8) continue;
            int s0 = e & 0x800 ? 7 - cut : cut, t0 = from * h + (e & 0x1000 ? h - 1 - top : top);
            CMD(0x24, (left + 8) << 14 | (y + end + 8) << 2, 2 << 24 | (left + cut) << 14 | (y + top + 8) << 2);
            *p++ = (uint64_t)((uint32_t)s0 << 21 | (uint32_t)t0 << 5) << 32 | (uint32_t)(e & 0x800 ? 0xFC00 : 0x0400) << 16 | (e & 0x1000 ? 0xFC00 : 0x0400);
        }
        if (end == 32) break;
    }
}
#define COMBINE(c) (*p++ = 0x3Cull << 56 | ((c) & 0x00FFFFFFFFFFFFFFull))
#define DRAWN RDPQ_COMBINER1((ZERO, ZERO, ZERO, TEX0), (ZERO, ZERO, ZERO, TEX0))
#define BLEND (SOM_BLENDING | SOM_READ_ENABLE | RDPQ_BLENDER((IN_RGB, IN_ALPHA, MEMORY_RGB, INV_MUX_ALPHA)))
enum { HALF = 0x80, THIRD = 0x55 };

/* The pixels of a sprite that make a shadow or a highlight: into the mask, or with priority at once. Apart, as sprites() can't grow in its place */
static LAST void shading_sprite(const uint16_t *s, uint32_t lines, int kinds, bool deep) {
    if (masking) {
        if (kinds & SHADOW) { CMD(0x2E, 0, (uint32_t)SHADED << 16); sprite(s, lines, 9); CMD(0x27, 0, 0); }
        if (kinds & HIGHLIGHT) { CMD(0x2E, 0, (uint32_t)LIT << 16); sprite(s, lines, 10); }
        return;
    }
    const uint64_t was = SPRITE_MODE | (deep ? SOM_ZSOURCE_PRIM | SOM_Z_COMPARE : 0);
    mode(was | BLEND);
    COMBINE(RDPQ_COMBINER1((ZERO, ZERO, ZERO, TEX0), (TEX0, ZERO, PRIM, ZERO)));
    if (kinds & SHADOW) { CMD(0x3A, 0, HALF); sprite(s, lines, 9); CMD(0x27, 0, 0); }
    if (kinds & HIGHLIGHT) { CMD(0x3A, 0, THIRD); sprite(s, lines, 10); }
    mode(was);
    COMBINE(DRAWN);
}

/* The last in the chain first, on the lines y0 to y1. In a picture with shadow and highlight colors 14 and 15 of palette 3 only change what
   is behind them. In sprites without priority they do that in `shade`. Those with priority make it darker or lighter at once */
static void sprites(int y0, int y1, bool prio, bool shading) {
    bool deep = false;
    const uint16_t *t = table;
    for (int n = chained; n--; ) {
        const uint16_t *s = t + 4 * chain[n].at;
        uint32_t e = s[2];
        const int kinds = shading ? chain[n].kinds : PLAIN;
        const bool operates = kinds & OPERATES;
        if ((e >> 15) != prio || !(masking ? operates : kinds & PLAIN || (operates && prio))) continue;
        int y = (s[0] & 0x1FF) - 128, w = (s[1] >> 10 & 3) + 1, h = 8 * ((s[1] >> 8 & 3) + 1);
        uint32_t lines = chain[n].lines;
        if (y < y0) lines = y0 - y < 32 ? lines >> (y0 - y) << (y0 - y) : 0;
        if (y1 - y < 32) lines = y1 > y ? lines & ((1u << (y1 - y)) - 1) : 0;
        if (!lines || FULL) continue;
        pic.sprites++;
        if (!masking && chain[n].depth != deep) {
            deep = chain[n].depth;
            mode(SPRITE_MODE | (deep ? SOM_ZSOURCE_PRIM | (prio ? SOM_Z_COMPARE : SOM_Z_WRITE) : 0));
            CMD(0x2E, 0, (prio ? 0x4000u : 0x1000u) << 16);
        }
        CMD(0x28, 0, 0); CMD(0x26, 0, 0);
        CMD(0x3D, 2 << 21 | 1 << 19 | 3, phys(md.vram + (e & 0x7FF) * 32));
        CMD(0x35, 2 << 21 | 1 << 19 | 1 << 9, 1 << 24);
        CMD(0x34, 0, 1 << 24 | 3 << 14 | (w * h - 1) << 2);
        if (!masking && kinds & PLAIN) sprite(s, lines, operates ? 8 : e >> 13 & 7);
        if (masking || (operates && prio)) shading_sprite(s, lines, kinds, deep);
    }
}

/* The planes on the lines y0 to y1, which have these registers */
static void behind(const uint8_t *reg, int y0, int y1, bool prio, void (*layer)(const uint8_t *, int, int, int, int, int, int, int, bool)) {
    static const uint8_t sizes[4] = {32, 64, 64, 128};
    int w = 8 * sizes[md.reg[16] & 3], h = 8 * sizes[md.reg[16] >> 4 & 3], ww = md.reg[12] & 1 ? 512 : 256, shown = md.reg[12] & 1 ? 320 : 256;
    layer(reg, 1, w, h, 0, shown, y0, y1, prio);
    /* The window takes the place of plane A: whole lines, and beside them whole columns */
    int wy = (reg[18] & 31) * 8, wx = (reg[17] & 31) * 16;
    if (wy < y0) wy = y0;
    if (wy > y1) wy = y1;
    if (wx > shown) wx = shown;
    int full0 = reg[18] & 0x80 ? wy : y0, full1 = reg[18] & 0x80 ? y1 : wy, rest0 = reg[18] & 0x80 ? y0 : wy, rest1 = reg[18] & 0x80 ? wy : y1;
    if (full0 < full1) layer(reg, 2, ww, 256, 0, shown, full0, full1, prio);
    if (rest0 < rest1) {
        int a0 = reg[17] & 0x80 ? 0 : wx, a1 = reg[17] & 0x80 ? wx : shown, b0 = reg[17] & 0x80 ? wx : 0, b1 = reg[17] & 0x80 ? shown : wx;
        if (a0 < a1) layer(reg, 0, w, h, a0, a1, rest0, rest1, prio);
        if (b0 < b1) layer(reg, 2, ww, 256, b0, b1, rest0, rest1, prio);
    }
}
static bool shades(const uint8_t *reg) { return reg[12] & 8 && reg[1] & 0x40; }
static void both(const uint8_t *reg, int band, int y0, int y1, bool prio) {
    colors(band, prio);
    if (shades(reg)) load_operators(band);
    CMD(0x39, 0, 1);
    mode(SOM_CYCLE_COPY | SOM_TLUT_RGBA16 | SOM_ALPHACOMPARE_THRESHOLD);
    behind(reg, y0, y1, prio, plane);
    mode(SPRITE_MODE);
    COMBINE(DRAWN);
    sprites(y0, y1, prio, shades(reg));
}
static void fill(int x0, int x1, int y0, int y1) { if (!FULL) CMD(0x36, (x1 - 1) << 14 | (y1 + 7) << 2, x0 << 14 | (y0 + 8) << 2); }
/* Where the lines of a band may get dark: a bit for each cell of the screen, in rows of 8 lines. Nothing has to be done elsewhere. First a
   plane's cells with priority are noted for each line, then they are drawn where the band has something dark */
static LAST_DATA uint64_t lit[224], dark[28 + BANDS];
static LAST_DATA int dark_n;
static LAST_DATA const uint64_t *dark_row;        /* of this band, for line 0 of the screen */
static LAST_DATA bool noting;
static uint64_t cells_of(int from, int to) { return from < to ? ((1ull << (to - from)) - 1) << from : 0; }
static LAST void lit_part(int x0, int x1, int y0, int y1) {
    if (noting) {
        const uint64_t m = cells_of((x0 + 7) >> 3, x1 >> 3);
        for (int y = y0; y < y1; y++) lit[y] |= m;
        return;
    }
    const uint64_t m = cells_of(x0 >> 3, (x1 + 7) >> 3);
    for (int r = y0 >> 3; r <= (y1 - 1) >> 3; r++) if (dark_row[r] & m) { fill(x0, x1, y0, y1); return; }
}
static LAST bool find_dark(int y0, int y1) {
    uint64_t *row = dark + dark_n - (y0 >> 3), any = 0;
    dark_row = row;
    for (int r = y0 >> 3; r <= (y1 - 1) >> 3; r++, dark_n++) {
        uint64_t m = ~0ull;
        for (int y = r * 8 < y0 ? y0 : r * 8; y < y1 && y < r * 8 + 8; y++) m &= lit[y];
        row[r] = ~m & cells_of(0, 40);
    }
    for (int n = 0; n < chained; n++) {
        const uint16_t *s = table + 4 * chain[n].at;
        if (!(chain[n].kinds & OPERATES) || s[2] >> 15) continue;
        int y = (s[0] & 0x1FF) - 128, x = (s[3] & 0x1FF) - 128, to = y + 8 * ((s[1] >> 8 & 3) + 1), x1 = x + 8 * ((s[1] >> 10 & 3) + 1);
        if (y < y0) y = y0;
        if (to > y1) to = y1;
        if (x < 0) x = 0;
        if (x1 > 320) x1 = 320;
        for (int r = y >> 3; y < to && r <= (to - 1) >> 3; r++) row[r] |= cells_of(x >> 3, (x1 + 7) >> 3);
    }
    for (int r = y0 >> 3; r <= (y1 - 1) >> 3; r++) any |= row[r];
    return any;
}
/* The dark cells as rectangles. `more`: a mode that doesn't draw the last column and line, unlike the fill mode */
static LAST void each_dark(const uint64_t *row, int y0, int y1, int more) {
    for (int r = y0 >> 3, end, last = (y1 - 1) >> 3; r <= last; r = end) {
        for (end = r + 1; end <= last && row[end] == row[r]; end++) {}
        const int from = r * 8 < y0 ? y0 : r * 8, to = end * 8 > y1 ? y1 : end * 8;
        uint64_t m = row[r];
        for (int c = 0; m >> c; c++) {
            if (!(m >> c & 1)) continue;
            int c1 = c;
            while (m >> c1 & 1) c1++;
            if (!FULL) CMD(0x36, (c1 * 8 - 1 + more) << 14 | (to + 7 + more) << 2, c * 8 << 14 | (from + 8) << 2);
            c = c1;
        }
    }
}
/* In fill mode: the cells of a plane that have priority. The same way through the plane as plane() */
static __attribute__((noinline)) void light(const uint8_t *reg, int k, int w, int h, int x0, int x1, int y0, int y1, bool prio) {
    (void)prio;
    if (k < 2 && reg[11] & 4 && uneven(reg, k, y0, y1)) return;      /* uneven_plane() */
    const int at = k < 2 ? kept_as(reg, k) : k, all = w / 8;
    for (int y = y0, n, from = y0; y < y1; y += n) {        /* whole lines wait from `from` on */
        const int v = k == 2 ? y : (y + md.line_vs[y][k]) & (h - 1), s = k == 2 ? 0 : -across(reg, k, y) & (w - 1), row = v >> 3;
        for (n = 1; y + n < y1 && (v + n) >> 3 == row && (k == 2 || (((y + n + md.line_vs[y + n][k]) & (h - 1)) == v + n && (-across(reg, k, y + n) & (w - 1)) == s)); n++) {}
        const int lit = high[at][row];
        if (lit == all) { if (y + n == y1) lit_part(x0, x1, from, y1); continue; }
        if (from < y) lit_part(x0, x1, from, y);
        from = y + n;
        if (!lit) continue;
        const uint16_t *e = seen[at] + row * all;
        for (int x = x0, c = (x0 + s) >> 3, next = x0 + 8 - ((x0 + s) & 7), since = -1; ; x = next, next += 8, c++) {
            const bool on = x < x1 && e[c & (all - 1)] >> 15;
            if (on && since < 0) since = x;
            if (!on && since >= 0) { lit_part(since, x, y, y + n); since = -1; }
            if (x >= x1) break;
        }
    }
}
static void uneven_plane(const uint8_t *reg, int k, int w, int h, int x0, int x1, int y0, int y1, bool prio) {
    if (k < 2 && uneven(reg, k, y0, y1)) plane(reg, k, w, h, x0, x1, y0, y1, prio);
}
/* Before anything else is in the picture: where these lines get dark. What it draws into the picture is covered later */
static __attribute__((noinline)) void mask(const uint8_t *reg, int band, int y0, int y1, uint32_t picture) {
    memset(lit + y0, 0, (y1 - y0) * sizeof *lit);
    noting = true; behind(reg, y0, y1, true, light); noting = false;
    if (!find_dark(y0, y1)) return;
    CMD(0x27, 0, 0);
    CMD(0x3F, 2 << 19 | 319, phys(shade));
    mode(SOM_CYCLE_FILL);
    CMD(0x37, 0, 0xFFFCFFFC);
    each_dark(dark_row, y0, y1, 0);
    CMD(0x27, 0, 0);
    CMD(0x37, 0, LIT_Z << 16 | LIT_Z);
    behind(reg, y0, y1, true, light);
    CMD(0x27, 0, 0);
    CMD(0x3F, 2 << 19 | 319, picture);
    CMD(0x3E, 0, phys(shade));
    CMD(0x28, 0, 0);
    CMD(0x3D, 2 << 19, phys(cells_with_priority));
    CMD(0x35, 0x100, 7 << 24);
    CMD(0x30, 0, 7 << 24 | 127 << 14);
    load_operators(band);
    CMD(0x39, 0, 1);
    mode(SPRITE_MODE | SOM_ZSOURCE_PRIM | SOM_Z_WRITE);
    COMBINE(DRAWN);
    CMD(0x2E, 0, (uint32_t)LIT << 16);
    masking = true;
    if (reg[11] & 4) behind(reg, y0, y1, true, uneven_plane);
    sprites(y0, y1, false, true);
    masking = false;
}
/* All that is drawn so far without priority gets half as bright */
static __attribute__((noinline)) void darken(int y0, int y1) {
    const uint64_t *row = dark + dark_n - (y0 >> 3);
    uint64_t any = 0;
    for (int r = y0 >> 3; r <= (y1 - 1) >> 3; r++, dark_n++) any |= row[r];
    if (!any) return;
    CMD(0x27, 0, 0);
    CMD(0x3E, 0, phys(shade));
    mode(SOM_CYCLE_1 | SOM_RGBDITHER_NONE | SOM_ALPHADITHER_NONE | SOM_COVERAGE_DEST_ZAP | SOM_ZSOURCE_PRIM | SOM_Z_COMPARE | BLEND);
    COMBINE(RDPQ_COMBINER1((ZERO, ZERO, ZERO, ZERO), (ZERO, ZERO, ZERO, PRIM)));
    CMD(0x3A, 0, HALF);
    CMD(0x2E, 0, (uint32_t)EDGE << 16);
    each_dark(row, y0, y1, 1);
    CMD(0x27, 0, 0);
    CMD(0x3E, 0, phys(depth));
}

#define MI(n) ((volatile uint32_t *)0xA4300000)[n]
static bool running;
__attribute__((noinline)) void rdp_wait(void) {
    uint32_t t = TICKS_READ();
    /* The end of the list sets the interrupt flag. The busy bits of the status can be set before any list ran */
    WAIT(running && !(MI(2) & 0x20), "the RDP, which draws the picture", DPC(3), DPC(2));
    running = false;
    pic.wait = TICKS_READ() - t;
    pic.rdp = DPC(6);
}

/* The screen takes a new address at once, also in the middle of a picture. So trap.S changes it, in the gap between two fields, once the RDP is done */
enum { FIRST_LINE = 0x25, LAST_LINE = 0x1FF };          /* in half lines, as in VI(10). trap.S knows them too */
volatile struct { uint32_t at, scale; } field_next, field_drawn;    /* the picture for the next gap, and the one the RDP draws, which comes after it. 0: none */
volatile uint32_t field_on;                                         /* on the screen */
uint32_t picture_unseen;
static uint32_t scale_of(int n) { return narrow[n] ? 0x19A : 0x200; }
/* For the next picture, while the RDP is still */
static __attribute__((noinline)) int free_one(void) {
    disable_interrupts();
    if (field_drawn.at) {
        if (field_next.at) picture_unseen++;            /* the third in one field */
        field_next.scale = field_drawn.scale; field_next.at = field_drawn.at;
        field_drawn.at = 0;
    }
    int n = 0;
    while (phys(frame[n]) == field_on || phys(frame[n]) == field_next.at) n++;
    enable_interrupts();
    return n;
}
/* How far the screen is past the start of the gap between two fields, in ticks. Below 0: it is still to come */
int32_t picture_phase(void) {
    const int32_t all = (VI(6) & 0x3FF) + 1;
    int32_t past = (int32_t)(VI(4) & 0x3FF) - (LAST_LINE + 3);
    if (past < -all / 2) past += all;
    return past * (FIELD / all);
}
/* Waits until the last picture is on the screen, and the one before isn't any more */
void picture_settle(void) {
    rdp_wait();
    WAIT(field_next.at || field_drawn.at, "the screen", VI(4), field_next.at);
}
bool picture(void) {
#ifdef NODRAW
    return false;               /* for the profiler, which stops at this picture's width */
#endif
    /* The RDP may still read what changes now */
    rdp_wait();
    uint32_t t = TICKS_READ();
    static uint32_t most = 2 * PORTION;
    if (cells_left()) { md_poll(); return false; }
    pic.cells = pic.tiles = pic.sprites = pic.rsp = 0;
    q = cells_at = looked = UncachedAddr(todo);
    planes();
    cells_start();
    uint32_t t1 = TICKS_READ();
    if (q - cells_at > most && !pic.whole) { most *= 2; return false; }    /* more each time, so that it ends */
    most = 2 * PORTION;
    turn ^= 1;
    p = UncachedAddr(list);
    #define REG(b) ((b) < md_bands ? md_band[b].reg : md.reg)
    #define COLOR(b) ((b) < md_bands ? md_band[b].color : md.color)
    #define TO(b) ((b) < md_bands ? md_band[b].to : 224)
    bool on = false;
    for (int b = 0; b <= md_bands; b++) {
        const uint16_t *c = COLOR(b);
        uint16_t *o = tlut[turn][b];
        for (int i = 0; i < 64; i++) o[64 + i] = i & 15 ? c[i] : 0;
        if (REG(b)[1] & 0x40) on = true;
        if (shades(REG(b))) {
            uint16_t *op = operators[turn][b];
            memcpy(op, o + 64 + 48, 32); op[14] = op[15] = 0;
            op[31] = 1; op[46] = 0xFFFF;        /* black and white */
        }
    }
    data_cache_hit_writeback(operators[turn], sizeof operators[turn]);
    data_cache_hit_writeback(tlut[turn], (md_bands + 1) * sizeof tlut[turn][0]);
    int next = free_one();
    narrow[next] = !(md.reg[12] & 1);
    CMD(0x3F, 2 << 19 | 319, phys(frame[next]));
    CMD(0x2D, 0, 320 << 14 | 240 << 2);
    if (on) {
        find_sprites();
        dark_n = 0;
        bool any = false;
        for (int b = 0; b <= md_bands; b++) any |= shades(REG(b));
        if (any) find_kinds();
        for (int b = 0, from = 0; b <= md_bands; from = TO(b), b++) if (shades(REG(b))) mask(REG(b), b, from, TO(b), phys(frame[next]));
    }
    mode(SOM_CYCLE_FILL);
    /* The backdrop, with the first and last color also above and below the picture */
    for (int b = 0, from = 0; b <= md_bands; b++) {
        uint32_t back = COLOR(b)[REG(b)[7] & 63];
        int to = b == md_bands ? 240 : TO(b) + 8;
        while (b < md_bands && COLOR(b + 1)[REG(b + 1)[7] & 63] == back) { b++; to = b == md_bands ? 240 : TO(b) + 8; }
        if (from) CMD(0x27, 0, 0);
        CMD(0x37, 0, back << 16 | back);
        CMD(0x36, 319 << 14 | (to - 1) << 2, from << 2);
        from = to;
    }
    if (on) {
        depths(phys(frame[next]));
        dark_n = 0;
        for (int b = 0, from = 0; b <= md_bands; from = TO(b), b++) if (REG(b)[1] & 0x40)
            for (int prio = 0; prio < 2; prio++) {
                both(REG(b), b, from, TO(b), prio);
                if (!prio && shades(REG(b))) darken(from, TO(b));
            }
    }
    CMD(0x29, 0, 0);
    pic.dwords = p - (uint64_t *)UncachedAddr(list);
    assertf(pic.dwords <= 16384, "list too long");
    pic.t_planes = t1 - t;
    pic.t_list = TICKS_READ() - t1;
#ifdef STEPS
    static int count; if (count++ < 4) debugf("list %lu, cells %lu, sprites %lu, DPC %08lx\n", pic.dwords, pic.cells, pic.sprites, DPC(3));
#endif
    t = TICKS_READ();
    WAIT((md_poll(), cells_left()), "the RSP, which draws the cells", SP(4), SP_PC);
    pic.wait_rsp = TICKS_READ() - t;
    MI(0) = 0x800;                      /* clear the flag */
    field_drawn.scale = scale_of(next); field_drawn.at = phys(frame[next]);
    running = true;
    DPC(3) = 0x3C0 | 1;                 /* clear the counters, lists from the main memory */
    DPC(0) = phys(list);
    DPC(1) = phys(p);
    shown = next;
    return true;
}

const uint16_t *picture_last(void) { return frame[shown]; }
void picture_show(void) {
    uint32_t t = pic.wait;
    rdp_wait();
    pic.wait += t;
}

bool picture_narrow(void) { return narrow[shown]; }
uint16_t *picture_spare(int n) { return frame[(shown + n) % 3]; }
uint16_t *picture_fourth(void) { data_cache_hit_writeback_invalidate(depth, sizeof depth); return depth; }
void picture_turn(int n) {
    shown = (shown + n) % 3;
    data_cache_hit_writeback_invalidate(frame[shown], sizeof frame[0]);
    narrow[shown] = false;
    field_next.scale = scale_of(shown); field_next.at = phys(frame[shown]);
    picture_settle();
}
uint16_t *picture_page(void) { return UncachedAddr(frame[0]); }

void picture_new(void) {
    memset(users, 0xFF, sizeof users);
    memset(cells_in, 0, sizeof cells_in);
    memset(sums, 0, sizeof sums);
    memset(md.tile_new, 1, sizeof md.tile_new);
    shape = ~0u;
    WAIT((md_poll(), cells_left()), "the RSP, which draws the cells", SP(4), SP_PC);
}

void picture_start(void) {
    disable_interrupts();
    data_cache_hit_writeback_invalidate(frame, sizeof frame);
    data_cache_hit_writeback_invalidate(list, sizeof list);
    data_cache_hit_writeback_invalidate(pixels, sizeof pixels);
    data_cache_hit_writeback_invalidate(depth, sizeof depth);
    for (int i = 64; i < 128; i++) cells_with_priority[i] = 1;
    data_cache_hit_writeback(cells_with_priority, sizeof cells_with_priority);
    data_cache_hit_writeback_invalidate(todo, sizeof todo);
    cells_load();
    q = cells_at = UncachedAddr(todo);
    memset(UncachedAddr(frame), 0, sizeof frame);
    /* 320 by 240 for NTSC, 59.83 pictures a second, without the RDK's display, which needs interrupts */
    static const uint32_t setup[14] = {0x3202, 0, 320, 0x200, 0, 0x3E52239, 525, 0xC15, 0xC150C15, 0x6C02EC, 0x2501FF, 0xE0204, 0x200, 0x400};
#ifndef NODRAW
    for (int i = 0; i < 14; i++) VI(i) = i == 1 ? phys(frame[0]) : setup[i];
#endif
}

void picture_interrupt(void) {
    field_on = phys(frame[0]);
    MI(3) = 0x555;                      /* none but the screen's */
    MI(3) = 0x080;
    VI(4) = 0;
    C0_WRITE_STATUS((C0_STATUS() & ~0xFF00) | 0x400);
    enable_interrupts();
}

#ifdef TEST
/* 1: colored bars by the CPU. 3: a wait that runs out. 2: a tile of its own as planes and as a sprite, through the way of the games. Never returns */
void picture_test(void) {
    debugf("test %d\n", TEST);
    if (TEST == 1) {
        uint16_t *q = UncachedAddr(frame[0]);
        for (int i = 0; i < 320 * 240; i++) q[i] = 0x1111u * (i % 320 / 40 + 1) | 1;
        while (1) {}
    }
    if (TEST == 3) { running = true; rdp_wait(); }
    static uint8_t vram[0x10000] __attribute__((aligned(0x10000)));
    uint16_t *v = (uint16_t *)vram;
    md.vram = vram;
    uint32_t *t = (uint32_t *)(vram + 32);
    for (int i = 0; i < 8; i++) t[i] = 0x11112222 + 0x11111111 * (i / 4);
    for (int i = 0; i < 64 * 32; i++) v[0xE000 / 2 + i] = (i & 3) == 0 ? 0x0001 : 0, v[0xC000 / 2 + i] = (i & 3) == 2 ? 0xA001 : 0;
    v[0xF800 / 2] = 128 + 50; v[0xF800 / 2 + 1] = 0x0500; v[0xF800 / 2 + 2] = 0xC001; v[0xF800 / 2 + 3] = 128 + 100;
    static const uint8_t regs[19] = {4, 0x74, 0x30, 0, 7, 0x7C, 0, 0, 0, 0, 0xFF, 0, 0x81, 0x3F, 0, 2, 1, 0, 0};
    memcpy(md.reg, regs, 19);
    for (int i = 0; i < 64; i++) md.color[i] = 0x1111 * (i >> 4) + 0xF800 / 4 * (i & 3) | 1;
    md.color[0] = 0x003F;
    picture_new();
    while (1) {
        picture(); picture_show();
        static int n; if (n++ < 3) debugf("list %lu, cells %lu, sprites %lu, DPC %08lx %08lx %08lx %08lx, frame %04x\n", pic.dwords, pic.cells, pic.sprites, DPC(0), DPC(1), DPC(2), DPC(3), *(volatile uint16_t *)UncachedAddr(frame[shown]));
        wait_ms(16);
    }
}
#endif
