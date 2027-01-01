/* The 68000 on m64k, and what happens at an address without memory */
#include <rdk.h>
#include <string.h>
#include "../md.h"
#include "../m64k/m64k.h"
#include "../m64k/tlb.h"
#include "../save.h"
#include "cpu68.h"
#include "../state.h"
#ifdef JIT68
#include "../jit68/jit68.h"
#endif

extern m64k_t m64k;             /* lies beside the tables of the core, see m64k_asm.S */
extern uint32_t n64z80_cbase;
extern const uint32_t trap_vector[4], trap_general[4];
uint32_t traps68;
uint32_t rom_writes;            /* stores to the cartridge, which does nothing with them */

int64_t goal;            /* cycle at which the current run ends */
static bool inside;
static uint32_t live;
static void empty_queue(void);

/* 64/9 master clocks a cycle: 7, and the bus is refreshed for 2 of 128 cycles. Cycles count from the start. */
static inline uint32_t clocks(uint32_t c) { return c * 7 + c / 9; }
static inline int64_t cycles(uint32_t t) { return ((uint64_t)t * 9 + 63) >> 6; }

uint32_t cpu68_time(void) { return clocks(inside ? (uint32_t)goal - live : (uint32_t)m64k.cycles); }
void m64k_once(m64k_t *m, int64_t until);
static int late;                /* the interrupt to take after one more instruction */
void cpu68_irq(int level) { if (!late) m64k_set_irq(&m64k, level); }
void cpu68_irq_late(int level) { if (!late && level > (m64k.sr >> 8 & 7)) { late = level; m64k.slice_break = 1; } else cpu68_irq(level); }
void cpu68_stall(uint32_t t) { m64k.cycles += (t * 9ull + 63) >> 6; m64k.slice_break = 1; }
void cpu68_break(void) { m64k.slice_break = 1; }
void cpu68_shift(uint32_t t) { m64k.cycles -= t / 64 * 9; }
static int ack(void *c, int level) {
    if (m64k.stopped) { m64k.stopped = 0; m64k.pc += 4; }
    return md_irq_ack(level);
}

/* The loops that wait for a variable in memory, see jit68_wait */
static uint32_t waits[8];
static int waiting, oldest;
#ifdef STEPS
static uint32_t word(uint32_t a) { return a < md.rom_size ? *(uint16_t *)(md.rom + a) : a >= 0xFF0000 ? *(uint16_t *)(md.ram + (a & 0xFFFE)) : 0; }
#endif
static __attribute__((noinline)) void find_wait(void) {
    uint32_t pc = m64k.pc & 0xFFFFFE;
    static uint32_t seen;
    if (pc == seen) return;
    seen = pc;
    for (uint32_t p = pc < 10 ? 0 : pc - 10; p <= pc; p += 2) if (jit68_wait(p)) {
        for (int i = 0; i < waiting; i++) if (waits[i] == p) return;
        waits[waiting < 8 ? waiting++ : oldest++ & 7] = p;
        m64k_set_idle_pcs(waits, waiting);
        return;
    }
}

#ifdef JIT68
static struct { uint32_t pc, path; int turn; } known[4];
/* Leaves out the turns of a loop that changes nothing, but for a rest that ends as if all of them had run */
static __attribute__((noinline)) void skip_idle(void) {
    static int oldest, misses;
    extern uint32_t jit68_on;
    if (misses > 32 && misses++ & (misses > 256 ? 63 : 7)) return;    /* a game that never waits like this isn't asked each time */
    uint32_t path, pc = m64k.pc;
    const int n = jit68_turn(&path);
    if (!n) { misses++; return; }
    misses = 0;
    int k = 0;
    while (k < 4 && (known[k].pc != pc || known[k].path != path)) k++;
    if (k == 4) {                   /* its time is what m64k takes for one */
        const uint32_t on = jit68_on;
        const int64_t from = m64k.cycles;
        jit68_on = 0;
        for (int i = 0; i < n; i++) m64k_once(&m64k, m64k.cycles + 1);
        jit68_on = on;
        k = oldest++ & 3;
        known[k].pc = pc; known[k].path = path; known[k].turn = m64k.pc == pc ? m64k.cycles - from : 0;
    }
    if (known[k].turn && goal > m64k.cycles) m64k.cycles += (goal - m64k.cycles - 1) / known[k].turn * known[k].turn;
}
#endif
/* An interrupt that waits is taken here: the core would start only to find it and stop again */
void m64k_exception_interrupt(m64k_t *m, int level);
static inline void run_once(void) {
    if (m64k.ipl > (m64k.sr >> 8 & 7) && !m64k.nmi_pending) m64k_exception_interrupt(&m64k, m64k.ipl);
    else m64k_once(&m64k, goal);
}

static int runs;                /* a game with an interrupt on each line has 226 a frame */
/* A run was stopped for an interrupt that comes one instruction later */
static __attribute__((noinline)) void take_late(void) {
    empty_queue();
#ifdef JIT68
    extern uint32_t jit68_on; uint32_t on = jit68_on; jit68_on = 0;
#endif
    goal = m64k.cycles + 1;
    m64k_once(&m64k, goal);
    empty_queue();
#ifdef JIT68
    jit68_on = on;
#endif
    int level = late;
    late = 0;
    if (level > (m64k.sr >> 8 & 7)) m64k_set_irq(&m64k, level); else md_irq();
}
/* Line interrupts that come one after the other: what md_frame() does for each, cpu68_run() and the exception, in one small piece of code, as little of
   it is still in the cache at the next one. Runs up to `stop` at most, returns the line it got to */
int cpu68_lines(uint32_t f, int line, uint32_t stop) {
    #define TO68(a) (0xFF000000 | (a))
    uint32_t to = *(u_uint32_t *)TO68(m64k.vbr + 28 * 4);      /* in the cartridge, so once is enough */
    if (!to) to = *(u_uint32_t *)TO68(m64k.vbr + 15 * 4);
    for (;;) {
        const int next = line + md.hcount;
        const uint32_t until = f + (38 + next) * LINE;
        const int64_t end = cycles(until);
        if (next >= 224 || (int32_t)(until - stop) > 0 || md.vint || (md.hint && !(md.reg[0] & 0x10)) || end <= m64k.cycles || end - m64k.cycles > 2000) return line;
        inside = true;
        do {
            const uint32_t sr = m64k.sr;
            if (m64k.ipl > (sr >> 8 & 7)) {         /* as m64k_exception_interrupt() and ack() for level 4 */
                if (m64k.stopped) { m64k.stopped = 0; m64k.pc += 4; }
                md.hint = false;
                m64k.ipl = 0;
                m64k.sr = (sr & ~0xC700) | 0x2400;
                *(u_uint32_t *)TO68(m64k.ssp - 4) = m64k.pc;
                *(uint16_t *)TO68(m64k.ssp -= 6) = sr;
                m64k.pc = to;
                m64k.cycles += 44;
                continue;
            }
            goal = end;
            m64k_once(&m64k, end);
            if (late) take_late();
        } while (m64k.cycles < end);
        empty_queue();
        inside = false;
        if (++runs == 7) { runs = 0; find_wait(); }
        line = next + 1;
        md.hcount = md.reg[10];
        md.hint = true;
        m64k.ipl = md.reg[0] & 0x10 ? 4 : 0;
    }
}

void cpu68_run(uint32_t until) {
    goal = cycles(until);
    if (goal <= m64k.cycles || md_cut) return;
    inside = true;
#ifdef JIT68
    if (goal - m64k.cycles > 2000) skip_idle();
#endif
    for (int64_t end = goal; m64k.cycles < end; ) {
        goal = end;
        run_once();
        if (!late) { if (md_cut) break; continue; }
        take_late();
        if (md_cut) break;
    }
    empty_queue();
    inside = false;
#ifndef NOWAITS
    if (++runs == 7) { runs = 0; find_wait(); }
#endif
}

uint32_t ticks68, ticks80;
#ifdef FASTTRAP
_Static_assert(offsetof(md_t, fm_busy) == 4 && offsetof(md_t, fm_status) == 8 && offsetof(md_t, fm_quiet) == 12, "see fast.S");
extern uint32_t trap_queued, trap_queue[32][4];
static __attribute__((noinline)) void late_write(const uint32_t *q) {
    const uint32_t a = q[0] & 0xFFFFFF;
    if (!q[3] && a & 4 && md_late_register(q[1] & 0xFFFF)) return;
    if (q[3]) { md_write(a, q[1] >> 16, 2); md_write(a + 2, q[1] & 0xFFFF, 2); } else md_write(a, q[1] & 0xFFFF, 2);
}
/* Applies the writes to the picture chip that fast.S noted down */
static void empty_queue(void) {
    uint32_t now = live, n = trap_queued / 16;
    if (!n) return;
    trap_queued = 0;
#ifdef STEPS
    int before = m64k.slice_break;      /* also set when an interrupt was taken at the end of a run */
    m64k.slice_break = 0;
#endif
    for (uint32_t i = 0; i < n; i++) {
        live = trap_queue[i][2];
        if (!md_late(trap_queue[i])) late_write(trap_queue[i]);
    }
#ifdef STEPS
    assertf(!m64k.slice_break, "a queued write started a DMA");
    m64k.slice_break |= before;
#endif
    live = now;
}
#else
static inline void empty_queue(void) {}
#endif
static bool taken(uint32_t op, const int64_t *r) {
    int64_t s = r[op >> 21 & 31], t = r[op >> 16 & 31];
    switch (op >> 26 & 15) {        /* the likely forms have 16 added */
    case 1: return op >> 16 & 1 ? s >= 0 : s < 0;
    case 4: return s == t;
    case 5: return s != t;
    case 6: return s <= 0;
    default: return s > 0;
    }
}

#ifdef STEPS
/* For finding hangs: a frame that takes two seconds stops with the place */
uint32_t frame_from;
void watch(const char *where) {
    assertf(!frame_from || TICKS_READ() - frame_from < 2 * TICKS_PER_SECOND, "%s: 68000 at %06lx, cycles %ld of %ld, op %04lx, Z80 at %04x, cycle %d, DMA code %lx length %02x%02x source %02x%02x%02x", where, m64k.pc,
        (int32_t)m64k.cycles, (int32_t)goal, word(m64k.pc & 0xFFFFFE), md.z.pc, (int)md.z.cyc, md.code, md.reg[20], md.reg[19], md.reg[23], md.reg[22], md.reg[21]);
}
#endif
#ifdef JIT68
/* Translated code adds small numbers to a mapped address, which may leave the 16 MB: the address goes on at the other end */
static uint32_t any_read(uint32_t a) { return a < md.rom_size && !(save_open && save_in_rom && a >> 16 == 0x20) ? *(uint16_t *)(md.rom + (a & ~1)) : a >= 0xFF0000 ? *(uint16_t *)(md.ram + (a & 0xFFFE)) : md_read(a & ~1, 2); }
static void around(int64_t *v, uint32_t a, uint32_t op) {
    a &= 0xFFFFFF;
    uint8_t *to = a >= 0xFF0000 ? md.ram + (a & 0xFFFF) : 0;
    uint32_t w = any_read(a), b = a & 1 ? w & 0xFF : w >> 8;
    switch (op) {
    case 0x20: *v = (int8_t)b; break;
    case 0x21: *v = (int16_t)w; break;
    case 0x22: *v = (int32_t)(w << 16 | (*v & 0xFFFF)); break;
    case 0x24: *v = b; break;
    case 0x25: *v = w; break;
    case 0x26: *v = (int32_t)((*v & 0xFFFF0000) | w); break;
    case 0x28: if (to) *to = *v; break;
    case 0x29: if (to) *(uint16_t *)to = *v; break;
    case 0x2A: if (to) *(uint16_t *)to = *v >> 16; break;
    case 0x2E: if (to) *(uint16_t *)(to - 1) = *v; break;
    default: assertf(0, "unknown access %02lx at the end of the memory", op);
    }
}
#endif
/* Where the jump or branch at `at` goes, whose delay slot had the access */
static inline __attribute__((always_inline)) uint32_t after_slot(int64_t *r, uint32_t at) {
    uint32_t b = *(uint32_t *)at;
    int64_t lo = r[0]; r[0] = 0;        /* its place holds LO */
    uint32_t next = b >> 26 == 0 ? r[b >> 21 & 31] : b >> 27 == 1 ? (at & 0xF0000000) | (b & 0x3FFFFFF) << 2 : taken(b, r) ? at + 4 + ((int32_t)(b << 16) >> 14) : at + 8;
    r[0] = lo;
    return next;
}
#ifdef JIT68
/* The 68000 asks the picture chip for its state again and again, from the same place in translated code: goes on to the first turn of the
   loop that gets another answer, or to the last one of this run. Each turn takes the same time and leaves the same registers. */
static __attribute__((noinline)) void skip_turns(int64_t *r, uint32_t a, uint32_t at, uint32_t op) {
    static struct { uint32_t at, live, traps; int64_t goal; uint32_t regs[16]; } lasts[2], *last = lasts;
    if ((op & 0x3A) != 0x20 || (a == 0xC00008 && op & 1) || !jit68_inside(at)) return;
    const bool two = at != last->at || traps68 != last->traps + 1;
    if (two) last = &lasts[last == lasts];      /* the time before the last one, see jit68_poll */
    uint32_t turn = last->live - live, *regs = m64k.dregs;
    _Static_assert(offsetof(m64k_t, aregs) == offsetof(m64k_t, dregs) + 32);
    if (at == last->at && traps68 == last->traps + 1 + two && goal == last->goal && turn - 1 < 400) {
        /* Only the answer's register may change. Asked first, because reading the loop takes long */
        int changed = -1, i = 15;
        while (i >= 0 && (regs[i] == last->regs[i] || (i < 8 && changed < 0 && !((regs[i] ^ last->regs[i]) >> 16)))) { if (regs[i] != last->regs[i]) changed = i; i--; }
        jit68_poll p = {0};
        if (i < 0) p = jit68_polls(at, m64k.aregs);
        if (p.bits && p.two == two && (changed < 0 || changed == p.reg)) {
            uint32_t now = cpu68_time(), before = clocks((uint32_t)goal - last->live);
            /* With two questions the second one of the last turn has to be before the change as well */
            int64_t turns = md_same(a, p.bits, before, now) ? (cycles(md_change(a, p.bits, now)) - (goal - live) + (two ? -1 : (int)turn - 1)) / (int)turn : 0, most = ((int32_t)live - 1) / (int32_t)turn;
            if (turns > most) turns = most;
            if (turns > 0) { live -= turns * turn; r[5] = (int32_t)live; }
        }
    }
    last->at = at; last->live = live; last->traps = traps68; last->goal = goal;
    memcpy(last->regs, regs, sizeof last->regs);
}
#endif
static __attribute__((noinline, noreturn, cold)) void lost(uint32_t a, uint32_t at) { assertf(0, "access to %08lx at %08lx", a, at); __builtin_unreachable(); }
/* LWL and LWR: a long in two halves */
static __attribute__((noinline)) void half(int64_t *v, uint32_t a, uint32_t op) {
    *v = (int32_t)(op >> 26 == 0x22 ? md_read(a, 2) << 16 | (*v & 0xFFFF) : (*v & 0xFFFF0000) | md_read(a - 1, 2));
}
uint32_t trap(int64_t *r, uint32_t a, uint32_t at, uint32_t cause) {
    uint32_t next = at + 4, op;
    if (cause >> 31) { next = after_slot(r, at); at += 4; }
    op = *(uint32_t *)at;
#ifdef STEPS
    watch(a >> 24 == 0xFE ? "Z80 access" : "68000 access");
#endif
    int64_t *v = &r[op >> 16 & 31];
#ifdef JIT68
    if (a >> 24 < 0xFE || (a >> 24 == 0xFE && jit68_inside(at))) {
        a &= 0xFFFFFF;
        if (a < md.rom_size || a >= 0xFF0000) { around(v, a, op >> 26); return next; }
        a |= 0xFF000000;
    }
    if ((uint8_t)(a >> 16) >= 0xE0 && a >> 24 == 0xFF) { around(v, a | 0xFFFF0000, op >> 26); return next; }     /* the work RAM again and again */
#endif
    if (a >> 24 == 0xFE) {
        md.z.cyc = n64z80_cbase + (uint32_t)r[22];
        uint32_t before = md.z.cyc;
        *v = md.z.read_byte(md.z.userdata, a);
        if ((uint32_t)r[6] == (uint32_t)md.rheld) r[6] = (int32_t)md.z.rmap;     /* the core's copy of the table's address */
        r[22] += (int32_t)(md.z.cyc - before);      /* it may have waited for the bus */
#ifdef TICKS
        ticks80 += TICKS_READ() - (uint32_t)r[29];
#endif
        return next;
    }
    if (a >> 24 != 0xFF || !inside) lost(a, at);
    a &= 0xFFFFFF;
    traps68++;
    empty_queue();
    live = r[5];
#ifdef JIT68
    if (a - 0xC00004 < 5) skip_turns(r, a, at, op >> 26);
#endif
    switch (op >> 26) {
    case 0x20: *v = (int8_t)md_read(a, 1); break;
    case 0x21: *v = (int16_t)md_read(a, 2); break;
    case 0x22: case 0x26: half(v, a, op); break;
    case 0x24: *v = md_read(a, 1); break;
    case 0x25: *v = md_read(a, 2); break;
    case 0x28: md_write(a, *v & 0xFF, 1); break;
    case 0x29: md_write(a, *v & 0xFFFF, 2); break;
    case 0x2A:
        md_write(a, (uint32_t)*v >> 16, 2);
#ifdef FASTTRAP
        if (!(cause >> 31) && *(uint32_t *)next == (op | 0xB8000000 ) + 3) { md_write(a + 2, *v & 0xFFFF, 2); next += 4; }
#endif
        break;
    case 0x2E: md_write(a - 1, *v & 0xFFFF, 2); break;
    default: lost(op, at);
    }
    if (m64k.slice_break) {         /* end the run at the next instruction */
        m64k.slice_break = 0;
        m64k.forced_remaining += (int32_t)r[5];
        r[5] = 0;
    }
#ifdef TICKS
    ticks68 += TICKS_READ() - (uint32_t)r[29];
#endif
    return next;
}

/* From 80000180: a store to the cartridge does nothing. The rest had an entry of the TLB, but no page: as without an entry */
uint32_t trap_rom(int64_t *r, uint32_t a, uint32_t at, uint32_t cause) {
    if ((cause >> 2 & 31) != 1 || (save_in_rom && (a >> 16 & 0xFF) == 0x20)) return trap(r, a, at, cause);
    rom_writes++;
    return cause >> 31 ? after_slot(r, at) : at + 4;
}

/* The save memory shares the first 64 KB at 200000 with the ROM. While it is open they have no page, and each access gets to trap(). */
static m64k_mapping_t upper, window;
void cpu68_save_start(void) {
    if (!save_in_rom) return;
    m64k_unmap_memory(&m64k, upper);
    window = m64k_map_memory(&m64k, 0x200000, 0x20000, md.rom + 0x200000, false);
    for (uint32_t a = 0x220000; a < 0x280000; a += 0x20000) m64k_map_memory(&m64k, a, 0x20000, md.rom + a, false);
    if (save_open) cpu68_save_window(true);
}
void cpu68_save_window(bool open) {
    C0_WRITE_INDEX(window >> 2);
    C0_TLBR();
    C0_WRITE_ENTRYLO0(open ? 1 : (PhysicalAddr(md.rom + 0x200000) & 0x3FFFF000) >> 6 | 3 << 3 | 1 << 1 | 1);
    C0_TLBWI();
}

void cpu68_start(const uint32_t *w) {
    m64k_init(&m64k);
    for (uint32_t a = 0; a < md.rom_size; a += 0x80000) {      /* two pages of 256 KB each */
        m64k_mapping_t m = m64k_map_memory(&m64k, a, 0x80000, md.rom + a, false);
        if (a == 0x200000) upper = m;
    }
    m64k_map_memory(&m64k, 0xFF0000, 0x10000, md.ram, true);
    /* A stack that begins at 0, as in Comix Zone: what is pushed first has its address counted down from FF000000 */
    __m64k_tlb_add((void *)0xFEFF0000, 0xFFFF, PhysicalAddr(md.ram), TLBF_OVERWRITE);
    m64k_set_hook_irqack(&m64k, ack, NULL);
    for (int i = 0; i < 8; i++) { m64k.dregs[i] = w[i]; m64k.aregs[i] = w[8 + i]; }
    m64k.pc = w[16]; m64k.sr = w[17];
    m64k.ssp = w[17] & 0x2000 ? w[15] : w[18];
    m64k.usp = w[17] & 0x2000 ? w[18] : w[15];
    m64k.cycles = cycles(w[19]);
    waiting = 0;
    m64k_set_idle_pcs(waits, 0);
#ifdef JIT68
    jit68_init();
#endif
    /* An address without memory ends at 80 while the kernel runs with 64-bit addresses, at 0 otherwise */
    static const struct { uint32_t at; const uint32_t *code; } vectors[] = {{0, trap_vector}, {0x80, trap_vector}, {0x180, trap_general}};
    for (int k = 0; k < 3; k++) {
        uint32_t at = vectors[k].at;
        volatile uint32_t *to = (volatile uint32_t *)(0xA0000000 + at);
        data_cache_hit_writeback_invalidate((void *)(0x80000000 + at), 16);
        for (int i = 0; i < 4; i++) to[i] = vectors[k].code[i];
        inst_cache_hit_invalidate((void *)(0x80000000 + at), 16);
    }
}
int cpu68_waits(uint32_t *to) { for (int i = 0; i < waiting; i++) to[i] = waits[i]; return waiting; }

void cpu68_parts(state_part part) { part(&m64k, sizeof m64k); }
void cpu68_restored(void) {
    m64k_set_hook_irqack(&m64k, ack, NULL);
    late = 0;
    waiting = 0;
    m64k_set_idle_pcs(waits, 0);
#ifdef JIT68
    memset(known, 0, sizeof known);
    jit68_init();
#endif
    if (save_in_rom) cpu68_save_window(save_open);
}
