/* See z80jit.h. A block follows the program from its start, through jumps and calls to fixed places, up to an instruction it doesn't know
   or a jump that depends on a register.

   F is worked out only when something reads it: an instruction that sets flags leaves its operands in FA and FB, and `flags` says how to
   get F from them. Cycles and R are added up and written down where something could look at them. */
#include "z80jit.h"
#include <string.h>
#include <stddef.h>
#include <rdk.h>
#include "z80cycles.h"

enum { A = S0, F = S1, HL = S2, DE = S3, BC = S4, FA = S5, CYC = S6, SPZ = S7, INS = S8, FB = V1, Z = A0 };   /* the interpreter's registers */
enum { REAL, ADD, SUB, CP, LAND, LOR, INC, DEC, BIT, ROT, ACC, ADDHL };     /* how to get F; the order of z80jit_flags */
enum { MOST = 32 };
#ifndef COLD_RUNS
#define COLD_RUNS 100     /* how often the interpreter runs a place before it is translated */
#endif
#define OFF(f) ((int)offsetof(z80, f))
#define ALL 0xFF
#define WZ 0x100

extern uint32_t **z80jit_table;
extern uint8_t *z80jit_kind, *z80jit_cold;
extern uint32_t z80jit_on, z80jit_stop, z80jit_seen[3];
extern const uint8_t n64z80_sz53p[256];
extern char _gp[];
extern const uint32_t z80jit_flags[];
extern void z80jit_go(void), z80jit_interp(void), z80jit_tie(void), z80jit_wait(void), z80jit_read(void), z80jit_read_c(void), z80jit_write(void),
    z80jit_write_out(void), z80jit_push(void), z80jit_adc(void), z80jit_sbc(void), z80jit_exx(void), z80jit_exaf(void);

uint8_t z80jit_kinds[Z80JIT_SIZE];
jit_t z80jit;
static uint32_t *table[Z80JIT_SIZE];
static uint8_t live[Z80JIT_SIZE], hits[Z80JIT_SIZE], cold_place[2 * Z80JIT_SIZE] __attribute__((aligned(0x2000)));
static uint8_t *const cold = cold_place + 0x1A80;     /* where the data cache had room in twelve games */
static uint32_t stores;         /* a bit for each page this block stores to without asking whether there is code */
static uint32_t code[0x30000 / 4] __attribute__((aligned(0x4000)));
static jit_site sites[4096];
static jit_block blocks[1024];
static uint8_t *ram;
static uintptr_t *wmap;
static int ram_at;              /* from the registers to the memory */
static bool trying;

/* ---- Reading Z80 code ---- */
typedef struct {
    uint16_t pc, next, to;      /* to: where it goes if it jumps */
    uint8_t op, pre, sub;       /* the opcode, the prefix, the opcode after CB */
    uint8_t len, cyc, r;        /* r: how much R grows */
    uint8_t number, wide, live; /* where its operand is if that may be read when it is needed, two bytes?, and it has to be read then */
    int8_t d;
    uint16_t n;
    uint16_t reads, writes, keeps, after;   /* bits of F, and WZ. after: what is still looked at after it */
    uint8_t leaves;             /* the block may be left 1: before it, 2: after it */
    uint16_t back;              /* a return whose place is known: that + 1 */
    bool ends;
} ins;
enum { BEFORE = 1, AFTER = 2 };

static const uint8_t cc_mask[8] = {0x40, 0x40, 1, 1, 4, 4, 0x80, 0x80};
static bool firm(uint32_t a, int n) { while (n--) if (hits[a++] >= JIT_GIVE_UP) return false; return true; }

static bool decode(ins *i, uint32_t pc) {
    memset(i, 0, sizeof *i);
    if (pc + 4 > Z80JIT_SIZE || !firm(pc, 1)) return false;
    const uint8_t *p = ram + pc;
    int op = p[0], x = op >> 6, y = op >> 3 & 7, z = op & 7, n = p[1], nn = p[1] | p[2] << 8;
    i->pc = pc; i->op = op; i->len = 1; i->r = 1; i->cyc = cyc_00[op];
    if (op == 0xCB) {
        i->pre = op; i->sub = n; i->len = 2; i->r = 2; i->cyc = 8;
        x = n >> 6; y = n >> 3 & 7; z = n & 7;
        if (z == 6) i->cyc += x == 1 ? 4 : 7, i->leaves = x == 1 ? BEFORE : BEFORE | AFTER;
        if (x == 0) { i->writes = ALL; if (y == 2 || y == 3) i->reads = 1; }
        if (x == 1) { i->writes = 0xFE; i->keeps = 1; if (z == 6) i->reads = WZ; }
        return firm(pc + 1, 1) && !(x == 0 && y == 6);
    }
    if (op == 0xDD || op == 0xFD) {
        i->pre = op; i->op = op = n; i->len = 2; i->r = 2; i->cyc = cyc_ddfd[op]; i->d = p[2];
        if (!firm(pc + 1, 2)) return false;
        x = op >> 6; y = op >> 3 & 7; z = op & 7;
        if (op == 0xCB) {
            i->sub = p[3]; i->len = 4; i->writes = WZ; i->leaves = BEFORE;
            if ((i->sub & 7) != 6 || i->sub < 0x40) return false;
            if (i->sub < 0x80) { i->writes |= 0xFE; i->keeps = 1; i->cyc = 20; } else { i->cyc = 23; i->leaves |= AFTER; }
            return firm(pc + 3, 1);
        }
        if (x == 1 && z == 6 && y != 6) { i->len = 3; i->writes = WZ; i->leaves = BEFORE; return true; }
        if (x == 1 && y == 6 && z != 6) { i->len = 3; i->writes = WZ; i->leaves = AFTER; return true; }
        if (x == 2 && z == 6) { i->len = 3; i->writes = WZ | ALL; i->leaves = BEFORE; if (y == 1 || y == 3) i->reads = 1; return true; }
        if (op == 0x34 || op == 0x35) { i->len = 3; i->writes = WZ | 0xFE; i->keeps = 1; i->leaves = BEFORE | AFTER; return true; }
        if (op == 0x36) { i->len = 4; i->n = p[3]; i->number = 3; i->live = live[pc + 3]; i->writes = WZ; i->leaves = AFTER; return true; }
        if (op == 0x21) { i->len = 4; i->n = p[2] | p[3] << 8; i->number = 2; i->wide = 1; i->live = live[pc + 2] | live[pc + 3]; return true; }
        if ((op & 0xCF) == 0x09) { i->writes = WZ | 0x3B; i->keeps = 0xC4; return true; }
        if (op == 0xE1 || op == 0xE5) i->leaves = BEFORE;
        return op == 0x23 || op == 0x2B || op == 0xE1 || op == 0xE5;
    }
    if (op == 0xED) return false;       /* the interpreter does these */
    if (x == 1) { if (z == 6) i->leaves = BEFORE; if (y == 6) i->leaves = AFTER; return op != 0x76; }
    if (x == 2 || (x == 3 && z == 6)) {
        i->writes = ALL;
        if (y == 1 || y == 3) i->reads = 1;
        if (x == 2 && z == 6) i->leaves = BEFORE;
        if (x == 3) { i->len = 2; i->n = n; i->number = 1; i->live = live[pc + 1]; }
        return true;
    }
    if (x == 0) switch (z) {
    case 0:
        if (op == 0) return true;
        if (op == 8) { i->reads = i->writes = ALL; return true; }
        i->len = 2; i->to = pc + 2 + (int8_t)n;
        if (op != 0x18) { i->leaves = AFTER; if (op != 0x10) i->reads = cc_mask[y - 4]; }
        return firm(pc + 1, 1);
    case 1:
        if (op & 8) { i->writes = WZ | 0x3B; i->keeps = 0xC4; return true; }
        i->len = 3; i->n = nn; i->number = 1; i->wide = 1; i->live = live[pc + 1] | live[pc + 2];
        return true;
    case 2:
        i->writes = WZ;
        i->leaves = y & 1 ? BEFORE : AFTER;
        if (y < 4) return true;
        i->len = 3; i->n = nn;
        if (y < 6) { i->leaves = 0; return nn < 0x3FFF && firm(pc + 1, 2) && !live[pc + 1] && !live[pc + 2]; }
        i->number = 1; i->wide = 1; i->live = live[pc + 1] | live[pc + 2];
        if (op == 0x3A && !i->live && nn < 0x4000) i->leaves = 0;
        return true;
    case 4: case 5: i->writes = 0xFE; i->keeps = 1; if (y == 6) i->leaves = BEFORE | AFTER; return true;
    case 6: i->len = 2; i->n = n; i->number = 1; i->live = live[pc + 1]; if (y == 6) i->leaves = AFTER; return true;
    case 7: i->writes = 0x3B; i->keeps = 0xC4; if (y >= 2) i->reads = 1; return y < 4;
    default: return true;
    }
    switch (z) {
    case 0: i->reads = cc_mask[y]; i->leaves = BEFORE | AFTER; return true;
    case 1:
        if (op == 0xD9 || op == 0xF9) return true;
        if (op == 0xE9) { i->ends = true; return true; }
        i->leaves = BEFORE;                                     /* the others take something from the stack */
        if (op == 0xC9) { i->writes = WZ; i->ends = true; }
        if (op == 0xF1) i->writes = ALL;
        return true;
    case 2: case 4:
        i->len = 3; i->to = nn; i->reads = cc_mask[y]; i->writes = WZ; i->leaves = z == 4 ? BEFORE | AFTER : AFTER;
        return firm(pc + 1, 2);
    case 3:
        if (op == 0xC3) { i->len = 3; i->to = nn; i->writes = WZ; return firm(pc + 1, 2); }
        return op == 0xEB || op == 0xF3;
    case 5:
        i->leaves = BEFORE;
        if (op == 0xF5) i->reads = ALL;
        if (op == 0xCD) { i->len = 3; i->to = nn; i->writes = WZ; return firm(pc + 1, 2); }
        return true;
    case 7: i->to = y * 8; i->writes = WZ; i->leaves = BEFORE; return true;
    }
    return false;
}
static bool is_jr(const ins *i) { return !i->pre && (i->op & 0xE7) == 0x20; }
static bool is_jp(const ins *i) { return !i->pre && (i->op & 0xC7) == 0xC2; }
static bool is_call(const ins *i) { return !i->pre && (i->op & 0xC7) == 0xC4; }
static bool is_ret(const ins *i) { return !i->pre && (i->op & 0xC7) == 0xC0; }
static bool is_goto(const ins *i) { return !i->pre && (i->op == 0xC3 || i->op == 0x18); }
static bool is_sub(const ins *i) { return !i->pre && (i->op == 0xCD || (i->op & 0xC7) == 0xC7); }

/* ---- Writing MIPS code ---- */
typedef struct { uint8_t kind, arg; int16_t value; } flags;     /* value: FB if it is a number, or -1 */
typedef struct {
    uint32_t *branch, *back;
    flags f;
    int16_t cyc, num, before;   /* before: cycles of this instruction in `cyc` */
    uint8_t what, reg, addr;
    const ins *i;
} stub;
enum { SLOW_READ, JUMP, CALL, RETURN, ELSEWHERE, OUT };
static stub stubs[2 * MOST + 8];
static int stub_n;
static flags f;                 /* how F stands */
static int cyc, num;            /* cycles and instructions not written down yet */
static int fixed[4];            /* the values of BC, DE, HL, SP if they are known, or -1 */
static bool loaded[4];          /* ... and whether they changed since the block began */
static uint16_t guess[4];       /* ... and what they were when it was made */
static const uint8_t pair[4] = {BC, DE, HL, SPZ};
static const flags real_f = {REAL, 0, -1};
#define SZ53P ((int)((const char *)n64z80_sz53p - _gp))
#define AT_RAM(a) (ram_at + ((a) & 0x1FFF))

static void li(int r, int v) { if (v) ORI(r, ZERO, v); else MOVE(r, ZERO); }
static void or_nop(int c) { if (c) ADDIU(CYC, CYC, c); else NOP(); }
static void add_cyc(void) { if (cyc) ADDIU(CYC, CYC, cyc); cyc = 0; }
static void add_num(void) { if (num) ADDIU(INS, INS, num); num = 0; }
static void site(const uint32_t *call, int pc, int cycles, int n, bool before) {
    jit_site_add(&z80jit, call + 2, (jit_site){.pc = pc, .cycles = cycles, .n = n, .kind = f.kind, .arg = f.arg, .value = f.value, .back = before});
}

/* Makes F right. Uses t0 to t7 and t9. */
static void real(void) {
    if (f.kind == LAND || f.kind == LOR || f.kind == ROT) {
        ADDU(T1, FA, GP);
        LBU(F, SZ53P, T1);
        if (f.kind == LAND) ORI(F, F, 0x10);
        if (f.kind == ROT) OR(F, F, FB);
    } else if (f.kind) {
        if (f.kind == BIT) LI16(T5, f.arg);
        JAL((const void *)z80jit_flags[f.kind]);
        if (f.value >= 0) li(FB, f.value); else NOP();
    }
    f = real_f;
}
/* The bits of F that the next instruction leaves alone have to be right if anything looks at them later */
static void keep(const ins *i) {
    if (!f.kind || !(i->after & i->keeps)) return;
    if (i->keeps == 1 && (f.kind == INC || f.kind == DEC || f.kind == BIT)) return;     /* these left C alone too */
    real();
}
static bool wanted(const ins *i, int bits) { return i->after & bits; }

/* Where the 8-bit register `r` is: A itself, or a copy in `t` */
static int get(int r, int t) {
    if (r == 7) return A;
    if (r & 1) ANDI(t, pair[r >> 1], 0xFF); else SRL(t, pair[r >> 1], 8);
    return t;
}
static void changed(int p) { fixed[p] = -1; loaded[p] = true; }
static void set(int r, int from) {
    if (r == 7) { if (from != A) MOVE(A, from); return; }
    int p = pair[r >> 1];
    changed(r >> 1);
    if (r & 1) { ANDI(p, p, 0xFF00); OR(p, p, from); } else { ANDI(p, p, 0xFF); SLL(T9, from, 8); OR(p, p, T9); }
}
static void store_wz(int v) { li(T9, v); SH(T9, OFF(mem_ptr), Z); }
static bool far(int p) { return !loaded[p] && guess[p] >= 0x4000; }

/* Reads the address in register `a`, or the fixed one, into `to`. `before`: cycles of this instruction that have passed by then. */
static void read_at(const ins *i, int a, int fix, int to, int before, bool far) {
    if (fix >= 0 && fix < 0x4000) { LBU(to, AT_RAM(fix), Z); return; }
    if (fix >= 0 || far) {
        if (fix >= 0) li(T0, fix); else MOVE(T0, a);
        uint32_t *c = JAL(fix >= 0x4000 && fix < 0x8000 ? z80jit_read_c : z80jit_read);
        or_nop(cyc + before);
        site(c, i->pc, -before, num, true);
        cyc = -before;
        if (to != T0) MOVE(to, T0);
        return;
    }
    ANDI(T9, a, 0xC000);
    uint32_t *b = BNE(T9, ZERO);
    ANDI(T9, a, 0x1FFF);
    ADDU(T9, T9, Z);
    LBU(to, ram_at, T9);
    stubs[stub_n++] = (stub){.branch = b, .back = jit_at, .f = f, .cyc = cyc + before, .num = num, .before = before, .what = SLOW_READ, .reg = to, .addr = a, .i = i};
}
/* Writes register `v` there. The instruction's cycles are in `cyc` already; `rest` of them pass after the write. */
static void write_at(const ins *i, int a, int fix, int v, int rest) {
    if (fix >= 0 && fix < 0x4000 && wmap[fix >> 8]) { SB(v, AT_RAM(fix), Z); stores |= 1u << (fix >> 8 & 31); return; }
    if (v != T1) MOVE(T1, v);
    if (fix >= 0) li(T0, fix); else if (a != T0) MOVE(T0, a);
    uint32_t *c = JAL(fix >= 0x4000 && !wmap[fix >> 8] ? z80jit_write_out : z80jit_write);
    or_nop(cyc - rest);
    cyc = rest;
    site(c, i->next, rest, num + i->r, false);
}
static void take(int to) {              /* the two bytes at SP, which is in the memory; uses T0 and T9 */
    ANDI(T9, SPZ, 0x1FFF);
    ADDU(T9, T9, Z);
    LBU(T0, ram_at, T9);
    ADDIU(T9, SPZ, 1);
    ANDI(T9, T9, 0x1FFF);
    ADDU(T9, T9, Z);
    LBU(T9, ram_at, T9);
    ADDIU(SPZ, SPZ, 2);
    ANDI(SPZ, SPZ, 0xFFFF);
    SLL(T9, T9, 8);
    OR(to, T0, T9);
}
static void pop(const ins *i, int to) {
    ANDI(T9, SPZ, 0xC000);
    stubs[stub_n++] = (stub){.branch = BNE(T9, ZERO), .f = f, .cyc = cyc, .num = num, .what = OUT, .i = i};
    take(to);                           /* its first instruction is harmless in the slot after the branch */
}
static void push(const ins *i) {        /* T4 */
    uint32_t *c = JAL(z80jit_push);
    or_nop(cyc + i->cyc);
    site(c, i->pc, -i->cyc, num, true);
    cyc = 0;
}

/* On to Z80 address `pc`. F has to be right. */
static void leave(uint32_t pc) {
    add_cyc();
    if (trying || pc >= Z80JIT_SIZE || hits[pc] >= JIT_GIVE_UP) { add_num(); J(z80jit_interp); LI16(T0, pc); return; }
    if (table[pc]) { J(table[pc]); ADDIU(INS, INS, num); num = 0; return; }
    LI16(T0, pc);
    JAL(z80jit_tie);
    ADDIU(INS, INS, num);
    num = 0;
}
/* The same for one that isn't translated on purpose */
static void out(uint32_t pc) { add_cyc(); add_num(); J(z80jit_interp); LI16(T0, pc); }

/* A branch that is taken if condition `cc` holds. The bit of F it needs comes from the operands if F isn't worked out. */
static uint32_t *branch_if(int cc) {
    int bit = cc_mask[cc], t = T1, v = f.value;
    bool turned = false;                /* t != 0 means that the bit is not set */
    switch (f.kind) {
    case REAL: ANDI(T1, F, bit); break;
    case ADD:
        if (v >= 0) ADDIU(T1, FA, v); else ADDU(T1, FA, FB);
        if (bit == 0x40) { ANDI(T1, T1, 0xFF); turned = true; }
        else if (bit == 1) SRL(T1, T1, 8);
        else {
            if (bit == 4) { XOR(T2, T1, FA); if (v >= 0) XORI(T3, T1, v); else XOR(T3, T1, FB); AND(T1, T2, T3); }
            ANDI(T1, T1, 0x80);
        }
        break;
    case SUB: case CP:
        if (bit == 0x40) { if (v >= 0) XORI(T1, FA, v); else XOR(T1, FA, FB); turned = true; }
        else if (bit == 1) { if (v >= 0) SLTIU(T1, FA, v); else SLTU(T1, FA, FB); }
        else {
            if (v >= 0) ADDIU(T1, FA, -v); else SUBU(T1, FA, FB);
            if (bit == 4) { if (v >= 0) XORI(T2, FA, v); else XOR(T2, FA, FB); XOR(T3, T1, FA); AND(T1, T2, T3); }
            ANDI(T1, T1, 0x80);
        }
        break;
    case LAND: case LOR: case ROT:
        if (bit == 0x40) { t = FA; turned = true; }
        else if (bit == 1) t = f.kind == ROT ? FB : ZERO;
        else if (bit == 0x80) ANDI(T1, FA, 0x80);
        else { ADDU(T1, FA, GP); LBU(T1, SZ53P, T1); ANDI(T1, T1, 4); }
        break;
    case INC: case DEC:
        if (bit == 1) ANDI(T1, F, 1);
        else if (bit == 0x40) { XORI(T1, FA, f.kind == INC ? 0xFF : 1); turned = true; }
        else if (bit == 0x80) { ADDIU(T1, FA, f.kind == INC ? 1 : -1); ANDI(T1, T1, 0x80); }
        else { XORI(T1, FA, f.kind == INC ? 0x7F : 0x80); turned = true; }
        break;
    case BIT:
        if (bit == 1) ANDI(T1, F, 1);
        else if (bit != 0x80) { ANDI(T1, FA, f.arg); turned = true; }
        else if (f.arg == 0x80) ANDI(T1, FA, 0x80);
        else t = ZERO;
        break;
    case ACC: if (bit == 1) t = FB; else ANDI(T1, F, bit); break;
    case ADDHL: if (bit == 1) { ADDU(T1, FA, FB); SRL(T1, T1, 16); } else ANDI(T1, F, bit); break;
    }
    return (cc & 1) != turned ? BNE(t, ZERO) : BEQ(t, ZERO);
}
/* The carry, 0 or 1, into T1 */
static void carry(void) {
    switch (f.kind) {
    case ADD: if (f.value >= 0) ADDIU(T1, FA, f.value); else ADDU(T1, FA, FB); SRL(T1, T1, 8); break;
    case SUB: case CP: if (f.value >= 0) SLTIU(T1, FA, f.value); else SLTU(T1, FA, FB); break;
    case LAND: case LOR: MOVE(T1, ZERO); break;
    case ROT: case ACC: MOVE(T1, FB); break;
    case ADDHL: ADDU(T1, FA, FB); SRL(T1, T1, 16); break;
    default: ANDI(T1, F, 1);
    }
}

/* A and register `v`, or the number `n` if that is not -1 */
static void alu(const ins *i, int y, int v, int n) {
    bool w = wanted(i, ALL);
    if (y == 1 || y == 3) {
        carry();
        if (n >= 0) li(FB, n); else MOVE(FB, v);
        JAL(y == 1 ? z80jit_adc : z80jit_sbc);
        NOP();
        f = real_f;
        return;
    }
    if (y == 0 || y == 2 || y == 7) {
        if (w && n < 0) MOVE(FB, v);
        if (w) MOVE(FA, A);
        f = w ? (flags){y == 0 ? ADD : y == 2 ? SUB : CP, 0, n} : real_f;
        if (y == 7) return;
        if (n >= 0) ADDIU(A, A, y ? -n : n); else if (y) SUBU(A, A, v); else ADDU(A, A, v);
        ANDI(A, A, 0xFF);
        return;
    }
    if (n >= 0) { if (y == 4) ANDI(A, A, n); else if (y == 5) XORI(A, A, n); else ORI(A, A, n); }
    else if (y == 5) XOR(A, A, v); else if (v != A) { if (y == 4) AND(A, A, v); else OR(A, A, v); }
    if (w) MOVE(FA, A);
    f = w ? (flags){y == 4 ? LAND : LOR, 0, -1} : real_f;
}

/* The operand: a number, or -1 and its value is in `t` */
static int number(const ins *i, int t) {
    if (!i->live) return i->n;
    int a = AT_RAM(i->pc + i->number);
    LBU(t, a, Z);
    if (i->wide) { LBU(T9, a + 1, Z); SLL(T9, T9, 8); OR(t, t, T9); }
    return -1;
}
static void inc_dec(const ins *i, bool dec, int from, int to) {
    f = real_f;
    if (wanted(i, 0xFE)) { MOVE(FA, from); f = (flags){dec ? DEC : INC, 0, -1}; }
    ADDIU(to, from, dec ? -1 : 1);
    ANDI(to, to, 0xFF);
}
/* `wz`: a register whose upper byte gives two of the bits, if from is -1 WZ in memory */
static void bit(const ins *i, int y, int v, int upper) {
    f = real_f;
    if (!wanted(i, 0xFE)) return;
    if (upper < 0) LBU(FB, OFF(mem_ptr), Z); else if (upper == v) MOVE(FB, v); else SRL(FB, upper, 8);
    MOVE(FA, v);
    f = (flags){BIT, 1 << y, -1};
}
static void add16(const ins *i, int to, int v) {
    if (wanted(i, WZ)) { ADDIU(T9, to, 1); SH(T9, OFF(mem_ptr), Z); }
    f = real_f;
    if (wanted(i, 0x3B)) { MOVE(FA, to); MOVE(FB, v); f = (flags){ADDHL, 0, -1}; }
    ADDU(to, to, v);
    ANDI(to, to, 0xFFFF);
}
/* Rotates and shifts: from FA to `to`, what falls out into FB, the carry before is in T1 */
static void rotate(int y, int to) {
    if (y & 1) { ANDI(FB, FA, 1); SRL(to, FA, 1); } else { SRL(FB, FA, 7); SLL(to, FA, 1); }
    if (y == 0) OR(to, to, FB);
    if (y == 1) { SLL(T3, FB, 7); OR(to, to, T3); }
    if (y == 2) OR(to, to, T1);
    if (y == 3) { SLL(T3, T1, 7); OR(to, to, T3); }
    if (y == 5) { ANDI(T3, FA, 0x80); OR(to, to, T3); }
    ANDI(to, to, 0xFF);
    MOVE(FA, to);
}

static void one_cb(const ins *i) {
    int x = i->sub >> 6, y = i->sub >> 3 & 7, z = i->sub & 7, v = T0;
    if (z == 6) read_at(i, HL, fixed[2], T0, x == 1 ? 12 : 8, far(2)); else v = get(z, T0);
    cyc += i->cyc;
    if (x == 1) { bit(i, y, v, z == 6 ? -1 : v); return; }
    if (x == 0) {
        if (y == 2 || y == 3) carry();
        MOVE(FA, v);
        rotate(y, T2);
        f = (flags){ROT, 0, -1};
    } else if (x == 2) ANDI(T2, v, 0xFF ^ 1 << y);
    else ORI(T2, v, 1 << y);
    if (z == 6) write_at(i, HL, fixed[2], T2, 0); else set(z, T2);
}

static void one_index(const ins *i) {
    int ix = i->pre == 0xDD ? OFF(ix) : OFF(iy), op = i->op, x = op >> 6, y = op >> 3 & 7, z = op & 7, n;
    if (op == 0xE5) { LHU(T4, ix, Z); push(i); return; }
    if (op == 0x21 || op == 0x23 || op == 0x2B || op == 0xE1 || (op & 0xCF) == 0x09) {
        if (op == 0x21) { n = number(i, T0); if (n >= 0) li(T0, n); }
        else if (op == 0xE1) pop(i, T0);
        else {
            LHU(T0, ix, Z);
            if (z == 3) ADDIU(T0, T0, op == 0x23 ? 1 : -1); else add16(i, T0, y >> 1 == 2 ? T0 : pair[y >> 1]);
        }
        SH(T0, ix, Z);
        cyc += i->cyc;
        return;
    }
    LHU(T4, ix, Z);
    if (i->d) { ADDIU(T4, T4, i->d); ANDI(T4, T4, 0xFFFF); }
    SH(T4, OFF(mem_ptr), Z);
    if (op == 0xCB) {
        y = i->sub >> 3 & 7;
        read_at(i, T4, -1, T0, 0, false);
        cyc += i->cyc;
        if (i->sub < 0x80) { bit(i, y, T0, T4); return; }
        if (i->sub < 0xC0) ANDI(T1, T0, 0xFF ^ 1 << y); else ORI(T1, T0, 1 << y);
        write_at(i, T4, -1, T1, i->cyc);
        return;
    }
    if (x == 2 || (x == 1 && y != 6) || (x == 0 && (z == 4 || z == 5))) {
        read_at(i, T4, -1, T0, i->cyc, false);
        cyc += i->cyc;
        if (x == 2) alu(i, y, T0, -1);
        else if (x == 1) set(y, T0);
        else { inc_dec(i, z == 5, T0, T1); write_at(i, T4, -1, T1, 0); }
        return;
    }
    cyc += i->cyc;
    if (op == 0x36) { n = number(i, T1); if (n >= 0) li(T1, n); } else { int v = get(z, T1); if (v != T1) MOVE(T1, v); }
    write_at(i, T4, -1, T1, 0);
}

/* One instruction, except jumps */
static void one(const ins *i) {
    int op = i->op, x = op >> 6, y = op >> 3 & 7, z = op & 7, c = i->cyc, p = y >> 1, n, v;
    if (i->pre == 0xCB) { one_cb(i); return; }
    if (i->pre) { one_index(i); return; }
    if (x == 1) {
        if (z == 6) { read_at(i, HL, fixed[2], y == 7 ? A : T0, 0, far(2)); if (y != 7) set(y, T0); }
        else if (y == 6) { cyc += c; v = get(z, T1); write_at(i, HL, fixed[2], v, 0); return; }
        else if (y != z) set(y, get(z, T0));
    } else if (x == 2) {
        v = T0;
        if (z == 6) read_at(i, HL, fixed[2], T0, 0, far(2)); else v = get(z, T0);
        alu(i, y, v, -1);
    } else if (x == 3) {
        if (z == 6) { n = number(i, T0); alu(i, y, T0, n); }
        else if (op == 0xD9) { JAL(z80jit_exx); NOP(); for (int k = 0; k < 3; k++) changed(k); }
        else if (op == 0xF9) { MOVE(SPZ, HL); fixed[3] = -1; }
        else if (op == 0xEB) { MOVE(T0, DE); MOVE(DE, HL); MOVE(HL, T0); int a = fixed[1]; fixed[1] = fixed[2]; fixed[2] = a; loaded[1] = loaded[2] = true; }
        else if (op == 0xF3) { SB(ZERO, OFF(iff1), Z); SB(ZERO, OFF(iff2), Z); SB(ZERO, OFF(evm_int), Z); SB(ZERO, OFF(evm_line), Z); }
        else if (op == 0xF1) { pop(i, T0); SRL(A, T0, 8); ANDI(F, T0, 0xFF); f = real_f; }
        else if (z == 1) { pop(i, T0); MOVE(pair[p], T0); changed(p); }
        else { if (op == 0xF5) { real(); SLL(T4, A, 8); OR(T4, T4, F); } else MOVE(T4, pair[p]); push(i); return; }
    } else switch (z) {
    case 0: if (op == 8) { real(); JAL(z80jit_exaf); NOP(); } break;
    case 1:
        if (op & 8) { add16(i, HL, pair[p]); changed(2); break; }
        n = number(i, T0);
        if (n >= 0) li(pair[p], n); else MOVE(pair[p], T0);
        changed(p);
        fixed[p] = n;
        break;
    case 2:
        if (y < 4) {
            if (y & 1) read_at(i, pair[p], fixed[p], A, 0, far(p));
            if (wanted(i, WZ)) { ADDIU(T9, pair[p], 1); if (y & 1) SH(T9, OFF(mem_ptr), Z); else { SB(T9, OFF(mem_ptr) + 1, Z); SB(A, OFF(mem_ptr), Z); } }
            if (!(y & 1)) { cyc += c; write_at(i, pair[p], fixed[p], A, 0); return; }
        } else if (y < 6) {
            if (y & 1) { LBU(HL, AT_RAM(i->n), Z); LBU(T1, AT_RAM(i->n + 1), Z); SLL(T1, T1, 8); OR(HL, HL, T1); changed(2); }
            else { SRL(T1, HL, 8); SB(HL, AT_RAM(i->n), Z); SB(T1, AT_RAM(i->n + 1), Z); stores |= 1u << (i->n >> 8 & 31) | 1u << ((i->n + 1) >> 8 & 31); }
            if (wanted(i, WZ)) store_wz(i->n + 1);
        } else {
            n = number(i, T4);
            if (y & 1) read_at(i, T4, n, A, 0, false);
            if (wanted(i, WZ)) {
                if (n >= 0) li(T9, (n + 1) & 0xFFFF); else ADDIU(T9, T4, 1);
                if (y & 1) SH(T9, OFF(mem_ptr), Z); else { SB(T9, OFF(mem_ptr) + 1, Z); SB(A, OFF(mem_ptr), Z); }
            }
            if (!(y & 1)) { cyc += c; write_at(i, T4, n, A, 0); return; }
        }
        break;
    case 3: ADDIU(pair[p], pair[p], y & 1 ? -1 : 1); ANDI(pair[p], pair[p], 0xFFFF); fixed[p] = -1; break;
    case 4: case 5:
        if (y == 6) { read_at(i, HL, fixed[2], T0, c, far(2)); cyc += c; inc_dec(i, z == 5, T0, T1); write_at(i, HL, fixed[2], T1, 0); return; }
        v = get(y, T0);
        inc_dec(i, z == 5, v, v);
        if (y != 7) set(y, T0);
        break;
    case 6:
        n = number(i, y == 6 ? T1 : T0);
        if (y == 6) { cyc += c; if (n >= 0) li(T1, n); write_at(i, HL, fixed[2], T1, 0); return; }
        if (n < 0) set(y, T0);
        else if (y == 7) li(A, n);
        else { changed(p); ANDI(pair[p], pair[p], y & 1 ? 0xFF00 : 0xFF); if (n) ORI(pair[p], pair[p], y & 1 ? n : n << 8); }
        break;
    case 7:
        if (y >= 2) carry();
        MOVE(FA, A);
        rotate(y, A);
        f = (flags){ACC, 0, -1};
        break;
    }
    cyc += c;
}

/* ---- Loops that wait ---- */
/* Does a turn of these `n` instructions leave everything as the turn before left it? It writes nothing to memory, reads only the machine's
   own memory, and no register it changes was read before that. Then the turns up to the next look at the time can be counted. */
static bool waits(const ins *in, int n) {
    int read = 0, written = 0;          /* a bit for each register: B C D E H L F A */
    for (; n--; in++) {
        int op = in->op, x = op >> 6, y = op >> 3 & 7, z = op & 7, r = 0, w = 0;
        if (in->pre == 0xCB) { if (in->sub >> 6 != 1 || (in->sub & 7) == 6) return false; r = 1 << (in->sub & 7) | 0x40; w = 0x40; }
        else if (in->pre) return false;
        else if (x == 1) { if (y == 6 || z == 6) return false; r = 1 << z; w = 1 << y; }
        else if (x == 2 || (x == 3 && z == 6)) {
            if (x == 2 && z == 6) return false;
            r = 0x80 | (x == 2 ? 1 << z : 0) | (y == 1 || y == 3 ? 0x40 : 0); w = 0x40 | (y < 7 ? 0x80 : 0);
        }
        else if (op == 0x3A) { if (in->live || in->n >= 0x4000) return false; w = 0x80; }
        else if (x == 0 && z == 6 && y != 6) w = 1 << y;
        else if (is_jr(in) || is_jp(in)) r = 0x40;
        else if (op && !is_goto(in)) return false;
        read |= r & ~written;
        written |= w;
    }
    return !(read & written);
}
/* Back to the start of the block at `top` */
static uint32_t *top;
static void again(const ins *in, int n, int need) {
    add_cyc();
    if (!waits(in, n)) { J(top); ADDIU(INS, INS, num); return; }
    int turn = 0, r = 0;
    for (int k = 0; k < n; k++) turn += in[k].cyc, r += in[k].r;
    if (is_jr(&in[n - 1])) turn += 5;
    add_num();
    LI16(T1, turn); LI16(T2, r); LI16(T3, need);
    op_(0x3C000000 | T4 << 16 | (uint32_t)top >> 16);
    ORI(T4, T4, (uint32_t)top);
    J(z80jit_wait); NOP();
}

/* ---- A block ---- */
static ins in[MOST];
static int read_block(jit_block *b, uint32_t pc, int most, uint32_t *next) {
    int n = 0, calls[8], depth = 0;
    while (n < most && b->spans < JIT_SPANS) {
        ins *i = &in[n];
        for (int k = 0; k < n; k++) if (in[k].pc == pc) goto done;
        if (!decode(i, pc)) break;
        n++;
        i->next = pc + i->len;
        if (b->spans && b->span[b->spans - 1].to == pc) b->span[b->spans - 1].to = i->next;
        else b->span[b->spans].from = pc, b->span[b->spans++].to = i->next;
        pc = i->next;
        if (is_goto(i)) pc = i->to;
        else if (is_sub(i)) { if (depth < 8) calls[depth++] = i->next; pc = i->to; }
        else if (!i->pre && i->op == 0xC9 && depth) { pc = calls[--depth]; i->back = 1 + pc; i->ends = false; }
        if (i->ends) break;
    }
done:
    *next = pc;
    return n;
}
static void mark(const jit_block *b, int n) {
    for (int k = 0; k < b->spans; k++) for (int p = b->span[k].from >> 8; p <= (b->span[k].to - 1) >> 8; p++) {
        if (!wmap[p]) continue;
        jit_drop(&z80jit, 1u << (p & 31));
        wmap[p] = wmap[p | 0x20] = 0;
    }
    for (int k = 0; k < n; k++) for (int a = in[k].pc; a < in[k].next; a++)
        if (in[k].live && a - in[k].pc >= in[k].number) { if (!z80jit_kinds[a]) z80jit_kinds[a] = 1; } else z80jit_kinds[a] = 2;
}
static void stub_code(const stub *s, uint32_t start, int need) {
    const ins *i = s->i;
    jit_here(s->branch);
    f = s->f; cyc = s->cyc; num = s->num;
    switch (s->what) {
    case SLOW_READ: {
        MOVE(T0, s->addr);
        uint32_t *c = JAL(z80jit_read);
        or_nop(cyc);
        site(c, i->pc, -s->before, num, true);
        add_cyc();                      /* written over below: the cycles are still to come where it goes on */
        if (s->cyc) jit_at[-1] = (jit_at[-1] & 0xFFFF0000) | (-s->cyc & 0xFFFF);
        uint32_t *b = BEQ(ZERO, ZERO);
        if (s->reg != T0) MOVE(s->reg, T0); else NOP();
        jit_aim(b, s->back);
        break; }
    case JUMP:
        real();
        if (!i->pre && i->op != 0) store_wz(i->to);
        if (i->to == start && !trying) again(in, i - in + 1, need); else leave(i->to);
        break;
    case CALL: {
        real();
        LI16(T4, i->next);
        uint32_t *c = JAL(z80jit_push);
        or_nop(cyc);
        site(c, i->pc, -i->cyc, num - i->r, true);
        cyc = 7;
        store_wz(i->to);
        leave(i->to);
        break; }
    case RETURN: {
        real();
        ANDI(T9, SPZ, 0xC000);
        uint32_t *b = BNE(T9, ZERO);
        take(T0);
        SH(T0, OFF(mem_ptr), Z);
        or_nop(cyc);
        J(z80jit_go); ADDIU(INS, INS, num);
        jit_here(b);
        cyc -= i->cyc + 6; num -= i->r;
        out(i->pc);
        break; }
    case ELSEWHERE:                     /* a return, but not to where the call came from: T0 */
        MOVE(T8, T0);
        real();
        add_cyc();
        add_num();
        J(z80jit_go); MOVE(T0, T8);
        break;
    case OUT:
        real();
        out(i->pc);
        break;
    }
}

static uint32_t *translate(uint32_t start, int most, int *did) {
    jit_block b = {.pc = start};
    uint32_t next;
    int n = read_block(&b, start, most, &next);
    if (n && !trying) mark(&b, n);
    for (int k = 0; k < n; k++) if (!in[k].pre && in[k].op == 0x22 && (!wmap[in[k].n >> 8] || !wmap[(in[k].n + 1) >> 8])) n = k, next = in[k].pc;
    if (did) *did = n;
    if (!n) return 0;
    int after = ALL | WZ;
    for (int k = n - 1; k >= 0; k--) {
        ins *i = &in[k];
        if (i->leaves & AFTER) after = ALL | WZ;
        i->after = after;
        after = (after & ~i->writes) | i->reads | (i->leaves & BEFORE ? ALL | WZ : 0);
    }
    jit_begin(&z80jit);
    top = jit_at;
    stores = 0; stub_n = 0; cyc = num = 0; f = real_f;
    for (int p = 0; p < 4; p++) fixed[p] = -1, loaded[p] = false;
    loaded[3] = true;
    /* Is there time for the whole block? It is looked at before each instruction, so the last one doesn't count. */
    ADDIU(T0, CYC, 0);
    uint32_t *late = BGEZ(T0);
    NOP();
    int need = 0, sum = 0;
    bool open = true;
    for (int k = 0; k < n; k++) {
        const ins *i = &in[k];
        need = sum;
        sum += i->cyc + 6 + 7;          /* two reads from 8000 up; a jump or a call that is taken */
        if (i->keeps) keep(i);
        if (is_goto(i)) { if (i->op == 0xC3 && wanted(i, WZ)) store_wz(i->to); cyc += i->cyc; }
        else if (is_jr(i) || is_jp(i) || is_call(i) || is_ret(i) || (!i->pre && i->op == 0x10)) {
            uint32_t *br;
            int y = i->op >> 3 & 7;
            cyc += i->cyc;
            if (i->op == 0x10) { ADDIU(BC, BC, -0x100); ANDI(BC, BC, 0xFFFF); changed(0); SRL(T1, BC, 8); br = BNE(T1, ZERO); }
            else br = branch_if(is_jr(i) ? y - 4 : y);
            NOP();
            stubs[stub_n++] = (stub){.branch = br, .f = f, .cyc = cyc + (is_jr(i) || i->op == 0x10 ? 5 : is_ret(i) ? 6 : 0), .num = num + i->r, .what = is_call(i) ? CALL : is_ret(i) ? RETURN : JUMP, .i = i};
            if ((is_jp(i) || is_call(i)) && wanted(i, WZ)) store_wz(i->to);
        } else if (is_sub(i)) {
            LI16(T4, i->next);
            push(i);
            if (wanted(i, WZ)) store_wz(i->to);
        } else if (!i->pre && i->op == 0xC9) {
            if (!i->back) real();
            pop(i, T0);
            SH(T0, OFF(mem_ptr), Z);
            cyc += i->cyc;
            if (i->back) {
                XORI(T1, T0, i->back - 1);
                stubs[stub_n++] = (stub){.branch = BNE(T1, ZERO), .f = f, .cyc = cyc, .num = num + i->r, .what = ELSEWHERE, .i = i};
                NOP();
            } else { num += i->r; add_cyc(); J(z80jit_go); ADDIU(INS, INS, num); open = false; }
        } else if (!i->pre && i->op == 0xE9) {
            real();
            cyc += i->cyc; num += i->r;
            add_cyc(); add_num();
            J(z80jit_go); MOVE(T0, HL);
            open = false;
        } else one(i);
        if (open) num += i->r;
    }
    if (open) { real(); if (next == start && !trying) again(in, n, need); else leave(next); }
    for (int k = 0; k < stub_n; k++) stub_code(&stubs[k], start, need);
    *top |= need;
    jit_here(late);
    J(z80jit_interp); LI16(T0, start);
    if (trying) { jit_visible(top, jit_at); return top; }
    b.stores = stores;
    return jit_end(&z80jit, b);
}

/* ---- For the core ---- */
int z80jit_budget;
uint32_t z80jit_ticks, z80jit_longest;
static uint32_t *make(uint32_t pc) {
    if (!COLD_RUNS || z80jit_budget) z80jit_budget--;
    else { cold[pc] = 20; return 0; }       /* later */
    uint32_t t = TICKS_READ();
    for (int p = 0; p < 3; p++) guess[p] = z80jit_seen[p];
    jit_room(&z80jit);
    uint32_t *c = translate(pc, MOST, 0);
    t = TICKS_READ() - t;
    z80jit_ticks += t;
    if (t > z80jit_longest) z80jit_longest = t;
    return c;
}
uint32_t *z80jit_make(uint32_t pc) { return make(pc); }
uint32_t *z80jit_make_tied(uint32_t pc, uint32_t *from) {
    uint32_t clears = z80jit.clears, *to = table[pc];
    if (!to) to = make(pc);
    if (to && clears == z80jit.clears) jit_link(&z80jit, from, to);
    return to;
}
/* The search looks at a dozen lines of memory, and a game leaves at few places */
static uint16_t last_site[64];
static __attribute__((noinline)) const jit_site *find_site(uint32_t ra) {
    const jit_site *s = jit_site_find(&z80jit, ra);
    assertf(s, "no note for the exit at %08lx", ra);
    last_site[ra >> 2 & 63] = s - sites;
    return s;
}
const jit_site *z80jit_site(uint32_t ra) {
    const uint32_t k = last_site[ra >> 2 & 63];
    return k < (uint32_t)z80jit.site_n && sites[k].ra == ra ? &sites[k] : find_site(ra);
}
/* Is this byte part of a number that a block uses, in an instruction that could read it when needed? */
static bool is_number(uint32_t a) {
    for (int b = 0; b < z80jit.block_n; b++) {
        if (z80jit.blocks[b].dead) continue;
        for (int k = 0; k < z80jit.blocks[b].spans; k++) {
            uint32_t p = z80jit.blocks[b].span[k].from, to = z80jit.blocks[b].span[k].to;
            if (a < p || a >= to) continue;
            ins i;
            while (decode(&i, p) && p + i.len <= a) p += i.len;
            return i.number && a >= p + i.number;
        }
    }
    return false;
}
#ifdef JITLOG
uint32_t z80jit_changes, z80jit_change_ticks;
#endif
void z80jit_changed(uint32_t a) {
#ifdef JITLOG
    uint32_t t = TICKS_READ();
#endif
    jit_wrote(&z80jit, a, is_number(a));
    z80jit_stop = 1;
#ifdef JITLOG
    z80jit_changes++; z80jit_change_ticks += TICKS_READ() - t;
#endif
}
void z80jit_use(bool on) { z80jit_on = on; }

void z80jit_init(z80 *z, uint8_t *memory, uintptr_t *w) {
    ram = memory; wmap = w;
    ram_at = (int)(memory - (uint8_t *)z);
    assertf(ram_at > -0x8000 && ram_at + 0x2000 < 0x8000, "the memory is too far from the registers");
    z80jit = (jit_t){.table = table, .kind = z80jit_kinds, .live = live, .hits = hits, .code = code, .end = code + sizeof code / 4, .sites = sites,
        .site_max = sizeof sites / sizeof *sites, .blocks = blocks, .block_max = sizeof blocks / sizeof *blocks, .gone = z80jit_go, .size = Z80JIT_SIZE};
    memset(live, 0, sizeof live); memset(hits, 0, sizeof hits); memset(cold, COLD_RUNS, Z80JIT_SIZE);
    memset(table, 0, sizeof table); memset(z80jit_kinds, 0, Z80JIT_SIZE);
    jit_clear(&z80jit);
    z80jit_table = table; z80jit_kind = z80jit_kinds; z80jit_cold = cold;
    z80jit_stop = 0;
}

#ifdef Z80JIT_CHECK
void z80jit_check_live(uint32_t a, bool on) { live[a] = on; }
uint32_t *z80jit_try(uint32_t pc, int most, int *did) {
    z80jit.site_n = 0;
    for (int p = 0; p < 3; p++) guess[p] = z80jit_seen[p];
    trying = true;
    uint32_t *c = translate(pc, most < MOST ? most : MOST, did);
    trying = false;
    return c;
}
#endif
