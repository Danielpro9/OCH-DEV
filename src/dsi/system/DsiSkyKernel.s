// The first skylight of a generated chunk, eight columns -- one word of a
// layer's nibbles -- at a time:
//
//   int dsiSkyWords(DsiSkylight::Kernel *k, int word, int end)
//
// With air at scanTop every column starts at 15 there. The layers down to the
// highest of the eight heights are whole words of 15; from there each column
// goes on alone, at 15 down to its height and less every cell's opacity below
// it, until nothing is left. Most columns end at the first cell.

    .syntax unified
    .arm

    .equ IDS, 0             // [16]
    .equ SKY, 64            // [16]
    .equ SCANTOP, 128
    .equ HEIGHTS, 132
    .equ OPACITY, 136
    .equ MISSING, 140

    .section .text.dsiSkyWords, "ax", %progbits
    .align 2
    .global dsiSkyWords
    .type dsiSkyWords, %function
// r0 k, r1 the word's first column, r2 its heights, r3 their highest (1 at
// least), r10 the ids at scanTop, r11 opacities, r12 scanTop, [sp] end * 8.
dsiSkyWords:
    stmfd   sp!, {r4-r11, lr}
    mov     r2, r2, lsl #3
    sub     sp, sp, #4
    str     r2, [sp]
    ldr     r12, [r0, #SCANTOP]
    ldr     r2, [r0, #HEIGHTS]
    ldr     r11, [r0, #OPACITY]
    mov     r1, r1, lsl #3
    add     r2, r2, r1, lsl #1
    mov     r5, r12, lsr #4
    ldr     r10, [r0, r5, lsl #2]
    cmp     r10, #0
    beq     .Lstop
    and     r4, r12, #15
    add     r10, r10, r4, lsl #8
.Lword:
    mvn     r5, #0
    ldr     r4, [sp]
    cmp     r1, r4
    bhs     .Lstop
    add     r4, r10, r1
    ldmia   r4, {r6, r7}
    orrs    r6, r6, r7
    bne     .Lstop
    mov     r3, #1
    .irp    n, 0, 2, 4, 6, 8, 10, 12, 14
    ldrsh   r4, [r2, #\n]
    cmp     r4, r3
    movgt   r3, r4
    .endr
    cmp     r3, r12
    bgt     .Lstop

    mov     r4, r12
    mvn     r9, #0
.Lopen:
    mov     r5, r4, lsr #4
    add     r6, r0, r5, lsl #2
    ldr     r6, [r6, #SKY]
    mov     r7, r5, lsl #4
    cmp     r7, r3
    movlt   r7, r3                  // the section's last open layer
    cmp     r6, #0
    beq     .Lstop
    and     r8, r4, #15
    add     r6, r6, r8, lsl #7
    add     r6, r6, r1, lsr #1
    sub     r8, r4, r7
1:  str     r9, [r6], #-128
    subs    r8, r8, #1
    bpl     1b
    sub     r4, r7, #1
    cmp     r4, r3
    bge     .Lopen

    // r4: the layer below them.
    cmp     r4, #0
    beq     .LnextWord
    mov     r5, r4, lsr #4
    ldr     r6, [r0, r5, lsl #2]
    cmp     r6, #0
    beq     .Lstop
    and     r7, r4, #15
    add     r6, r6, r7, lsl #8
    add     r6, r6, r1
    mov     r9, #0
.Lcolumn:
    add     r7, r2, r9, lsl #1
    ldrsh   r7, [r7]
    cmp     r7, r3
    bne     .Ldescend
    ldrb    r8, [r6, r9]
    ldr     r8, [r11, r8, lsl #2]
    cmp     r8, #15
    blt     .Ldescend
.LnextColumn:
    add     r9, r9, #1
    cmp     r9, #8
    bne     .Lcolumn
.LnextWord:
    add     r1, r1, #8
    add     r2, r2, #16
    b       .Lword

.Lstop:
    str     r5, [r0, #MISSING]
    mov     r0, r1, lsr #3
    add     sp, sp, #4
    ldmfd   sp!, {r4-r11, pc}

// Column r1 + r9 from layer r4 down, its height in r7.
.Ldescend:
    stmfd   sp!, {r1-r4, r6, r9, r12}
    add     r1, r1, r9
    mov     r2, r4                  // y
    mov     r3, #15                 // light
    and     r12, r1, #1
    mov     r12, r12, lsl #2
    mov     lr, #15
    mov     lr, lr, lsl r12
.Lsection:
    mov     r5, r2, lsr #4
    add     r8, r0, r5, lsl #2
    ldr     r6, [r8, #IDS]
    ldr     r8, [r8, #SKY]
    cmp     r6, #0
    beq     .Lmissing
    and     r4, r2, #15
    add     r6, r6, r4, lsl #8
    add     r6, r6, r1              // the cell's id
    cmp     r8, #0
    addne   r8, r8, r4, lsl #7
    addne   r8, r8, r1, lsr #1      // its byte of light
.Lcell:
    cmp     r2, r7
    bge     2f
    ldrb    r9, [r6]
    ldr     r9, [r11, r9, lsl #2]
    subs    r3, r3, r9
    ble     .Ldark
2:  cmp     r8, #0
    beq     .Lmissing
    ldrb    r9, [r8]
    bic     r9, r9, lr
    orr     r9, r9, r3, lsl r12
    strb    r9, [r8], #-128
    sub     r6, r6, #256
    subs    r2, r2, #1
    beq     .Ldark
    subs    r4, r4, #1
    bpl     .Lcell
    b       .Lsection
.Ldark:
    ldmfd   sp!, {r1-r4, r6, r9, r12}
    b       .LnextColumn
.Lmissing:
    ldmfd   sp!, {r1-r4, r6, r9, r12}
    b       .Lstop
    .size dsiSkyWords, . - dsiSkyWords
