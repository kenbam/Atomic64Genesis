# The last part of the job: the YM2612's 24 operators with their envelopes, 53,267 samples a second, mixed with the PSG and the
# sample channel of samples.c. decode.c has turned the registers into two lists of changes for each block.
#
# The six voices lie side by side in one vector, so an operator of all voices is one step. A block is 24 samples.
# envelopes: eight steps of all envelopes, one for three samples, with the volume of each operator.
# voices:    the operators. S4 works one sample behind the others. In the chip S1 and S2 are heard by S4 one sample late, S1 by
#            S3 two, and the others that are heard one, so none waits for another. model/voices.h does the same bit for bit.
# mix:       volume of the voices, left and right, with the PSG and sample channel.
# The state lies in main memory between frames, at the same offsets as here.

#include <rsp.inc>

    .set noreorder
    .set at

#include "../layout.h"

#define SAVED1      0x280
#define SAVED1_END  0x440
#define SAVED2      0xB20
#define SAVED2_END  0x1000

# 0xC00 and up is reached with negative offsets
#define UP(at) (at - 0x1000)

#define GAIN  0x440             /* eight steps of S1 to S4, and S1 once more for the first two samples of the next step */
#define VO    0x6C0             /* the voices, 24 samples each */
#define OUT   0x7E0             /* 24 stereo samples */
#define PSG   0x840             /* what main memory has for the block: PSG, sample channel, events */
#define DAC   0x870             /* right behind it */
#define EVENTS 0x940            /* EV_MOST bytes */

    .data
    .ds.b 0x230
    .ds.b 0x20                  # the job, see layout.h
CONSTS:     .half 1, 2, -2, 0xFF80, 25663, -10510, 1188, 4
CONSTS2:    .half 32, 1023, -22662, 7575, -1298, 0, 0, 0
            .half 32767, 32767, 32767, 32767, 32767, 32767, 0xFFC0, 0x20     # the last two are no voices
    .ds.b 0x900 - 0x280
PATTERNS:   # NN, KK, MM of the rates below 48, then of the others
    .half 1, 1, 1, 0,       7, 13107, 0x8001, 0,    3, 1, 3, 0,     7, 1, 7, 0
    .half 0, 1, 1, 0,       3, 1, 3, 0,             1, 1, 1, 0,     3, 13107, 0x8000, 0

    .text
    .globl _start
# reads or writes all phases and returns
.macro phases op
    \op   $v01, UP(L_PHH)+0x00,zero
    \op   $v02, UP(L_PHL)+0x00,zero
    \op   $v03, UP(L_PHH)+0x10,zero
    \op   $v04, UP(L_PHL)+0x10,zero
    \op   $v05, UP(L_PHH)+0x20,zero
    \op   $v06, UP(L_PHL)+0x20,zero
    \op   $v07, UP(L_PHH)+0x30,zero
    jr    ra
     \op   $v08, UP(L_PHL)+0x30,zero
.endm
_start:
#define K     $v31
#define KMAX  $v30
#define K2    $v29
#define zero_ K2.e6
#define blocks s0
#define count  s1
#define out    s2
#define pcm    s3
#define base   s4
#define psg    s5
#define next   k0               /* from an event to the next: 4 or -4 */
#define list   k1               /* the next block's events in main memory */
#define event  a0               /* the next one here */
#define when   a1

    lw    base, H_RAM(zero)
    addiu list, base, R_EVENTS
    addiu psg, base, R_INPUT
    jal   lists
     li   t0, EVENTS
    jal   state                         # waits for both
     li   t3, 0
    jal   inputs
     nop
    li    t0, %lo(CONSTS)
    vadd  $v00, $v00, $v00          # clears the flags that whoever ran before left
    lqv   K, 0x00,t0
    lqv   KMAX, 0x20,t0
    jal   fetch
     nop
    lqv   $v09, L_YS+0x00,zero
    lqv   $v10, L_YS+0x10,zero
    lqv   $v11, L_YS+0x20,zero
    lqv   $v12, L_YS+0x30,zero
    lqv   $v13, L_YS+0x40,zero
    lqv   $v14, L_YS+0x50,zero
    lqv   $v15, L_YS+0x60,zero
    lw    blocks, H_BLOCKS(zero)
    lhu   count, L_COUNT(zero)
    lw    pcm, H_OUT(zero)

# ---- envelopes ----
# b = 2 ^ -(a + e) for the envelope a and the total level e, and that to the 16th
.macro loud a, b, c, e
    vmudh \a, \a, K2.e0
    vmadh \a, \e, K.e0
    vmulf \b, KMAX, K2.e3
    vmacf \b, \a, K2.e4
    vmulf \c, KMAX, K2.e2
    vmacf \c, \a, \b
    vmulf \b, KMAX, KMAX
    vmacf \b, \a, \c
    vmulf \b, \b, \b
    vmulf \b, \b, \b
    vmulf \b, \b, \b
    vmulf \b, \b, \b
.endm
# One row of operators at one step. at: the row's offset, now: 4 times the counter
.macro envelope at, now, a, b, c, d, e, flags
    lqv   \a, UP(L_MUL)+\at,zero
    vmudm \b, \a, \now
    vsar  \c, COP2_ACC_LO           # 0: this step counts for the rate
    lqv   \d, UP(L_NN)+\at,zero
    vand  \b, \b, \d
    lqv   \d, UP(L_KK)+\at,zero
    vmudn \b, \b, \d
    lqv   \d, UP(L_MM)+\at,zero
    vand  \b, \b, \d
    veq   \b, \b, K2.e6
    lqv   \d, UP(L_I0)+\at,zero
    lqv   \e, UP(L_I1)+\at,zero
    vmrg  \b, \d, \e
    veq   \c, \c, K2.e6
    vmrg  \b, \b, K2.e6
    lqv   \d, UP(L_AA)+\at,zero
    vmudn \d, \b, \d
    lqv   \a, UP(L_ENV)+\at,zero
    vnor  \c, \a, K2.e6
    lqv   \e, UP(L_DD)+\at,zero
    vmudh \a, \a, K.e0
    vmadm \a, \c, \d
    vmadh \a, \b, \e
    vlt   \a, \a, K2.e1
    sqv   \a, UP(L_ENV)+\at,zero
    lqv   \d, UP(L_DIR)+\at,zero
    lqv   \e, UP(L_END)+\at,zero
    vmudh \d, \a, \d
    vge   \d, \d, \e
    cfc2  \flags, COP2_CTRL_VCC
    lqv   \e, UP(L_TLA)+\at,zero
    loud  \a, \b, \c, \e
    sqv   \b, \at,s6
.endm

block:                              # the saved state already has the volumes of the step before
    li    t0, %lo(CONSTS2)
    lqv   K2, 0x00,t0
    li    s6, GAIN
    li    event, EVENTS
    li    next, 4
    li    when, 0
step:
    lw    a3, 0(event)
    beqz  a3, 1f
     srl  t0, a3, 28
    bne   t0, when, 1f
     nop
    jal   events
     nop
    li    t8, 0                     # what is new for S1 counts from here on
    jal   regain
     addiu t9, s6, -0x10
1:
    addiu count, count, 1
    andi  count, count, 0xFFF
    sltiu t0, count, 1
    addu  count, count, t0          # 0 is left out
    sll   t0, count, 2
    mtc2  t0, K2.e5
    addiu t0, count, 1              # S1 is one sample ahead of the others, so here it makes the next step already
    andi  t0, t0, 0xFFF
    sltiu t1, t0, 1
    addu  t0, t0, t1
    sll   t0, t0, 2
    mtc2  t0, K2.e7
    envelope 0x00, K2.e7, $v16, $v17, $v18, $v19, $v20, t1
    sqv   $v17, 0x40,s6
    envelope 0x10, K2.e5, $v21, $v22, $v23, $v24, $v25, t2
    envelope 0x20, K2.e5, $v26, $v27, $v28, $v00, $v19, t3
    envelope 0x30, K2.e5, $v20, $v24, $v25, $v16, $v17, t4
    sll   t2, t2, 8
    or    t1, t1, t2
    sll   t3, t3, 16
    or    t1, t1, t3
    sll   t4, t4, 24
    or    t1, t1, t4
    beqz  t1, stepped
     li   v0, 0
change:                             # a bit for each operator whose state ends
    andi  t0, t1, 1
    beqz  t0, 1f
     srl  t1, t1, 1
    lbu   v1, L_STATE(v0)
    jal   enter
     addiu v1, v1, 1
1:  bnez  t1, change
     addiu v0, v0, 1
stepped:
    lw    a3, 0(event)
    addiu when, when, 8
    srl   t0, a3, 28
    bne   t0, when, 1f
     nop
    jal   events
     nop
    li    t8, 0x10
2:  jal   regain                    # new for S2 to S4 in this step
     addu t9, t8, s6
    addiu t8, t8, 0x10
    li    t0, 0x40
    bne   t8, t0, 2b
     nop
1:  addiu when, when, -7
    li    t0, 8
    bne   when, t0, step
     addiu s6, s6, 0x50
    li    event, EVENTS + EV_MOST - 4
    li    next, -4

# ---- voices ----
# phase += step, then a = phase
.macro advance at, hi, lo, a, b
    lqv   \a, UP(L_INL)+\at,zero
    lqv   \b, UP(L_INH)+\at,zero
    vaddc \lo, \lo, \a
    vadd  \b, \hi, \b
    vsar  \hi, COP2_ACC_LO
.endm
# y = sine of a, times the volume at gain. The chip's phase has 1024 steps, each with the value of its middle. It is a quarter
# turn behind, so this is a cosine: 1 - 2|a| goes through the first quarter of the sine.
.macro sine y, a, b, c, gain
    vand  \a, \a, KMAX.e6
    vor   \a, \a, KMAX.e7
    vabs  \b, \a, \a
    vmudh \a, \b, K.e2
    vmadh \a, KMAX, K.e0
    lqv   \c, \gain,s6
    vmulf \b, \a, \a
    vmulf \a, \a, \c
    vmulf \c, KMAX, K.e5
    vmacf \c, \b, K.e6
    vmulf \c, \b, \c
    vmacf \c, KMAX, K.e4
    vmulf \y, \a, \c
.endm
# y1a, y2a: S1 and S2 of the sample before, y1b, y2b: of the one before that. $v15: S3 of the sample before.
.macro sample s, y1new, y1a, y1b, y2new, y2a, y2b, g1, g4, a4, b4, c4, a3, b3, c3, a2, b2, c2, a1, b1, c1
    advance 0x30, $v07, $v08, \a4, \b4
    lqv   \a4, L_R41,zero
    lqv   \b4, L_R42,zero
    lqv   \c4, L_R43,zero
    vmudn \a4, \y1b, \a4
    vmadn \a4, \y2b, \b4
    vmadn \a4, $v15, \c4
    vmadn \a4, $v07, K.e0
    sine \a4, \a4, \b4, \c4, \g4
    # The converter has nine bits, and each operator is cut to that before the sum. A negative one of less than 2 counts as 0.
    lqv   \b4, L_C3,zero
    vadd  $v15, $v15, K.e0
    vand  $v15, $v15, \b4
    lqv   \b4, L_C2,zero
    vadd  \c4, \y2a, K.e0
    vand  \c4, \c4, \b4
    vadd  \a4, \a4, K.e0
    vand  \a4, \a4, KMAX.e6
    advance 0x20, $v05, $v06, \a3, \b3
    lqv   \a3, L_R31,zero
    lqv   \b3, L_R32,zero
    vmudn \a3, \y1b, \a3
    vmadn \a3, \y2a, \b3
    vmadn \a3, $v05, K.e0
    advance 0x00, $v01, $v02, \a1, \b1
    lqv   \a1, L_FB,zero
    vmudm \b1, \y1a, \a1
    vmadm \b1, \y1b, \a1
    vmudn \a1, \b1, K.e7
    vand  \a1, \a1, KMAX.e6
    vaddc \a1, \a1, $v01
    lqv   \b4, L_C1,zero
    vaddc \y1b, \y1b, K.e0         # vadd would take the carry of the line above
    vand  \y1b, \y1b, \b4
    vmudh \b4, \y1b, K.e1
    vmadh \b4, $v15, K.e1
    vmadh \b4, \c4, K.e1
    vmadh \b4, \a4, K.e1
    vand  \b4, \b4, K.e3
    ssv   \b4\().e0, -120+\s*2,s7
    ssv   \b4\().e1,  -72+\s*2,s7
    ssv   \b4\().e2,  -24+\s*2,s7
    ssv   \b4\().e3,   24+\s*2,s7
    ssv   \b4\().e4,   72+\s*2,s7
    ssv   \b4\().e5,  120+\s*2,s7
    sine $v15, \a3, \b3, \c3, 0x20
    advance 0x10, $v03, $v04, \a2, \b2
    lqv   \a2, L_R21,zero
    vmudn \a2, \y1a, \a2
    vmadn \a2, $v03, K.e0
    sine \y2new, \a2, \b2, \c2, 0x10
    sine \y1new, \a1, \b1, \c1, \g1
.endm

    li    s6, GAIN
    li    s7, VO + 120
    li    when, 0
voices:                             # a new volume counts from sample 2 on for S1, from 1 for S4
    lw    a3, 0(event)
    beqz  a3, 1f
     srl  t0, a3, 28
    bne   t0, when, 1f
     nop
    jal   store
     nop
    jal   events
     nop
    jal   fetch
     nop
1:
    sample 0, $v09, $v11, $v10, $v12, $v14, $v13, -0x10, -0x20, $v16,$v17,$v18, $v19,$v20,$v21, $v22,$v23,$v24, $v25,$v26,$v27
    sample 1, $v10, $v09, $v11, $v13, $v12, $v14, -0x10, 0x30, $v28,$v29,$v00, $v16,$v17,$v18, $v19,$v20,$v21, $v22,$v23,$v24
    sample 2, $v11, $v10, $v09, $v14, $v13, $v12, 0x00, 0x30, $v25,$v26,$v27, $v28,$v29,$v00, $v16,$v17,$v18, $v19,$v20,$v21
    addiu when, when, 1
    li    t0, 8
    addiu s6, s6, 0x50
    bne   when, t0, voices
     addiu s7, s7, 6
    lqv   $v16, -0x20,s6
    lqv   $v17, -0x10,s6
    sqv   $v16, L_GAIN4-VO,s6
    sqv   $v17, L_GAIN1-VO,s6
    # The next block's events
    jal   lists
     li   t0, EVENTS

# ---- mix ----
    li    s6, VO
    li    out, OUT
    lqv   $v28, L_PANL,zero
    lqv   $v29, L_PANR,zero
mix:
    lqv   $v16, 0x00,s6
    lqv   $v17, 0x30,s6
    lqv   $v18, 0x60,s6
    lqv   $v19, 0x90,s6
    lqv   $v20, 0xC0,s6
    lqv   $v21, 0xF0,s6
    lqv   $v24, PSG-VO,s6
    lqv   $v25, DAC-VO,s6
    veq   $v26, $v25, K.e0          # 1 where the sample channel is off
    vmrg  $v21, $v21, $v25
    vmulf $v22, $v16, $v28.e0
    vmacf $v22, $v17, $v28.e1
    vmacf $v22, $v18, $v28.e2
    vmacf $v22, $v19, $v28.e3
    vmacf $v22, $v20, $v28.e4
    vmacf $v22, $v21, $v28.e5
    vmacf $v22, $v24, $v28.e6
    vmulf $v23, $v16, $v29.e0
    vmacf $v23, $v17, $v29.e1
    vmacf $v23, $v18, $v29.e2
    vmacf $v23, $v19, $v29.e3
    vmacf $v23, $v20, $v29.e4
    vmacf $v23, $v21, $v29.e5
    vmacf $v23, $v24, $v29.e6
    ssv   $v22.e0, 0x00,out
    ssv   $v23.e0, 0x02,out
    ssv   $v22.e1, 0x04,out
    ssv   $v23.e1, 0x06,out
    ssv   $v22.e2, 0x08,out
    ssv   $v23.e2, 0x0A,out
    ssv   $v22.e3, 0x0C,out
    ssv   $v23.e3, 0x0E,out
    ssv   $v22.e4, 0x10,out
    ssv   $v23.e4, 0x12,out
    ssv   $v22.e5, 0x14,out
    ssv   $v23.e5, 0x16,out
    ssv   $v22.e6, 0x18,out
    ssv   $v23.e6, 0x1A,out
    ssv   $v22.e7, 0x1C,out
    ssv   $v23.e7, 0x1E,out
    addiu s6, s6, 0x10
    li    t0, VO + 0x30
    bne   s6, t0, mix
     addiu out, out, 0x20
    li    t0, OUT
    move  t2, pcm
    addiu pcm, pcm, 0x60
    li    t1, 0x5F
    jal   dma
     li   t3, 1
    jal   inputs
     addiu blocks, blocks, -1
    bgtz  blocks, block
     nop

    jal   store
     nop
    sqv   $v09, L_YS+0x00,zero
    sqv   $v10, L_YS+0x10,zero
    sqv   $v11, L_YS+0x20,zero
    sqv   $v12, L_YS+0x30,zero
    sqv   $v13, L_YS+0x40,zero
    sqv   $v14, L_YS+0x50,zero
    sqv   $v15, L_YS+0x60,zero
    sh    count, L_COUNT(zero)
    jal   state
     li   t3, 1
    # The first part comes back for the next job. It begins with the break that ends this one.
    li    t0, 0x1000 + PART_FIRST
    addiu t2, base, R_CODE
    mtc0  t0, COP0_DMA_SPADDR
    mtc0  t2, COP0_DMA_RAMADDR
    li    s0, PART_FIRST
    li    t1, PART_BYTES - 1
    li    t0, PART_LOADER
    jr    t0
     mtc0 t1, COP0_DMA_READ

# the next block's events
lists:
    move  t2, list
    addiu list, list, EV_MOST
    li    t1, EV_MOST - 1
    li    t3, 0
# t0: here, t1: bytes - 1, t2: main memory, t3: 0 reads, 1 writes
dma:
1:  mfc0  t4, COP0_DMA_FULL
    bnez  t4, 1b
     nop
    mtc0  t0, COP0_DMA_SPADDR
    mtc0  t2, COP0_DMA_RAMADDR
    bnez  t3, 1f
     nop
    jr    ra
     mtc0 t1, COP0_DMA_READ
1:  jr    ra
     mtc0 t1, COP0_DMA_WRITE

# the phases, which are in registers while the voices run
fetch:
    phases lqv
store:
    phases sqv

# the saved state, t3: as for dma. Waits until all is there.
state:
    move  gp, ra
    li    t0, SAVED1
    li    t1, SAVED1_END - SAVED1 - 1
    jal   dma
     addiu t2, base, SAVED1
    li    t0, SAVED2
    li    t1, SAVED2_END - SAVED2 - 1
    jal   dma
     addiu t2, base, SAVED2
1:  mfc0  t0, COP0_DMA_BUSY
    bnez  t0, 1b
     nop
    jr    gp
     nop

# the PSG and the sample channel for the next block
inputs:
    li    t0, PSG
    move  t2, psg
    li    t1, 0x5F
    li    t3, 0
    j     dma
     addiu psg, psg, 0x60

# the volume of the row at t8 to t9
regain:
    lqv   $v16, UP(L_ENV),t8
    lqv   $v19, UP(L_TLA),t8
    loud  $v16, $v17, $v18, $v19
    jr    ra
     sqv  $v17, 0x00,t9

# ---- events ----
# a3: the first of this step, there is one
events:
    move  gp, ra
1:  srl   t0, a3, 16
    andi  t1, t0, 0xFFF
    andi  t0, t0, EV_COMMAND
    beqz  t0, 3f
     andi v0, a3, 31
    andi  t0, a3, EV_LOUD
    sll   t2, v0, 1
    beqz  t0, 2f
     srl  v1, a3, 8
    sh    zero, L_ENV(t2)
2:  lhu   t0, L_ENV(t2)
    andi  t3, v1, EV_KEEP
    beqz  t3, 4f
     andi v1, v1, 3
    j     5f
     lbu  v1, L_STATE(v0)
4:  or    t0, t0, v1                # an attack at full volume is over: decay
    sltiu t0, t0, 1
    or    v1, v1, t0
5:  jal   enter
     nop
    j     6f
     nop
3:  sh    a3, 0(t1)
6:  addu  event, event, next
    lw    a3, 0(event)
    beqz  a3, 7f
     srl  t0, a3, 28
    beq   t0, when, 1b
     nop
7:  jr    gp
     nop

# operator v0 comes into state v1: attack, decay, sustain, release. Leaves t1 alone.
enter:
    sll   t7, v0, 1
    lhu   t5, L_SL(t7)
    addiu t4, t7, 0xC00
    li    t6, 1
    bne   v1, t6, 1f
     li   t3, 0
    bnez  t5, 2f                    # with nothing to decay it is sustain already
     nop
    li    v1, 2
1:  bnez  v1, 2f
     li   t5, 0x7FFF                # sustain has no end
    li    t5, 0
    li    t3, 0x1000
2:  sb    v1, L_STATE(v0)
    sh    t5, L_END-0xC00(t4)
    sh    t3, L_AA-0xC00(t4)
    sltiu t5, v1, 1
    xori  t3, t5, 1
    sh    t3, L_DD-0xC00(t4)
    sll   t5, t5, 1
    subu  t5, t6, t5
    sh    t5, L_DIR-0xC00(t4)
    sll   t3, v0, 2
    addu  t3, t3, v1
    lbu   t3, L_RATES(t3)
    # the rate
    srl   t6, t3, 2
    andi  t7, t3, 3
    sll   t7, t7, 3
    li    t5, 11
    sub   t5, t5, t6
    bgez  t5, 1f
     addiu t2, t6, -12
    li    t5, 0
1:  li    t0, 0x4000
    srlv  t0, t0, t5
    sh    t0, L_MUL-0xC00(t4)
    li    t6, 1
    bltz  t2, 2f                    # below 48: 0 and 1
     li   t5, 0
    andi  t0, t3, 3
    sllv  t6, t6, t2
    addiu t7, t7, 0x20
    beqz  t0, 1f
     move t5, t6
    sll   t5, t6, 1
1:  sltiu t0, t2, 3
    bnez  t0, 2f
     nop
    move  t5, t6                    # 60 and up: 8
2:  sltiu t0, t3, 2                 # 0 and 1 stand still
    beqz  t0, 3f
     lhu  t0, %lo(PATTERNS)+0(t7)
    li    t6, 0
3:  sh    t5, L_I0-0xC00(t4)
    sh    t6, L_I1-0xC00(t4)
    sh    t0, L_NN-0xC00(t4)
    lhu   t0, %lo(PATTERNS)+2(t7)
    lhu   t5, %lo(PATTERNS)+4(t7)
    sh    t0, L_KK-0xC00(t4)
    sh    t5, L_MM-0xC00(t4)
    jr    ra
     nop
