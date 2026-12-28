# At PART_LOADER: waits for the next program and starts it. t0 must not be 0.
#include <rsp.inc>
    .set noreorder
    .text
    .globl _start
_start:
    bnez  t0, _start
     mfc0 t0, COP0_DMA_BUSY
    jr    s0
     nop
