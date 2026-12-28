# Around the parts of the job in C. FIRST: this is the first one, which the last one loads again before the job ends.
#include <rsp.inc>
#include "../layout.h"

    .set noreorder
    .text
    .globl _start
_start:
#ifdef FIRST
    break                               # the end of the job. A jump right behind would stay pending in the halted RSP.
    .rept 5
    addiu zero, zero, 1
    .endr
#endif
    jal   part
     li   sp, 0x1000

# a0, a signed halfword, times a1, up to 24 bits without a sign
    .globl mul
mul:
    mtc2  a0, $v01.e0
    srl   v1, a1, 16
    mtc2  a1, $v02.e0
    mtc2  v1, $v03.e0
    vmudm $v04, $v01, $v02
    vmadh $v04, $v01, $v03
    vsar  $v05, COP2_ACC_MD
    vsar  $v06, COP2_ACC_LO
    mfc2  v0, $v05.e0
    mfc2  v1, $v06.e0
    sll   v0, v0, 16
    andi  v1, v1, 0xFFFF
    jr    ra
     or   v0, v0, v1

#ifndef FIRST
#define W_XL   0x00                     /* the new step is XH, XL times M */
#define W_XH   0x10
#define W_M    0x20
#define W_OUT  0x30                     /* step, and phase before the sample at which the voices hear of it: upper and lower halves of 20 bits times 4096 */
#define AT(field) field-D_STEP_H,a0

.macro scaled high, low, at
    vmudn $v15, \low, $v18.e0
    vmadh $v15, \high, $v18.e0
    vsar  $v16, COP2_ACC_MD
    vsar  $v17, COP2_ACC_LO
    sqv   $v16, W_OUT+\at,a1
    sqv   $v17, W_OUT+\at+0x10,a1
.endm

# The phases of the voice at a0 up to sample $v19, which becomes their SINCE
to_sample:
    lqv   $v12, AT(D_SINCE)
    lqv   $v13, AT(D_STEP_H)
    lqv   $v14, AT(D_STEP_L)
    lqv   $v10, AT(D_PHASE_H)
    lqv   $v11, AT(D_PHASE_L)
    vsubc $v12, $v19, $v12
    sqv   $v19, AT(D_SINCE)
# $v10, $v11: phase, upper and lower half, += $v12 times the step $v13, $v14
run:
    vmudn $v15, $v14, $v12
    vmadh $v15, $v13, $v12
    vsar  $v16, COP2_ACC_MD
    vsar  $v17, COP2_ACC_LO
    vaddc $v11, $v11, $v17
    vadd  $v10, $v10, $v16
    jr    ra
     vsar $v10, COP2_ACC_LO             # without a limit

# New steps for a voice's operators from sample s7 on. a0: voice * 16, a1: D_WORK, a2: sample at which the voices hear of it,
# one earlier for S4. Returns a bit for each operator whose step is another one.
    .globl retune
retune:
    move  a3, ra
    addiu a0, a0, D_STEP_H
    subu  a2, a2, s7
    mtc2  a2, $v18.e1
    mtc2  s7, $v18.e3
    li    t0, -1
    vxor  $v25, $v25, $v25
    vor   $v19, $v25, $v18.e3
    mtc2  t0, $v25.e3
    li    t2, 4096
    mtc2  t2, $v18.e0
    jal   to_sample
     lqv  $v20, W_XL,a1
    lqv   $v21, W_XH,a1
    lqv   $v22, W_M,a1
    sqv   $v10, AT(D_PHASE_H)
    sqv   $v11, AT(D_PHASE_L)
    vmudn $v15, $v20, $v22
    vmadh $v15, $v21, $v22
    vsar  $v23, COP2_ACC_MD
    vsar  $v24, COP2_ACC_LO
    vsubc $v15, $v13, $v13              # clears what vne would add to its result
    vne   $v15, $v23, $v13
    cfc2  v0, COP2_CTRL_VCC
    vne   $v15, $v24, $v14
    cfc2  v1, COP2_CTRL_VCC
    sqv   $v23, AT(D_STEP_H)
    sqv   $v24, AT(D_STEP_L)
    scaled $v23, $v24, 0x00
    vaddc $v12, $v25, $v18.e1
    vor   $v13, $v23, $v23
    jal   run
     vor  $v14, $v24, $v24
    scaled $v10, $v11, 0x20
    or    v0, v0, v1
    jr    a3
     andi v0, v0, 15

# All phases go on by a0 samples, the length of the job
    .globl next_job
next_job:
    move  a2, ra
    mtc2  a0, $v18.e0
    li    a0, D_STEP_H + 0x50
    vxor  $v20, $v20, $v20
    vor   $v19, $v20, $v18.e0
1:  jal   to_sample
     slti v0, a0, D_STEP_H + 1
    sqv   $v10, AT(D_PHASE_H)
    sqv   $v11, AT(D_PHASE_L)
    sqv   $v20, AT(D_SINCE)
    beqz  v0, 1b
     addiu a0, a0, -0x10
    jr    a2
     nop
#undef AT
#endif

#ifdef FIRST
# Stores the halfword a0 from a1 on up to the end of the block at S_DAC
    .globl fill
fill:
    mtc2  a0, $v01.e0
    vxor  $v02, $v02, $v02
    vor   $v01, $v02, $v01.e0
1:  sqv   $v01, 0,a1                    # up to the end of its 16 bytes
    ori   a1, a1, 15
    addiu a1, a1, 1
    slti  v0, a1, S_DAC + 0x30
    bnez  v0, 1b
     nop
    jr    ra
     nop

# Adds the 32 halfwords at S_UNITS times a0 to the words at S_EDGES_H and S_EDGES_L and clears them
    .globl add_units
add_units:
    mtc2  a0, $v01.e0
    vxor  $v02, $v02, $v02
    li    v0, S_UNITS
1:  lqv   $v03, 0,v0
    vmudh $v04, $v03, $v01.e0
    vsar  $v05, COP2_ACC_HI
    vsar  $v06, COP2_ACC_MD
    lqv   $v07, S_EDGES_H-S_UNITS,v0
    lqv   $v08, S_EDGES_L-S_UNITS,v0
    vaddc $v08, $v08, $v06
    vadd  $v07, $v07, $v05
    sqv   $v02, 0,v0
    sqv   $v08, S_EDGES_L-S_UNITS,v0
    sqv   $v07, S_EDGES_H-S_UNITS,v0
    addiu v0, v0, 0x10
    slti  v1, v0, S_UNITS + 0x40
    bnez  v1, 1b
     nop
    jr    ra
     nop
#endif

    .globl dma_wait, pull, push
dma_wait:
    mfc0  v0, COP0_DMA_BUSY
    bnez  v0, dma_wait
     nop
    jr    ra
     nop
push:
    b     1f
     li   v1, 1
pull:
    li    v1, 0
1:  mfc0  v0, COP0_DMA_FULL
    bnez  v0, 1b
     nop
    addiu a2, a2, -1
    mtc0  a0, COP0_DMA_SPADDR
    bnez  v1, 2f
     mtc0 a1, COP0_DMA_RAMADDR
    b     dma_wait                      # its data is always needed at once
     mtc0 a2, COP0_DMA_READ
2:  jr    ra
     mtc0 a2, COP0_DMA_WRITE

# a0: main memory of the next program
    .globl next_part
next_part:
1:  mfc0  t0, COP0_DMA_BUSY
    bnez  t0, 1b
     li   t1, 0x1000 + PART_FIRST
    mtc0  t1, COP0_DMA_SPADDR
    mtc0  a0, COP0_DMA_RAMADDR
    li    s0, PART_FIRST
    li    t1, PART_BYTES - 1
    li    t0, PART_LOADER
    jr    t0
     mtc0 t1, COP0_DMA_READ
