/* From 68000 instructions to MIPS code. See jit68.h, and jit68_asm.S for the ways in and out. */
#include <string.h>
#include <rdk.h>
#include "../md.h"
#include "../save.h"
#include "../m64k/m64k.h"
#include "jit68.h"

#define PLACES 4096             /* as in jit68_asm.S */
#define MOST 24                 /* instructions in a block */
#define BLOCKS 3000
jit68_place jit68_places[PLACES];
uint8_t jit68_cold[PLACES];
static uint16_t first[PLACES], more[BLOCKS];    /* blocks of the same place in the table */
static uint8_t changes[PLACES]; /* how often the program in the work RAM was another one at this place */
static uint8_t operand[0x1000]; /* a bit for each word of the work RAM that the program changes by itself: read when it is needed */
static struct { uint32_t pc; int n; uint16_t word[64]; } made_from[64];        /* the program of the newest blocks there */
static int made_n;
static uint32_t code[128 * 1024] __attribute__((aligned(0x4000)));
static jit_block blocks[BLOCKS];
jit_t jit68;
uint32_t jit68_ticks, jit68_longest, jit68_frame, jit68_calls;
const uint8_t *jit68_program;
extern uint32_t jit68_on;
extern const char jit68_core[], jit68_look[], jit68_go[], jit68_tie[], jit68_next[], jit68_mul[], jit68_rte[], jit68_stale[], jit68_late[];
extern uint32_t pc_diff;        /* the 68000's pc less the address m64k has for it */

/* ---- The program ---- */
/* Code in the work RAM may change at any time. A block made from it compares the program with what it was made from each time it starts, and
   ends after a store that might change the rest of it. */
static bool in_ram(uint32_t pc) { return (pc >> 16 & 0xFF) == 0xFF && (pc >> 24 == 0 || pc >> 24 == 0xFF); }
static uint32_t word(uint32_t a) {
    if (in_ram(a)) return *(const uint16_t *)(md.ram + (a & 0xFFFF));
    if (jit68_program && a - JIT68_TEST < 0x1000) return *(const uint16_t *)(jit68_program + (a - JIT68_TEST));
    return a < md.rom_size ? *(const uint16_t *)(md.rom + a) : 0x4AFC;      /* outside: an instruction that isn't one */
}
static uint32_t dword(uint32_t a) { return word(a) << 16 | word(a + 2); }
extern m64k_t m64k;
static __attribute__((noinline)) bool waits(uint32_t p) {
    uint32_t op = word(p), a, n = 2;
    if ((op & 0xFF00) == 0x0C00) n = (op & 0xC0) == 0x80 ? 6 : 4; else if ((op & 0xFFC0) == 0x0800) n = 4;     /* a number before the address */
    int mode = op >> 3 & 7;
    if ((op & 0x3F) == 0x38) { a = (int16_t)word(p + n); n += 2; } else if ((op & 0x3F) == 0x39) { a = dword(p + n); n += 4; }
    else if (mode == 2) a = m64k.aregs[op & 7]; else if (mode == 5) { a = m64k.aregs[op & 7] + (int16_t)word(p + n); n += 2; } else return false;
    uint32_t b = word(p + n);
    if ((a & 0xFFFFFF) < 0xE00000 || (b >> 8) < 0x62 || (b >> 8) > 0x6F || (b & 0xFF ? (int8_t)b : (int16_t)word(p + n + 2)) != -(int)(n + 2)) return false;
    /* A loop around it that also begins here, as for a row of variables: m64k would take its turns for turns of this one */
    for (uint32_t q = p + n + 2; q < p + n + 26; q += 2) {
        uint32_t w = word(q);
        if ((w & 0xF0F8) == 0x50C8 ? q + 2 + (int16_t)word(q + 2) == p : w >> 12 == 6 && q + 2 + (w & 0xFF ? (int8_t)w : (int16_t)word(q + 2)) == p) return false;
    }
    return true;
}
bool jit68_wait(uint32_t p) {
    uint32_t op = word(p);
    bool test = (op & 0xFF00) == 0x4A00 && (op & 0xC0) != 0xC0, load = (op & 0xC000) == 0 && (op & 0x3000) && (op & 0x1C0) == 0, compare = (op & 0xF000) == 0xB000 && (op & 0x1C0) < 0xC0;
    bool number = ((op & 0xFF00) == 0x0C00 && (op & 0xC0) != 0xC0) || (op & 0xFFC0) == 0x0800;
    return (test || load || compare || number) && waits(p);
}

/* ---- What an instruction is ---- */
enum { DN, AN, AT_, PLUS, MINUS, D16, IDX, ABSW, ABSL, PC16, PCIDX, IMM, NONE };
typedef struct { uint8_t mode, reg; uint16_t x; int32_t v; uint32_t live; } ea;        /* v: displacement, address or number; x: the extension word of an index;
                                                                                   live: where it is in the work RAM, if it has to be read there each time */
enum { MOVE68, MOVEA, ADD, SUB, AND68, OR68, EOR, CMP, ADDA, SUBA, CMPA, NEG, NOT68, CLR, TST, MOVEQ, SWAP, EXT, EXG, LEA, PEA, NOP68, RTE, RTS, MUL,
    BTST, BCHG, BCLR, BSET, TO_CCR, CCR_WITH, FROM_SR, TO_USP, FROM_USP, SCC, ADDX, SUBX, ASL, ASR, LSL, LSR, ROL, ROR, ROXL, ROXR, TO_MEM, FROM_MEM, LINK, UNLK, BCC, DBCC, BRA, BSR, JMP, JSR };
enum { NV = 1, ZC = 2, X = 4, ALL = 7 };
typedef struct {
    uint32_t pc, next, to;
    uint16_t op;
    uint8_t what, size, cc;     /* size in bytes */
    ea src, dst;
    uint8_t reads, writes, live;/* flags. live: what is still looked at after it */
    bool chip;                  /* one of its accesses may reach a chip, and that may end the run */
    bool quick;                 /* a small number in the opcode: other cycles */
    bool ends;
} ins;

static const uint8_t ea_cycles[] = {0, 0, 4, 4, 6, 8, 10, 8, 12, 8, 10, 4, 0};
static bool fixed_ea(const ea *e) { return e->mode >= ABSW && e->mode <= PC16; }
/* Work RAM or cartridge for sure. The stack counts as RAM: if it ever isn't, the run only ends later */
static bool memory(const ea *e) {
    if (e->mode <= AN || e->mode >= PC16) return true;
    if (e->live) return false;
    if (e->mode == ABSW || e->mode == ABSL) { uint32_t a = e->v & 0xFFFFFF; return a >= 0xFF0000 || a < md.rom_size; }
    return e->reg == 7 && e->mode != IDX;
}
#ifdef JIT68_CHECK
uint32_t jit68_live_blocks, jit68_changes;      /* blocks made that read an operand of their own each time; blocks found changed */
#endif
static bool live_word(uint32_t a) { return in_ram(a) && operand[a >> 4 & 0xFFF] >> (a >> 1 & 7) & 1; }
static bool get_ea(ea *e, int mode, int reg, int size, uint32_t *pc) {
    uint32_t at = *pc;
    *e = (ea){.mode = mode < 7 ? mode : 7 + reg, .reg = reg};
    switch (e->mode) {
    case D16: case ABSW: e->v = (int16_t)word(*pc); *pc += 2; break;
    case IDX: e->x = word(*pc); e->v = (int8_t)e->x; *pc += 2; break;
    case ABSL: e->v = dword(*pc); *pc += 4; break;
    case PC16: e->v = *pc + (int16_t)word(*pc); *pc += 2; break;
    case PCIDX: e->x = word(*pc); e->v = *pc + (int8_t)e->x; *pc += 2; break;
    case IMM: if (size == 4) e->v = dword(*pc), *pc += 4; else e->v = size == 1 ? (int8_t)word(*pc) : (int16_t)word(*pc), *pc += 2; break;
    }
    if ((e->mode == ABSW || e->mode == ABSL || e->mode == IMM) && (live_word(at) || (*pc - at == 4 && live_word(at + 2)))) e->live = at;
    return e->mode <= IMM;
}
static bool can_write(const ea *e) { return e->mode <= ABSL; }

static bool decode_one(ins *i, uint32_t pc) {
    uint32_t op = word(pc), at = pc + 2;
    int m = op >> 3 & 7, r = op & 7, n = op >> 9 & 7, z = op >> 6 & 3, size = z < 3 ? 1 << z : 0;
    const ea dn = {.mode = DN, .reg = n}, an = {.mode = AN, .reg = n};
    *i = (ins){.pc = pc, .op = op, .size = size, .src = {.mode = NONE}, .dst = {.mode = NONE}, .writes = NV | ZC};
    switch (op >> 12) {
    case 0:
        if (op & 0x100 || n == 4) {
            if (m == AN) return false;                  /* MOVEP */
            i->what = BTST + z;
            i->reads = ZC; i->writes = 0;
            if (op & 0x100) i->src = dn; else get_ea(&i->src, 7, 4, 1, &at);
            if (!get_ea(&i->dst, m, r, 1, &at) || i->dst.mode == IMM || (z && !can_write(&i->dst))) return false;
            i->size = m == DN ? 4 : 1;
            break;
        }
        if ((op & 0xF1FF) == 0x3C && n < 6 && n != 2 && n != 3) { i->what = CCR_WITH; i->reads = i->writes = ALL; get_ea(&i->src, 7, 4, 1, &at); break; }
        if (!size || n == 7 || (op & 0x3F) == 0x3C) return false;
        i->what = (const uint8_t[]){OR68, AND68, SUB, ADD, 0, EOR, CMP}[n];
        get_ea(&i->src, 7, 4, size, &at);
        if (!get_ea(&i->dst, m, r, size, &at) || m == AN || !can_write(&i->dst)) return false;
        if (i->what == ADD || i->what == SUB) i->writes = ALL;
        break;
    case 1: case 2: case 3:
        i->size = size = op >> 12 == 1 ? 1 : op >> 12 == 2 ? 4 : 2;
        i->what = MOVE68;
        if (!get_ea(&i->src, m, r, size, &at) || (size == 1 && m == AN)) return false;
        if (!get_ea(&i->dst, op >> 6 & 7, n, size, &at) || !can_write(&i->dst)) return false;
        if (i->dst.mode == AN) { if (size == 1) return false; i->what = MOVEA; i->writes = 0; }
        break;
    case 4:
        if ((op & 0x1C0) == 0x1C0) {
            i->what = LEA; i->writes = 0; i->dst = an;
            if (!get_ea(&i->src, m, r, 2, &at) || m < AT_ || m == PLUS || m == MINUS || i->src.mode == IMM) return false;
            break;
        }
        if ((op & 0xFB80) == 0x4880 && m != DN) {       /* MOVEM */
            i->what = op & 0x400 ? FROM_MEM : TO_MEM; i->writes = 0;
            i->size = op & 0x40 ? 4 : 2;
            i->src.x = word(at); at += 2;               /* which registers */
            if (!get_ea(&i->dst, m, r, 2, &at) || m < AT_ || i->dst.mode == IMM || (m == MINUS && i->what == FROM_MEM) || (m == PLUS && i->what == TO_MEM)) return false;
            if (i->what == TO_MEM && !can_write(&i->dst)) return false;
            break;
        }
        if ((op & 0xFFB8) == 0x4880) { i->what = EXT; i->size = op & 0x40 ? 4 : 2; i->dst = (ea){.mode = DN, .reg = r}; break; }
        if ((op & 0xFFF8) == 0x4840) { i->what = SWAP; i->size = 4; i->dst = (ea){.mode = DN, .reg = r}; break; }
        if ((op & 0xFFC0) == 0x4840) {
            i->what = PEA; i->writes = 0;
            if (!get_ea(&i->src, m, r, 2, &at) || m < AT_ || m == PLUS || m == MINUS || i->src.mode == IMM) return false;
            break;
        }
        if ((op & 0xFF80) == 0x4E80) {
            i->what = op & 0x40 ? JMP : JSR; i->writes = 0; i->ends = true;
            if (!get_ea(&i->src, m, r, 2, &at) || m < AT_ || m == PLUS || m == MINUS || i->src.mode == IMM) return false;
            break;
        }
        if ((op & 0xFFF0) == 0x4E50 && r != 7) {
            i->what = op & 8 ? UNLK : LINK; i->writes = 0; i->dst = (ea){.mode = AN, .reg = r};
            if (i->what == LINK) i->dst.v = (int16_t)word(at), at += 2;
            break;
        }
        if (op - 0x4E71 <= 4 && op & 1) { i->what = NOP68 + (op >> 1 & 3); i->writes = 0; i->ends = op != 0x4E71; break; }
        if ((op & 0xFFF0) == 0x4E60) {
            i->what = op & 8 ? FROM_USP : TO_USP; i->writes = 0; i->reads = ALL;        /* left to m64k outside the supervisor mode */
            *(op & 8 ? &i->dst : &i->src) = (ea){.mode = AN, .reg = r};
            break;
        }
        if ((op & 0xFFC0) == 0x40C0) {
            i->what = FROM_SR; i->size = 2; i->writes = 0; i->reads = ALL;
            if (!get_ea(&i->dst, m, r, 2, &at) || m == AN || !can_write(&i->dst)) return false;
            break;
        }
        if ((op & 0xFFC0) == 0x44C0) {
            i->what = TO_CCR; i->size = 2; i->writes = ALL;
            if (!get_ea(&i->src, m, r, 2, &at) || m == AN) return false;
            break;
        }
        if (!size) return false;
        switch (op >> 8 & 15) {
        case 2: i->what = CLR; break;
        case 4: i->what = NEG; i->writes = ALL; break;
        case 6: i->what = NOT68; break;
        case 10: i->what = TST; break;
        default: return false;
        }
        if (!get_ea(&i->dst, m, r, size, &at) || m == AN || !can_write(&i->dst)) return false;
        break;
    case 5:
        i->cc = op >> 8 & 15;
        if (!size) {
            if (m != AN) {
                i->what = SCC; i->size = 1; i->writes = 0; i->reads = i->cc < 2 ? 0 : NV | ZC;
                if (!get_ea(&i->dst, m, r, 1, &at) || !can_write(&i->dst)) return false;
                break;
            }
            i->what = DBCC; i->writes = 0; i->reads = i->cc == 1 ? 0 : NV | ZC;
            if (i->cc == 0) return false;
            i->dst = (ea){.mode = DN, .reg = r};
            i->to = at + (int16_t)word(at); at += 2;
            break;
        }
        i->quick = true;
        i->src = (ea){.mode = IMM, .v = n ? n : 8};
        if (!get_ea(&i->dst, m, r, size, &at) || !can_write(&i->dst)) return false;
        if (m == AN) { if (size == 1) return false; i->what = op & 0x100 ? SUBA : ADDA; i->writes = 0; }
        else i->what = op & 0x100 ? SUB : ADD, i->writes = ALL;
        break;
    case 6: {
        int32_t d = (int8_t)op;
        i->to = at + d; i->size = 1;
        if (!d) i->to = at + (int16_t)word(at), at += 2, i->size = 2;
        i->cc = op >> 8 & 15; i->writes = 0;
        i->what = i->cc == 0 ? BRA : i->cc == 1 ? BSR : BCC;
        if (i->what == BCC) i->reads = NV | ZC; else i->ends = true;
        break;
    }
    case 7:
        if (op & 0x100) return false;
        i->what = MOVEQ; i->dst = dn; i->src = (ea){.mode = IMM, .v = (int8_t)op}; i->size = 4;
        break;
    case 8: case 9: case 11: case 12: case 13: {
        int t = op >> 12;
        i->what = t == 8 ? OR68 : t == 9 ? SUB : t == 11 ? CMP : t == 12 ? AND68 : ADD;
        if (!size) {
            if (t == 8) return false;                   /* a division */
            i->size = size = op & 0x100 ? 4 : 2;
            if (t == 12) {
                i->what = MUL; i->size = 2; i->dst = dn;
                if (!get_ea(&i->src, m, r, 2, &at) || m == AN) return false;
                break;
            }
            i->what = t == 9 ? SUBA : t == 11 ? CMPA : ADDA;
            i->dst = an;
            if (t != 11) i->writes = 0;
            if (!get_ea(&i->src, m, r, size, &at)) return false;
            break;
        }
        if (t == 9 || t == 13) i->writes = ALL;
        if (!(op & 0x100)) { i->dst = dn; if (!get_ea(&i->src, m, r, size, &at) || (m == AN && (size == 1 || t == 8 || t == 12))) return false; break; }
        if (t == 11) { if (m == AN) return false; i->what = EOR; }
        else if (t == 12 && m <= AN) {
            if (z == 0 || (z == 2 && m == DN)) return false;
            i->what = EXG; i->writes = 0; i->size = 4;
            i->src = z == 1 && m == AN ? an : dn;
            i->dst = (ea){.mode = m, .reg = r};
            break;
        } else if (m == DN && (t == 9 || t == 13)) {
            i->what = t == 9 ? SUBX : ADDX; i->reads = ZC | X;
            i->src = (ea){.mode = DN, .reg = r}; i->dst = dn;
            break;
        } else if (m <= AN) return false;               /* with X in memory, or BCD */
        i->src = dn;
        if (!get_ea(&i->dst, m, r, size, &at) || !can_write(&i->dst)) return false;
        break;
    }
    case 14:
        {
        const int kind = size ? op >> 3 & 3 : n;
        if (kind > 3) return false;
        i->what = (const uint8_t[]){ASR, ASL, LSR, LSL, ROXR, ROXL, ROR, ROL}[kind * 2 + (op >> 8 & 1)];
        i->writes = i->what == ROL || i->what == ROR ? NV | ZC : ALL;
        i->reads = kind == 2 ? X : 0;
        i->src = (ea){.mode = IMM, .v = !size ? 1 : n ? n : 8};
        i->dst = (ea){.mode = DN, .reg = r};
        if (!size) {                                    /* in memory, by one */
            i->size = 2;
            if (!get_ea(&i->dst, m, r, 2, &at) || m < AT_ || !can_write(&i->dst)) return false;
        } else if (op & 0x20) {
            if (kind == 2) return false;
            i->src = dn; i->reads = ALL;                /* left to m64k when it is far */
        }
        }
        break;
    default: return false;
    }
    i->next = at;
    if (i->what != LEA && i->what != PEA && i->what != JMP && i->what != JSR) i->chip = !memory(&i->src) || !memory(&i->dst);
    return true;
}

static bool live_fits(const ins *i, uint32_t pc) {
    if (i->src.live && ((i->src.mode == IMM && i->what != MOVE68 && i->what != MOVEA) || i->what == LEA || i->what == PEA || i->what == JSR)) return false;
    for (uint32_t a = pc; a < i->next; a += 2) if (live_word(a)) {
        const ea *e[2] = {&i->src, &i->dst};
        bool known = false;
        for (int k = 0; k < 2; k++) if (e[k]->live && a >= e[k]->live && a < e[k]->live + (e[k]->mode == ABSW || (e[k]->mode == IMM && i->size < 4) ? 2 : 4)) known = true;
        if (!known) return false;
    }
    return true;
}
/* False: this one is left to m64k */
static bool decode(ins *i, uint32_t pc) {
    if (!decode_one(i, pc)) return false;
    if (!in_ram(pc) || live_fits(i, pc)) return true;
    /* The marks are from another program, or on a word that has to be known here. Without them the block compares these words, and gives up
       when they change too often */
    for (uint32_t a = pc; a < i->next; a += 2) operand[a >> 4 & 0xFFF] &= ~(1 << (a >> 1 & 7));
    return decode_one(i, pc);
}

/* ---- The registers of the 68000 in those of the N64 ----
   0-7 D, 8-15 A, 16-23 the address in an A register as the N64 sees it. `off`: how far that A register has moved on since. */
#define SLOTS 10
static const uint8_t slot[SLOTS] = {S0, S1, S2, S3, S4, S5, T7, T8, T9, A3};
static int8_t own[SLOTS], where[24];
static uint8_t bits[SLOTS];     /* how many of the low bits are right */
static uint16_t used[SLOTS], now;
static int32_t off[8];
/* The empty delay slot of the newest way out. A register's value that is needed soon goes there */
typedef struct { uint32_t *from, to; uint8_t r, size : 4, flags : 3, core : 1; } way;     /* flags: those still to be made there, from register r. core: m64k goes on */
static way ways[3 * MOST + 4];
static int way_n;
static uint32_t *gap;
static void forget(int n) { if (where[n] >= 0) own[(int)where[n]] = -1, where[n] = -1; }
static int take(int n) {
    int s = where[n];
    if (s < 0) {
        for (int k = 0; k < SLOTS && s < 0; k++) if (own[k] < 0) s = k;
        if (s < 0) for (int k = 0; k < SLOTS; k++) if (used[k] < now && (s < 0 || used[k] < used[s])) s = k;
        assertf(s >= 0, "no register left");
        if (own[s] >= 0) where[(int)own[s]] = -1;
        own[s] = n; where[n] = s; bits[s] = 0;
    }
    used[s] = now;
    return s;
}
static __attribute__((noinline)) void load_early(int r) {
    if (gap != jit_at - 2 || (way_n && ways[way_n - 1].flags && ways[way_n - 1].r == r)) return;
    *gap = *--jit_at;
    gap = 0;
}
static int value(int n, int size) {
    int s = take(n);
    if (bits[s] < size * 8) {
        LW(slot[s], 4 * n, A0);
        bits[s] = 32;
        if (gap) load_early(slot[s]);
    }
    return slot[s];
}
/* The register for a new value. It may be the one that holds the old value */
static int new(int n) { return slot[take(n)]; }
/* The new value is in the register that new() gave */
static void changed(int n, int size) {
    int s = where[n];
    if (size == 4) SW(slot[s], 4 * n, A0); else if (size == 2) SH(slot[s], 4 * n + 2, A0); else SB(slot[s], 4 * n + 3, A0);
    bits[s] = size * 8;
    if (n >= 8) forget(8 + n);
}
static int map(int n) {
    if (where[16 + n] < 0) { int a = value(8 + n, 4), m = new(16 + n); OR(m, a, A2); off[n] = 0; }
    return new(16 + n);
}
static void move_on(int n, int by) {
    int a = value(8 + n, 4);
    ADDIU(a, a, by); SW(a, 4 * (8 + n), A0);
    off[n] += by;
    if (off[n] > 16000 || off[n] < -16000) forget(16 + n);
}

/* ---- Cycles ---- */
static int cyc, total;          /* not taken off yet; since the start of the block */
static void charge(int n) { cyc += n; total += n; }
static void sync(void) {
    if (cyc) ADDIU(A1, A1, -cyc);
    cyc = 0;
}
/* A way out of the block. Taken if the branch `b` is, whose delay slot takes the cycles off. Where the run ends it is a jump as well: the block
   that is made there begins the next run, or m64k would */
static void leave(uint32_t *b, uint32_t to, int cycles, bool core) {
    gap = ADDIU(A1, A1, -cycles);
    if (cycles) gap = 0; else *gap = 0;
    cyc -= cycles;
    ways[way_n++] = (way){.from = b, .to = to, .core = core};
}

static void number(int r, int32_t v) {
    if (v == (int16_t)v) ADDIU(r, ZERO, v);
    else if (!((uint32_t)v >> 16)) ORI(r, ZERO, v);
    else { LUI(r, (uint32_t)v >> 16); if (v & 0xFFFF) ORI(r, r, v); }
}

/* ---- Memory ---- */
typedef struct { uint8_t r; int16_t d; bool chip; } place;
static bool far(int32_t d) { return d > 32000 || d < -32000; }
static place at_fixed(uint32_t a) {
    a |= 0xFF000000;
    if (a >= 0xFFFF8000) return (place){ZERO, a};
    if (far((int16_t)a)) { number(T4, a); return (place){T4, 0}; }
    LUI(T4, (a + 0x8000) >> 16);
    return (place){T4, a};
}
static void index_of(int t, uint16_t x) {
    int r = value(x >> 12, x & 0x800 ? 4 : 2);
    if (x & 0x800) MOVE(t, r); else SLL(t, r, 16), SRA(t, t, 16);
}
/* An operand that the program changes, sign-extended */
static void read_live(int r, uint32_t a, int size) {
    uint32_t p = (uint32_t)md.ram + (a & 0xFFFF);
    LUI(r == T4 ? T4 : T0, (p + 0x8000) >> 16);
    int b = r == T4 ? T4 : T0;
    if (size == 2) LH(r, (int16_t)p, b);
    else if (size == 1) LB(r, (int16_t)p + 1, b);
    else { ADDIU(T0, b, (int16_t)p); LWL(r, 0, T0); LWR(r, 3, T0); }
}
/* The address of an operand, for LW and the like. Moves the A register of (An)+ and -(An). Uses T4, and T0 for an index */
static place at(const ea *e, int size) {
    int n = e->reg, m, by = size == 1 && n == 7 ? 2 : size;
    place p = {0};
    switch (e->mode) {
    case AT_: m = map(n); p = (place){m, off[n]}; break;
    case PLUS: m = map(n); p = (place){m, off[n]}; move_on(n, by); break;
    case MINUS: m = map(n); p = (place){m, off[n] - by}; move_on(n, -by); break;
    case D16: m = map(n);
        if (far(off[n] + e->v)) { ADDIU(T4, value(8 + n, 4), e->v); OR(T4, T4, A2); p = (place){T4, 0}; }
        else p = (place){m, off[n] + e->v};
        break;
    case IDX: index_of(T0, e->x); ADDU(T4, value(8 + n, 4), T0); ADDIU(T4, T4, e->v); OR(T4, T4, A2); p = (place){T4, 0}; break;
    case PCIDX: index_of(T0, e->x); number(T4, e->v | 0xFF000000); ADDU(T4, T4, T0); p = (place){T4, 0}; break;
    default:
        if (e->live) { read_live(T4, e->live, e->mode == ABSW ? 2 : 4); OR(T4, T4, A2); p = (place){T4, 0}; }
        else p = at_fixed(e->v);
    }
    p.chip = !memory(e);
    return p;
}
static void load(int r, place p, int size) {
    if (p.chip) sync();
    if (size == 4) LWL(r, p.d, p.r), LWR(r, p.d + 3, p.r);
    else if (size == 2) LHU(r, p.d, p.r);
    else LBU(r, p.d, p.r);
}
/* fast.S knows a store to a chip by its register: t6 */
static void store(int r, place p, int size, bool backwards) {
    if (p.chip) { sync(); if (r != T6) MOVE(T6, r); r = T6; }
    if (size == 4 && backwards) SWR(r, p.d + 3, p.r), SWL(r, p.d, p.r);
    else if (size == 4) SWL(r, p.d, p.r), SWR(r, p.d + 3, p.r);
    else if (size == 2) SH(r, p.d, p.r);
    else SB(r, p.d, p.r);
}

/* ---- Flags: s6 N in bit 31 and N^V in bit 63; s7 not Z in the low half, C in bit 32; s8 X in bit 0 ---- */
static int live;
static bool clean;              /* the high half of s7 is empty */
static uint8_t flags_r, flags_size;     /* what they were made from last */
static void flags_of(int r, int size) {
    flags_r = r; flags_size = size;
    int sh = 32 - 8 * size;
    if (live & NV) SLL(S6, r, sh);
    if (live & ZC) { if (live & NV) AND(S7, S6, V1); else SLL(S7, r, sh), AND(S7, S7, V1); clean = true; }
}
/* a + b or a - b; b may be a number. The result goes to r, if not 0. Uses T0 to T3 */
static void sum(bool minus, int r, int a, int b, bool isnum, int32_t v, int size) {
    int sh = 32 - 8 * size, b32 = T1;
    uint32_t up = (uint32_t)v << sh;
    if (live & ALL) {
        if (isnum) { if (up) number(T1, up); else b32 = ZERO; } else SLL(T1, b, sh);
        SLL(T0, a, sh);
        if (live & NV) { if (minus) DSUBU(S6, T0, b32); else DADDU(S6, T0, b32); }
        if (live & (ZC | X)) {
            int to = live & ZC ? S7 : T2;
            AND(T0, T0, V1);
            if (!isnum || up >> 31) AND(T1, T1, V1);
            if (minus) DSUBU(to, T0, b32); else DADDU(to, T0, b32);
            if (live & ZC) clean = false;
            if (live & X) DSRL(S8, to, 32);
        }
    }
    if (!r) return;
    if (isnum) { int32_t k = minus ? -v : v; if (k == (int16_t)k) ADDIU(r, a, k); else { number(T3, v); if (minus) SUBU(r, a, T3); else ADDU(r, a, T3); } }
    else if (minus) SUBU(r, a, b); else ADDU(r, a, b);
}
/* A branch that is taken if the condition is true */
static uint32_t *branch(int cc) {
    switch (cc) {
    case 2: case 3: SLL(T0, S7, 0); SLTIU(T0, T0, 1); if (!clean) { DSRL(T1, S7, 32); ANDI(T1, T1, 1); OR(T0, T0, T1); } return cc == 2 ? BEQ(T0, ZERO) : BNE(T0, ZERO);
    case 4: case 5: DSRL(T1, S7, 32); ANDI(T1, T1, 1); return cc == 4 ? BEQ(T1, ZERO) : BNE(T1, ZERO);
    case 6: case 7: { int r = S7; if (!clean) SLL(T0, S7, 0), r = T0; return cc == 6 ? BNE(r, ZERO) : BEQ(r, ZERO); }
    case 8: case 9: DSRL(T0, S6, 63); SRL(T1, S6, 31); ANDI(T1, T1, 1); return cc == 8 ? BEQ(T0, T1) : BNE(T0, T1);
    case 10: case 11: SLL(T0, S6, 0); return cc == 10 ? BGEZ(T0) : BLTZ(T0);
    case 12: return BGEZ(S6);
    case 13: return BLTZ(S6);
    default: SLL(T0, S7, 0); SLTIU(T0, T0, 1); SLT(T1, S6, ZERO); OR(T0, T0, T1); return cc == 14 ? BEQ(T0, ZERO) : BNE(T0, ZERO);
    }
}

/* The flags as the 68000 has them, to t0 */
static void flags_out(void) {
    DSRL(T0, S6, 63); SRL(T1, S6, 31); XOR(T0, T0, T1); SLL(T0, T0, 1); SLL(T1, T1, 3); OR(T0, T0, T1);
    DSRL(T1, S7, 32); ANDI(T1, T1, 1); OR(T0, T0, T1);
    SLL(T1, S7, 0); SLTIU(T1, T1, 1); SLL(T1, T1, 2); OR(T0, T0, T1);
    ANDI(T1, S8, 1); SLL(T1, T1, 4); OR(T0, T0, T1);
}
static void flags_in(int r) {
    if (live & NV) { SLL(T1, r, 28); DSLL(S6, r, 62); XOR(S6, S6, T1); }
    if (live & ZC) { ANDI(T1, r, 4); XORI(T1, T1, 4); DSLL(S7, r, 32); OR(S7, S7, T1); clean = false; }
    if (live & X) SRL(S8, r, 4);
}

/* ---- Leaving ---- */
static uint32_t from;           /* the block's own pc */
static uint32_t *find(uint32_t pc) {
    for (int b = first[pc >> 1 & (PLACES - 1)]; b; b = more[b - 1]) if (blocks[b - 1].pc == pc) return blocks[b - 1].code;
    return 0;
}
/* What seldom runs lies apart from the blocks, or it would take their room in the instruction cache. A branch reaches 32768 instructions */
#define APART 4096
static uint32_t *apart, *apart_end;
static bool apart_used(const uint32_t *at) { return apart_end - apart < 1024 || at - apart > 28000; }
static void turn(void) { uint32_t *t = jit_at; jit_at = apart; apart = t; }      /* writes there from now on, or here again */
static bool elsewhere(uint32_t to) {            /* not by a tie between two blocks */
    return (to & 1) || !(to < JIT68_TEST + 0x1000 || (in_ram(to) && to >> 24 == from >> 24 && in_ram(from))) || (in_ram(from) && !in_ram(to)) || jit68_wait(to);
}
/* Looks for the block at `to`. When there is one, the jump or branch at `site` goes there itself, see jit68_link() */
static void tie(uint32_t to, const void *how, uint32_t *site) {
    const bool other = elsewhere(to);
    LUI(T4, to >> 16);
    if (other) J(jit68_go); else JAL(how);
    ORI(T4, T4, to);
    if (!other) op_((uint32_t)site);
}
static uint32_t *known(uint32_t to) {
#ifdef JIT68_CHECK
    return 0;
#else
    return elsewhere(to) ? 0 : find(to);
#endif
}
static void jump_to(uint32_t to, int cycles, const void *how) {
    uint32_t *c = known(to), *site = J(c ? c : apart);
    ADDIU(A1, A1, -cycles);
    if (c) return;
    turn(); tie(to, how, site); turn();
}
static bool reaches(const uint32_t *from, const uint32_t *to) { return to - from - 1 == (int16_t)(to - from - 1); }
static void mapped_pc(uint32_t pc) { pc |= 0xFF000000; LUI(T5, pc >> 16); ORI(T5, T5, pc); }

/* ---- One instruction ---- */
static int ones(uint32_t v) { int n = 0; for (; v; v &= v - 1) n++; return n; }
static int reg_of(const ea *e) { return e->mode == AN ? 8 + e->reg : e->reg; }
/* Pushes the long in t6 on the stack */
static void push(void) { ea sp = {.mode = MINUS, .reg = 7}; store(T6, at(&sp, 4), 4, false); }

/* A shift by a register: the count in t5, its cycles taken off. A far one is left to m64k, or the block would ask for too much time at its start */
#define FAR 16
static void count_of(const ins *i) {
    ANDI(T5, value(i->src.reg, 1), 63);
    SLTIU(T0, T5, FAR + 1);
    leave(BEQ(T0, ZERO), i->pc, cyc, true);
    SLL(T0, T5, 1); SUBU(A1, A1, T0);
    total += 2 * FAR;
}

/* The source operand in a register, with its address's cycles: a register of the 68000's own, or t */
static int fetch(const ea *e, int size, int t) {
    charge(ea_cycles[e->mode]);
    if (e->mode <= AN) return value(reg_of(e), size);
    if (e->mode == IMM) { if (e->live) read_live(t, e->live, size); else number(t, e->v); return t; }
    load(t, at(e, size), size);
    return t;
}

static void one(const ins *i) {
    int size = i->size, sh = 32 - 8 * size, r, d;
    const ea *s = &i->src, *e = &i->dst;
    bool isnum = s->mode == IMM, logic = i->what == AND68 || i->what == OR68 || i->what == EOR;
    live = i->live & (i->writes | i->reads);
    switch (i->what) {
    case MOVE68:
        charge((size == 4 ? 12 - (e->mode <= AN ? 4 : 0) - (s->mode <= AN ? 4 : 0) : 4) - (e->mode == MINUS ? 2 : 0));
        if (e->mode == DN) {
            if (s->mode <= AN) { r = fetch(s, size, T6); d = new(e->reg); if (d != r) MOVE(d, r); }
            else {
                charge(ea_cycles[s->mode]);
                if (isnum) { d = new(e->reg); if (s->live) read_live(d, s->live, size); else number(d, s->v); }
                else { place p = at(s, size); d = new(e->reg); load(d, p, size); }
            }
            changed(e->reg, size);
            flags_of(d, size);
        } else {
            r = fetch(s, size, T6);
            /* move.l a0,-(a0) stores the old value */
            if (s->mode == AN && s->reg == e->reg && (e->mode == PLUS || e->mode == MINUS)) MOVE(T6, r), r = T6;
            charge(ea_cycles[e->mode]);
            store(r, at(e, size), size, e->mode == MINUS);
            flags_of(r, size);
        }
        break;
    case MOVEA:
        charge(size == 4 ? 8 - (s->mode <= AN ? 4 : 0) : 4);
        r = fetch(s, size, T5);
        d = new(8 + e->reg);
        if (size == 4 || isnum) { if (d != r) MOVE(d, r); } else SLL(d, r, 16), SRA(d, d, 16);
        changed(8 + e->reg, 4);
        break;
    case ADD: case SUB: case CMP: case AND68: case OR68: case EOR: {
        bool cmp = i->what == CMP, to_ea = i->op >> 12 == 0 || i->op >> 12 == 5 || i->op & 0x100;
        place p = {0};
        int a, after = 0;
        if (!to_ea) {
            charge(ea_cycles[s->mode]);
            if (size == 4) charge((s->mode <= AN ? 6 : 10) + (s->mode == DN || isnum ? 2 : 0) + (s->mode == AN && (i->what == ADD || i->what == SUB) ? 2 : 0) - (cmp && (s->mode == DN || isnum) ? 2 : 0));
            else charge(4);
            if (s->mode <= AN) r = value(reg_of(s), size); else { r = T5; if (!isnum) load(T5, at(s, size), size); }
        } else {
            r = isnum ? T5 : value(s->reg, size);
            if (i->quick || i->op >> 12) after = e->mode == DN ? (size == 4 ? 8 : 4) : size == 4 ? 16 : 8;
            else if (cmp) after = size == 4 ? (e->mode == DN ? 14 : 16) : 8;
            else after = e->mode == DN ? (size == 4 ? 16 : 8) : size == 4 ? 24 : 12;
        }
        if (e->mode == DN) a = value(e->reg, size);
        else { charge(ea_cycles[e->mode]); p = at(e, size); load(T6, p, size); a = T6; }
        charge(after);
        d = cmp ? 0 : e->mode == DN ? new(e->reg) : T6;
        if (logic) {
            uint32_t v = size == 4 ? (uint32_t)s->v : size == 2 ? s->v & 0xFFFF : s->v & 0xFF;
            if (isnum && !(v >> 16)) { if (i->what == AND68) ANDI(d, a, v); else if (i->what == OR68) ORI(d, a, v); else XORI(d, a, v); }
            else { if (isnum) number(T5, s->v); if (i->what == AND68) AND(d, a, r); else if (i->what == OR68) OR(d, a, r); else XOR(d, a, r); }
        } else sum(i->what != ADD, d, a, r, isnum, s->v, size);
        if (cmp) break;
        if (e->mode != DN) store(T6, p, size, false); else changed(e->reg, size);
        if (logic) flags_of(d, size);
        break;
    }
    case ADDA: case SUBA:
        if (i->quick) { charge(size == 4 ? 6 : 8); move_on(e->reg, i->what == SUBA ? -s->v : s->v); break; }
        charge(size == 2 ? 8 : 10 - (s->mode <= AN ? 2 : 0) + (isnum ? 2 : 0));
        r = fetch(s, size, T5);
        if (size == 2 && !isnum) { SLL(T5, r, 16); SRA(T5, T5, 16); r = T5; }
        d = value(8 + e->reg, 4);
        if (i->what == SUBA) SUBU(d, d, r); else ADDU(d, d, r);
        changed(8 + e->reg, 4);
        break;
    case CMPA:
        charge(size == 2 ? 6 : 10 - (s->mode <= AN ? 4 : 0));
        if (isnum) { charge(ea_cycles[IMM]); r = T5; } else r = fetch(s, size, T5);
        if (size == 2 && !isnum) { SLL(T5, r, 16); SRA(T5, T5, 16); r = T5; }
        sum(true, 0, value(8 + e->reg, 4), r, isnum, s->v, 4);
        break;
    case NEG: case NOT68: case CLR: {
        place p = {0};
        charge(ea_cycles[e->mode]);
        if (e->mode == DN) d = i->what == CLR ? new(e->reg) : value(e->reg, size);
        else { p = at(e, size); load(T6, p, size); d = T6; }
        charge(e->mode == DN ? (size == 4 ? 6 : 4) : size == 4 ? 16 : 8);
        if (i->what == NEG) { MOVE(T5, d); sum(true, 0, ZERO, T5, false, 0, size); SUBU(d, ZERO, T5); }
        else if (i->what == NOT68) NOR(d, d, ZERO);
        else MOVE(d, ZERO);
        if (e->mode != DN) store(T6, p, size, false); else changed(e->reg, size);
        if (i->what == CLR) { flags_r = ZERO; flags_size = size; if (live & NV) MOVE(S6, ZERO); if (live & ZC) MOVE(S7, ZERO), clean = true; }
        else if (i->what == NOT68) flags_of(d, size);
        break;
    }
    case TST:
        charge(4);
        r = fetch(e, size, T5);
        if (size == 4 && e->mode != DN) charge(4);
        flags_of(r, size);
        break;
    case MOVEQ:
        charge(4);
        d = new(e->reg); ADDIU(d, ZERO, s->v); changed(e->reg, 4);
        flags_of(d, 4);
        break;
    case SWAP:
        charge(4);
        d = value(e->reg, 4); SRL(T0, d, 16); SLL(d, d, 16); OR(d, d, T0); changed(e->reg, 4);
        flags_of(d, 4);
        break;
    case EXT:
        charge(4);
        d = value(e->reg, size / 2);
        SLL(d, d, size == 4 ? 16 : 24); SRA(d, d, size == 4 ? 16 : 24);
        changed(e->reg, size);
        flags_of(d, size);
        break;
    case EXG: {
        int a = reg_of(s), b = reg_of(e);
        charge(6);
        MOVE(T5, value(a, 4)); r = value(b, 4);
        MOVE(new(a), r); changed(a, 4);
        MOVE(new(b), T5); changed(b, 4);
        break;
    }
    case LEA: case PEA: {
        bool pea = i->what == PEA;
        charge(ea_cycles[s->mode] + (s->mode == IDX || s->mode == PCIDX ? 2 : 0) + (pea ? 8 : 0));
        if (s->mode == AT_ || s->mode == D16) { r = value(8 + s->reg, 4); d = pea ? T6 : new(8 + e->reg); ADDIU(d, r, s->v); }
        else if (s->mode == IDX || s->mode == PCIDX) {
            index_of(T0, s->x);
            if (s->mode == PCIDX) number(T4, s->v), ADDU(T4, T4, T0); else ADDU(T4, value(8 + s->reg, 4), T0), ADDIU(T4, T4, s->v);
            d = pea ? T6 : new(8 + e->reg); MOVE(d, T4);
        } else { d = pea ? T6 : new(8 + e->reg); number(d, s->v); }
        if (pea) push(); else changed(8 + e->reg, 4);
        break;
    }
    case LINK:
        MOVE(T6, value(8 + e->reg, 4));
        push();
        r = value(15, 4); d = new(8 + e->reg); MOVE(d, r); changed(8 + e->reg, 4);
        move_on(7, e->v);
        charge(16);
        break;
    case UNLK: {
        ea sp = {.mode = PLUS, .reg = 7};
        charge(12);
        r = value(8 + e->reg, 4); d = new(15); MOVE(d, r); changed(15, 4);
        load(T6, at(&sp, 4), 4);
        MOVE(new(8 + e->reg), T6); changed(8 + e->reg, 4);
        break;
    }
    case NOP68: charge(4); break;
    case MUL: {
        bool sign = i->op & 0x100;
        r = fetch(s, 2, T5);
        d = value(e->reg, 2);
        SLL(T0, r, 16); SLL(T1, d, 16);
        if (sign) { SRA(T0, T0, 16); SRA(T1, T1, 16); MULT(T0, T1); SLL(T1, T0, 1); XOR(T0, T0, T1); ANDI(T0, T0, 0xFFFF); }
        else { SRL(T0, T0, 16); SRL(T1, T1, 16); MULTU(T0, T1); }
        charge(38);
        total += 32;            /* two more for each bit */
        JAL(jit68_mul); NOP();
        d = new(e->reg); MFLO(d); changed(e->reg, 4);
        flags_of(d, 4);
        break;
    }
    case BTST: case BCHG: case BCLR: case BSET: {
        int mask = size == 4 ? 31 : 7, n = s->v & mask;
        place p = {0};
        if (isnum) charge(4);
        if (e->mode == DN && !(i->op & 0x40)) charge(2);
        charge(ea_cycles[e->mode]);
        if (e->mode == DN) d = value(e->reg, 4); else { p = at(e, 1); load(T6, p, 1); d = T6; }
        charge(i->what == BTST ? 4 : 8 - (size == 4 && n < 16 ? 2 : 0));
        if (isnum) { if (n < 16) ORI(T2, ZERO, 1u << n); else LUI(T2, 1u << (n - 16)); }
        else {
            ANDI(T0, value(s->reg, 1), mask); ORI(T2, ZERO, 1); SLLV(T2, T2, T0);
            if (size == 4 && i->what != BTST) { SRL(T0, T0, 4); SLL(T0, T0, 1); SUBU(A1, A1, T0); total += 2; }
        }
        AND(T3, T2, d);
        /* Z takes the bit, C stays */
        if (!(live & ZC)) {}
        else if (clean) AND(S7, T3, V1);
        else { DSRL(S7, S7, 32); DSLL(S7, S7, 32); AND(T1, T3, V1); OR(S7, S7, T1); }
        if (i->what == BTST) break;
        if (i->what == BCHG) XOR(d, d, T2); else if (i->what == BCLR) XOR(d, d, T3); else OR(d, d, T2);
        if (e->mode == DN) changed(e->reg, 4); else store(T6, p, 1, false);
        break;
    }
    case TO_CCR: charge(12); flags_in(fetch(s, 2, T5)); break;
    case CCR_WITH:
        charge(20);
        flags_out();
        if (i->op >> 8 == 0) ORI(T0, T0, s->v & 31); else if (i->op >> 8 == 2) ANDI(T0, T0, s->v & 31); else XORI(T0, T0, s->v & 31);
        flags_in(T0);
        break;
    case FROM_SR: {
        place p = {0};
        charge(ea_cycles[e->mode] + (e->mode == DN ? 6 : 8));
        if (e->mode != DN) { p = at(e, 2); if (p.chip) load(T6, p, 2); }
        flags_out();
        LW(T6, offsetof(m64k_t, sr), A0); ANDI(T6, T6, 0xFF00); OR(T6, T6, T0);
        if (e->mode == DN) { MOVE(new(e->reg), T6); changed(e->reg, 2); } else store(T6, p, 2, false);
        break;
    }
    case TO_USP: case FROM_USP:
        LW(T0, offsetof(m64k_t, sr), A0); ANDI(T0, T0, 0x2000);
        leave(BEQ(T0, ZERO), i->pc, cyc, true);
        charge(4);
        if (i->what == TO_USP) SW(value(8 + s->reg, 4), offsetof(m64k_t, usp), A0);
        else { LW(new(8 + e->reg), offsetof(m64k_t, usp), A0); changed(8 + e->reg, 4); }
        break;
    case SCC: {
        place p = {0};
        charge(ea_cycles[e->mode] + (e->mode == DN ? 4 : 0));
        if (e->mode == DN) d = new(e->reg); else { d = T6; p = at(e, 1); if (p.chip) load(T6, p, 1); }
        uint32_t *yes = i->cc < 2 ? 0 : branch(i->cc);
        if (i->cc != 1) ADDIU(d, ZERO, -1);
        if (i->cc) MOVE(d, ZERO);
        if (yes) jit_here(yes);
        if (e->mode != DN) { store(T6, p, 1, false); charge(8); break; }
        changed(e->reg, 1);
        if (yes) { ANDI(T0, d, 2); SUBU(A1, A1, T0); total += 2; } else if (!i->cc) charge(2);
        break;
    }
    case ADDX: case SUBX: {
        const bool minus = i->what == SUBX;
        charge(size == 4 ? 8 : 4);
        r = value(s->reg, size); d = value(e->reg, size);
        ANDI(T5, S8, 1);
        if (live & ALL) {
            SLL(T2, T5, sh); SLL(T1, r, sh); SLL(T0, d, sh);
            if (live & NV) { if (minus) DSUBU(S6, T0, T1), DSUBU(S6, S6, T2); else DADDU(S6, T0, T1), DADDU(S6, S6, T2); }
            AND(T0, T0, V1); AND(T1, T1, V1);
            if (minus) DSUBU(T3, T0, T1), DSUBU(T3, T3, T2); else DADDU(T3, T0, T1), DADDU(T3, T3, T2);
            /* Z stays only if this is 0 as well */
            if (live & ZC) { if (!clean) AND(S7, S7, V1); OR(S7, S7, T3); clean = false; }
            if (live & X) DSRL(S8, T3, 32);
        }
        if (minus) SUBU(d, d, r), SUBU(d, d, T5); else ADDU(d, d, r), ADDU(d, d, T5);
        changed(e->reg, size);
        break;
    }
    case ASL: case LSL: case ASR: case LSR: case ROL: case ROR: case ROXL: case ROXR: {
        const int n = s->v, w = 8 * size;
        const bool by = !isnum;                         /* by t5 */
        uint32_t *zero = 0;
        place p = {0};
        if (by) count_of(i);
        charge(ea_cycles[e->mode] + (e->mode != DN ? 8 : (by ? 0 : 2 * n) + (size == 4 ? 8 : 6)));
        if (e->mode == DN) { r = value(e->reg, size); d = new(e->reg); } else { p = at(e, size); load(T6, p, size); r = d = T6; }
        SLL(T0, r, sh);
        switch (i->what) {
        case ASL: case LSL:                             /* C is the last bit that falls out */
            AND(T1, T0, V1);
            if (by) DSLLV(T1, T1, T5); else DSLL(T1, T1, n);
            if (live & NV) {
                SLL(S6, T1, 0);
                /* V: the bits that fell out weren't all like the new sign */
                if (i->what == ASL) { if (by) DSRAV(T2, S6, T5); else DSRA(T2, S6, n); SUBU(T2, T2, T0); SLTU(T2, ZERO, T2); DSLL(T2, T2, 63); XOR(S6, S6, T2); }
            }
            if (live & ZC) MOVE(S7, T1), clean = false;
            if (live & X) { if (by) zero = BEQ(T5, ZERO), DSRL(T2, T1, 32), MOVE(S8, T2), jit_here(zero); else DSRL(S8, T1, 32); }
            SRL(d, T1, sh);
            break;
        case ASR: case LSR:                             /* one bit more, for C */
            if (i->what == ASR) SRA(T0, T0, sh); else if (sh) SRL(T0, T0, sh); else AND(T0, T0, V1);
            if (by) { DSLL(T0, T0, 1); if (i->what == ASR) DSRAV(T0, T0, T5); else DSRLV(T0, T0, T5); }
            else if (n > 1) { if (i->what == ASR) SRA(T0, T0, n - 1); else DSRL(T0, T0, n - 1); }
            DSRA(T1, T0, 1);
            if (live & (ZC | X)) ANDI(T2, T0, 1);
            SLL(d, T1, 0);
            if (live & NV) SLL(S6, T1, sh);
            if (live & ZC) { SLL(T1, T1, sh); AND(T1, T1, V1); DSLL(S7, T2, 32); OR(S7, S7, T1); clean = false; }
            if (live & X) { if (by) zero = BNE(T5, ZERO), ANDI(T1, S8, 1), MOVE(T2, T1), jit_here(zero); MOVE(S8, T2); }
            break;
        case ROL: case ROR: {
            const int left = i->what == ROL ? n & (w - 1) : (w - n) & (w - 1);
            SRL(T0, T0, sh);
            if (by) {
                if (i->what == ROL) ANDI(T3, T5, w - 1); else SUBU(T3, ZERO, T5), ANDI(T3, T3, w - 1);
                SLLV(T1, T0, T3); ADDIU(T2, ZERO, w); SUBU(T2, T2, T3);
                if (size == 4) { SRLV(T2, T0, T2); } else DSRLV(T2, T0, T2);
                OR(d, T1, T2);
            } else if (left) { SLL(T1, T0, left); SRL(T0, T0, w - left); OR(d, T0, T1); } else MOVE(d, T0);
            if (live & NV) SLL(S6, d, sh);
            if (live & ZC) {
                /* C is the bit that went around last: the lowest after ROL, the highest after ROR */
                SLL(T1, d, sh); AND(S7, T1, V1);
                if (i->what == ROL) ANDI(T0, d, 1); else DSRL(T0, S7, 31);
                if (by) { SLTU(T1, ZERO, T5); AND(T0, T0, T1); }
                DSLL(T0, T0, 32); OR(S7, S7, T0);
                clean = false;
            }
            break;
        }
        default: {                                      /* X goes around with them, above the highest */
            const int left = i->what == ROXL ? n : w + 1 - n;
            if (sh) SRL(T0, T0, sh); else AND(T0, T0, V1);
            ANDI(T1, S8, 1); DSLL(T1, T1, w); OR(T0, T0, T1);
            DSLL(T1, T0, left); DSRL(T0, T0, w + 1 - left); OR(T0, T0, T1);
            SLL(d, T0, 0);
            if (live & NV) SLL(S6, T0, sh);
            if (live & ZC) DSLL(S7, T0, sh), clean = false;
            if (live & X) DSRL(S8, T0, w);
        }
        }
        if (e->mode == DN) changed(e->reg, size); else store(T6, p, size, false);
        break;
    }
    case TO_MEM: case FROM_MEM: {
        bool to = i->what == TO_MEM, down = e->mode == MINUS, own_reg = down || e->mode == PLUS;
        int regs = s->x, n = ones(regs), k = 0;
        place p;
        charge((to ? 4 : 8) + ea_cycles[e->mode] - (down ? 2 : 0));
        if (own_reg) { r = map(e->reg); p = (place){r, off[e->reg], !memory(e)}; } else p = at(e, size);
        if (far(p.d + 64) || far(p.d - 64)) { ADDIU(T4, p.r, p.d); p.r = T4; p.d = 0; }
        for (int q = 0; q < 16; q++) if (regs >> q & 1) {
            int reg = down ? 15 - q : q;
            place x = p;
            k++;
            x.d += down ? -size * k : size * (k - 1);
            if (to) {
                int held = where[reg];
                charge(size == 4 ? 8 : 4);
                if (held >= 0 && bits[held] >= size * 8) r = slot[held]; else LW(T6, 4 * reg, A0), r = T6;
                store(r, x, size, false);
            } else {
                if (x.chip) sync();
                if (size == 4) LWL(T6, x.d, x.r), LWR(T6, x.d + 3, x.r); else LH(T6, x.d, x.r);
                charge(size == 4 ? 8 : 4);
                SW(T6, 4 * reg, A0);
            }
        }
        /* An address register that was loaded and moves itself ends where the memory did */
        if (!to) for (int q = 0; q < 16; q++) if (regs >> q & 1 && !(own_reg && q == 8 + e->reg)) { forget(q); if (q >= 8) forget(8 + q); }
        if (own_reg) move_on(e->reg, down ? -size * n : size * n);
        break;
    }
    }
}

/* ---- A block ---- */
static ins in[MOST];
static bool may_change(const ins *i, uint32_t start) {
    const ea *e = &i->dst;
    if (i->what == TST || i->what == CMP || i->what == CMPA || i->what == BTST || i->what == FROM_MEM || e->mode <= AN || e->mode > ABSL) return false;
    if (e->mode < ABSW) return e->reg != 7;             /* the stack is somewhere else */
    if (e->live) return true;
    return in_ram(e->v) && ((e->v - start + 64) & 0xFFFF) < 512;
}
static void same_program(uint32_t start, uint32_t end) {
    uint32_t hi = ((uint32_t)md.ram + (start & 0xFFFF) + 0x8000) >> 16, d = (uint32_t)&pc_diff, a = start;
    LUI(T0, (d + 0x8000) >> 16);
    LW(T0, (int16_t)d, T0);
    LUI(T1, (start - (start | 0xFF000000)) >> 16);
    uint32_t *no[64]; int n = 0;
    no[n++] = BNE(T0, T1);
    LUI(T0, hi);
    while (a < end) {
        int16_t lo = (uint32_t)md.ram + (a & 0xFFFF);
        if (live_word(a)) { a += 2; continue; }
        if (a & 2 || a + 2 == end || live_word(a + 2)) { LHU(T1, lo, T0); ORI(T2, ZERO, word(a)); a += 2; }
        else { LW(T1, lo, T0); LUI(T2, word(a)); ORI(T2, T2, word(a + 2)); a += 4; }
        no[n++] = BNE(T1, T2);
        NOP();
    }
    turn();
    for (int i = 1; i < n; i++) jit_here(no[i]);
    mapped_pc(start); J(jit68_stale); NOP();
    jit_here(no[0]);
    mapped_pc(start); J(jit68_core); NOP();
    turn();
}
/* The flags are made from its result alone. When the next instruction makes others, they are only needed where the block is left: made there then */
static bool later(const ins *i) {
    return i->what == MOVE68 || i->what == TST || i->what == AND68 || i->what == OR68 || i->what == EOR || i->what == NOT68 || i->what == CLR;
}
/* `careful`: asks after each instruction whether there is time for the next. For the end of a run, see jit68_careful() */
static uint32_t *translate(uint32_t start, bool careful) {
    int n = 0, room = 0;
    uint32_t pc = start;
    while (n < MOST && room < 40) {
        ins *i = &in[n];
        if (jit68_wait(pc) || !decode(i, pc)) break;
        n++; room++;
        if (i->what == TO_MEM || i->what == FROM_MEM) room += ones(i->src.x);
        pc = i->next;
        if (i->ends || (in_ram(start) && (may_change(i, start) || pc - start > 100))) break;
    }
    if (!n || (in_ram(start) && (start ^ in[n - 1].next) & 0x8000)) return 0;       /* one LUI has to do for all of it */
    from = start;
    int after = ALL;
    for (int k = n - 1; k >= 0; k--) {
        ins *i = &in[k];
        const bool can = i->chip || i->what == BCC || i->what == DBCC || i->ends;      /* it can be left there */
        if (can && !later(i)) after = ALL;
        i->live = careful ? ALL : after;
        if (can) after = ALL;
        after = (after & ~i->writes) | i->reads;
    }
    jit_begin(&jit68);
    if (apart_used(jit_at)) { apart = jit_at; apart_end = jit68.next = jit_at += APART; }
    uint32_t *const top = jit_at, *const top_apart = apart;
    for (int k = 0; k < SLOTS; k++) own[k] = -1, used[k] = 0;
    memset(where, -1, sizeof where);
    cyc = total = way_n = 0; now = 0; clean = false;
    /* Is there time for the whole block? m64k begins an instruction if any cycle is left */
    if (in_ram(start)) same_program(start, in[n - 1].next);
    uint32_t *check = ADDIU(T0, A1, 0);
    uint32_t *late = BLEZ(T0);
    gap = NOP();
    int need = 0;
    for (int k = 0; k < n; k++) {
        const ins *i = &in[k];
        const ea *s = &i->src;
        need = careful ? 0 : total; now++;
        if (careful && k) {
            ADDIU(T0, A1, -cyc);
            leave(BLEZ(T0), i->pc, cyc, false);
        }
        switch (i->what) {
        case BCC: {
            leave(branch(i->cc), i->to, cyc + 10, false);
            charge(i->size == 1 ? 8 : 12);
            break;
        }
        case DBCC: {
            uint32_t *over = i->cc == 1 ? 0 : branch(i->cc);
            if (over) NOP();
            const int d = value(i->dst.reg, 2), before = cyc;
            ANDI(T0, d, 0xFFFF);
            ADDIU(d, d, -1); changed(i->dst.reg, 2);
            leave(BNE(T0, ZERO), i->to, cyc + 10, false);
            if (!over) { charge(14); break; }
            /* The two ways on have different things in the registers, so both are ends */
            jump_to(i->next, cyc + 14, jit68_next);
            jit_here(over);
            jump_to(i->next, before + 12, jit68_next);
            goto stubs;
        }
        case BRA: jump_to(i->to, cyc + 10, jit68_tie); goto stubs;
        case BSR:
            charge(16);
            number(T6, i->next); push();
            jump_to(i->to, cyc + 2, jit68_tie);
            goto stubs;
        case JMP: case JSR:
            charge(ea_cycles[s->mode] + (i->what == JSR ? 8 : 0));
            if (s->live) read_live(T4, s->live, s->mode == ABSW ? 2 : 4);      /* a jump in the work RAM that the program aims anew */
            else if (s->mode == PCIDX) { index_of(T0, s->x); number(T4, s->v); ADDU(T4, T4, T0); }
            else if (s->mode == IDX) { index_of(T0, s->x); ADDU(T4, value(8 + s->reg, 4), T0); ADDIU(T4, T4, s->v); }
            else if (!fixed_ea(s)) ADDIU(T4, value(8 + s->reg, 4), s->v);
            if (i->what == JSR) { number(T6, i->next); push(); }
            charge(s->mode == ABSL ? 0 : s->mode == AT_ || s->mode == IDX || s->mode == PCIDX ? 4 : 2);
            if (fixed_ea(s) && !s->live) jump_to(s->v, cyc, jit68_tie); else { J(jit68_go); ADDIU(A1, A1, -cyc); }
            goto stubs;
        case RTS: {
            ea sp = {.mode = PLUS, .reg = 7};
            charge(16);
            load(T4, at(&sp, 4), 4);
            J(jit68_go); ADDIU(A1, A1, -cyc);
            goto stubs;
        }
        case RTE: charge(20); J(jit68_rte); ADDIU(A1, A1, -cyc); goto stubs;
        default: one(i);
        }
        if (i->chip) {          /* the access may have ended the run */
            leave(BLEZ(A1), i->next, cyc, false);
            if (later(i)) { way *w = &ways[way_n - 1]; w->flags = (NV | ZC) & ~i->live; w->r = flags_r; w->size = flags_size; }
        }
    }
    {
        ins i;
        if (jit68_wait(pc) || !decode(&i, pc)) { mapped_pc(pc); J(jit68_core); ADDIU(A1, A1, -cyc); }
        else jump_to(pc, cyc, jit68_next);
    }
stubs:
    gap = 0;
    turn();
    for (int k = 0; k < way_n; k++) {
        const way *w = &ways[k];
        uint32_t *c = w->flags || w->core ? 0 : w->to == start && !careful ? top : known(w->to);
#ifdef JIT68_CHECK
        c = 0;
#endif
        if (c && reaches(w->from, c)) { jit_aim(w->from, c); continue; }
        jit_here(w->from);
        if (w->flags) { live = w->flags; flags_of(w->r, w->size); }
        if (w->core) { mapped_pc(w->to); J(jit68_core); NOP(); }
        else tie(w->to, jit68_tie, w->flags ? 0 : w->from);
    }
    *check |= -need & 0xFFFF;
    jit_here(late);
    mapped_pc(start);
    if (careful || in_ram(start)) J(jit68_core), NOP(); else JAL(jit68_late), NOP(), op_(0);        /* how often */
    turn();
    jit_visible(top_apart, apart);
    assertf(apart <= apart_end && jit_at - top_apart < 32768, "too much or too far apart at %06lx", start);
    assertf(jit_at - top < 2048, "a block of %d words at %06lx", (int)(jit_at - top), start);
#ifdef JIT68_CHECK
    if (in_ram(start)) for (uint32_t a = start; a < in[n - 1].next; a += 2) if (live_word(a)) { jit68_live_blocks++; break; }
#endif
    if (careful) { uint32_t *c = jit_end(&jit68, (jit_block){.pc = start}); more[jit68.block_n - 1] = 0; return c; }
    if (in_ram(start)) {
        int k = made_n++ % 64;
        for (int o = 0; o < 64; o++) if (made_from[o].pc == start) made_from[o].pc = 1;
        made_from[k].pc = start;
        made_from[k].n = 0;
        for (uint32_t a = start; a < in[n - 1].next; a += 2) made_from[k].word[made_from[k].n++] = word(a);
    }
    uint32_t *c = jit_end(&jit68, (jit_block){.pc = start});
    uint16_t *head = &first[start >> 1 & (PLACES - 1)];
    more[jit68.block_n - 1] = *head;
    *head = jit68.block_n;
    return c;
}

/* ---- For the core ---- */
#ifdef COUNT68
uint32_t jit68_count_core[2 * PLACES], jit68_count_cold[2 * PLACES];
void jit68_count_print(int frames) {
    for (int k = 0; k < 2; k++) {
        uint32_t *t = k ? jit68_count_cold : jit68_count_core, all = 0;
        for (int i = 0; i < 2 * PLACES; i += 2) all += t[i];
        debugf("COUNT68 %s %lu a frame:", k ? "cold" : "core", all / frames);
        for (int n = 0; n < 24; n++) {
            int b = 0;
            for (int i = 0; i < 2 * PLACES; i += 2) if (t[i] > t[b]) b = i;
            debugf(" %06lx(%04lx)=%lu.%lu", t[b + 1] & 0xFFFFFF, word(t[b + 1] & 0xFFFFFF), t[b] / frames, t[b] * 10 / frames % 10);
            t[b] = 0;
        }
        debugf("\n");
        memset(t, 0, 8 * PLACES);
    }
}
#endif
static void cleared(void) {
    memset(jit68_places, 0, sizeof jit68_places);
    memset(first, 0, sizeof first);
    apart = apart_end = 0;
}
static uint8_t often __attribute__((section(".gnu.linkonce.b.loops")));
static __attribute__((noinline)) void make_room(void) {
    const uint32_t before = jit68.clears;
    if (jit_room(&jit68) && apart_used(jit68.next) && jit68.next + APART + 2048 >= jit68.end) jit_clear(&jit68);
    if (jit68.clears == before) return;
    /* A game with more code than room: what runs seldom has to wait longer each time, and all is counted again */
    if (often < 240) often += 40;
    memset(jit68_cold, often, sizeof jit68_cold);
}
static uint32_t *make(uint32_t pc) {
    uint32_t *c = find(pc);
    if (c || jit68_wait(pc)) return c;
    uint32_t t = TICKS_READ();
    make_room();
    c = translate(pc, false);
    t = TICKS_READ() - t;
    jit68_ticks += t; jit68_frame += t;
    if (t > jit68_longest) jit68_longest = t;
    return c;
}
/* m64k jumped to m (the address as it has it) often enough: the code there, or the way back into m64k */
const void *jit68_make(uint32_t m) {
    uint32_t pc = m + pc_diff, i = pc >> 1 & (PLACES - 1);
    jit68_calls++;
    if (jit68_frame > JIT68_TICKS) { jit68_cold[i] = 10; return jit68_core; }       /* later */
    const void *c = in_ram(pc) && changes[i] > 8 ? 0 : make(pc);
    if (!c) c = jit68_core;
    jit68_places[i] = (jit68_place){m, (uint32_t *)c};
    return c;
}
/* The block at m often starts with too little time for all of it. From now on it goes on in a careful one then. `count` is behind the
   call at its end, see translate() */
const void *jit68_careful(uint32_t *count, uint32_t m) {
    /* Not after the first 128 KB: with more, OutRunners and Virtua Fighter 2 get slower */
    if (jit68_frame > JIT68_TICKS || jit68.next - jit68.code > 32 * 1024) { *count = 0; return jit68_core; }
    uint32_t t = TICKS_READ();
    uint32_t *c = translate(m + pc_diff, true);
    if (c) { count[-4] = jit_jump(c); jit_visible(count - 4, count - 3); }
    t = TICKS_READ() - t;
    jit68_ticks += t; jit68_frame += t;
    return c ? c : (const uint32_t *)jit68_core;
}
/* The program at m, in the work RAM, isn't what its block was made from. Whoever jumps to the old block goes on in m64k */
void jit68_changed(uint32_t m) {
    uint32_t pc = m + pc_diff, i = pc >> 1 & (PLACES - 1);
    if (changes[i] < 255) changes[i]++;
#ifdef JIT68_CHECK
    jit68_changes++;
#endif
    /* One or two words: likely an address or a number that the program counts up. More: another program */
    for (int k = 0; k < 64; k++) if (made_from[k].pc == pc) {
        uint32_t at[2]; int n = 0;
        for (int w = 0; w < made_from[k].n; w++) if (made_from[k].word[w] != word(pc + 2 * w) && !live_word(pc + 2 * w)) { if (n < 2) at[n] = pc + 2 * w; n++; }
        if (n <= 2) for (int w = 0; w < n; w++) operand[at[w] >> 4 & 0xFFF] |= 1 << (at[w] >> 1 & 7);
        made_from[k].pc = 1;
    }
    for (int b = first[i]; b; b = more[b - 1]) if (blocks[b - 1].pc == pc) {
        uint32_t *c = blocks[b - 1].code;
        blocks[b - 1].pc = 1;           /* no block has this one */
        jit_at = c; mapped_pc(pc); J(jit68_look); NOP(); jit_visible(c, jit_at);
    }
    if (jit68_places[i].pc == m) jit68_places[i].pc = 0;
    jit68_cold[i] = COLD68;
}
/* A tie found its block: the jump or branch named behind it goes there from now on. The tie does, if there is none or the block is too far */
void jit68_link(uint32_t *from, const uint32_t *to) {
    uint32_t *site = (uint32_t *)from[2];
    if (site && *site >> 26 != 2) {
        if (reaches(site, to)) { jit_aim(site, to); jit_visible(site, site + 1); return; }
        site = 0;
    }
    jit_link(&jit68, site ? site : from, to);
}
uint32_t *jit68_get(uint32_t pc) {
    uint32_t *c = make(pc);
    if (c) jit68_places[pc >> 1 & (PLACES - 1)] = (jit68_place){pc | 0xFF000000, c};
    return c;
}
/* Whether the block that has the code at `at` is a loop that only asks the picture chip and looks at the answer */
static bool stores(const ins *i) { return i->dst.mode > AN && i->dst.mode < NONE && i->what != CMP && i->what != TST && i->what != BTST; }
static uint32_t looked_at;      /* the address registers polls() has used, a bit each */
static bool asks(const ea *e, const uint32_t *a) {
    if (e->mode == AT_ || e->mode == D16) looked_at |= 1u << e->reg;
    uint32_t to = e->mode == ABSW || e->mode == ABSL ? (uint32_t)e->v : e->mode == AT_ || e->mode == D16 ? a[e->reg] + e->v : 0;
    return (to >> 16 & 0xE0) == 0xC0;
}
/* Twice the same question in a turn, each time with one bit looked at and a way out: Darius waits like this */
static jit68_poll asks_twice(const ins *i, const uint32_t *aregs) {
    jit68_poll answer = {.reg = i->dst.reg, .two = true};
    for (int k = 0; k < 6; k += 3) {
        const ins *q = &i[k];
        if (q->what != MOVE68 || q->size == 4 || q->dst.mode != DN || q->dst.reg != answer.reg || !asks(&q->src, aregs) || q->src.mode != i->src.mode || q->src.reg != i->src.reg || q->src.v != i->src.v
            || q->size != i->size || q[1].what != BTST || q[1].src.mode != IMM || q[1].dst.mode != DN || q[1].dst.reg != answer.reg || q[2].what != BCC) return (jit68_poll){0};
        answer.bits |= 1u << (q[1].src.v & 31);
    }
    answer.bits &= i->size == 1 ? 0xFF : 0xFFFF;
    return answer;
}
static __attribute__((noinline, section("last_text"))) jit68_poll polls(uint32_t pc, const uint32_t *aregs) {
    const jit68_poll no = {0};
    looked_at = 0;
    if (pc & 1) return no;
    ins i[12];
    uint32_t to = 1, p = pc;
    int six = 0;
    while (six < 6 && decode_one(&i[six], p)) p = i[six++].next;
    if (six == 6 && i[5].what == BCC && i[5].to == pc) { const jit68_poll twice = asks_twice(i, aregs); if (twice.bits) return twice; }
    p = pc;
    for (int n = 0; n < 12 && to == 1; n++, p = i[0].next) {
        if (!decode_one(&i[0], p) || i[0].what == DBCC || (i[0].ends && i[0].what != BRA)) return no;
        if ((i[0].what == BCC || i[0].what == BRA) && i[0].to <= p) to = i[0].to;
        else if (i[0].what == BRA) return no;
    }
    if (to & 1) return no;
    const uint32_t end = p;
    int n = 0, asked = -1;
    for (p = to; p < end; p = i[n++].next) {
        if (n == 12 || !decode_one(&i[n], p) || stores(&i[n]) || i[n].what == DBCC || i[n].what == FROM_MEM || i[n].what == UNLK || i[n].what == LINK || i[n].what == PEA || (i[n].ends && i[n].next != end)) return no;
        const bool chip = asks(&i[n].src, aregs) || (i[n].what != MOVE68 && asks(&i[n].dst, aregs));
        if (chip && (asked >= 0 || i[n].size == 4)) return no;
        if (chip) asked = n; else if (!memory(&i[n].src) || !memory(&i[n].dst)) {
            const ea *e = memory(&i[n].src) ? &i[n].dst : &i[n].src;
            if (e->mode != AT_ && e->mode != D16) return no;
            looked_at |= 1u << e->reg;
            if (((aregs[e->reg] + e->v) & 0xFFFFFF) < 0xE00000) return no;
        }
    }
    if (asked < 0 || p != end) return no;
    const ins *q = &i[asked];
    jit68_poll answer = {.bits = 0xFFFF, .reg = -1};
    if (q->what == MOVE68 && q->dst.mode == DN) {
        answer.reg = q->dst.reg;
        const ins *l = q + 1;
        if (l->src.mode == IMM && l->dst.mode == DN && l->dst.reg == answer.reg) {
            if (l->what == BTST && asked == n - 3) answer.bits = 1u << (l->src.v & 31);
            else if (l->what == AND68 && l->size == q->size) answer.bits = l->src.v;
        }
    } else if (q->what == AND68 && q->dst.mode == DN) {
        if (asked && q[-1].what == MOVEQ && q[-1].dst.reg == q->dst.reg) answer.bits = q[-1].src.v;
    } else if (q->what == BTST && q->src.mode == IMM && asked == n - 2) answer.bits = 1u << (q->src.v & 7);
    answer.bits &= q->size == 1 ? 0xFF : q->what == BTST ? 0xFF : 0xFFFF;
    return answer;
}
static inline bool same_regs(uint32_t which, const uint32_t *a, const uint32_t *b) {
    for (; which; which >>= 1, a++, b++) if (which & 1 && *a != *b) return false;
    return true;
}
static struct { uint32_t at, clears, pc, old, looked_at, a[8]; jit68_poll answer; } loops[64] __attribute__((section(".gnu.linkonce.b.loops"))), *asked = loops;     /* by place: a game can wait in many copies of a loop, one after the other */
static __attribute__((noinline, section("last_text"))) void look(uint32_t at, const uint32_t *aregs, bool same) {
    if (!same) {
        const jit_block *b = 0;
        for (int i = 0; i < jit68.block_n; i++) if ((uint32_t)blocks[i].code <= at && (!b || blocks[i].code > b->code)) b = &blocks[i];
        asked->pc = b ? b->pc : 1;
    }
    asked->at = at; asked->clears = jit68.clears;
    memcpy(asked->a, aregs, sizeof asked->a);
    asked->answer = polls(asked->pc, aregs);
    asked->looked_at = looked_at;
}
jit68_poll jit68_polls(uint32_t at, const uint32_t *aregs) {
    asked = &loops[at >> 2 & 63];
    const bool same = at == asked->at && asked->clears == jit68.clears;
    /* A game can change its loop in the RAM. An old no does no harm there, so it is asked again now and then */
    if (!same || (in_ram(asked->pc) && (asked->answer.bits || !(++asked->old & 63))) || !same_regs(asked->looked_at, asked->a, aregs)) look(at, aregs, same);
    return asked->answer;
}
static uint32_t *room = code, *room_end = code + sizeof code / 4;
bool jit68_inside(uint32_t a) { return a >= (uint32_t)room && a < (uint32_t)room_end; }
uint8_t *jit68_lend(uint32_t bytes) {
    jit68.end = room_end = code + (sizeof code - bytes) / 4;
    jit_clear(&jit68);
    return (uint8_t *)room_end;
}
void jit68_more(uint8_t *from, uint8_t *to) {
    uint32_t *a = (uint32_t *)(((uint32_t)from + 0x3FFF) & ~0x3FFF);     /* aligned like `code` */
    if ((uint8_t *)a + sizeof code >= to) return;
    room = a; room_end = (uint32_t *)to;
    jit68_init();
}
void jit68_init(void) {
    jit68 = (jit_t){.code = room, .end = room_end, .site_max = 1000, .blocks = blocks, .block_max = BLOCKS, .cleared = cleared};
    often = COLD68;
    memset(jit68_cold, COLD68, sizeof jit68_cold);
    memset(changes, 0, sizeof changes);
    memset(operand, 0, sizeof operand);
    jit_clear(&jit68);
    jit68_on = 1;
}

/* ---- Loops that change nothing ----
   Follows the program from where the 68000 is, with its registers and memory, until it is there again in the same state. Then every further
   turn is the same until an interrupt comes. Only for the work RAM and the cartridge: a chip may answer differently each time. */
enum { N_ = 8, Z_ = 4, V_ = 2, C_ = 1 };
typedef struct { uint32_t r[16]; uint8_t flags, known; } walk;
static uint8_t *spot(uint32_t a, int size) {
    a &= 0xFFFFFF;
    if ((size > 1 && a & 1) || a + size > 0x1000000) return 0;
    if (a >= 0xFF0000) return md.ram + (a & 0xFFFF);
    return a + size <= md.rom_size && (a < 0x200000 || !save_in_rom) ? md.rom + a : 0;
}
static uint32_t cut(uint32_t v, int size) { return size == 4 ? v : size == 2 ? (uint16_t)v : (uint8_t)v; }
static int32_t extend(uint32_t v, int size) { return size == 4 ? (int32_t)v : size == 2 ? (int16_t)v : (int8_t)v; }
static uint32_t fetched(const uint8_t *p, int size) { return size == 1 ? *p : size == 2 ? *(const uint16_t *)p : (uint32_t)((const uint16_t *)p)[0] << 16 | ((const uint16_t *)p)[1]; }
static uint32_t to_address(walk *w, const ea *e, int size) {
    uint32_t *a = &w->r[8 + e->reg], by = size == 1 && e->reg == 7 ? 2 : size, i = w->r[e->x >> 12];
    if (!(e->x & 0x800)) i = (int16_t)i;
    switch (e->mode) {
    case AT_: return *a;
    case PLUS: *a += by; return *a - by;
    case MINUS: return *a -= by;
    case D16: return *a + e->v;
    case IDX: return *a + e->v + i;
    case PCIDX: return e->v + i;
    default: return e->v;
    }
}
static bool read_ea(walk *w, const ea *e, int size, uint32_t *v) {
    if (e->mode <= AN) *v = cut(w->r[e->mode * 8 + e->reg], size);
    else if (e->mode == IMM) *v = cut(e->v, size);
    else { const uint8_t *p = spot(to_address(w, e, size), size); if (!p) return false; *v = fetched(p, size); }
    return true;
}
/* A store has to find its value there already */
static bool same_there(uint32_t a, int size, uint32_t v) { const uint8_t *p = (a & 0xFFFFFF) >= 0xFF0000 ? spot(a, size) : 0; return p && fetched(p, size) == cut(v, size); }
static void put_reg(uint32_t *r, int size, uint32_t v) { *r = size == 4 ? v : size == 2 ? (*r & 0xFFFF0000) | (uint16_t)v : (*r & 0xFFFFFF00) | (uint8_t)v; }
static bool push_there(walk *w, uint32_t v) { return same_there(w->r[15] -= 4, 4, v); }
static bool holds(const walk *w, int cc, bool *yes) {
    static const uint8_t need[8] = {0, C_ | Z_, C_, Z_, V_, N_, N_ | V_, N_ | V_ | Z_};
    const int f = w->flags;
    if (need[cc >> 1] & ~w->known) return false;
    const bool less = !(f & N_) != !(f & V_);
    const bool set[8] = {false, f & (C_ | Z_), f & C_, f & Z_, f & V_, f & N_, less, less || f & Z_};
    *yes = set[cc >> 1] == (cc & 1);
    return true;
}
static void result(walk *w, uint32_t v, int size, int vc) {
    w->flags = (extend(v, size) < 0 ? N_ : 0) | (cut(v, size) ? 0 : Z_) | vc;
    w->known = N_ | Z_ | V_ | C_;
}
int jit68_turn(uint32_t *path) {
    if ((m64k.sr & 0xA000) != 0x2000 || m64k.ipl > (m64k.sr >> 8 & 7)) return 0;
    walk w = {.known = 0};
    memcpy(w.r, m64k.dregs, sizeof w.r);
    w.r[15] = m64k.ssp;
    uint32_t from[16], start = m64k.pc, pc = start, sum = 0, s, d, v;
    int mask = m64k.sr >> 8 & 7;
    memcpy(from, w.r, sizeof from);
    for (int n = 1; n <= 16; n++) {
        ins i;
        sum = sum * 31 + pc;
        if (word(pc) == 0x46FC) {                   /* MOVE #number,SR */
            v = word(pc + 2);
            if ((v & 0xA000) != 0x2000 || (mask = v >> 8 & 7) < m64k.ipl) return 0;
            w.flags = v & 15; w.known = 15;
            pc += 4;
        } else {
            if (!decode_one(&i, pc)) return 0;
            const int size = i.size;
            bool yes;
            pc = i.next;
            switch (i.what) {
            case NOP68: break;
            case MOVE68: case CLR:
                s = 0;
                if (i.what == MOVE68 && !read_ea(&w, &i.src, size, &s)) return 0;
                if (i.dst.mode == DN) put_reg(&w.r[i.dst.reg], size, s); else if (!same_there(to_address(&w, &i.dst, size), size, s)) return 0;
                result(&w, s, size, 0);
                break;
            case MOVEQ: w.r[i.dst.reg] = i.src.v; result(&w, i.src.v, 4, 0); break;
            case MOVEA: if (!read_ea(&w, &i.src, size, &s)) return 0; w.r[8 + i.dst.reg] = extend(s, size); break;
            case ADDA: case SUBA:
                if (!read_ea(&w, &i.src, size, &s)) return 0;
                w.r[8 + i.dst.reg] += i.what == ADDA ? extend(s, size) : -extend(s, size);
                break;
            case LEA: w.r[8 + i.dst.reg] = to_address(&w, &i.src, 4); break;
            case TST: if (!read_ea(&w, &i.dst, size, &d)) return 0; result(&w, d, size, 0); break;
            case EXT: d = w.r[i.dst.reg]; d = extend(d, size / 2); put_reg(&w.r[i.dst.reg], size, d); result(&w, d, size, 0); break;
            case BTST:
                if (!read_ea(&w, &i.src, 4, &s) || !read_ea(&w, &i.dst, size, &d)) return 0;
                w.flags = (w.flags & ~Z_) | (d >> (s & (size * 8 - 1)) & 1 ? 0 : Z_); w.known |= Z_;
                break;
            case CMP: case CMPA: {
                if (!read_ea(&w, &i.src, size, &s)) return 0;
                const int all = i.what == CMPA ? 4 : size;
                if (!read_ea(&w, &i.dst, all, &d)) return 0;
                if (all > size) s = extend(s, size);
                v = cut(d - s, all);
                result(&w, v, all, (extend((d ^ s) & (d ^ v), all) < 0 ? V_ : 0) | (d < s ? C_ : 0));
                break;
            }
            case ADD: case SUB: case AND68: case OR68: case EOR:
                if (i.dst.mode != DN || !read_ea(&w, &i.src, size, &s)) return 0;
                d = cut(w.r[i.dst.reg], size);
                v = cut(i.what == ADD ? d + s : i.what == SUB ? d - s : i.what == AND68 ? d & s : i.what == OR68 ? d | s : d ^ s, size);
                put_reg(&w.r[i.dst.reg], size, v);
                result(&w, v, size, i.what == ADD ? (extend((d ^ v) & (s ^ v), size) < 0 ? V_ : 0) | (v < d ? C_ : 0) : i.what == SUB ? (extend((d ^ s) & (d ^ v), size) < 0 ? V_ : 0) | (d < s ? C_ : 0) : 0);
                break;
            case BCC: if (!holds(&w, i.cc, &yes)) return 0; if (yes) pc = i.to; break;
            case BSR: if (!push_there(&w, pc)) return 0; pc = i.to; break;
            case BRA: pc = i.to; break;
            case JSR: s = to_address(&w, &i.src, 4); if (!push_there(&w, pc)) return 0; pc = s; break;
            case JMP: pc = to_address(&w, &i.src, 4); break;
            case RTS: { const uint8_t *p = spot(w.r[15], 4); if (!p) return 0; pc = fetched(p, 4); w.r[15] += 4; break; }
            default: return 0;
            }
        }
        if (pc & 1) return 0;
        if (pc == start && mask == (m64k.sr >> 8 & 7) && !memcmp(from, w.r, sizeof from)) { *path = sum; return n; }
    }
    return 0;
}

#ifdef JIT68_CHECK
/* The next program at the same place gets as many chances as the first. The old blocks stay, to be found changed */
void jit68_forgive(bool operands) { memset(changes, 0, sizeof changes); if (operands) memset(operand, 0, sizeof operand); }
/* A random program of instructions that decode() takes, for check68.c. No access to an odd address and no store to the cartridge: m64k can't do
   those. `bad`: registers that may hold anything by now, so no address comes from them. The first registers are set by check68_random(). */
static bool fits(ea *e, uint16_t *x, int size, bool stores, int bad, uint32_t (*rnd)(void)) {
    if (e->mode <= AN || e->mode == IMM || e->mode == NONE) return true;
    switch (e->mode) {
    case ABSW: *x = 0xE000 | (rnd() & 0x1EFE); return true;
    case ABSL: x[0] = rnd() & 1 ? 0xFF : rnd() & 1 ? 0xC0 : stores ? 0xA1 : 1; x[1] = x[0] == 0xFF ? 0xE000 | (rnd() & 0x1FFE) : rnd() & 0x1E; return true;
    case PC16: *x &= 0x1FE; return !stores;
    case D16: *x = (int16_t)(rnd() << 4) >> 4 & (e->reg == 1 || e->reg == 2 ? 0x1E : ~1); break;
    case IDX: case PCIDX: *x = (rnd() & 3) << 12 | (rnd() & 0x8FE); if (e->mode == PCIDX) return !stores && !(bad >> (*x >> 12) & 1); if (bad >> (*x >> 12) & 1) return false; break;
    }
    if (bad >> (8 + e->reg) & 1) return false;
    if (stores && (e->reg == 3 || e->reg == 4)) return false;
    if (size == 1 && (e->mode == PLUS || e->mode == MINUS) && e->reg != 7) return false;
    return true;
}
int jit68_random_abs;           /* the first word of the program that is a short address, or -1 */
uint32_t jit68_random_clean[32];        /* the words where an instruction starts */
int jit68_random(uint16_t *to, uint32_t base, int most, uint32_t (*rnd)(void)) {
    int n = 0, at = 0, bad = 0xF0;
    /* In the work RAM a program also changes its own operands: short addresses and numbers, before, behind and next to the instruction that does it */
    int operands[64], operand_n = 0, writer[24], writer_n = 0;
    jit68_random_abs = -1;
    memset(jit68_random_clean, 0, sizeof jit68_random_clean);
    for (int tries = 0; n < most && tries < 3000 && at < 500; tries++) {
        if (in_ram(base) && writer_n < 24 && rnd() % 8 == 0) {
            to[at] = 0x5479;                            /* addq.w #2,address */
            to[at + 1] = 0xFF; to[at + 2] = 0xE000;
            writer[writer_n++] = at + 2;
            jit68_random_clean[at / 32] |= 1u << at % 32;
            at += 3; n++;
            continue;
        }
        for (int k = 0; k < 5; k++) to[at + k] = rnd();
        ins i;
        if (!decode(&i, base + 2 * at) || i.what == RTS || i.what == RTE || i.what == UNLK) continue;
        if (i.what == BCC || i.what == BRA || i.what == BSR) { if (to[at] & 1) continue; if (!(to[at] & 0xFF)) to[at + 1] &= 0x3FE; }
        if (i.what == DBCC) to[at + 1] &= 0x3FE;
        if (i.what == LINK) to[at + 1] = -(rnd() & 0x1FE);
        bool movem = i.what == TO_MEM || i.what == FROM_MEM, address = i.what == LEA || i.what == PEA || i.what == JMP || i.what == JSR;
        /* The extension words, in the order the instruction has them */
        uint16_t *x = &to[at + 1 + (movem ? 1 : 0)];
        bool stores = i.what != CMP && i.what != TST && i.what != BTST && i.what != FROM_MEM;
        if (!fits(&i.src, x, i.size, false, bad, rnd)) continue;
        int words = i.src.mode == IMM && !i.quick && i.what != MOVEQ && i.what < ASL ? (i.size == 4 && i.what < BTST ? 2 : 1) : i.src.mode == D16 || (i.src.mode >= IDX && i.src.mode <= PCIDX) ? (i.src.mode == ABSL ? 2 : 1) : 0;
        if (!fits(&i.dst, x + words, movem ? 2 : i.size, stores, bad, rnd)) continue;
        if (movem && i.dst.mode == PLUS && to[at + 1] >> (8 + i.dst.reg) & 1) to[at + 1] &= ~(1 << (8 + i.dst.reg));
        if (movem && i.what == FROM_MEM) to[at + 1] &= 0x7FFF;
        if (!decode(&i, base + 2 * at)) continue;
        if (address && fixed_ea(&i.src) && i.src.v & 1) continue;
        if (jit68_wait(i.pc)) continue;
        int out = i.dst.mode == DN ? 1 << i.dst.reg : i.dst.mode == AN ? 256 << i.dst.reg : 0;
        if (i.what == EXG) out |= 1 << reg_of(&i.src);
        if (i.what == FROM_MEM) out |= i.src.x;
        if (i.what == CMP || i.what == CMPA || i.what == TST || i.what == BTST) out = 0;
        if (i.quick && i.dst.mode == AN && !(i.src.v & 1)) out = 0;
        if (out & 0x8000) continue;                     /* the stack stays where it is */
        bad |= out;
        if (operand_n < 62 && i.src.mode == ABSW) operands[operand_n++] = x - to;
        if (operand_n < 62 && i.dst.mode == ABSW) operands[operand_n++] = x + words - to;
        if (operand_n < 62 && i.src.mode == IMM && words) operands[operand_n++] = x + words - 1 - to;
        if (jit68_random_abs >= 0) {} else if (i.src.mode == ABSW) jit68_random_abs = x - to; else if (i.dst.mode == ABSW) jit68_random_abs = x + words - to;
        jit68_random_clean[at / 32] |= 1u << at % 32;
        at += (i.next - i.pc) / 2; n++;
        if (i.ends) break;
    }
    to[at] = 0x4AFC;
    for (int k = 0; k < writer_n; k++) if (operand_n) to[writer[k]] = base + 2 * operands[rnd() % operand_n];
    return n;
}
#endif
