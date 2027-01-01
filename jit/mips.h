/* Writes MIPS instructions. Shared by the translators of the two processors. */
#ifndef JIT_MIPS_H
#define JIT_MIPS_H
#include <stdint.h>
enum { ZERO, AT, V0, V1, A0, A1, A2, A3, T0, T1, T2, T3, T4, T5, T6, T7, S0, S1, S2, S3, S4, S5, S6, S7, T8, T9, K0, K1, GP, SP_, S8, RA };

extern uint32_t *jit_at;        /* where the next instruction goes */
static inline uint32_t *op_(uint32_t w) { *jit_at = w; return jit_at++; }
#define RTYPE(fn, d, s, t, sa) op_((uint32_t)(s) << 21 | (uint32_t)(t) << 16 | (uint32_t)(d) << 11 | (uint32_t)(sa) << 6 | (fn))
#define ITYPE(o, t, s, i) op_((uint32_t)(o) << 26 | (uint32_t)(s) << 21 | (uint32_t)(t) << 16 | ((i) & 0xFFFF))
#define NOP() op_(0)
#define ADDU(d, s, t) RTYPE(0x21, d, s, t, 0)
#define SUBU(d, s, t) RTYPE(0x23, d, s, t, 0)
#define AND(d, s, t) RTYPE(0x24, d, s, t, 0)
#define OR(d, s, t) RTYPE(0x25, d, s, t, 0)
#define XOR(d, s, t) RTYPE(0x26, d, s, t, 0)
#define NOR(d, s, t) RTYPE(0x27, d, s, t, 0)
#define SLTU(d, s, t) RTYPE(0x2B, d, s, t, 0)
#define MOVE(d, s) OR(d, s, ZERO)
#define SLL(d, t, n) RTYPE(0, d, 0, t, n)
#define SRL(d, t, n) RTYPE(2, d, 0, t, n)
#define JR(s) RTYPE(8, 0, s, 0, 0)
#define SLT(d, s, t) RTYPE(0x2A, d, s, t, 0)
#define SRA(d, t, n) RTYPE(3, d, 0, t, n)
#define DADDU(d, s, t) RTYPE(0x2D, d, s, t, 0)
#define DSUBU(d, s, t) RTYPE(0x2F, d, s, t, 0)
#define SLLV(d, t, s) RTYPE(4, d, s, t, 0)
#define SRLV(d, t, s) RTYPE(6, d, s, t, 0)
#define DSRAV(d, t, s) RTYPE(0x17, d, s, t, 0)
#define DSLLV(d, t, s) RTYPE(0x14, d, s, t, 0)
#define DSRLV(d, t, s) RTYPE(0x16, d, s, t, 0)
#define DSLL(d, t, n) RTYPE((n) < 32 ? 0x38 : 0x3C, d, 0, t, (n) & 31)
#define DSRL(d, t, n) RTYPE((n) < 32 ? 0x3A : 0x3E, d, 0, t, (n) & 31)
#define DSRA(d, t, n) RTYPE((n) < 32 ? 0x3B : 0x3F, d, 0, t, (n) & 31)
#define MFLO(d) RTYPE(0x12, d, 0, 0, 0)
#define MULT(s, t) RTYPE(0x18, 0, s, t, 0)
#define MULTU(s, t) RTYPE(0x19, 0, s, t, 0)
#define ADDIU(t, s, i) ITYPE(9, t, s, i)
#define SLTIU(t, s, i) ITYPE(11, t, s, i)
#define ANDI(t, s, i) ITYPE(12, t, s, i)
#define ORI(t, s, i) ITYPE(13, t, s, i)
#define XORI(t, s, i) ITYPE(14, t, s, i)
#define LI16(t, i) ORI(t, ZERO, i)
#define LUI(t, i) ITYPE(15, t, 0, i)
#define LB(t, i, s) ITYPE(32, t, s, i)
#define LH(t, i, s) ITYPE(33, t, s, i)
#define LWL(t, i, s) ITYPE(34, t, s, i)
#define LW(t, i, s) ITYPE(35, t, s, i)
#define LWR(t, i, s) ITYPE(38, t, s, i)
#define SWL(t, i, s) ITYPE(42, t, s, i)
#define SW(t, i, s) ITYPE(43, t, s, i)
#define SWR(t, i, s) ITYPE(46, t, s, i)
#define LBU(t, i, s) ITYPE(36, t, s, i)
#define LHU(t, i, s) ITYPE(37, t, s, i)
#define SB(t, i, s) ITYPE(40, t, s, i)
#define SH(t, i, s) ITYPE(41, t, s, i)
/* Branches are written with an open target; jit_here() fills it in */
#define BEQ(s, t) ITYPE(4, t, s, 0)
#define BNE(s, t) ITYPE(5, t, s, 0)
#define BGEZ(s) ITYPE(1, 1, s, 0)
#define BLTZ(s) ITYPE(1, 0, s, 0)
#define BLEZ(s) ITYPE(6, 0, s, 0)
static inline void jit_aim(uint32_t *branch, const uint32_t *to) { *branch = (*branch & 0xFFFF0000) | ((to - branch - 1) & 0xFFFF); }
static inline void jit_here(uint32_t *branch) { jit_aim(branch, jit_at); }
static inline uint32_t jit_jump(const void *to) { return 2u << 26 | ((uint32_t)(uintptr_t)to >> 2 & 0x3FFFFFF); }
static inline uint32_t jit_call(const void *to) { return 3u << 26 | ((uint32_t)(uintptr_t)to >> 2 & 0x3FFFFFF); }
#define J(to) op_(jit_jump(to))
#define JAL(to) op_(jit_call(to))
#endif
