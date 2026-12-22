// uint32 dsiLcgScan(uint32 low, int32 count)
//
// Steps the low 32 bits of java.util.Random's state count times (count >= 1)
// and says (non-zero) whether one of the states has a low word of 0xFFFA0000
// or more -- the only ones whose draw nextInt(5) can reject (see
// Random::skipNextInt5()). The low word's sequence does not need the high one:
// two instructions a draw, the compares chained on the carry.

    .syntax unified
    .arm

    .section .text.dsiLcgScan, "ax", %progbits
    .align 2
    .global dsiLcgScan
    .type dsiLcgScan, %function
dsiLcgScan:
    rsb     r1, r1, #0
    and     r3, r1, #15             // draws the first round leaves out
    sub     r1, r1, r3
    ldr     r12, =0xDEECE66D
    mov     r2, #11
    cmn     r0, #0                  // carry clear
    add     pc, pc, r3, lsl #3
    nop
.Lround:
    .rept 16
    mla     r0, r12, r0, r2
    cmncc   r0, #0x60000
    .endr
    bcs     .Lfound
    adds    r1, r1, #16
    bcc     .Lround
    mov     r0, #0
    bx      lr
.Lfound:
    mov     r0, #1
    bx      lr
    .ltorg
    .size dsiLcgScan, . - dsiLcgScan
