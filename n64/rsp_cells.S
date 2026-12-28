# Draws cells of 8 by 8 pixels: four bits a pixel become a byte with the palette and the priority on top.
# The CPU sets the head and starts this at 0. It stops when all cells are done. A cell is 8 bytes: plane << 16 | entry of the map, target.
#include <rsp.inc>

    .set noreorder
    .set at

    .data
    .align 4
HEAD:                           # written by the CPU, see picture.c
VRAM:       .long 0
CELLS:      .long 0             # where the cells are
COUNT:      .long 0             # bytes of them
TIME:       .long 0             # clocks (62.5 MHz) it took
ROWS:       .long 0, 0, 0, 0    # for each plane how the DMA writes 8 rows
    .align 4
CONSTS:     .half 0x2000, 0x0200, 0x0F00, 0x000F, 0, 0, 0, 0

    .bss
    .align 4
QUEUE:      .ds.b 256
TILES:      .ds.b 64            # two buffers each, one is worked on while the other is moved
PIXELS:     .ds.b 128

    .text
    .globl _start
_start:
    #define head    s0
    #define left    s1
    #define at_q    s2
    #define end_q   s3
    #define buf     s4
    #define entry   s5
    #define target  s6
    #define vram    s7
    #define kto     $v31
    li    t0, %lo(CONSTS)
    lqv   kto, 0,t0
    lw    vram, %lo(VRAM)(zero)
    lw    head, %lo(CELLS)(zero)
    lw    left, %lo(COUNT)(zero)
    li    buf, 0
    mfc0  t2, COP0_DP_CLOCK
    sw    t2, %lo(TIME)(zero)
more:
    blez  left, finish
     li   t0, 256
    blt   left, t0, 1f
     move t1, left
    li    t1, 256
1:  li    at_q, %lo(QUEUE)
    addu  end_q, at_q, t1
2:  mfc0  t2, COP0_DMA_FULL
    bnez  t2, 2b
     addiu t3, t1, -1
    mtc0  at_q, COP0_DMA_SPADDR
    mtc0  head, COP0_DMA_RAMADDR
    mtc0  t3, COP0_DMA_READ
    addu  head, head, t1
    subu  left, left, t1
3:  mfc0  t2, COP0_DMA_BUSY
    bnez  t2, 3b
     nop
cell:
    lw    entry, 0(at_q)
    lw    target, 4(at_q)
    # The tile
    andi  t0, entry, 0x7FF
    sll   t0, t0, 5
    addu  t0, t0, vram
    li    a0, %lo(TILES)
    srl   t1, buf, 1
    addu  a0, a0, t1
    li    a1, %lo(PIXELS)
    addu  a1, a1, buf
4:  mfc0  t2, COP0_DMA_FULL
    bnez  t2, 4b
     li   t3, 31
    mtc0  a0, COP0_DMA_SPADDR
    mtc0  t0, COP0_DMA_RAMADDR
    mtc0  t3, COP0_DMA_READ
    # Palette and priority in both bytes of each lane
    srl   t4, entry, 9
    andi  t4, t4, 0x70
    sll   t5, t4, 8
    or    t4, t4, t5
    mtc2  t4, $v30.e0
    # Upside down: the last row first
    andi  t6, entry, 0x1000
    beqz  t6, 5f
     li   t7, 8
    addiu a1, a1, 56
    li    t7, -8
5:  andi  t8, entry, 0x800
    li    t9, 4
6:  mfc0  t2, COP0_DMA_BUSY
    bnez  t2, 6b
     nop
rows:                           # two at a time
    luv   $v01, 0,a0            # each byte << 7
    addiu a0, a0, 8
    addiu t9, t9, -1
    vmudl $v02, $v01, kto.e0    # left pixel to bits 8 to 11
    vmudl $v03, $v01, kto.e1    # right pixel to bits 0 to 3
    vand  $v02, $v02, kto.e2
    vand  $v03, $v03, kto.e3
    vor   $v02, $v02, $v30.e0
    bnez  t8, mirrored
     vor  $v02, $v02, $v03
    sdv   $v02.e0, 0,a1
    addu  a1, a1, t7
    sdv   $v02.e4, 0,a1
    bnez  t9, rows
     addu a1, a1, t7
    b     out
     nop
mirrored:                       # pairs from the back, and the two pixels of a pair changed over
    .irp e, 0, 4
    sdv   $v02.e\e, 0,a1
    lw    v0, 0(a1)
    lw    v1, 4(a1)
    srl   t0, v0, 24
    sb    t0, 7(a1)
    srl   t0, v0, 16
    sb    t0, 6(a1)
    srl   t0, v0, 8
    sb    t0, 5(a1)
    sb    v0, 4(a1)
    srl   t0, v1, 24
    sb    t0, 3(a1)
    srl   t0, v1, 16
    sb    t0, 2(a1)
    srl   t0, v1, 8
    sb    t0, 1(a1)
    sb    v1, 0(a1)
    addu  a1, a1, t7
    .endr
    bnez  t9, rows
     nop
out:
    li    a1, %lo(PIXELS)
    addu  a1, a1, buf
    srl   t0, entry, 14
    andi  t0, t0, 0xC
    lw    t1, %lo(ROWS)(t0)
7:  mfc0  t2, COP0_DMA_FULL
    bnez  t2, 7b
     xori buf, buf, 64
    mtc0  a1, COP0_DMA_SPADDR
    mtc0  target, COP0_DMA_RAMADDR
    mtc0  t1, COP0_DMA_WRITE
    addiu at_q, at_q, 8
    bne   at_q, end_q, cell
     nop
    b     more
     nop
finish:
    mfc0  t2, COP0_DMA_BUSY
    bnez  t2, finish
     nop
    mfc0  t2, COP0_DP_CLOCK
    lw    t0, %lo(TIME)(zero)
    subu  t2, t2, t0
    sw    t2, %lo(TIME)(zero)
    break
    nop
