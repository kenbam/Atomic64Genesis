# The ways between m64k and translated code. Included by m64k_asm.S.
#
# Translated code keeps m64k's registers for the context, the cycles left, the flags and the masks. Everything else is free there.
# A register of the 68000 is always written to the context at once, so a block can be left after any instruction.

    .section .sdata
    .globl jit68_on, jit68_single
jit68_on:       .word 0
jit68_single:   .word 0         # the lab: stop after this block
    .text

.macro JIT68_FIND miss          # t5: address as m64k has it. The code in t2, or on to `miss` with the counter's index in t1
    sll   t1, m_pc, 2
    lui   t2, %hi(jit68_places)
    andi  t1, t1, 0x7FF8
    addu  t2, t2, t1
    lw    t3, %lo(jit68_places)(t2)
    bne   t3, m_pc, \miss
     lw   t2, %lo(jit68_places)+4(t2)
.endm
.macro JIT68_BACK               # what C and translated code may have changed
    li    rmw_cyctable, 0
    move  dptr, ctx
.endm

#ifdef COUNT68
.macro JIT68_COUNT table        # the lab: how often m64k goes on at m_pc, for this reason
    sll   t0, m_pc, 2
    andi  t0, t0, 0x7FF8
    la    t1, \table
    addu  t0, t0, t1
    lw    t1, 0(t0)
    addiu t1, t1, 1
    sw    t1, 0(t0)
    sw    m_pc, 4(t0)
.endm
#else
.macro JIT68_COUNT table
.endm
#endif

    .set push
    .set noreorder
# m64k jumped to m_pc. Goes on in translated code if there is any, and counts otherwise.
    .globl jit68_look
ALIGN(jit68_look):
    lw    t0, %gp_rel(jit68_on)(gp)
    beqz  t0, main_loop
     lw   t0, %gp_rel(pc_diff)(gp)
    srl   t2, m_pc, 16
    andi  t2, t2, 0xFF
    addiu t3, t2, -0xFF
    beqz  t3, 3f                # in the work RAM
     lui  t1, 0x0100            # the address has nothing in its top byte
    bne   t0, t1, main_loop
     srl  t2, t2, 6
    bnez  t2, main_loop         # in the cartridge
     nop
3:  JIT68_FIND 1f
    jr    t2
     nop
1:  JIT68_COUNT jit68_count_cold
    sll   t1, m_pc, 2
    andi  t1, t1, 0x7FF8
    srl   t1, t1, 3
    lui   t2, %hi(jit68_cold)
    addu  t2, t2, t1
    lbu   t3, %lo(jit68_cold)(t2)
    beqz  t3, 2f
     addiu t3, t3, -1
    j     main_loop
     sb   t3, %lo(jit68_cold)(t2)
2:  sw    m_cycles, 112(sp)
    sw    m_pc, 116(sp)
    jal   jit68_make
     move a0, m_pc
    jal   jit68_state
     lw   m_pc, 116(sp)
    jr    t2                    # the block, or jit68_core
     lw   m_cycles, 112(sp)
jit68_state:                    # m64k's registers after a call of C. Keeps v0 in t2
    move  t2, v0
    la    ctx, m64k
    li    mmap_mask, M64K_CONFIG_MEMORY_BASE
    la    lax_base, LAX_BASE_ADDR
    li    zx64_mask, -1
    jr    ra
     dsrl32 zx64_mask, zx64_mask, 0

# From a block: m64k goes on at m_pc
    .globl jit68_core
jit68_core:
    JIT68_COUNT jit68_count_core
    JIT68_BACK
#ifdef JIT68_CHECK
    lw    t0, %gp_rel(jit68_single)(gp)
    bnez  t0, main_loop_exit
     nop
#endif
    j     main_loop
     nop

# From a block without the time for all of it, by jal with a counter behind it
    .globl jit68_late
jit68_late:
    lw    t0, 0(ra)
    slti  t1, t0, 30
    addiu t0, t0, 1
    bnez  t1, jit68_core
     sw   t0, 0(ra)
    sw    m_cycles, 112(sp)
    sw    m_pc, 116(sp)
    move  a0, ra
    jal   jit68_careful
     move a1, m_pc
    jal   jit68_state
     lw   m_pc, 116(sp)
    jr    t2
     lw   m_cycles, 112(sp)

# From the start of a block in the work RAM: the program there isn't the one it was made from. t5 has its address
    .globl jit68_stale
jit68_stale:
    sw    m_cycles, 112(sp)
    sw    m_pc, 116(sp)
    jal   jit68_changed
     move a0, m_pc
    jal   jit68_state
     lw   m_pc, 116(sp)
    j     jit68_core
     lw   m_cycles, 112(sp)

# From a block: a jump to eaptr32, which was read from memory or a register
    .globl jit68_go
jit68_go:
    or    m_pc, eaptr32, mmap_mask
    subu  t0, eaptr32, m_pc
    sw    t0, %gp_rel(pc_diff)(gp)
#ifdef JIT68_CHECK
    lw    t1, %gp_rel(jit68_single)(gp)
    bnez  t1, main_loop_exit
     nop
#endif
    lui   t1, 0x0100
    bne   t0, t1, 3f
     nop
2:  JIT68_FIND 1f
    lui   t0, %hi(jit68_core)   # nothing to gain there: see jit68_make
    addiu t0, t0, %lo(jit68_core)
    beq   t2, t0, 1f
     nop
    jr    t2
     nop
3:  beqz  t0, 2b                # FFxxxxxx: a block in the RAM looks at the top byte itself, no other has this address
     nop
1:
jit68_jump:
    JIT68_BACK
    j     jmp_exec
     nop

# From a block, by jal with eaptr32 in the delay slot: a jump to a known place. Becomes a direct jump when there is a block.
    .globl jit68_tie
jit68_tie:
    or    m_pc, eaptr32, mmap_mask
#ifdef JIT68_CHECK
    lw    t1, %gp_rel(jit68_single)(gp)
    bnez  t1, main_loop_exit
     nop
#endif
    JIT68_FIND jit68_jump
    lui   t0, %hi(jit68_core)
    addiu t0, t0, %lo(jit68_core)
    beq   t2, t0, jit68_jump
     nop
jit68_bind:
    sw    m_cycles, 112(sp)
    sw    t2, 116(sp)
    addiu a0, ra, -8
    jal   jit68_link
     move a1, t2
    jal   jit68_state
     nop
    lw    t2, 116(sp)
    jr    t2
     lw   m_cycles, 112(sp)

# The same for the instruction after the block, which isn't a jump for m64k
    .globl jit68_next
jit68_next:
    or    m_pc, eaptr32, mmap_mask
#ifdef JIT68_CHECK
    lw    t1, %gp_rel(jit68_single)(gp)
    bnez  t1, main_loop_exit
     nop
#endif
    JIT68_FIND 1f
    lui   t0, %hi(jit68_core)   # not to be tied: it wants the address in m_pc, which only this way sets
    addiu t0, t0, %lo(jit68_core)
    bne   t2, t0, jit68_bind
     nop
1:  JIT68_BACK
    j     jit68_look
     nop

# After a multiplication: a cycle pair for each bit set in t0
    .globl jit68_mul
jit68_mul:
    sll   t1, t0, 1
    andi  t0, t0, 0xAAAA
    subu  t0, t1, t0
    srl   t1, t0, 2
    andi  t1, t1, 0x6666
    andi  t0, t0, 0x6666
    addu  t0, t0, t1
    srl   t1, t0, 4
    addu  t0, t0, t1
    andi  t0, t0, 0x1E1E
    srl   t1, t0, 8
    addu  t0, t0, t1
    andi  t0, t0, 0xFF
    jr    ra
     subu m_cycles, m_cycles, t0

# From a block: the end of an interrupt, op_rte of m64k in one piece. Not when the stack changes or another interrupt waits, m64k does those.
# Its cycles are taken off already
    .section .text.jit68_rte, "ax"
    .globl jit68_rte
jit68_rte:
    lw    t3, M64K_OFF_AREGS+7*4(ctx)
    lw    t2, M64K_OFF_SR(ctx)
    or    t1, t3, mmap_mask
    lhu   t0, 0(t1)
    lbu   t6, M64K_OFF_IPL(ctx)
    and   t7, t0, t2
    andi  t7, t7, SR_SUPERV
    beqz  t7, 1f
     lbu  t9, M64K_OFF_NMI_PENDING(ctx)
    srl   t7, t0, 8
    andi  t7, t7, 7
    slt   t7, t7, t6
    or    t7, t7, t9
    bnez  t7, 1f
     lwl  eaptr32, 2(t1)
    lwr   eaptr32, 5(t1)
    addiu t3, t3, 6
    sw    t3, M64K_OFF_AREGS+7*4(ctx)
    andi  t0, t0, SR_MASK
    sw    t0, M64K_OFF_SR(ctx)
    srl   flag_x, t0, 4
    andi  flag_x, flag_x, 1
    sll   t1, t0, 28
    dsll  flag_nv, t0, 62
    xor   flag_nv, flag_nv, t1
    andi  t1, t0, 4
    xori  t1, t1, 4
    dsll  flag_zc, t0, 32
    j     jit68_go
     or   flag_zc, flag_zc, t1
1:  JIT68_BACK
    addiu m_cycles, m_cycles, 20
    j     op_rte
     li   opcode, 0x4E73
    .text
    .set pop
    .globl main_loop_exit, pc_diff
