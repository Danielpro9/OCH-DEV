// The spheres of an ore vein (WorldGenMinable), for every terrain:
//
//   void dsiVeinSpheres(DsiOreVein::Kernel *k)
//
// For each sphere l, two java.util.Random draws, its centre on the line
// between the vein's ends and its radius, all in Q16 as the C++ steps this
// replaces did (see DsiOreVein.h); then the rows of cells along z inside it.
// A row's cells are bits: the distance test is a compare and a conditional
// ORR a cell. k->rows holds the cells the vein already has -- and the ones it
// may not write, so nothing is clipped here -- and only a row's new cells are
// appended to the list, in the order of their first visit.
//
// Stops after the last sphere or when the list has less than a sphere's 36
// rows left (list > listEnd).

    .syntax unified
    .arm

    .equ STATE, 0           // low, high word; the high one's top half is junk
    .equ SPHERE, 8          // next l, last l, step
    .equ LINE, 20           // X0 Y0 Z0, (X1 - X0) << 11, Y, Z
    .equ BLOCKS12, 44       // numberOfBlocks << 12
    .equ TABLES, 48         // const int32 *fraction, *sine
    .equ CLIP, 56           // Q16: first x, end x, first z, end z
    .equ LIST, 72           // next entry, last start allowed
    .equ ROWS, 80           // &row of cell x = 0, y = 0
    .equ SQX, 84            // int32 [7] each
    .equ SQY, 112
    .equ SQZ, 140           // [9]: two past the end are written
    .equ ZSHIFT, 12         // DsiOreVein::kWin

    .section .text.dsiVeinSpheres, "ax", %progbits
    .align 2
    .global dsiVeinSpheres
    .type dsiVeinSpheres, %function

// state r1:r2 -> next (r12 = the multiplier's low word; its high one is 5).
.macro LCG
    umull   r6, r7, r1, r12
    mla     r7, r2, r12, r7
    add     r7, r7, r1, lsl #2
    add     r7, r7, r1
    adds    r1, r6, #11
    adc     r2, r7, #0
.endm

// The squares of the normalised distances of the cells inside: from \from up
// (one cell more at most lies outside there), to [r8]; r12 = 1/radius, r11 =
// 16/radius. |t| < 1 holds for at least one cell, radius >= 1/2.
.macro SQUARES centre, from
    rsb     r7, \centre, \from, lsl #16
    add     r7, r7, #0x8000
    mov     r7, r7, lsl #12
    smull   r9, r10, r7, r11
    cmn     r10, #0x10000
    addle   r10, r10, r12
    addle   \from, \from, #1
1:  mul     r9, r10, r10
    add     r10, r10, r12
    cmp     r10, #0x10000
    mov     r9, r9, lsr #16
    str     r9, [r8], #4
    blt     1b
.endm

.macro CELL square, bit
    cmp     \square, r10
    orrlt   r11, r11, #\bit
.endm

dsiVeinSpheres:
    push    {r0, r4-r11, lr}
    sub     sp, sp, #16             // sqY, rows, sqX, sqX end
.Lsphere:
    ldr     r0, [sp, #16]
    ldmia   r0, {r1, r2, r3, r4, r5}
    ldr     r6, [r0, #LIST]
    ldr     r7, [r0, #LIST + 4]
    cmp     r3, r4
    cmple   r6, r7
    addgt   sp, sp, #20
    popgt   {r4-r11, pc}

    ldr     r12, =0xDEECE66D
    LCG
    mov     r8, r2, lsl #16         // the draw's top 16 bits
    LCG
    add     r9, r3, r5
    stmia   r0, {r1, r2, r9}

    ldr     r9, [r0, #BLOCKS12]
    ldr     r4, [r0, #TABLES]
    ldr     r5, [r0, #TABLES + 4]
    umull   r6, r9, r8, r9          // draw * blocks / 16
    ldr     r5, [r5, r3, lsl #2]
    ldr     r4, [r4, r3, lsl #2]
    add     r5, r5, #0x10000        // sine + 1
    mov     r5, r5, lsl #14
    mov     r9, r9, lsl #2
    umull   r6, r8, r5, r9
    add     r8, r8, #0x10000
    mov     r8, r8, lsr #1          // radius

    // 0xFFFFFFFF / radius on the divider while the centre is worked out.
    mov     r6, #0x04000000
    add     r6, r6, #0x280
    mov     r5, #1                  // 64 / 32 bits
    strh    r5, [r6]
    mvn     r5, #0
    mov     r7, #0
    add     r6, r6, #0x10
    stmia   r6, {r5, r7, r8}

    mov     r4, r4, lsl #5
    add     r12, r0, #LINE
    ldmia   r12, {r1, r2, r3, r5, r7, r9}
    smull   r10, r11, r5, r4
    smull   r10, r12, r7, r4
    add     r1, r1, r11
    smull   r10, r11, r9, r4
    add     r2, r2, r12
    add     r3, r3, r11

    add     r12, r0, #CLIP
    ldmia   r12, {r9, r10, r11, r12}
    add     r4, r1, r8
    cmp     r4, r9
    blt     .Lsphere
    add     r4, r3, r8
    cmp     r4, r11
    blt     .Lsphere
    sub     r4, r1, r8
    cmp     r4, r10
    bge     .Lsphere
    sub     r6, r3, r8
    cmp     r6, r12
    bge     .Lsphere
    sub     r5, r2, r8
    mov     r4, r4, asr #16         // first cell x, y, z
    mov     r5, r5, asr #16
    mov     r6, r6, asr #16

    mov     r12, #0x04000000
    add     r12, r12, #0x280
2:  ldrh    r7, [r12]
    tst     r7, #0x8000
    bne     2b
    ldr     r12, [r12, #0x20]
    mov     r11, r12, lsl #4

    add     r8, r0, #SQX
    SQUARES r1, r4
    mov     r1, r8                  // their end
    add     r8, r0, #SQY
    SQUARES r2, r5
    add     r2, r0, #SQY
    sub     r2, r8, r2              // rows * 4
    add     r8, r0, #SQZ
    SQUARES r3, r6
    mov     r9, #0x10000            // cells that never pass
    str     r9, [r8]
    str     r9, [r8, #4]
    add     lr, r6, #ZSHIFT

    ldr     r7, [r0, #ROWS]
    add     r12, r0, #SQY
    add     r7, r7, r4, lsl #6
    add     r7, r7, r5, lsl #2      // the first row's cells
    stmia   sp, {r12}
    str     r2, [sp, #4]
    add     r10, r0, #SQZ
    sub     r11, r8, r10
    cmp     r11, #12
    bgt     .Lwide

    // Up to three cells: r0 row, r1/r2 squares y and rows left, r3 = 1 - x
    // square, r4-r6 squares z, r7 list, r8/r9 squares x and their end.
    mov     r9, r1
    ldmia   r10, {r4, r5, r6}
    add     r8, r0, #SQX
    ldr     r12, [r0, #LIST]
    mov     r0, r7
    mov     r7, r12
.LxNarrow:
    ldr     r3, [r8], #4
    ldmia   sp, {r1, r2}
    rsb     r3, r3, #0x10000
.LyNarrow:
    ldr     r10, [r1], #4
    ldr     r12, [r0], #4
    subs    r10, r3, r10
    ble     .LnextNarrow
    mov     r11, #0
    CELL    r4, 1
    CELL    r5, 2
    CELL    r6, 4
    bics    r11, r11, r12, lsr lr
    beq     .LnextNarrow
    orr     r12, r12, r11, lsl lr
    str     r12, [r0, #-4]
    orr     r11, r11, lr, lsl #8
    orr     r11, r11, r0, lsl #16
    str     r11, [r7], #4
.LnextNarrow:
    subs    r2, r2, #4
    bne     .LyNarrow
    ldr     r2, [sp, #4]
    add     r0, r0, #64
    cmp     r8, r9
    sub     r0, r0, r2
    bne     .LxNarrow
    ldr     r0, [sp, #16]
    str     r7, [r0, #LIST]
    b       .Lsphere

    // Four to six: r4-r9 squares z; list and squares x in memory.
.Lwide:
    add     r8, r0, #SQX
    str     r8, [sp, #8]
    str     r1, [sp, #12]
    mov     r0, r7
    ldmia   r10, {r4-r9}
.LxWide:
    ldr     r12, [sp, #8]
    ldr     r3, [r12], #4
    str     r12, [sp, #8]
    ldmia   sp, {r1, r2}
    rsb     r3, r3, #0x10000
.LyWide:
    ldr     r10, [r1], #4
    ldr     r12, [r0], #4
    subs    r10, r3, r10
    ble     .LnextWide
    mov     r11, #0
    CELL    r4, 1
    CELL    r5, 2
    CELL    r6, 4
    CELL    r7, 8
    CELL    r8, 16
    CELL    r9, 32
    bics    r11, r11, r12, lsr lr
    beq     .LnextWide
    orr     r12, r12, r11, lsl lr
    str     r12, [r0, #-4]
    ldr     r10, [sp, #16]
    orr     r11, r11, lr, lsl #8
    orr     r11, r11, r0, lsl #16
    ldr     r12, [r10, #LIST]
    str     r11, [r12], #4
    str     r12, [r10, #LIST]
.LnextWide:
    subs    r2, r2, #4
    bne     .LyWide
    ldr     r2, [sp, #4]
    add     r0, r0, #64
    sub     r0, r0, r2
    ldr     r10, [sp, #8]
    ldr     r11, [sp, #12]
    cmp     r10, r11
    bne     .LxWide
    b       .Lsphere
    .ltorg
    .size dsiVeinSpheres, . - dsiVeinSpheres

// void dsiVeinFill(uint32 (*row)[16], int32 count, uint32 value): count >= 1
// rows of 16 words.
    .section .text.dsiVeinFill, "ax", %progbits
    .align 2
    .global dsiVeinFill
    .type dsiVeinFill, %function
dsiVeinFill:
    push    {r4-r8, lr}
    mov     r3, r2
    mov     r4, r2
    mov     r5, r2
    mov     r6, r2
    mov     r7, r2
    mov     r8, r2
    mov     r12, r2
1:  stmia   r0!, {r2-r8, r12}
    subs    r1, r1, #1
    stmia   r0!, {r2-r8, r12}
    bgt     1b
    pop     {r4-r8, pc}
    .size dsiVeinFill, . - dsiVeinFill

// int dsiVeinStore(DsiOreVein::Store *k)
//
// The runs of dsiVeinSpheres' list, ended by a 0 one, into the plain ids of up
// to 2 x 2 x 2 chunk sections: every cell that holds stone (id 1) becomes the
// ore. Returns 0 at the end; 1 with k->next past a run it cannot write (that
// section has no plain ids at hand); 2 after a changed run when k->tell is set,
// its cells in k->told. Not in the plain DS build, whose veins go into the
// generator's own buffer.
#if !defined(DSI_NTR_BUILD)
    .equ S_NEXT, 0
    .equ S_FIRSTROW, 4      // of the entries' high half, less x's bias << 6
    .equ S_YBIAS, 8
    .equ S_ZBIAS, 12
    .equ S_ORE, 16
    .equ S_TELL, 20
    .equ S_TOLD, 24         // x, y, z (from the first section's corner), cells
    .equ S_SECTIONS, 48     // x | z << 1 | y << 2: ids, changed x, y, z bits

    .section .text.dsiVeinStore, "ax", %progbits
    .align 2
    .global dsiVeinStore
    .type dsiVeinStore, %function
dsiVeinStore:
    push    {r4-r11, lr}
    ldmia   r0, {r1, r3}
    ldr     r2, [r0, #S_YBIAS]
    ldr     r5, [r0, #S_ORE]
.Srun:
    ldr     r6, [r1], #4
    ldr     r10, [r0, #S_ZBIAS]
    rsb     r7, r3, r6, lsr #16
    and     r4, r6, #0x1f00
    ands    r6, r6, #63             // cells
    beq     .Send
    mov     r7, r7, lsl #16
    mov     r8, r7, lsr #22         // x
    mov     r7, r7, lsl #10
    add     r9, r2, r7, lsr #28     // y
    add     r10, r10, r4, lsr #8    // z
    orr     r7, r8, r9
    orr     r7, r7, r10
    cmp     r7, #31
    bhi     .Sslow
    and     r4, r10, #15
    rsb     r7, r4, #16
    movs    r11, r6, lsr r7
    bne     .Ssplit
.Sone:
    mov     r7, r8, lsr #4
    mov     r11, r10, lsr #4
    orr     r7, r7, r11, lsl #1
    mov     r11, r9, lsr #4
    orr     r7, r7, r11, lsl #2
    add     lr, r0, r7, lsl #4
    ldr     r7, [lr, #S_SECTIONS]!
    cmp     r7, #1
    bls     .Snone
    and     r11, r9, #15
    add     r7, r7, r11, lsl #8
    add     r7, r7, r4, lsl #4
    and     r11, r8, #15
    add     r7, r7, r11
    mov     r12, #1
    mov     r11, #0                 // changed
.Scell:
    movs    r6, r6, lsr #1
    bcc     .Sgap
    ldrb    r4, [r7]
    cmp     r4, #1
    strbeq  r5, [r7]
    orreq   r11, r11, r12
    cmp     r6, #0
    beq     .Sdone
.Sgap:
    add     r7, r7, #16
    mov     r12, r12, lsl #1
    b       .Scell
.Sdone:
    cmp     r11, #0
    beq     .Srun
    ldmib   lr, {r4, r6, r7}
    mov     r12, #1
    orr     r4, r4, r12, lsl r8
    orr     r6, r6, r12, lsl r9
    orr     r7, r7, r11, lsl r10
    stmib   lr, {r4, r6, r7}
    ldr     r12, [r0, #S_TELL]
    cmp     r12, #0
    beq     .Srun
    str     r1, [r0, #S_NEXT]
    add     r0, r0, #S_TOLD
    stmia   r0, {r8-r11}
    mov     r0, #2
    pop     {r4-r11, pc}
.Snone:                             // 1: no section, no stone; 0: see the caller
    beq     .Srun
.Sslow:
    str     r1, [r0, #S_NEXT]
    mov     r0, #1
    pop     {r4-r11, pc}
.Send:
    mov     r0, #0
    pop     {r4-r11, pc}
// Cells of the next chunk along z: put back as a run of their own.
.Ssplit:
    ldr     r12, [r1, #-4]
    bic     r12, r12, #63
    orr     r12, r12, r11
    add     r12, r12, r7, lsl #8
    str     r12, [r1, #-4]!
    bic     r6, r6, r11, lsl r7
    cmp     r6, #0
    beq     .Srun
    b       .Sone
    .size dsiVeinStore, . - dsiVeinStore
#endif
