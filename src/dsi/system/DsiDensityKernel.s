// One lattice column of one octave of the 3D density noise (Java 1.2.5, Beta,
// Nether and End terrain): the inner part of
// NoiseGeneratorPerlin::dsiAddDensityOctave().
//
//   void dsiDensityColumn(DsiDensityCtx *ctx, int32 x4, int32 z4, uint32 mask)
//
// mask: the samples wanted, bit y (y < 32), not zero. x4/z4: the column's
// fractions in the cell, Q16 times 4. The arithmetic is that of gradQ16() and
// lerpQ16(), bit for bit:
//  - a lerp a + ((t * (b - a)) >> 16) is taken from the high word of one
//    SMULL: t scaled by 2^14 and the difference by 4 (the gradients are kept
//    times 4), so nothing is shifted together from two registers;
//  - along z the scale is 2^16, which only fits a signed register below one
//    half: from there on the same value is written from the other end,
//    b + (((t - 1) * (b - a)) >> 16) -- the "far" loops;
//  - samples are found from the mask with CLZ, a run of samples in one cell
//    after another; a run's eight corner gradients use the fraction of its
//    first sample whether that one is wanted or not (the ctx's run table).
//
// ctx (offsets below; filled by dsiAddDensityOctave()):

    .syntax unified
    .arm

    .equ XZ0, 0             // int32 [4][16]: x and z part of the 16 gradients
    .equ XZ1, 64            // at the corners (0,0) (0,1) (1,0) (1,1)
    .equ XZ2, 128
    .equ XZ3, 192
    .equ GY, 256            // int32 [16]: their y coefficient
    .equ HASH, 320          // perm + p[cx], perm + p[cx + 1], perm + cz, fade(x) << 14
    .equ LOOP, 336          // &fadeY[k = 0], &out[y = 31], z factor << 16, shift
    .equ REST, 352          // the samples still to do
    .equ BITS, 356          // the current run's
    .equ INNER, 360         // the inner loop to use
    .equ RUNOF, 368         // uint8 [32]: run of sample y = 31 - k
    .equ RUNS, 400          // {mask, cell y, first fraction * 4, -} [32]

    .section .text.dsiDensityColumn, "ax", %progbits
    .align 2
    .global dsiDensityColumn
    .type dsiDensityColumn, %function

// table[h] = gx(h) x + gz(h) z: r1 = x, r2 = z, r3 = -x, r4 = -z, to r12.
.macro GRADS
    add     r5, r1, r2
    sub     r6, r2, r1
    sub     r7, r1, r2
    rsb     r8, r5, #0
    stmia   r12!, {r1, r3}
    stmia   r12!, {r1, r3}
    stmia   r12!, {r5, r6, r7, r8}
    str     r2, [r12], #4
    stmia   r12!, {r2, r4}
    str     r4, [r12], #4
    stmia   r12!, {r1, r2, r3, r4}
.endm

// \out = lerp(fade x, gradient(hash r9, corner table \ta), (r10, \tb)),
// times 4 when \x4 is 1 (the gradients are kept times 4: 4 * a + 4 * the
// step, the same bits as the value shifted left by 2).
.macro CORNERS out, ta, tb, x4
    and     r9, r9, #15
    and     r10, r10, #15
    add     r9, r0, r9, lsl #2
    add     r10, r0, r10, lsl #2
    ldr     r11, [r9, #GY]
    ldr     r9, [r9, #\ta]
    ldr     r12, [r10, #GY]
    ldr     r10, [r10, #\tb]
    mla     r9, r11, r6, r9
    mla     r10, r12, r6, r10
    sub     r10, r10, r9
    smull   r11, r12, r4, r10
    .if \x4
    add     \out, r9, r12, lsl #2
    .else
    add     \out, r12, r9, asr #2
    .endif
.endm

// The samples of one run: r0 = their bits, r1 = &fadeY[k = 0], r2 = &out[31],
// r3 = z factor << 16, r4 = shift, r5/r7 = corners z0: value at y0, (y1 - y0)
// * 4; lr/r8 = the same for z1.
.macro SAMPLES base, shift
    clz     r6, r0
    mov     r10, #0x80000000
    ldr     r9, [r1, r6, lsl #2]
    bics    r0, r0, r10, lsr r6
    smull   r10, r11, r9, r7
    smull   r10, r12, r9, r8
    add     r11, r11, r5
    add     r12, r12, lr
    sub     r9, r12, r11
    smull   r10, r9, r3, r9
    ldr     r10, [r2, -r6, lsl #2]
    add     r9, r9, \base
    add     r10, r10, r9, \shift r4
    str     r10, [r2, -r6, lsl #2]
.endm

dsiDensityColumn:
    push    {r0, r4-r11, lr}
    str     r3, [r0, #REST]
    mov     r12, r0
    rsb     r3, r1, #0
    rsb     r4, r2, #0
    GRADS
    sub     r2, r2, #0x40000
    rsb     r4, r2, #0
    GRADS
    add     r2, r2, #0x40000
    rsb     r4, r2, #0
    sub     r1, r1, #0x40000
    rsb     r3, r1, #0
    GRADS
    sub     r2, r2, #0x40000
    rsb     r4, r2, #0
    GRADS

.Lrun:
    ldr     r0, [sp]
    ldr     r12, [r0, #REST]
    cmp     r12, #0
    popeq   {r0, r4-r11, pc}
    clz     r11, r12
    add     r11, r11, r0
    ldrb    r11, [r11, #RUNOF]
    add     r1, r0, #HASH
    ldmia   r1, {r1, r2, r3, r4}
    add     r11, r0, r11, lsl #4
    ldr     r10, [r11, #RUNS]
    ldr     r5, [r11, #RUNS + 4]
    ldr     r6, [r11, #RUNS + 8]
    and     r9, r12, r10
    bic     r12, r12, r10
    str     r12, [r0, #REST]
    str     r9, [r0, #BITS]

    ldrb    r7, [r1, r5]!           // p[a + cy], p[a + cy + 1]
    ldrb    r1, [r1, #1]
    ldrb    r8, [r2, r5]!           // p[b + cy], p[b + cy + 1]
    ldrb    r2, [r2, #1]
    ldrb    r9, [r7, r3]!
    ldrb    r10, [r8, r3]!
    CORNERS r5, XZ0, XZ2, 0
    ldrb    r9, [r7, #1]
    ldrb    r10, [r8, #1]
    CORNERS lr, XZ1, XZ3, 0
    sub     r6, r6, #0x40000
    ldrb    r9, [r1, r3]!
    ldrb    r10, [r2, r3]!
    CORNERS r7, XZ0, XZ2, 1
    ldrb    r9, [r1, #1]
    ldrb    r10, [r2, #1]
    CORNERS r8, XZ1, XZ3, 1
    sub     r7, r7, r5, lsl #2      // (y1 - y0) * 4: y1 came times 4
    sub     r8, r8, lr, lsl #2

    add     r1, r0, #LOOP
    ldr     r12, [r0, #INNER]
    ldr     r0, [r0, #BITS]
    ldmia   r1, {r1, r2, r3, r4}
    bx      r12

    .global dsiDensityNearDown
dsiDensityNearDown:
    SAMPLES r11, asr
    bne     dsiDensityNearDown
    b       .Lrun
    .global dsiDensityNearUp
dsiDensityNearUp:
    SAMPLES r11, lsl
    bne     dsiDensityNearUp
    b       .Lrun
    .global dsiDensityFarDown
dsiDensityFarDown:
    SAMPLES r12, asr
    bne     dsiDensityFarDown
    b       .Lrun
    .global dsiDensityFarUp
dsiDensityFarUp:
    SAMPLES r12, lsl
    bne     dsiDensityFarUp
    b       .Lrun
    .size dsiDensityColumn, . - dsiDensityColumn
