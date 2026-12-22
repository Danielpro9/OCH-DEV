// A generated chunk's ids into its sections (Chunk::importGeneratedSections()),
// for every terrain. The generator's buffer is x << 11 | z << 7 | y, a section
// y << 8 | z << 4 | x: a 16 x 16 x 16 byte transpose, done here two sections
// (32 bytes of a column, a cache line) at a time.
//
//   unsigned dsiImportScan(const uint8_t *source)
//     Bit 0: the lower section holds a block; bit 1: the upper one.
//   void dsiImportSections(DsiChunkImport::Kernel *k)
//     Transposes the sections with a destination and adds up their counts.
//   int dsiColumnTops(const uint8_t *blocks, int height, const uint8_t *flags,
//                     int16_t *heightMap)
//     Each column's highest block below height (a multiple of 16) with bit 1
//     of its id's flags set, plus one, into heightMap (z << 4 | x), which is
//     left as it is without one; returns the largest value stored, or 0.
//
// For one z the 16 columns are copied to the stack (DTCM: read once from main
// RAM, whatever the cache's replacement does), then taken four rows at a time:
// 64 cells of one block are four stored rows of it; the rest goes through 4 x
// 4 byte transposes into four rows of 16 bytes. Rows are written four words at
// once, which main RAM takes as a burst.

    .syntax unified
    .arm

    .equ K_SOURCE, 0        // the pair's first cell (x = 0, z = 0)
    .equ K_IDS, 4           // [2]: ids of the lower and upper section, or null
    .equ K_COUNTS, 12       // per id: 1 + (ticks on load) << 16, 0 for air
    .equ K_TOTAL, 16        // [2]: their sums

    .equ ROWS, 512          // after the 16 columns of 8 words
    .equ V_KERNEL, ROWS + 64
    .equ V_SOURCE, V_KERNEL + 4
    .equ V_Z, V_KERNEL + 8
    .equ FRAME, V_KERNEL + 16

    .section .text.dsiImportScan, "ax", %progbits
    .align 2
    .global dsiImportScan
    .type dsiImportScan, %function
dsiImportScan:
    stmfd   sp!, {r4-r11, lr}
    mov     r12, #256
1:  ldmia   r0, {r4-r11}
    add     r0, r0, #128
    orr     r4, r4, r5
    orr     r6, r6, r7
    orr     r8, r8, r9
    orr     r10, r10, r11
    orr     r4, r4, r6
    orr     r8, r8, r10
    orrs    r5, r4, r8
    bne     2f
    subs    r12, r12, #1
    bne     1b
    mov     r0, #0
    ldmfd   sp!, {r4-r11, pc}

    // One half has a block: the other one alone, in the columns left.
2:  mov     r1, #1
    cmp     r4, #0
    moveq   r1, #2
    cmpne   r8, #0
    movne   r0, #3
    ldmfdne sp!, {r4-r11, pc}
    cmp     r1, #1
    addeq   r0, r0, #16
    b       4f
3:  ldmia   r0, {r4-r7}
    add     r0, r0, #128
    orr     r4, r4, r5
    orr     r6, r6, r7
    orrs    r4, r4, r6
    bne     5f
4:  subs    r12, r12, #1
    bne     3b
    mov     r0, r1
    ldmfd   sp!, {r4-r11, pc}
5:  mov     r0, #3
    ldmfd   sp!, {r4-r11, pc}
    .size dsiImportScan, . - dsiImportScan

// Adds the count of the four cells in \word (r7: the last word counted, r8:
// its count) to r6, 1 << \times times.
.macro COUNT word, times=0
    cmp     \word, r7
    movne   r7, \word
    blne    .Lcount
    add     r6, r6, r8, lsl #\times
.endm

// Columns 4\g .. 4\g + 3 of the four rows at r9.
.macro GROUP g
    ldr     r0, [r9, #\g * 128]
    ldr     r1, [r9, #\g * 128 + 32]
    ldr     r2, [r9, #\g * 128 + 64]
    ldr     r3, [r9, #\g * 128 + 96]
    cmp     r0, r0, ror #8
    cmpeq   r0, r1
    cmpeq   r0, r2
    cmpeq   r0, r3
    bne     1f
    str     r0, [sp, #ROWS + \g * 4]
    str     r0, [sp, #ROWS + \g * 4 + 16]
    str     r0, [sp, #ROWS + \g * 4 + 32]
    str     r0, [sp, #ROWS + \g * 4 + 48]
    COUNT   r0, 2
    b       2f
1:  // Byte k of r0..r3 is row k; swap the odd bytes, then the halves.
    eor     r5, r1, r0, lsr #8
    and     r5, r5, r4
    eor     r0, r0, r5, lsl #8
    eor     r1, r1, r5
    eor     r5, r3, r2, lsr #8
    and     r5, r5, r4
    eor     r2, r2, r5, lsl #8
    eor     r3, r3, r5
    eor     r5, r2, r0, lsr #16
    mov     r5, r5, lsl #16
    eor     r0, r0, r5
    eor     r2, r2, r5, lsr #16
    eor     r5, r3, r1, lsr #16
    mov     r5, r5, lsl #16
    eor     r1, r1, r5
    eor     r3, r3, r5, lsr #16
    str     r0, [sp, #ROWS + \g * 4]
    str     r1, [sp, #ROWS + \g * 4 + 16]
    str     r2, [sp, #ROWS + \g * 4 + 32]
    str     r3, [sp, #ROWS + \g * 4 + 48]
    COUNT   r0
    COUNT   r1
    COUNT   r2
    COUNT   r3
2:
.endm

// r0 against columns 4\g .. 4\g + 3 of the four rows.
.macro SAME g
    ldr     r1, [r9, #\g * 128]
    ldr     r2, [r9, #\g * 128 + 32]
    ldr     r3, [r9, #\g * 128 + 64]
    ldr     r5, [r9, #\g * 128 + 96]
    cmp     r0, r1
    cmpeq   r0, r2
    cmpeq   r0, r3
    cmpeq   r0, r5
    bne     .Lmixed
.endm

    .section .text.dsiImportSections, "ax", %progbits
    .align 2
    .global dsiImportSections
    .type dsiImportSections, %function
dsiImportSections:
    stmfd   sp!, {r4-r11, lr}
    sub     sp, sp, #FRAME
    ldr     r1, [r0, #K_SOURCE]
    mov     r2, #0
    str     r0, [sp, #V_KERNEL]
    str     r2, [r0, #K_TOTAL]
    str     r2, [r0, #K_TOTAL + 4]
.Lz:
    str     r1, [sp, #V_SOURCE]
    str     r2, [sp, #V_Z]
    mov     r0, sp
    .rept   16
    ldmia   r1, {r4-r11}
    add     r1, r1, #2048
    stmia   r0!, {r4-r11}
    .endr

    ldr     r0, [sp, #V_KERNEL]
    ldr     r10, [r0, #K_IDS]
    mov     r9, sp
.Lsection:
    // r9: the rows' words in the columns; r10: the section's ids.
    cmp     r10, #0
    beq     .LnextSection
    ldr     r12, [sp, #V_Z]
    ldr     r11, [r0, #K_COUNTS]
    add     r10, r10, r12, lsl #4
    mov     r4, #0xff
    orr     r4, r4, r4, lsl #16
    mov     r6, #0
    mov     r7, #0                  // four cells of air count 0
    mov     r8, #0
.Lrows:
    ldr     r0, [r9]
    ldr     r1, [r9, #32]
    ldr     r2, [r9, #64]
    ldr     r3, [r9, #96]
    cmp     r0, r0, ror #8
    cmpeq   r0, r1
    cmpeq   r0, r2
    cmpeq   r0, r3
    bne     .Lmixed
    SAME    1
    SAME    2
    SAME    3
    cmp     r0, #0                  // the ids start as air
    addeq   r10, r10, #1024
    beq     .LnextRows
    stmia   r10, {r0-r3}
    add     r10, r10, #256
    stmia   r10, {r0-r3}
    add     r10, r10, #256
    stmia   r10, {r0-r3}
    add     r10, r10, #256
    stmia   r10, {r0-r3}
    add     r10, r10, #256
    COUNT   r0, 4
.LnextRows:
    add     r9, r9, #4
    sub     r12, r9, sp
    tst     r12, #12
    bne     .Lrows

    ldr     r0, [sp, #V_KERNEL]
    tst     r12, #16                // set after the lower section
    addne   r1, r0, #K_TOTAL
    addeq   r1, r0, #K_TOTAL + 4
    ldr     r2, [r1]
    add     r2, r2, r6
    str     r2, [r1]
    b       .LsectionDone
.LnextSection:
    add     r9, r9, #16
    sub     r12, r9, sp
.LsectionDone:
    tst     r12, #16
    ldrne   r10, [r0, #K_IDS + 4]
    bne     .Lsection

    ldr     r1, [sp, #V_SOURCE]
    ldr     r2, [sp, #V_Z]
    add     r1, r1, #128
    add     r2, r2, #1
    cmp     r2, #16
    bne     .Lz
    add     sp, sp, #FRAME
    ldmfd   sp!, {r4-r11, pc}

.Lmixed:
    GROUP   0
    GROUP   1
    GROUP   2
    GROUP   3
    add     r12, sp, #ROWS
    .rept   4
    ldmia   r12!, {r0-r3}
    stmia   r10, {r0-r3}
    add     r10, r10, #256
    .endr
    b       .LnextRows

// r8 = the count of the four cells in r7.
.Lcount:
    and     r5, r7, #0xff
    ldr     r8, [r11, r5, lsl #2]
    cmp     r7, r7, ror #8
    moveq   r8, r8, lsl #2
    bxeq    lr
    mov     r5, r7, lsr #8
    and     r5, r5, #0xff
    ldr     r12, [r11, r5, lsl #2]
    mov     r5, r7, lsr #16
    and     r5, r5, #0xff
    ldr     r5, [r11, r5, lsl #2]
    add     r8, r8, r12
    mov     r12, r7, lsr #24
    ldr     r12, [r11, r12, lsl #2]
    add     r8, r8, r5
    add     r8, r8, r12
    bx      lr
    .size dsiImportSections, . - dsiImportSections

    .section .text.dsiColumnTops, "ax", %progbits
    .align 2
    .global dsiColumnTops
    .type dsiColumnTops, %function
dsiColumnTops:
    stmfd   sp!, {r4-r11, lr}
    mov     lr, #0
    mov     r11, #256
.Lcolumn:
    add     r12, r0, r1
1:  ldmdb   r12!, {r4-r7}
    orr     r8, r4, r5
    orr     r8, r8, r6
    orrs    r8, r8, r7
    bne     2f
    cmp     r12, r0
    bne     1b
    b       .LnextColumn
2:  // The highest block of the 16: its word, then its byte.
    sub     r9, r12, r0
    add     r9, r9, #15
    movs    r8, r7
    bne     3f
    sub     r9, r9, #4
    movs    r8, r6
    bne     3f
    sub     r9, r9, #4
    movs    r8, r5
    subeq   r9, r9, #4
    moveq   r8, r4
3:  clz     r10, r8
    bic     r10, r10, #7
    mov     r8, r8, lsl r10
    ldrb    r8, [r2, r8, lsr #24]
    sub     r9, r9, r10, lsr #3
    tst     r8, #2
    beq     5f
4:  add     r9, r9, #1
    strh    r9, [r3]
    cmp     r9, lr
    movgt   lr, r9
.LnextColumn:
    add     r3, r3, #2
    add     r0, r0, #2048
    subs    r11, r11, #1
    beq     6f
    tst     r11, #15
    subeq   r0, r0, #32768
    addeq   r0, r0, #128
    b       .Lcolumn
5:  // A flower, a torch...: cell by cell from there.
    subs    r9, r9, #1
    bmi     .LnextColumn
    ldrb    r8, [r0, r9]
    ldrb    r8, [r2, r8]
    tst     r8, #2
    beq     5b
    b       4b
6:  mov     r0, lr
    ldmfd   sp!, {r4-r11, pc}
    .size dsiColumnTops, . - dsiColumnTops
