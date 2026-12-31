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
1:  j     trap_library
     nop

# The screen's interrupt, at the start of the gap between two fields: puts the picture that waits on it, see picture.c
    .section .text.field, "ax"
trap_library:
    mfc0  k1, $13
    andi  k1, k1, 0x7C
    beqz  k1, field
     lui  k0, 0xA440
    li    k1, 2                 # an error: from now on the screen's interrupt belongs to the library, which shows a message
    sw    k1, 0xC(k0)
to_library:
    lui   k0, %hi(inthandler)
    addiu k0, k0, %lo(inthandler)
    jr    k0
     nop
field:
    lui   k1, 0xA440
    lw    k0, 0xC(k1)
    xori  k0, k0, 0x200         # another line: the library has it
    beqz  k0, 1f
     lw   k0, 0x10(k1)
    j     to_library
     nop
1:
    sw    zero, 0x10(k1)        # seen
    andi  k0, k0, 0x3FF
    addiu k0, k0, -0x23
    sltiu k0, k0, 0x1FF - 0x23
    bnez  k0, 3f                # too late, the next picture has begun
     lui  k0, %hi(field_next)
    lw    k0, %lo(field_next)(k0)
    bnez  k0, 2f
     lui  k1, %hi(field_next)
    lui   k0, 0xA430
    lw    k0, 8(k0)
    andi  k0, k0, 0x20          # the RDP is done
    beqz  k0, 3f
     lui  k0, %hi(field_drawn)
    lw    k0, %lo(field_drawn)(k0)
    beqz  k0, 3f
     lui  k1, %hi(field_drawn)
    sw    zero, %lo(field_drawn)(k1)
    lw    k1, %lo(field_drawn+4)(k1)
    b     4f
     nop
2:  sw    zero, %lo(field_next)(k1)
    lw    k1, %lo(field_next+4)(k1)
4:  sw    k1, %gp_rel(field_kept)(gp)
    lui   k1, 0xA440
    sw    k0, 4(k1)
    lui   k1, %hi(field_on)
    sw    k0, %lo(field_on)(k1)
    lw    k1, %gp_rel(field_kept)(gp)
    lui   k0, 0xA440
    sw    k1, 0x30(k0)
3:  eret
     nop

#ifdef FASTTRAP
# The position of the beam, a half word or one of its bytes, as in md_read(). It depends on nothing in the queue.
# The second time from the same place in a run it may be a loop that waits: trap() has skip_turns() for that
#define MD_FRAME_AT 0x2724      /* offsetof(md_t, frame_at) */
    .section .text.fast_hv, "ax"
fast_hv:
    xori  t1, t1, 8
    bnez  t1, fast_hv_no
     andi t0, k0, 7
    andi  t2, t3, 0xFC00
    li    t1, 0x9400            # lhu
    beq   t2, t1, 1f
     lui  k0, %hi(goal + 4)
    li    t1, 0x9000            # lbu
    bne   t2, t1, fast_hv_no
     sltiu t1, t0, 2
    beqz  t1, fast_hv_no
     lw   t0, %lo(goal + 4)(k0)
    lw    t1, %gp_rel(hv_at)(gp)
    lw    t2, %gp_rel(hv_goal)(gp)
    sw    k1, %gp_rel(hv_at)(gp)
    bne   t1, k1, 2f
     sw   t0, %gp_rel(hv_goal)(gp)
    beq   t2, t0, fast_hv_no
     nop
2:  mfc0  t0, $8
    andi  t0, t0, 1
    b     3f
     ori  t3, t3, 0x20
1:  bnez  t0, fast_hv_no
     nop
3:  sll   t0, t0, 6
    or    t3, t3, t0            # bit 5: a byte, bit 6: the lower one
    mflo  t1
    mfhi  t2
    sd    t1, %gp_rel(trap_lo)(gp)
    sd    t2, %gp_rel(trap_hi)(gp)
    lw    t0, %lo(goal + 4)(k0)
    li    t1, 0x38E38E39        # / 9
    subu  t0, t0, a1
    multu t0, t1
    sll   t1, t0, 3
    subu  t0, t1, t0
    lui   k0, %hi(md + MD_FRAME_AT)
    lw    k0, %lo(md + MD_FRAME_AT)(k0)
    mfhi  t1
    srl   t1, t1, 1
    addu  t0, t0, t1            # now
    subu  t0, t0, k0            # since the frame began
    srl   t1, t0, 21
    bnez  t1, fast_hv_not
     nop
    li    t1, 0x4CA67991        # / 3420, right below 1 << 21
    multu t0, t1
    lui   k0, %hi(traps68)
    lw    t2, %lo(traps68)(k0)
    addiu t2, t2, 1
    sw    t2, %lo(traps68)(k0)
    mfhi  t1
    srl   t1, t1, 10            # line
    li    t2, 3420
    nop
    multu t1, t2
    addiu t1, t1, 224
    sltiu k0, t1, 262
    beqzl k0, 1f
     addiu t1, t1, -262
1:  sltiu k0, t1, 235
    beqzl k0, 1f
     addiu t1, t1, -6
1:  mflo  t2
    subu  t0, t0, t2            # in the line
    li    t2, 4682              # / 14, right below 3420
    nop
    multu t0, t2
    andi  t1, t1, 0xFF
    sll   t1, t1, 8
    ld    t2, %gp_rel(trap_hi)(gp)
    mflo  t0
    srl   t0, t0, 16
    or    t1, t1, t0
    ld    t0, %gp_rel(trap_lo)(gp)
    mthi  t2
    mtlo  t0
    andi  t0, t3, 0x40
    bnezl t0, 1f
     andi t1, t1, 0xFF
    andi  t0, t3, 0x20
    bnezl t0, 1f
     srl  t1, t1, 8
1:  j     fast_give
     andi t3, t3, 0x1F
fast_hv_not:
    ld    t1, %gp_rel(trap_lo)(gp)
    ld    t2, %gp_rel(trap_hi)(gp)
    mtlo  t1
    mthi  t2
fast_hv_no:
    j     trap_slow
     nop

    .section .sdata
    .balign 8192
    .space 0x1240           # a free place in the data cache, see place.sh
trap_t0:        .dword 0
trap_t1:        .dword 0
trap_t2:        .dword 0
trap_t3:        .dword 0
    .globl trap_queued
trap_queued:    .word 0         # bytes in the queue
field_kept:     .word 0
trap_lo:        .dword 0
trap_hi:        .dword 0
hv_at:          .word 0         # the last byte read from there: the place, and the end of the run
hv_goal:        .word 0
    .space 0x2000 - 0x1240 - 24
    .section .bss
    .balign 8192
    .space 0x510
    .globl trap_queue
trap_queue:     .space 32*16    # address, value, cycles left, 1 for a long
#endif
