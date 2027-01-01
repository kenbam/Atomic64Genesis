# The translator's side of the core: ways into translated code, out of it, and what it calls. Included by n64z80_asm.S.
#
# Translated code keeps the interpreter's registers (rA ... rN, rZ, rRMAP, rRB). rPC, rBIAS, rLIM and rPC0 mean nothing there:
# s5 and v1 hold the operands of flags that are not worked out yet, t and ra are free. rCYC and rN are right wherever it is left.

#define rFA    s5
#define rFB    v1

    .section .sdata
    .subsection 1
    .globl z80jit_table, z80jit_on, z80jit_stop
z80jit_table:   .word 0     # Z80 address -> code
z80jit_kind:    .word 0     # see jit.h
z80jit_on:      .word 0
z80jit_stop:    .word 0     # a block was removed: leave translated code after this write
z80jit_back:    .word 0     # the instruction that was left has to be done again
z80jit_single:  .word 0     # the lab: come back after this block
z80jit_cold:    .word 0     # Z80 address -> how often it still runs in the interpreter before it is translated
z80jit_seen:    .word 0, 0, 0   # BC, DE and HL when a block is made
    .globl z80jit_kind, z80jit_back, z80jit_seen, z80jit_single, z80jit_cold
# Leaves Z80 address t0 to the interpreter if it hasn't run often yet: most code runs a few times only and isn't worth it
.macro IF_COLD
    lw    t1, %gp_rel(z80jit_cold)(gp)
    addu  t1, t1, t0
    lbu   t2, 0(t1)
    beqz  t2, 9f
     addiu t2, t2, -1
    b     z80jit_interp
     sb   t2, 0(t1)
9:
.endm

    HOT
# Go on at Z80 address t0, in translated code if there is any. F, rCYC and rN are right.
    .globl z80jit_go
z80jit_go:
    sltiu t1, t0, Z80JIT_SIZE
    lw    t2, %gp_rel(z80jit_table)(gp)
    beqz  t1, z80jit_interp
     sll  t1, t0, 2
    addu  t1, t1, t2
    lw    t1, 0(t1)
#ifdef Z80JIT_CHECK
    lw    t2, %gp_rel(z80jit_single)(gp)
    bnez  t2, z80jit_interp
     nop
#endif
    beqz  t1, jit_miss
     nop
    jr    t1
     nop

    .globl z80jit_interp
z80jit_interp:
    REMAP
#ifdef Z80JIT_CHECK
    lw    t2, %gp_rel(z80jit_single)(gp)
    beqz  t2, 1f
     nop
    bltz  rCYC, stop
     lw   t0, %gp_rel(n64z80_cbase)(gp)     # an event: with its service, like a step of the interpreter
    b     slow_exit
     sw   t0, %gp_rel(n64z80_until)(gp)
1:
#endif
    DISPATCH

    COLD
.macro JIT_C fn                 # call C with the registers it may change kept
    sw    rBC, %gp_rel(z80jit_seen)(gp)
    sw    rDE, %gp_rel(z80jit_seen+4)(gp)
    sw    rHL, %gp_rel(z80jit_seen+8)(gp)
    sw    rRB, FR(F_WR+36)
    jal   \fn
     sw   t0, FR(F_WR+32)
    lw    rZ, FR(F_Z)
    lw    rRB, FR(F_WR+36)
    lw    t0, FR(F_WR+32)
    lw    rRMAP, N64Z80_OFF_RMAP(rZ)
.endm

jit_miss:
    IF_COLD
    move  a0, t0
    JIT_C z80jit_make
    beqz  v0, z80jit_interp
     nop
    jr    v0
     nop

# From a block that jumps to t0, which had no code yet (jal): makes it and ties the two together.
    .globl z80jit_tie
z80jit_tie:
#ifdef Z80JIT_CHECK
    lw    t2, %gp_rel(z80jit_single)(gp)
    bnez  t2, z80jit_interp
     nop
#endif
    IF_COLD
    addiu a1, ra, -8
    move  a0, t0
    JIT_C z80jit_make_tied
    beqz  v0, z80jit_interp
     nop
    jr    v0
     nop

# The Z80 waits in a block that changes nothing after its first turn: t1 cycles a turn, t2 instructions a turn, t3 what the block
# needs to begin, t4 the block. Goes on after as many whole turns as it would begin.
    .globl z80jit_wait
z80jit_wait:
    addu  t5, rCYC, t3
    bgez  t5, 1f
     subu t5, t1, t5
    addiu t5, t5, -1
    divu  zero, t5, t1
    mflo  t5
    nop
    nop
    multu t5, t1
    mflo  t6
    addu  rCYC, rCYC, t6
    nop
    multu t5, t2
    mflo  t6
    addu  rN, rN, t6
1:  jr    t4
     nop

    HOT
# Read Z80 address t0 -> t0. Three cycles more from 8000 up. A place without memory is asked for in C, which may take time: then the
# instruction is given back to the interpreter from its start.
    .globl z80jit_read
z80jit_read:
    srl   t1, t0, 15
    addu  rCYC, rCYC, t1
    sll   t1, t1, 1
    addu  rCYC, rCYC, t1
    srl   t1, t0, 8
    sll   t1, t1, 2
    addu  t1, t1, rRMAP
    lw    t1, 0(t1)
    addu  t1, t1, t0
    srl   t2, t1, 24
    xori  t2, t2, 0xFE
    beqz  t2, 1f
     nop
    jr    ra
     lbu  t0, 0(t1)
    .globl z80jit_read_c
z80jit_read_c:
1:  sw    ra, FR(F_WR+0)
    sw    rFB, FR(F_WR+4)
    sw    t4, FR(F_WR+12)
    lw    t9, %gp_rel(n64z80_cbase)(gp)
    addu  t9, t9, rCYC
    sw    t9, N64Z80_OFF_CYC(rZ)
    sw    t9, FR(F_WR+8)
    move  a1, t0
    lw    t9, N64Z80_OFF_READ_BYTE(rZ)
    lw    a0, N64Z80_OFF_USERDATA(rZ)
    sw    rRB, FR(F_WR+36)
    jalr  t9
     sw   t0, FR(F_WR+32)
    lw    rZ, FR(F_Z)
    lw    rRB, FR(F_WR+36)
    lw    t2, FR(F_WR+8)
    lw    t1, N64Z80_OFF_CYC(rZ)
    lw    rRMAP, N64Z80_OFF_RMAP(rZ)
    lw    rFB, FR(F_WR+4)
    lw    t4, FR(F_WR+12)
    lw    ra, FR(F_WR+0)
    bne   t1, t2, 2f
     subu t1, t1, t2
    jr    ra
     andi t0, v0, 0xFF
2:  addu  rCYC, rCYC, t1            # it waited: take the read back
    lw    t0, FR(F_WR+32)
    srl   t1, t0, 15
    subu  rCYC, rCYC, t1
    sll   t1, t1, 1
    b     jit_leave
     subu rCYC, rCYC, t1

#ifdef FASTTRAP
#define MDZ 0x2748                      /* offsetof(md_t, z), which rZ points to */
#define MDZ_RMAP (0x2E00 - MDZ)
#define MDZ_RHELD (0x4B60 - MDZ)
#define MDZ_BANK (0x58E0 - MDZ)
#endif
# Write t1 to Z80 address t0.
    .globl z80jit_write
z80jit_write:
    lw    t9, %gp_rel(n64z80_wmap)(gp)
    srl   a1, t0, 8
    sll   a1, a1, 2
    addu  a1, a1, t9
    lw    a1, 0(a1)
    beqz  a1, 1f
     addu a1, a1, t0
    jr    ra
     sb   t1, 0(a1)
1:  sltiu a1, t0, 2 * Z80JIT_SIZE       # memory with code nearby?
    beqz  a1, z80jit_write_out
     srl  a1, t0, 8
    sll   a1, a1, 2
    addu  a1, a1, rRMAP
    lw    a1, 0(a1)
    addu  a1, a1, t0
    lbu   t3, 0(a1)
    lw    t9, %gp_rel(z80jit_kind)(gp)
    andi  t2, t0, Z80JIT_SIZE - 1
    beq   t3, t1, 2f                    # nothing changes
     addu t9, t9, t2
    lbu   t9, 0(t9)
    sltiu t9, t9, 2
    beqz  t9, z80jit_write_c
     nop
    sb    t1, 0(a1)
2:  jr    ra
     nop
#ifndef FASTTRAP
    .globl z80jit_write_out
z80jit_write_out:
#endif
z80jit_write_c:
    sw    ra, FR(F_WR+0)
    sw    rFB, FR(F_WR+4)
    lw    t9, %gp_rel(n64z80_cbase)(gp)
    addu  t9, t9, rCYC
    sw    t9, N64Z80_OFF_CYC(rZ)
    lw    t9, N64Z80_OFF_WRITE_BYTE(rZ)
    move  a1, t0
    move  a2, t1
    lw    a0, N64Z80_OFF_USERDATA(rZ)
    jalr  t9
     sw   rRB, FR(F_WR+36)
    lw    rZ, FR(F_Z)
    lw    rRB, FR(F_WR+36)
    ld    t0, N64Z80_OFF_EVENTS(rZ)
    ld    t1, N64Z80_OFF_EV_MASK(rZ)
    lw    rRMAP, N64Z80_OFF_RMAP(rZ)
    lw    rFB, FR(F_WR+4)
    and   t0, t0, t1
    lw    t1, %gp_rel(z80jit_stop)(gp)
    lw    ra, FR(F_WR+0)
    or    t0, t0, t1
    bnez  t0, 3f
     nop
    jr    ra
     nop
3:  sw    zero, %gp_rel(z80jit_stop)(gp)
    lw    t0, %gp_rel(n64z80_cbase)(gp)     # an event: the run is looked at after this instruction. Harmless if there is none
    addu  t0, t0, rCYC
    sw    t0, %gp_rel(n64z80_cbase)(gp)
    b     jit_leave
     move rCYC, zero
#ifdef FASTTRAP
# One bit of the cartridge's bank, as in z_write(). Games send nine in a row, some of them for every line of the picture
    .section .text.z80jit_write_out, "ax"
    .globl z80jit_write_out
z80jit_write_out:                       # an address without memory
    srl   t9, t0, 8
    xori  t9, t9, 0x60
    beqz  t9, 2f
     lw   t2, MDZ_BANK(rZ)
    j     z80jit_write_c
     nop
2:  sll   t1, t1, 23
    lui   t9, 0x80
    and   t1, t1, t9
    srl   t2, t2, 1
    or    t2, t2, t1
    lui   t9, 0xFF
    ori   t9, t9, 0x8000
    and   t2, t2, t9
    lw    t1, MDZ_BANK+4(rZ)            # mapped
    lbu   t9, MDZ_BANK+12(rZ)           # held
    sw    t2, MDZ_BANK(rZ)
    xor   t1, t1, t2
    or    t1, t1, t9
    bnez  t1, 1f
     addiu rRMAP, rZ, MDZ_RHELD
    addiu rRMAP, rZ, MDZ_RMAP
1:  jr    ra
     sw   rRMAP, N64Z80_OFF_RMAP(rZ)
#endif
    COLD
# Leave a block in the middle: ra says where. The rest of the state comes from its note.
jit_leave:
    sw    rRB, FR(F_WR+36)
    sw    rFB, FR(F_WR+4)
    move  a0, ra
    jal   z80jit_site
     nop
    lw    rZ, FR(F_Z)
    lw    rRB, FR(F_WR+36)
    lw    rFB, FR(F_WR+4)
    lw    rRMAP, N64Z80_OFF_RMAP(rZ)
    lh    t1, 8(v0)                 # cycles
    lbu   t2, 12(v0)                # instructions
    lh    t3, 10(v0)                # the operand if it is a number
    lbu   t5, 14(v0)
    addu  rCYC, rCYC, t1
    bltz  t3, 1f
     addu rN, rN, t2
    move  rFB, t3
1:  lbu   t1, 13(v0)                # how to get the flags
    lw    t0, 4(v0)
    lbu   t4, 15(v0)                # 1: before the instruction, 0: after it
    sw    t4, %gp_rel(z80jit_back)(gp)
    beqz  t1, 2f
     sw   t0, FR(F_WR+32)
    sll   t1, t1, 2
    la    t2, z80jit_flags
    addu  t2, t2, t1
    lw    t2, 0(t2)
    jalr  t2
     nop
2:  lw    t4, %gp_rel(z80jit_back)(gp)
    beqz  t4, z80jit_interp
     lw   t0, FR(F_WR+32)
    REMAP                           # it had begun already, so it runs whatever the time is
#ifdef Z80JIT_CHECK
    lw    t2, %gp_rel(z80jit_single)(gp)
    bnez  t2, stop
     nop
#endif
    b     dispatch_nocyc
     nop

    HOT
# Push t4. If that isn't a plain store to one page of memory, the interpreter does the whole instruction.
    .globl z80jit_push
z80jit_push:
    addiu t1, rSP, -2
    andi  t1, t1, 0xFFFF
    lw    t9, %gp_rel(n64z80_wmap)(gp)
    srl   t0, t1, 8
    sll   t0, t0, 2
    addu  t0, t0, t9
    lw    t0, 0(t0)
    andi  t2, t1, 0xFF
    xori  t2, t2, 0xFF
    beqz  t2, 1f
     addu t9, t0, t1
    beqz  t0, 1f
     srl  t2, t4, 8
    move  rSP, t1
    sb    t4, 0(t9)
    jr    ra
     sb   t2, 1(t9)
1:  j     push_near
     nop

    .section .text.z80jit_push_near, "ax"
push_near:
    srl   t0, t1, 14                    # a page with code: Streets of Rage 3 has its stack there
    bnez  t0, 1f
     andi t0, t1, Z80JIT_SIZE - 1
    sltiu t2, t0, Z80JIT_SIZE - 1
    beqz  t2, 1f
     lw   t9, %gp_rel(z80jit_kind)(gp)
    addu  t9, t9, t0
    lbu   t2, 0(t9)
    lbu   t9, 1(t9)
    or    t2, t2, t9
    sltiu t2, t2, 2
    beqz  t2, 1f
     srl  t0, t1, 8
    sll   t0, t0, 2
    addu  t0, t0, rRMAP
    lw    t9, 0(t0)
    addu  t9, t9, t1
    move  rSP, t1
    srl   t2, t4, 8
    sb    t4, 0(t9)
    jr    ra
     sb   t2, 1(t9)
1:  j     jit_leave
     nop

    HOT
# Work out F from the open operands. The order is that of the kinds in z80jit.c.
    .globl z80jit_flags
    .section .rodata
    .balign 4
z80jit_flags:
    .word 0, m_add, m_sub, m_cp, m_and, m_or, m_inc, m_dec, m_bit, m_rot, m_acc, m_addhl
    HOT
m_add:
    ADDB  rFA, rFB, zero
    jr    ra
     nop
m_sub:
    xori  t0, rFB, 0xFF
    li    t1, 1
    ADDB  rFA, t0, t1
    xori  rF, rF, 0x11
    jr    ra
     ori  rF, rF, 0x02
m_cp:
    subu  t2, rFA, rFB
    andi  t3, t2, 0xFF
    addu  t3, t3, gp
    lbu   t1, %gp_rel(n64z80_sz53p)(t3)
    sltu  t4, rFA, rFB
    xor   t5, rFA, rFB
    xor   t6, t5, t2
    andi  t6, t6, 0x10
    xor   t7, rFA, t2
    and   t5, t5, t7
    andi  t5, t5, 0x80
    srl   t5, t5, 5
    andi  t1, t1, 0xC0
    or    t1, t1, t4
    or    t1, t1, t6
    or    t1, t1, t5
    andi  t9, rFB, 0x28
    or    t1, t1, t9
    jr    ra
     ori  rF, t1, 0x02
m_and:
    addu  t1, rFA, gp
    lbu   rF, %gp_rel(n64z80_sz53p)(t1)
    jr    ra
     ori  rF, rF, 0x10
m_or:
    addu  t1, rFA, gp
    jr    ra
     lbu  rF, %gp_rel(n64z80_sz53p)(t1)
m_inc:
    b     inc_core
     move t0, rFA
m_dec:
    b     dec_core
     move t0, rFA
m_bit:                              # t5 = the mask
    and   t2, rFA, t5
    move  t3, rFB
    BITFLAGS
    jr    ra
     nop
m_rot:
    addu  t1, rFA, gp
    lbu   rF, %gp_rel(n64z80_sz53p)(t1)
    jr    ra
     or   rF, rF, rFB
m_acc:
    andi  rF, rF, 0xC4
    or    rF, rF, rFB
    andi  t1, rFA, 0x28
    jr    ra
     or   rF, rF, t1
m_addhl:
    addu  t0, rFA, rFB
    xor   t1, t0, rFA
    xor   t1, t1, rFB
    andi  rF, rF, 0xC4
    srl   t2, t1, 8
    andi  t2, t2, 0x10
    srl   t3, t0, 8
    andi  t3, t3, 0x28
    srl   t4, t0, 16
    or    rF, rF, t2
    or    rF, rF, t3
    jr    ra
     or   rF, rF, t4

# A = A + rFB + t1, or A - rFB - t1, with all flags
    .globl z80jit_adc, z80jit_sbc, z80jit_exx, z80jit_exaf
z80jit_adc:
    ADDB  rA, rFB, t1
    jr    ra
     andi rA, t2, 0xFF
z80jit_sbc:
    xori  t1, t1, 1
    xori  t0, rFB, 0xFF
    ADDB  rA, t0, t1
    xori  rF, rF, 0x11
    ori   rF, rF, 0x02
    jr    ra
     andi rA, t2, 0xFF
z80jit_exaf:
    lbu   t0, N64Z80_OFF_A_(rZ)
    lbu   t1, N64Z80_OFF_F_(rZ)
    sb    rA, N64Z80_OFF_A_(rZ)
    sb    rF, N64Z80_OFF_F_(rZ)
    move  rA, t0
    jr    ra
     move rF, t1
z80jit_exx:                         # B' C' D' E' H' L' lie in this order, from an even address on
    lhu   t0, N64Z80_OFF_B_(rZ)
    lhu   t1, N64Z80_OFF_D_(rZ)
    lhu   t2, N64Z80_OFF_H_(rZ)
    sh    rBC, N64Z80_OFF_B_(rZ)
    sh    rDE, N64Z80_OFF_D_(rZ)
    sh    rHL, N64Z80_OFF_H_(rZ)
    move  rBC, t0
    move  rDE, t1
    jr    ra
     move rHL, t2

#ifdef Z80JIT_CHECK
# void z80jit_run_one(z80 *z, const uint32_t *block)
    COLD
    .globl z80jit_run_one
z80jit_run_one:
    sw    a1, %gp_rel(z80jit_single)(gp)
    lw    a1, N64Z80_OFF_CYC(a0)
    addiu a1, a1, 20000
    move  a2, zero
    PROLOGUE
    lw    t0, %gp_rel(z80jit_single)(gp)
    jr    t0
     nop
#endif
