# The frequent accesses, without a call: the Z80 reads the sound chip's status, the 68000 writes to the picture chip and asks a controller.
# A write goes to a queue with its time; trap() and the end of a run empty it. Not queued: what may start a DMA or
# change the interrupts (registers 0 and 1, and command words with bit 7).
    sd    t0, %gp_rel(trap_t0)(gp)
    sd    t1, %gp_rel(trap_t1)(gp)
    sd    t2, %gp_rel(trap_t2)(gp)
    sd    t3, %gp_rel(trap_t3)(gp)
    mfc0  t0, $13
    mfc0  k0, $8
    bltz  t0, trap_slow         # in a delay slot
     mfc0 k1, $14
    srl   t1, k0, 16
    li    t2, 0xFE00
    lw    t3, 0(k1)
    beq   t1, t2, fast_status
     srl  t3, t3, 16
    li    t2, 0xFFC0
    bne   t1, t2, fast_pad
     andi t1, k0, 0xFFF8
    bnez  t1, to_hv
     andi t3, t3, 0xFC1F
    lw    t0, %gp_rel(trap_queued)(gp)
    li    t2, 0xA40E            # sh t6
    beq   t3, t2, fast_word
     sltiu t1, t0, 32*16
    li    t2, 0xA80E            # swl t6, and swr after it
    bne   t3, t2, trap_slow
     nop
    beqz  t1, trap_slow
     andi t1, k0, 4
    beqz  t1, 2f                # data
     srl  t1, t6, 30
    xori  t1, t1, 2
    bnez  t1, 1f                # a command: bit 7 of its second half
     andi t1, t6, 0x80
    srl   t1, t6, 24            # two registers, neither 0 nor 1
    andi  t1, t1, 0x1E
    beqz  t1, trap_slow
     srl  t1, t6, 14
    andi  t1, t1, 3
    xori  t1, t1, 2
    bnez  t1, trap_slow
     srl  t1, t6, 8
    andi  t1, t1, 0x1E
    beqz  t1, trap_slow
     nop
    b     2f
     nop
1:  bnez  t1, trap_slow
     nop
2:  lw    t2, 4(k1)             # swr, or a jump with swr in its delay slot
    srl   t3, t2, 26
    li    t1, 0x2E
    beq   t3, t1, 3f
     addiu k1, k1, 8
    li    t1, 2
    bne   t3, t1, trap_slow
     sll  k1, t2, 6
    srl   k1, k1, 4
    lui   t1, 0x8000
    or    k1, k1, t1
3:  b     fast_queue
     li   t3, 1
fast_word:
    beqz  t1, trap_slow
     andi t1, k0, 4
    beqz  t1, 2f
     andi t1, t6, 0x80
    srl   t2, t6, 14
    andi  t2, t2, 3
    xori  t2, t2, 2
    bnez  t2, 1f
     andi t2, t6, 0x1E00
    sltiu t1, t2, 1             # register 0 or 1
1:  bnez  t1, trap_slow
     nop
2:  addiu k1, k1, 4
    li    t3, 0
fast_queue:
    lui   t2, %hi(trap_queue)
    addiu t2, t2, %lo(trap_queue)
    addu  t2, t2, t0
    sw    k0, 0(t2)
    sw    t6, 4(t2)
    sw    a1, 8(t2)
    sw    t3, 12(t2)
    addiu t0, t0, 16
    mtc0  k1, $14
    sw    t0, %gp_rel(trap_queued)(gp)
    ld    t0, %gp_rel(trap_t0)(gp)
fast_out:
    ld    t1, %gp_rel(trap_t1)(gp)
    ld    t2, %gp_rel(trap_t2)(gp)
    ld    t3, %gp_rel(trap_t3)(gp)
    eret
     nop
fast_status:
    andi  t1, k0, 0xE000
    li    t2, 0x4000
    bne   t1, t2, trap_slow
     lw   t0, %gp_rel(n64z80_cbase)(gp)
    lui   k0, %hi(md)
    addiu k0, k0, %lo(md)
    addu  t0, t0, s6
    sll   t1, t0, 4
    subu  t1, t1, t0
    lw    t0, 0(k0)             # z_from
    addu  t0, t0, t1            # now
    lw    t2, 12(k0)            # fm_quiet
    subu  t2, t2, t0
    bltz  t2, trap_slow
     lw   t2, 4(k0)             # fm_busy
    subu  t2, t0, t2
    srl   t2, t2, 31            # busy after now
    sll   t2, t2, 7
    lw    t1, 8(k0)             # fm_status
    or    t1, t1, t2
    andi  t3, t3, 0xFC1F
    li    t2, 0x9008            # lbu t0
    addiu k1, k1, 4
    beq   t3, t2, 1f
     li   t2, 0x9010            # lbu s0
    bne   t3, t2, trap_slow
     nop
    move  s0, t1
    mtc0  k1, $14
    b     fast_out
     ld   t0, %gp_rel(trap_t0)(gp)
1:  mtc0  k1, $14
    b     fast_out
     move t0, t1

to_hv:
    j     fast_hv
     nop

# A byte to or from the data of the first two controllers. The same as pad() in md.c
#define MD_IO 0x590C            /* offsetof(md_t, io); the pad's buttons are behind it */
fast_pad:
    srl   t1, k0, 5
    li    t2, 0xFFA10000 >> 5 & 0x7FFFFFF
    bne   t1, t2, trap_slow
     andi t1, k0, 0x1E
    addiu t2, t1, -2
    sltiu t2, t2, 3             # 2 or 4
    beqz  t2, trap_slow
     lui  t0, %hi(md + MD_IO)
    srl   t1, t1, 1
    addiu t0, t0, %lo(md + MD_IO)
    addu  t0, t0, t1
    andi  t1, t3, 0xFC1F
    li    t2, 0xA00E            # sb t6
    bne   t1, t2, 1f
     andi t1, t3, 0xEC00
    b     5f
     sb   t6, 0(t0)
1:  li    t2, 0x8000            # lb, lbu
    bne   t1, t2, trap_slow
     andi k0, k0, 4
    lbu   t2, 0(t0)             # data
    lbu   t1, 3(t0)             # direction
    bnezl k0, 1f
     li   k0, 0                 # nothing pressed on the second
    lbu   k0, 16-1(t0)
1:  andi  t0, t1, 0x40
    beqz  t0, 2f
     nor  k0, k0, zero
    andi  t0, t2, 0x40
    bnez  t0, 2f
     andi t0, k0, 3
    srl   k0, k0, 2
    andi  k0, k0, 0x30
    b     3f
     or   k0, k0, t0
2:  andi  k0, k0, 0x3F
    ori   k0, k0, 0x40
3:  nor   t0, t1, zero
    andi  t0, t0, 0x7F
    and   k0, k0, t0
    ori   t1, t1, 0x80
    and   t1, t1, t2
    or    t1, t1, k0
    andi  t0, t3, 0x1000        # lbu
    bnez  t0, 4f
     andi t3, t3, 0x1F
    sll   t1, t1, 24
    sra   t1, t1, 24
fast_give:                      # t1 to the register t3
4:  sll   t3, t3, 3
    lui   t0, %hi(fast_to)
    addu  t0, t0, t3
    addiu t0, t0, %lo(fast_to)
    jr    t0
     nop
fast_to:
    .irp  r, 0,1,2,3,4,5,6,7
    b     5f
     move $\r, t1
    .endr
    b     5f
     sd   t1, %gp_rel(trap_t0)(gp)
    b     5f
     sd   t1, %gp_rel(trap_t1)(gp)
    b     5f
     sd   t1, %gp_rel(trap_t2)(gp)
    b     5f
     sd   t1, %gp_rel(trap_t3)(gp)
    .irp  r, 12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,26,28,29,30,31
    b     5f
     move $\r, t1
    .endr
5:  addiu k1, k1, 4
    mtc0  k1, $14
    b     fast_out
     ld   t0, %gp_rel(trap_t0)(gp)
