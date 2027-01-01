#include "md.h"
#include "state.h"
#include "save.h"
#include <string.h>
#include <stddef.h>
#ifdef Z80JIT
#include "z80/z80jit.h"
#endif

md_t md __attribute__((aligned(8192)));
#ifdef N64
_Static_assert(offsetof(md_t, reg) == 0x2700 && offsetof(md_t, frame_at) == 0x2724 && offsetof(md_t, rmap) == 0x2E00 && offsetof(md_t, wmap) == 0x4760, "see md.h");
_Static_assert(offsetof(md_t, z) == 0x2748 && offsetof(md_t, rheld) == 0x4B60 && offsetof(md_t, bank) == 0x58E0 && offsetof(md_t, mapped) == 0x58E4 && offsetof(md_t, held) == 0x58EC, "see z80jit_asm.S");
#endif
bool md_mix;

#define RD16(p, a) (*(uint16_t *)((p) + (a)))
#ifdef N64
#define core_init n64z80_init
#define core_run n64z80_run
#else
#define core_init z80_init
#define core_run z80_run
void z80_set_trap(uint32_t pc);
#define n64z80_set_trap z80_set_trap
#define n64z80_set_wmap(m) ((void)(m))
#endif
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* ---- Sound chip: busy time and timers. One step of its timers is 1008 clocks. ---- */
/* Up to when a status read needs no timer */
static void fm_quiet(void) {
    int n = 0x100000;
    if ((md.fm_mode & 1) && md.ta < n) n = md.ta;
    if ((md.fm_mode & 2) && md.tb < n) n = md.tb;
    md.fm_quiet = md.fm_at + (n - 1) * 1008;
}
static void fm_advance(uint32_t t) {
    int32_t d = t - md.fm_at;
    if (d <= 0) return;
    int n = (d + 1007) / 1008;
    md.fm_at += n * 1008;
    if (md.fm_mode & 1) {
        md.ta -= n;
        while (md.ta <= 0) { md.ta += md.ta_from; if (md.fm_mode & 4) md.fm_status |= 1; }
    }
    if (md.fm_mode & 2) {
        md.tb -= n;
        while (md.tb <= 0) { md.tb += md.tb_from; if (md.fm_mode & 8) md.fm_status |= 2; }
    }
    fm_quiet();
}

#ifndef N64
void (*md_heard)(uint32_t t, int port, uint32_t v);     /* the PC version compares every write */
#endif
/* Up to three frames wait for the RSP and two for room in the ring, while the next one is written. It reads in pieces of 64 bytes, also behind the end */
enum { LISTS = 6 };
static uint32_t lists[LISTS][2][SOUND_MAX + 16] __attribute__((aligned(16)));
static int set;
static void lists_next(void) {
    set = (set + 1) % LISTS;
    md.samples = lists[set][0]; md.notes = lists[set][1];
    md.sample_n = md.note_n = 0;
}
/* The two processors take turns, so a write may come after a later one of the other */
static void sound_add(uint32_t *list, uint32_t *n, uint32_t w, int shift) {
    if (*n == SOUND_MAX) { md.lost++; return; }
    int i = (*n)++;
    for (; i > 0 && list[i - 1] >> shift > w >> shift; i--) list[i] = list[i - 1];
    list[i] = w;
}
/* A write to a register of the YM2612, which is in fm_reg, or with port 0 to the PSG */
static inline void fm_note(uint32_t t, int port, uint32_t v) {
#ifndef N64
    if (md_heard) md_heard(t - md.frame_at, port, v);
#endif
    t -= md.frame_at;
    if ((int32_t)t < 0) t = 0;
    if (t >> 20) t = 0xFFFFF;
    if (port && md.fm_reg == 0x2A) sound_add(md.samples, &md.sample_n, t << 8 | (v & 0xFF), 8);
    else sound_add(md.notes, &md.note_n, t >> 5 << 17 | (port ? md.fm_reg : 0x1FF) << 8 | (v & 0xFF), 17);
}

/* The tests: this frame's lists go into sound_hash */
void md_sound_check(void) {
    uint32_t h = md.sound_hash ^ md.sample_n << 16 ^ md.note_n;
    for (uint32_t i = 0; i < md.sample_n; i++) h = (h ^ md.samples[i]) * 16777619u;
    for (uint32_t i = 0; i < md.note_n; i++) h = (h ^ md.notes[i]) * 16777619u;
    md.sound_hash = h;
    md.dac_writes += md.sample_n;
}

static inline uint32_t busy_until(uint32_t t) { return (t + 41) / 42 * 42 + 32 * 42; }

static void fm_write(uint32_t t, int port, uint8_t v) {
    if (!(port & 1)) { md.fm_reg = (port & 2) << 7 | v; return; }
    fm_note(t, port, v);
    md.fm_busy = busy_until(t);
    if (md.fm_reg - 0x24 > 3u) return;
    /* Only these need the timers as they are now. After all others the next one or a status read catches up */
    fm_advance(t);
    int now = 1024 - md.ta_from;
    switch (md.fm_reg) {
    case 0x24: md.ta_from = 1024 - ((now & 3) | v << 2); break;
    case 0x25: md.ta_from = 1024 - ((now & 0x3FC) | (v & 3)); break;
    case 0x26: md.tb_from = (256 - v) * 16; break;
    case 0x27:
        if ((v & 1) && !(md.fm_mode & 1)) md.ta = md.ta_from;
        if ((v & 2) && !(md.fm_mode & 2)) md.tb = md.tb_from;
        if (v & 0x10) md.fm_status &= ~1;
        if (v & 0x20) md.fm_status &= ~2;
        md.fm_mode = v;
        fm_quiet();
        break;
    }
}

static uint8_t fm_read(uint32_t t) {
    fm_advance(t);
    return md.fm_status | ((int32_t)(md.fm_busy - t) > 0 ? 0x80 : 0);
}

/* ---- Z80 ---- */
static inline uint32_t z_time(void) { return md.z_from + 15 * (uint32_t)md.z.cyc; }

static void map_bank(void) {
    uint32_t b = md.bank < md.rom_size ? md.bank : 0;
    const uintptr_t to = (uintptr_t)(md.rom8 + b) - 0x8000;
#ifdef N64
    typedef uint64_t __attribute__((may_alias)) two;    /* entries at once: some games change the bank all the time */
    const uint64_t both = (uint64_t)to << 32 | to;
    for (two *p = (two *)&md.rmap[0x80], *end = p + 64; p < end; p += 4) p[0] = p[1] = p[2] = p[3] = both;
#else
    for (int p = 0x80; p < 0x100; p++) md.rmap[p] = to;
#endif
    md.mapped = md.bank;
}
/* While a DMA may hold the bus, the Z80 reads through a second table in which the cartridge is missing. Every read then asks md_z80_read. */
static inline void hold(bool on) { md.held = on; md.z.rmap = on || md.bank != md.mapped ? md.rheld : md.rmap; }

uint8_t md_z80_read(uint16_t a) {
    if (a < 0x8000) return a < 0x6000 ? fm_read(z_time()) : 0xFF;
    /* The first read of the cartridge since a DMA began or the bank changed. Its three extra cycles are already counted. */
    int32_t wait = md.held ? (int32_t)(md.bus_until - (z_time() - 45)) : 0;
    if (md.bank != md.mapped) map_bank();
    hold(false);
    if (wait > 0) {
        int n = (wait + 14) / 15;
        md.z.cyc += n;
        md.z_from -= 15 * n - wait;
    }
    return *(const uint8_t *)(md.rmap[a >> 8] + a);
}
#ifdef Z80JIT_CHECK
void md_check_hold(bool on, uint32_t wait) { hold(on); md.bus_until = z_time() + wait; }
#endif
/* The same for a write, which waits and costs three cycles more */
static void z_bus(void) {
    int32_t wait = md.held ? (int32_t)(md.bus_until - z_time()) : 0;
    md.z_from += (wait > 0 ? wait : 0) + 45;
}

static void z_write(void *u, uint16_t a, uint8_t v) {
    if (a < 0x4000) {
        uint8_t *p = &md.zram[a & 0x1FFF];
        if (*p == v) return;
        *p = v;
#ifdef Z80JIT
        z80jit_wrote(a & 0x1FFF);
#endif
    }
    else if (a < 0x6000) fm_write(z_time(), a & 3, v);
    else if (a < 0x6100) { md.bank = (md.bank >> 1 | (uint32_t)(v & 1) << 23) & 0xFF8000; hold(md.held); }     /* nine writes a bit each: mapped at the next read */
    else if (a >= 0x7F00) z_bus();
    if (a >= 0x7F00 && a < 0x7F20 && (a & 0x18) == 0x10) fm_note(z_time(), 0, v);     /* the PSG */
}
static uint8_t z_read(void *u, uint16_t a) { return md_z80_read(a); }
static uint8_t z_in(z80 *z, uint16_t port) { return 0xFF; }
static void z_out(z80 *z, uint16_t port, uint8_t v) {}

/* LOWER BOUND ONLY, not for the emulator. Contra mixes up to three samples from 05C5 to 0637, one value a turn, until timer A runs
   out. Whole turns are done here, except one that ends a sample, meets the timer, or passes `until`. */
#define MIX_HEAD 0x5C5
#define MIX_SUM 0xEFCA5FF7u          /* of the 14 bytes there */
static bool is_mix(void) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 14; i++) h = (h ^ md.zram[MIX_HEAD + i]) * 16777619u;
    return h == MIX_SUM;
}
static inline uint8_t z_peek(uint16_t a) { return *(uint8_t *)(md.rmap[a >> 8] + a); }

static void mix(uint32_t until_cyc) {
    z80 *z = &md.z;
    if (md.held || md.bank != md.mapped || md.fm_reg != 0x2A || !is_mix()) return;
    int c = z->c, turns = 0, v = 0;
    uint16_t p1 = z->d_ << 8 | z->e_, p2 = z->b_ << 8 | z->c_, p3 = z->d << 8 | z->e;
    #define TABLE(a) (md.zram[a] | md.zram[(a) + 1] << 8)
    uint16_t t1 = TABLE(0x5D5), t2 = TABLE(0x5E9), t3 = TABLE(0x609);
    uint32_t cyc = z->cyc, t = z_time();
    if ((md.fm_mode & 5) != 5) return;
    fm_advance(t);
    if (md.fm_status & 1) return;
    uint32_t full = md.fm_at + (md.ta - 1) * 1008;      /* the timer's flag is up after this */
    unsigned r = z->r;
    /* A read from the cartridge costs the Z80 three cycles more */
    #define MORE(a) (3 * ((a) >> 15))
    #define LOUD(p, t) do { s = z_peek(p); if (s == 0x80) goto out; at = (t & 0xFF00) | ((t + s) & 0xFF); s = (int8_t)z_peek(at); n += MORE(p) + MORE(at); } while (0)
    #define ADD() do { v = (int8_t)v + s; n += 14; k += 2; if (v > 127) { v = 127; n += 27; k += 3; } else if (v < -128) { v = -127; n += 17; k += 2; } } while (0)
    for (;;) {
        int n = 18, k = 3, s;                           /* cycles and instructions */
        uint16_t at;
        v = 0;
        if (c & 2) { LOUD(p1, t1); v = s; n += 7 + 4+7+6+4 + 7+7 + 10+4+4+7 + 4; k += 12; } else { n += 12 + 60; k += 7; }
        n += 11; k += 2;
        if (c & 4) { LOUD(p2, t2); n += 7 + 4+7+6+4 + 7+7 + 10+4+4+7 + 4; k += 11; ADD(); k += 1; } else { n += 12 + 50; k += 6; }
        n += 11; k += 2;
        if (c & 1) { LOUD(p3, t3); n += 7 + 7+6 + 7+7 + 10+4+4+7 + 4; k += 9; ADD(); k += 1; } else { n += 12 + 60 + 4; k += 8; }
        /* ld a,b; xor 80; ld hl; bit 7,(hl) and jr; ld (hl),2A; bit and jr; ld (4001),a; ld hl; bit 0,(hl); jp z */
        uint32_t end = cyc + n + 4+7+10 + 12+7 + 10 + 12+7 + 13 + 10 + 12 + 10;
        k += 15;                                        /* R counts BIT twice */
        if ((int32_t)(end - until_cyc) >= 0 || (int32_t)(md.z_from + 15 * (end - 10) - full) > 0
            || (int32_t)(md.fm_busy - (md.z_from + 15 * (end - 81))) > 0) break;
        uint32_t w = md.z_from + 15 * (end - 32);
        v = (v & 0xFF) ^ 0x80;
        fm_note(w, 1, v);
        md.fm_busy = busy_until(w);
        p1 += c >> 1 & 1; p2 += c >> 2 & 1; p3 += c & 1;
        cyc = end; r += k; turns++;
        z->a = v;
    }
out:
    if (!turns) return;
    md.mixed += turns;
    z->cyc = cyc;
    z->r = (z->r & 0x80) | (r & 0x7F);
    z->d_ = p1 >> 8; z->e_ = p1; z->b_ = p2 >> 8; z->c_ = p2; z->d = p3 >> 8; z->e = p3;
    z->b = z->a ^ 0x80; z->h = 0x40; z->l = 0;
    z->f = 0x54 | (z->a & 0x28);
    z->mem_ptr = MIX_HEAD;
}

/* A stopped Z80 does nothing, four cycles at a time, until an interrupt. False: one comes now */
static __attribute__((noinline)) bool halted_until(uint32_t until) {
    z80 *z = &md.z;
    if ((z->iff1 && (z->irq_line || z->int_pending)) || z->nmi_pending || z->iff_delay) return false;
    uint32_t n = (until - (uint32_t)z->cyc + 3) / 4;
    z->cyc += 4 * n;
    z->r = (z->r & 0x80) | ((z->r + n) & 0x7F);
    return true;
}
/* A Z80 that jumps to where it is until an interrupt comes, with or without an EI before it. Leaves out whole turns */
static int jumped;              /* runs until it is taken for a Z80 that never waits like this */
static __attribute__((noinline)) void jumps_until(uint32_t until) {
    z80 *z = &md.z;
    const uint8_t *m = md.zram;
    uint32_t pc = z->pc, from, turn, steps = 1;
    if (pc >= 0x1FFD || !pc) return;
    if (m[pc] == 0xC3 && (from = m[pc + 1] | m[pc + 2] << 8) + 1 == pc && m[from] == 0xFB) turn = 14, steps = 2;
    else if (m[pc] == 0xFB && m[pc + 1] == 0xC3 && (from = m[pc + 2] | m[pc + 3] << 8) == pc) turn = 14, steps = 2;
    else if (m[pc] == 0xC3 && from == pc) turn = 10;
    else if (m[pc] == 0x18 && m[pc + 1] == 0xFE) from = pc, turn = 12;
    else return;
    if (z->irq_line || z->int_pending || z->nmi_pending || z->mem_ptr != from || (steps == 2 && !(z->iff1 && z->iff2))) return;
    jumped = 2000;
    const uint32_t n = (until - (uint32_t)z->cyc - 1) / turn;
    z->cyc += n * turn;
    z->r = (z->r & 0x80) | ((z->r + n * steps) & 0x7F);
}
static void z_run(uint32_t t) {
    if (md.zstate != 1) return;
    int32_t left = t - z_time();
    if (left <= 0) return;
    uint32_t until = md.z.cyc + (left + 14) / 15;
    uint16_t last;
    n64z80_set_wmap(md.wmap);
    n64z80_set_trap(md_mix ? MIX_HEAD : 0x10000);
#ifdef Z80JIT
    z80jit_use(!md_mix);
#endif
    if (jumped) jumped--;
    while ((int32_t)(until - (uint32_t)md.z.cyc) > 0) {
        if (md.z.halted && halted_until(until)) break;
        if (md_mix && md.z.pc == MIX_HEAD) mix(until);
        if (until - (uint32_t)md.z.cyc > 100) jumps_until(until);
        /* In pieces, to notice when it has nothing more to do */
        core_run(&md.z, jumped && until - (uint32_t)md.z.cyc > 4000 ? (uint32_t)md.z.cyc + 3000 : until, &last);
#ifdef STEPS
        void watch(const char *);
        watch("Z80");
#endif
    }
}

static void z_reset(void) {
    z80 *z = &md.z;
    z->pc = 0; z->i = z->r = 0; z->iff1 = z->iff2 = 0; z->interrupt_mode = 0; z->events = 0; z->ev_mask = 0;
    md.fm_mode = md.fm_status = 0; md.fm_busy = 0; fm_quiet();
}

static void z_control(int state, uint32_t t) {
    if (state == md.zstate) return;
    z_run(t);
    bool ran = md.zstate == 1;
    if ((state & 1) && !(md.zstate & 1)) z_reset();
    md.zstate = state;
    if (state == 1 && !ran) md.z_from = (t + 14) / 15 * 15 - 15 * (uint32_t)md.z.cyc;
}

#ifdef N64
_Static_assert(offsetof(md_t, io) == 0x590C && offsetof(md_t, pads) == 0x591C, "see fast.S");
_Static_assert((offsetof(md_t, samples) & 0x1FFF) == 0x1C24, "place4 was measured for this");
#endif
/* ---- Picture chip ---- */
static int level(void) { return md.vint && (md.reg[1] & 0x20) ? 6 : md.hint && (md.reg[0] & 0x10) ? 4 : 0; }
static void irq(void) { cpu68_irq(level()); }
void md_irq(void) { irq(); }
/* The chip forgets the higher of the two that wait, whichever one the 68000 has taken */
int md_irq_ack(int taken) {
    (void)taken;
    if (level() == 6) md.vint = md.f_flag = false; else md.hint = false;
    irq();
    return 0;
}

/* BBB0GGG0RRR0 as the N64 wants it */
static uint16_t color(uint32_t v) { return (v & 14) << 12 | (v >> 5 & 7) << 8 | (v >> 9 & 7) << 3 | 1; }

uint16_t md_columns[40];
/* The lines up to the one at time `t` have the vertical scroll there is now */
static void lines_to(uint32_t t) {
    int l = (int)((t - md.frame_at) / LINE) - 38 + 1;
    if (l >= 224) { l = 224; if (md.lines_done < l) memcpy(md_columns, md.vsram, sizeof md_columns); }
    while (md.lines_done < l) { md.line_vs[md.lines_done][0] = md.vsram[0]; md.line_vs[md.lines_done++][1] = md.vsram[1]; }
}
band_t md_band[BANDS];
int md_bands;
static int band_from;
/* The lines up to the one at time `t` have the colors and registers there are now */
static void band_to(uint32_t t) {
    int l = (int)((t - md.frame_at) / LINE) - 38 + 1;
    if (l <= band_from || l > 223 || md_bands == BANDS - 1) return;
    band_t *b = &md_band[md_bands++];
    memcpy(b->color, md.color, sizeof b->color);
    memcpy(b->reg, md.reg, sizeof b->reg);
    b->to = band_from = l;
}
uint16_t md_table[320];
int md_table_to;
/* The video memory gets something at md.addr, or the address of the sprite table changes. Greatest Heavyweights has other sprites for its
   status line. Only the first change in a picture is kept */
static __attribute__((noinline)) void table_before(uint32_t t, bool all) {
    uint32_t to = all ? 0 : md.addr, n = all ? 0x10000 : md.code & 0x20 ? 2 * (md.reg[19] | md.reg[20] << 8) : 2;
    const uint32_t at = (md.reg[5] & (md.reg[12] & 1 ? 0x7E : 0x7F)) << 9;
    int l = (int)((t - md.frame_at) / LINE) - 38 + 1;
    if (md_table_to || l <= 0 || l > 223 || to >= at + sizeof md_table || to + n <= at) return;
    memcpy(md_table, md.vram + at, sizeof md_table);
    md_table_to = l;
}
static void put(uint32_t v) {
    uint32_t a = md.addr;
    switch (md.code & 15) {
    case 1:
        if (a & 1) v = (v >> 8 | v << 8) & 0xFFFF;
        RD16(md.vram, a & 0xFFFE) = v;
        md.tile_new[a >> 5] = 1;
        break;
    case 3: md.cram[a >> 1 & 63] = v; md.color[a >> 1 & 63] = color(v); break;
    case 5: md.vsram[a >> 1 & 63] = v; break;
    }
    md.addr = (a + md.reg[15]) & 0xFFFF;
}
static void put8(uint32_t a, uint8_t v) {
    uint16_t *w = &RD16(md.vram, a & 0xFFFE);
    *w = a & 1 ? (*w & 0xFF00) | v : (*w & 0xFF) | v << 8;
    md.tile_new[a >> 5] = 1;
}

enum { VIDEO, COLORS };
/* A long transfer goes on for several frames. Not in dma_time(), whose place in the cache is small */
static __attribute__((noinline)) uint32_t dma_long(uint32_t places, uint32_t in, uint32_t slow, uint32_t fast) {
    in %= FRAME;
    for (uint32_t spent = 0;;) {
        uint32_t rate = fast, left;
        if (in < 37 * LINE) left = 37 * LINE - in; else { left = FRAME - in; rate = slow; }
        uint32_t can = left * rate / LINE;
        if (places <= can) return spent + places * LINE / rate;
        places -= can;
        spent += left;
        in += left;
        if (in == FRAME) in = 0;
    }
}
/* How long the chip needs for so many places from time `t` */
static uint32_t dma_time(uint32_t places, uint32_t t, int kind) {
    bool wide = md.reg[12] & 1;
    uint32_t slow = wide ? 18 : 16, fast = kind == COLORS ? wide ? 198 : 161 : wide ? 204 : 166;
    if (!(md.reg[1] & 0x40)) return places * LINE / fast;
    uint32_t in = t - md.frame_at;
    if (in >= FRAME) in -= FRAME;
    return dma_long(places, in, slow, fast);
}

static __attribute__((noinline)) void copy(uint32_t n) {
    for (uint32_t from = md.reg[21] | md.reg[22] << 8; n--; from = (from + 1) & 0xFFFF) {
        uint16_t w = RD16(md.vram, from & 0xFFFE);
        put8(md.addr, from & 1 ? w : w >> 8);
        md.addr = (md.addr + md.reg[15]) & 0xFFFF;
    }
}
static void dma(uint32_t t) {
    uint32_t n = md.reg[19] | md.reg[20] << 8;
    if (!n) n = 0x10000;
    if (md.reg[23] >> 6 == 2) { md.fill = true; return; }
    if (md.reg[23] >> 6 == 3) {
        md.dma_until = t + dma_time(2 * n, t, VIDEO);
        copy(n);
        return;
    }
    uint32_t from = (md.reg[21] | md.reg[22] << 8 | (uint32_t)md.reg[23] << 16) << 1, to = from + 2 * n;
    bool video = (md.code & 15) == 1, ram = from >= 0xE00000;
    md.dma_words += n;
    uint32_t busy = dma_time(video ? 2 * n : n, t, video ? VIDEO : COLORS);
    if ((md.code & 15) == 5) lines_to(t);
    if ((md.code & 15) == 3) band_to(t);
    z_run(t);
    md.bus_until = t + busy;
    hold(true);
    cpu68_stall(busy);
    const uint8_t *s = ram ? md.ram : md.rom;
    uint32_t mask = ram ? 0xFFFF : 0x3FFFFF;
    from &= mask;
    if (video && md.reg[15] == 2 && !(md.addr & 1) && md.addr + 2 * n <= 0x10000 && from + 2 * n <= (ram ? 0x10000 : md.rom_size)) {
        memcpy(md.vram + md.addr, s + from, 2 * n);
        for (uint32_t i = md.addr >> 5; i <= (md.addr + 2 * n - 1) >> 5; i++) md.tile_new[i] = 1;
        md.addr = (md.addr + 2 * n) & 0xFFFF;
    } else for (; n--; from = (from + 2) & mask) put(ram || from < md.rom_size ? RD16(s, from) : 0);
    to >>= 1;
    md.reg[19] = md.reg[20] = 0; md.reg[21] = to; md.reg[22] = to >> 8;
}

static inline uint32_t line_of(uint32_t t) { return (t - md.frame_at) / LINE; }

static bool hints_off;           /* this run goes on through line interrupts, as they are switched off */
bool md_cut;                     /* it has to end now */
static __attribute__((noinline)) void hints_again(int r, uint8_t change, uint32_t w) {
    if (change && (r == 10 || (r == 0 && w & 0x10))) { md_cut = true; cpu68_break(); }
}
static __attribute__((noinline)) void before(int r, uint32_t t) { if (r == 5) table_before(t, true); else band_to(t); }
static void control(uint32_t w, uint32_t t) {
    if (md.second) {
        md.second = false;
        md.latch = (w & 3) << 14;
        md.addr = md.latch | (md.addr & 0x3FFF);
        md.code = (md.code & 3) | (w >> 2 & 0x3C);
        if ((md.code & 15) == 1) table_before(t, false);
        if ((md.code & 0x20) && (md.reg[1] & 0x10)) dma(t);
    } else if ((w & 0xC000) == 0x8000) {
        int r = w >> 8 & 31;
        if (r > 23) return;
        uint8_t old = md.reg[r];
        if (old != (uint8_t)w && (0x638A2 >> r & 1)) before(r, t);    /* display on, sprites, backdrop, scrolling, shadow, window */
        md.reg[r] = w;
        if (hints_off) hints_again(r, old ^ w, w);
        if (r < 2 && ((old ^ w) & (r ? 0x20 : 0x10))) {
            /* The 68000 notices an interrupt that waited for this one instruction later. Fatal Rewind needs it */
            if (w & (r ? 0x20 : 0x10)) cpu68_irq_late(level()); else irq();
        }
    } else {
        md.second = true;
        md.addr = md.latch | (w & 0x3FFF);
        md.code = (md.code & 0x3C) | w >> 14;
    }
}

static uint32_t vint_at(void) { return md.frame_at + ((md.reg[12] & 1) ? 788 : 770); }
static uint32_t status(uint32_t t) {
    uint32_t in = t - md.frame_at, s = 0x3600;
    if (in >= FRAME) in -= FRAME;
    uint32_t h = in % LINE;
    /* A read in the instruction during which the picture ends sees the flag, and the interrupt comes after it. Pac-Man 2 waits for that */
    if (md.f_flag || (md.before_vint && (int32_t)(t - vint_at()) >= 0)) s |= 0x80;
    if (in < 37 * LINE || !(md.reg[1] & 0x40)) s |= 8;
    if (h >= 280 && h < 860) s |= 4;
    if ((int32_t)(md.dma_until - t) > 0) s |= 2;
    md.second = false;
    md.status_reads++;
    return s;
}

/* For a 68000 that waits, see cpu68.c. `bits`: those of the answer it looks at, `a`: the address, odd for the low byte */
static uint32_t in_word(uint32_t a, uint32_t bits) { return bits > 0xFF || (a & 1) ? bits : bits << 8 | bits; }
bool md_same(uint32_t a, uint32_t bits, uint32_t t0, uint32_t t1) {
    bool second = md.second;
    uint32_t reads = md.status_reads;
    bool same = a & 8 ? line_of(t0) == line_of(t1) : !((status(t0) ^ status(t1)) & in_word(a, bits));
    md.second = second; md.status_reads = reads;
    return same;
}
/* When the answer changes next, or earlier */
uint32_t md_change(uint32_t a, uint32_t bits, uint32_t t) {
    uint32_t in = t - md.frame_at, from = md.frame_at;
    if (in >= FRAME) in -= FRAME, from += FRAME;
    const uint32_t h = in % LINE, line = t - h;
    if (a & 8) return a & 1 ? t : line + LINE;
    uint32_t first = from + FRAME;
    #define AT(x) do { uint32_t x_ = (x); if ((int32_t)(x_ - t) > 0 && (int32_t)(x_ - first) < 0) first = x_; } while (0)
    bits = in_word(a, bits);
    if (bits & 8) AT(from + 37 * LINE);
    if (bits & 4) { AT(line + 280); AT(line + 860); AT(line + LINE + 280); }
    if (bits & 2) AT(md.dma_until);
    if (bits & 0x80 && md.before_vint) AT(vint_at());
    return first;
}

static void data(uint32_t v, uint32_t t) {
    md.second = false;
    if ((md.code & 15) == 5) lines_to(t);
    if ((md.code & 15) == 3 && md.cram[md.addr >> 1 & 63] != v) band_to(t);
    put(v);
    if (!md.fill) return;
    uint32_t n = md.reg[19] | md.reg[20] << 8;
    if (!n) n = 0x10000;
    md.fill = false;
    uint32_t before = 2 * dma_time(1, t, VIDEO);        /* the write that started it goes first */
    md.dma_until = t + before + dma_time(n, t + before, VIDEO);
    for (; n--; md.addr = (md.addr + md.reg[15]) & 0xFFFF) put8(md.addr ^ 1, v >> 8);
    md.reg[19] = md.reg[20] = 0;
}

/* A queued word that sets a register. False: it is another one, or the picture changes from this line on */
bool md_late_register(uint32_t v) {
    const uint32_t r = v >> 8 & 31;
    if (md.second || (v & 0xC000) != 0x8000 || r > 23 || (md.reg[r] != (uint8_t)v && (hints_off || 0x63882 >> r & 1))) return false;
    md.reg[r] = v;
    md.port_writes++;
    return true;
}
static __attribute__((noinline)) void late_change(uint32_t code, uint32_t i, uint32_t w) {
    if (code == 5) { lines_to(cpu68_time()); md.vsram[i] = w; } else { band_to(cpu68_time()); md.color[i] = color(w); md.cram[i] = w; }
}
/* The data: a scroll value or a color. False: it is another kind */
static __attribute__((noinline)) bool late_data(const uint32_t *q) {
    const uint32_t v = q[1], code = md.code & 15;
    if ((code != 5 && code != 3) || md.fill) return false;
    uint16_t *to = code == 5 ? md.vsram : md.cram;
    for (int half = q[3] ? 16 : 0; half >= 0; half -= 16) {
        const uint32_t i = md.addr >> 1 & 63, w = v >> half & 0xFFFF;
        if (to[i] != w) late_change(code, i, w);
        md.addr = (md.addr + md.reg[15]) & 0xFFFF;
        md.port_writes++;
    }
    md.second = false;
    return true;
}
/* A queued write (see fast.S) of the kinds games send for each line: a whole command or data. False: it is another one. The command needs no
   register saved, and most are one */
bool md_late(const uint32_t *q) {
    const uint32_t v = q[1];
    if (!(q[0] & 4)) return late_data(q);
    if (!q[3] || md.second || v >> 30 == 2) return false;
    if (v >> 30 == 1 && ((v & 3) << 14 | (v >> 16 & 0x3FFF)) - ((md.reg[5] & 0x7E) << 9) < 1024) return false;      /* maybe the sprite table: control() looks */
    md.latch = (v & 3) << 14;
    md.addr = md.latch | (v >> 16 & 0x3FFF);
    md.code = v >> 30 | (v >> 2 & 0x3C);        /* never a DMA, those aren't queued */
    md.port_writes += 2;
    return true;
}

/* ---- Accesses of the 68000 outside its two memories ---- */
/* fast.S has the same for the first two */
static uint8_t pad(int port) {
    if (port == 2) return md.io[3] | 0x7F;
    int d = md.io[1 + port], c = md.io[4 + port], b = ((const uint8_t *)&md.pads)[port];
    int high = c & 0x40 ? d & 0x40 : 0x40;
    int in = high ? 0x40 | (~b & 0x3F) : (~b & 3) | (~b >> 2 & 0x30);
    return (d & (c | 0x80)) | (in & ~c & 0x7F);
}

/* Reads back what the picture chip has */
static __attribute__((noinline)) uint32_t data_read(void) {
    uint32_t a = md.addr, v = 0;
    md.second = false;
    switch (md.code & 15) {
    case 0: v = RD16(md.vram, a & 0xFFFE); break;
    case 8: v = md.cram[a >> 1 & 63] & 0xEEE; break;
    case 4: v = md.vsram[a >> 1 & 63] & 0x7FF; break;
    }
    md.addr = (a + md.reg[15]) & 0xFFFF;
    return v;
}
uint32_t md_read(uint32_t a, int size) {
    uint32_t t = cpu68_time(), v = 0;
    if (a >= 0xC00000 && a < 0xE00000) {
        if ((a & 0x1C) == 4) v = status(t);
        else if ((a & 0x1C) == 0) v = data_read();
        else if ((a & 0x1C) == 8) { uint32_t l = line_of(t) + 224; if (l >= 262) l -= 262; if (l > 234) l -= 6; v = (l & 0xFF) << 8 | (t - md.frame_at) % LINE / 14; }
        return size == 2 ? v : a & 1 ? v & 0xFF : v >> 8;
    }
    if (a >= 0xA00000 && a < 0xA10000) {
        if (md.zstate != 3) return 0;
        a &= 0x7FFF;
        v = a < 0x4000 ? md.zram[a & 0x1FFF] : a < 0x6000 ? fm_read(t) : 0xFF;
        return size == 2 ? v * 0x101 : v;
    }
    if (a >= 0xA10000 && a < 0xA10020) { int r = a >> 1 & 15; v = r >= 1 && r <= 3 ? pad(r - 1) : md.io[r]; return size == 2 ? v * 0x101 : v; }
    /* Only one bit is connected. The others keep what was on the bus, the next instruction, which is never 0. Fatal Rewind waits for that */
    if ((a & 0xFFFF00) == 0xA11100) { v = md.zstate == 3 ? 0x66 : 0x67; return size == 2 ? v << 8 : v; }
    if (a < 0x400000) return save_read(a, size);
    return 0;
}

static __attribute__((noinline)) void to_save(uint32_t a, uint32_t v, int size) {
    if (a < 0x400000 ? save_write(a, v, size) : (size > 1 || (a & 1)) && save_switch(v)) cpu68_save_window(save_open);
}
void md_write(uint32_t a, uint32_t v, int size) {
    uint32_t t = cpu68_time();
    if (a >= 0xC00000 && a < 0xE00000) {
        md.port_writes++;
        v = size == 1 ? (v & 0xFF) * 0x101 : v & 0xFFFF;
        if ((a & 0x1C) == 0) data(v, t);
        else if ((a & 0x1C) == 4) control(v, t);
        else if ((a & 0x18) == 0x10) fm_note(t, 0, v & 0xFF);
        return;
    }
    if (a < 0x400000 || (a & 0xFFFFFE) == 0xA130F0) { to_save(a, v, size); return; }
    uint8_t b = size == 2 ? v >> 8 : v;
    if (a >= 0xA00000 && a < 0xA10000) {
        if (md.zstate != 3) return;
        a &= 0x7FFF;
        if (a >= 0x4000 && a < 0x6000) fm_write(t, a & 3, b); else z_write(0, a, b);
        return;
    }
    if (a >= 0xA10000 && a < 0xA10020) { md.io[a >> 1 & 15] = v; return; }
#ifdef BUSLOG
    extern void md_bus_note(uint32_t at, int v);
    if ((a & 0xFFFF00) == 0xA11100 && md.frame < 52) md_bus_note(t - md.frame_at, b & 1);
#endif
    if ((a & 0xFFFF00) == 0xA11100) z_control((md.zstate & 1) | (b & 1) << 1, t);
    if ((a & 0xFFFF00) == 0xA11200) z_control((md.zstate & 2) | (b & 1), t);
}

/* ---- One frame ---- */
/* The clock has 32 bits and would run over after 80 seconds. It goes back in time, by a multiple of everything that is counted in steps
   (64, 15 and 1008). Times long past come along, or they would lie in the future one day. */
#ifndef CLOCK_BACK
#define CLOCK_BACK (20160u * 53000)
#endif
_Static_assert(CLOCK_BACK % 20160 == 0, "see above");
static __attribute__((noinline)) void clock_back(void) {
    uint32_t *past[3] = {&md.dma_until, &md.bus_until, &md.fm_busy};
    for (int i = 0; i < 3; i++) if ((int32_t)(*past[i] - md.frame_at) < -(int32_t)FRAME) *past[i] = md.frame_at - FRAME;
    fm_advance(md.frame_at - FRAME);
    if (md.frame_at < CLOCK_BACK + FRAME) return;
    for (int i = 0; i < 3; i++) *past[i] -= CLOCK_BACK;
    md.frame_at -= CLOCK_BACK;
    md.fm_at -= CLOCK_BACK;
    md.z_from += 15 * (uint32_t)md.z.cyc - CLOCK_BACK;
    md.z.cyc = 0;
    fm_quiet();
    cpu68_shift(CLOCK_BACK);
}

/* With sound the RSP and the audio output want something every few milliseconds */
static uint32_t last;           /* the last time it got something */
static void run68(uint32_t until) {
#ifdef SOUND
    if ((int32_t)(last - md.frame_at) < 0 || last - md.frame_at > FRAME) last = md.frame_at;
    while ((int32_t)(until - last) > (int32_t)(56 * LINE)) { last += 56 * LINE; cpu68_run(last); md_poll(); }
#endif
    cpu68_run(until);
}
/* Line interrupts that are switched off, one of which waits already: more of them change nothing until the game switches them on or sets
   another distance. Returns the line where they count again */
static __attribute__((noinline)) int hints_skip(uint32_t f, int line, int next) {
    const int every = md.reg[10];
    hints_off = true; md_cut = false;
    run68(f + (38 + 224) * LINE - 1);
    hints_off = md_cut = false;
    const uint32_t now = cpu68_time();
    for (; next < 224 && (int32_t)(now - (f + (38 + next) * LINE)) >= 0; next = line + every) line = next + 1;
    md.hcount = next - line;
    return line;
}
void md_frame(uint16_t pads) {
    uint32_t f = md.frame_at, v = vint_at();
    md.pads = pads;
#ifdef Z80JIT
    z80jit_budget = 1;
#endif
#ifdef JIT68
    extern uint32_t jit68_frame; jit68_frame = 0;
#endif
    md.lines_done = md_bands = band_from = md_table_to = 0;
    lists_next();
    if (md.hcount == 0) { md.hint = true; irq(); }
    md.before_vint = true;
    cpu68_run(v);
    z_run(v);
    md.before_vint = false;
    md.vint = md.f_flag = true;
    irq();
    md.z.irq_line = 1; md.z.int_data = 0xFF;
    cpu68_run(f + LINE);
    z_run(f + LINE);
    md.z.irq_line = 0; md.z.int_pending = 0;
    run68(f + 37 * LINE);
    md.hcount = md.reg[10];
    for (int line = 0; line < 224; ) {
        int next = line + md.hcount;
        if (next >= 224) { md.hcount -= 224 - line; break; }
        if (md.hint && !(md.reg[0] & 0x10)) { line = hints_skip(f, line, next); continue; }
        run68(f + (38 + next) * LINE);
        md.hcount = md.reg[10];
        md.hint = true;
        irq();
        line = next + 1;
#ifdef N64
        if (md.hcount < 4) line = cpu68_lines(f, line, last + 56 * LINE);
#endif
    }
    run68(f + FRAME);
#ifdef N64
    md_68_done();
#endif
    z_run(f + FRAME);
    lines_to(f + FRAME - 1);
    md.frame_at += FRAME;
    md.frame++;
    clock_back();
}

/* All of md that is an address. They are other ones in another build */
static struct { uint8_t *rom, *ram, *vram; const uint8_t *rom8; } own;
static void addresses(void) {
    md.rom = own.rom; md.rom8 = own.rom8; md.ram = own.ram; md.vram = own.vram;
    md.z.read_byte = z_read; md.z.write_byte = z_write; md.z.port_in = z_in; md.z.port_out = z_out; md.z.rmap = md.rmap;
    for (int p = 0; p < 0x40; p++) md.rmap[p] = (uintptr_t)md.zram - (p & 0x20) * 256, md.wmap[p] = md.rmap[p];
#ifdef N64
    for (int p = 0x40; p < 0x80; p++) md.rmap[p] = 0xFE000000u;     /* no memory here: the read traps, see io.S */
#endif
#ifdef Z80JIT
    z80jit_init(&md.z, md.zram, md.wmap);
#endif
    memcpy(md.rheld, md.rmap, sizeof md.rheld);
    for (int p = 0x80; p < 0x100; p++) md.rheld[p] = md.rheld[0x40];
    map_bank();
    hold(md.held);
}

void md_start(const uint8_t *s, uint8_t *rom, const uint8_t *rom8, uint32_t rom_size, uint8_t *ram, uint8_t *vram) {
    uint32_t w[START_WORDS];
    for (int i = 0; i < START_WORDS; i++) w[i] = be32(s + 4 * i);
    s += 4 * START_WORDS;
    memset(&md, 0, sizeof md);
#ifdef START_AT
    /* For clocks.sh: every clock starts this far in, shortly before it runs over */
    _Static_assert(START_AT % 20160 == 0, "see CLOCK_BACK");
    md.frame_at = md.dma_until = md.bus_until = START_AT;
    w[23] += START_AT; w[45] += START_AT; w[96] += START_AT; w[97] += START_AT;
#endif
    own.rom = rom; own.rom8 = rom8; own.ram = ram; own.vram = vram;
    md.rom = rom; md.rom8 = rom8; md.rom_size = rom_size; md.ram = ram; md.vram = vram;
    #define WORDS(to, n) for (int i = 0; i < (n); i += 2, s += 2) *(uint16_t *)((uint8_t *)(to) + i) = s[0] << 8 | s[1]
    if (w[START_EMPTY]) { memset(ram, 0, 0x10000); memset(vram, 0, 0x10000); }
    else {
        WORDS(ram, 0x10000);
        memcpy(md.zram, s, 0x2000); s += 0x2000;
        WORDS(vram, 0x10000); WORDS(md.cram, 0x80); WORDS(md.vsram, 0x80);
    }
    /* The recording has the colors packed as BBBGGGRRR */
    for (int i = 0; i < 64; i++) { uint32_t v = md.cram[i]; md.cram[i] = v = (v & 0x1C0) << 3 | (v & 0x38) << 2 | (v & 7) << 1; md.color[i] = color(v); }
    core_init(&md.z);
    z80 *z = &md.z;
    #define TWO(h, l, x) (z->h = (x) >> 8, z->l = (x))
    z->pc = w[24]; z->sp = w[25];
    TWO(a, f, w[26]); TWO(b, c, w[27]); TWO(d, e, w[28]); TWO(h, l, w[29]); z->ix = w[30]; z->iy = w[31]; z->mem_ptr = w[32];
    TWO(a_, f_, w[33]); TWO(b_, c_, w[34]); TWO(d_, e_, w[35]); TWO(h_, l_, w[36]);
    z->r = w[37]; z->iff1 = w[38]; z->iff2 = w[39]; z->halted = w[40]; z->interrupt_mode = w[41]; z->i = w[42];
    z->evm_int = z->evm_line = w[38] ? 0xFF : 0;
    md.z_from = w[45]; z->cyc = 0;
    md.bank = w[46]; md.zstate = w[47];
    addresses();
    for (int i = 0; i < 24; i++) md.reg[i] = w[48 + i];
    md.f_flag = w[80] >> 7 & 1; md.addr = w[81]; md.code = w[82]; md.second = w[83]; md.latch = w[84];
    md.hint = w[87] != 0; md.vint = w[88] != 0; md.hcount = w[89];
    md.ta = w[90]; md.ta_from = 1024 - w[91]; md.fm_mode = w[92]; md.fm_status = w[93]; md.tb = w[94]; md.tb_from = w[95] ? w[95] : 4096;     /* 0 at power-on: never set, the longest */
    md.fm_at = w[96]; md.fm_busy = w[97]; md.fm_reg = 0x2A; fm_quiet();
    for (int i = 0; i < 16; i++) md.io[i] = w[100 + i];
    cpu68_start(w + 4);
}

void md_parts(state_part part) {
    part(&md, sizeof md);
    part(md.ram, 0x10000); part(md.vram, 0x10000);
    part(&jumped, sizeof jumped); part(&hints_off, sizeof hints_off); part(&md_cut, sizeof md_cut);
}
void md_restored(void) {
    addresses();
    md.samples = lists[set][0]; md.notes = lists[set][1];
}
