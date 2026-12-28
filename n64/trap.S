# Reads and writes of the two processors where no memory is mapped: FFxxxxxx for the 68000, FE00xxxx for the Z80.
# Saves all registers, lets trap() do the access, and goes on where it says.
#include <regdef.h>
    .set noreorder
    .set noat
    .text
#ifdef PAD
    .skip PAD, 0                  # only to try other places in the instruction cache
#endif
    .globl trap_vector
trap_vector:                    # copied to 80000000
    lui   k0, %hi(trap_entry)
    addiu k0, k0, %lo(trap_entry)
    jr    k0
     nop
    .globl trap_entry
trap_entry:
#ifdef FASTTRAP
#include "fast.S"
trap_slow:
    ld    t0, %gp_rel(trap_t0)(gp)
    ld    t1, %gp_rel(trap_t1)(gp)
    ld    t2, %gp_rel(trap_t2)(gp)
    ld    t3, %gp_rel(trap_t3)(gp)
#endif
    .macro CALL function
    addiu sp, sp, -304
    .irp r, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,30,31
    sd    $\r, 32+8*\r(sp)
    .endr
#ifdef TICKS
    mfc0  t0, $9
    sd    t0, 32+8*29(sp)
#endif
    mflo  t0
    mfhi  t1
    sd    t0, 32(sp)
    sd    t1, 32+8*26(sp)
    mfc0  a1, $8                # address
    mfc0  a2, $14               # where
    mfc0  a3, $13               # cause
    # trap() may run the Z80, whose reads trap too: leave the exception state meanwhile
    mfc0  t0, $12
    sd    t0, 32+8*27(sp)
    li    t1, ~3                # neither EXL nor IE
    and   t0, t0, t1
    mtc0  t0, $12
    nop
    nop
    nop
    jal   \function
     addiu a0, sp, 32
    ld    t0, 32+8*27(sp)
    mtc0  t0, $12               # EXL again
    nop
    nop
    nop
    mtc0  v0, $14
    ld    t0, 32(sp)
    ld    t1, 32+8*26(sp)
    mtlo  t0
    mthi  t1
    .irp r, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,30,31
    ld    $\r, 32+8*\r(sp)
    .endr
    addiu sp, sp, 304
    eret
     nop
    .endm
    CALL trap

# 80000180: a store to the cartridge, or an access to the half of a pair that has no page. All else belongs to the library.
    .section .text.trap_general, "ax"
    .globl trap_general
trap_general:                   # copied there
    lui   k0, %hi(trap_other)
    addiu k0, k0, %lo(trap_other)
    jr    k0
     mfc0 k1, $13
trap_other:
    andi  k1, k1, 0x7C
    addiu k1, k1, -4
    sltiu k1, k1, 12            # TLB: 1 a store to a read-only page, 2 and 3 no valid page
    beqz  k1, 1f
     mfc0 k1, $8
    srl   k1, k1, 24
    sltiu k1, k1, 0xFE          # the space of the two processors
    bnez  k1, 1f
     nop
    CALL  trap_rom
1:  lui   k0, %hi(inthandler)
    addiu k0, k0, %lo(inthandler)
    jr    k0
     nop

#ifdef FASTTRAP
    .section .sdata
    .balign 8192
    .space 0x1240           # a free place in the data cache, see place.sh
trap_t0:        .dword 0
trap_t1:        .dword 0
trap_t2:        .dword 0
trap_t3:        .dword 0
    .globl trap_queued
trap_queued:    .word 0         # bytes in the queue
    .space 0x2000 - 0x1240
    .section .bss
    .balign 8192
    .space 0x510
    .globl trap_queue
trap_queue:     .space 32*16    # address, value, cycles left, 1 for a long
#endif
