// Breeze terrain (ChunkProviderGenerateBreeze.cpp): the stone, water and air of
// a chunk's 256 columns, every byte of the generation buffer once:
//
//   void dsiBreezeFill(uint32_t *blocks, const uint8_t *heights, uint32_t stone, uint32_t water)
//
// Column i (buffer order, x * 16 + z: 128 bytes from blocks + 32 * i) is stone for
// y = 0..heights[i], water for heights[i] < y <= 62 (below sea level 63) and air
// above. heights[i] is 1..120; stone and water are the block id in all four bytes
// (stone's id is not 0).
//
// Whole words only, four at a store where it can: a column is about 40
// instructions (computed jumps into runs of stmia/str instead of loops).

    .syntax unified
    .arm

    .section .text.dsiBreezeFill, "ax", %progbits
    .align 2
    .global dsiBreezeFill
    .type dsiBreezeFill, %function
dsiBreezeFill:
    stmfd   sp!, {r4-r11, lr}
    mov     r4, r2                  // r4-r7: stone
    mov     r5, r2
    mov     r6, r2
    mov     r7, r2
    mov     r8, #0                  // r8-r11: air
    mov     r9, #0
    mov     r10, #0
    mov     r11, #0
    add     lr, r1, #256
    str     lr, [sp, #-4]!          // the heights' end

.Lcolumn:
    ldrb    r2, [r1], #1
    add     r2, r2, #1              // n: stone bytes, 2..121
    mov     r12, r2, lsr #4         // whole 16-byte groups: 0..7
    rsb     r12, r12, #7
    add     pc, pc, r12, lsl #2     // into the run below, 7 - groups in
    nop
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    stmia   r0!, {r4-r7}
    tst     r2, #8
    stmiane r0!, {r4, r5}
    tst     r2, #4
    strne   r4, [r0], #4
    // r0: word n / 4, its low n % 4 bytes stone.
    and     r12, r2, #3
    mov     r12, r12, lsl #3
    rsb     r12, r12, #32
    mvn     lr, #0
    mov     lr, lr, lsr r12         // their mask (a shift by 32 gives 0)
    cmp     r2, #63
    bhs     .Lland

    // Sea (h < 62): water above the stone to y = 62, y = 63 air. p = n / 4 (0..15)
    // is the word with the stone's end; word 15 (y = 60..63) is water but its top.
    mov     r12, r2, lsr #2
    cmp     r12, #15
    biceq   r2, r3, #0xFF000000
    movne   r2, r3
    bic     r2, r2, lr
    and     lr, r4, lr
    orr     r2, r2, lr
    str     r2, [r0], #4
    bic     r2, r3, #0xFF000000     // word 15
    add     pc, pc, r12, lsl #2     // words p + 1 .. 14, then 15 (none for p = 15)
    nop
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r3, [r0], #4
    str     r2, [r0], #4
    stmia   r0!, {r8-r11}           // y = 64..127
    stmia   r0!, {r8-r11}
    stmia   r0!, {r8-r11}
    stmia   r0!, {r8-r11}
    b       .Lnext

    // Land (h >= 62): air above the stone, 32 - ceil(n / 4) words (1..16).
.Lland:
    ands    lr, r4, lr
    strne   lr, [r0], #4            // the stone's last word, if it has air
    add     r12, r2, #3
    mov     r12, r12, lsr #2
    rsb     r12, r12, #32
    mov     lr, r12, lsr #2
    rsb     lr, lr, #4
    add     pc, pc, lr, lsl #2
    nop
    stmia   r0!, {r8-r11}
    stmia   r0!, {r8-r11}
    stmia   r0!, {r8-r11}
    stmia   r0!, {r8-r11}
    tst     r12, #2
    stmiane r0!, {r8, r9}
    tst     r12, #1
    strne   r8, [r0], #4

.Lnext:
    ldr     r12, [sp]
    cmp     r1, r12
    bne     .Lcolumn
    add     sp, sp, #4
    ldmfd   sp!, {r4-r11, pc}
    .size dsiBreezeFill, . - dsiBreezeFill
