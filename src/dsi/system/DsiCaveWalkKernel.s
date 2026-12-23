// Cave tunnels (MapGenCaves.cpp, walkCaveSegmentFixed()): the steps of a
// fixed-point segment walk, in ARM with the walk's state in registers.
//
//   int dsiCaveWalk<Emit><Variant>(DsiCaveWalk *walk)
//
// The very arithmetic of the C loop it replaced: Q16 sines (caveSinQ16()
// values), the six 24-bit draws of the LCG held shifted left by 16 (a 64-bit
// wrap), nextInt(4) == 0 as the state's top two bits, radius 1.5 +
// mulQ16(sin(step * pi / endStep), width). Runs walk->step up to
// walk->endStep; returns 1 when it stopped at walk->branchAt (that step's
// draws done, walk->step == branchAt), else 0 (walk->step == endStep). The
// position, angles, velocities, LCG state and output pointer are written
// back either way.
//
// Emit: Boxes writes each node's CaveNodeBox (block x, z, twice the radius;
// 8 bytes) for recordCaveNodeFixed(); Nodes the whole CaveNodeRecord (24
// bytes) for walkedNodes().
// Variant: 0 / 1 (DSi): one- / two-block steps, sines from g_caveSineTurn
// (16-byte entries {sin, cos} x {64 * value + rounding, slope}: one load
// multiple and two multiply-adds an angle). dsiCaveWalkQ (plain DS): the
// step shift and the output kind from the walk, sines from the 1 KB
// quarter-wave table (the fold in a dozen instructions; no 16 KB table in
// the DS's 4 MB).
//
// The C loop kept the position, angles and draws on the stack and built the
// LCG multiplier's high word with a mov each draw.

    .syntax unified
    .arm

    // DsiCaveWalk (MapGenCaves.cpp)
    .equ W_X, 0
    .equ W_Y, 4
    .equ W_Z, 8
    .equ W_YAW, 12
    .equ W_PITCH, 16
    .equ W_YAWVEL, 20
    .equ W_PITCHVEL, 24
    .equ W_LCGLO, 28
    .equ W_LCGHI, 32
    .equ W_STEP, 36
    .equ W_END, 40
    .equ W_BRANCH, 44
    .equ W_DECAY, 48
    .equ W_SCALE, 52
    .equ W_WIDTH, 56
    .equ W_SKIP, 60
    .equ W_SINE, 64
    .equ W_OUT, 68
    .equ W_SHIFT, 72
    .equ W_RECORDS, 76

    // The frame: what a step reads but does not keep in a register.
    .equ F_W, 0
    .equ F_Y, 4
    .equ F_STEP, 8
    .equ F_END, 12
    .equ F_BRANCH, 16
    .equ F_DECAY, 20
    .equ F_SCALE, 24
    .equ F_WIDTH, 28
    .equ F_SKIP, 32
    .equ F_SINE, 36
    .equ F_OUT, 40
    .equ F_SHIFT, 44
    .equ F_RECORDS, 48
    .equ FRAME, 52                      // + 9 saved registers: 88, 8-aligned

    // One LCG step on the state << 16, low word in \lo, high word in r11:
    // state * 0x5DEECE66D + (11 << 16) mod 2^64 into \out (the new low word)
    // and r11, with r0 = 0xDEECE66D (the multiplier's low word; its high
    // word 5 is a shift and an add). The 2^32 terms and the addend are the
    // accumulator umlal adds low * r0 to. \out != \lo: the six draws of a
    // step alternate the low word between r10 and r2 (back in r10 after six).
    .macro LCG_STEP lo, out
    add     \out, \lo, \lo, lsl #2      // low * 5
    mla     r11, r0, r11, \out          // + high * 0xDEECE66D
    mov     \out, #0xB0000
    umlal   \out, r11, \lo, r0          // + low * 0xDEECE66D, 64-bit
    .endm

    // caveSinQ16(\idx) into \out (\out may be \idx) from the quarter-wave
    // table at r0: j = idx & 0x3fff, mirrored in odd quadrants, linear
    // between T[j >> 6] and the next, negated in the second half turn.
    // r2, r3, lr: scratch.
    .macro SINE_QUARTER idx, out
    mov     r2, \idx, lsl #18
    mov     r2, r2, lsr #18
    tst     \idx, #0x4000
    rsbne   r2, r2, #0x4000
    mov     r3, r2, lsr #6
    add     r3, r0, r3, lsl #2
    ldmia   r3, {r3, lr}
    and     r2, r2, #63
    sub     lr, lr, r3
    mul     lr, r2, lr
    tst     \idx, #0x8000
    add     \out, r3, lr, asr #6
    rsbne   \out, \out, #0
    .endm

    // \dst += \src << the step shift: 0, 1, or (2) the walk's, through \tmp.
    .macro SHIFT_ADD dst, src, tmp, shift
    .if \shift == 2
    ldr     \tmp, [sp, #F_SHIFT]
    add     \dst, \dst, \src, lsl \tmp
    .elseif \shift == 1
    add     \dst, \dst, \src, lsl #1
    .else
    add     \dst, \dst, \src
    .endif
    .endm

    // \dst = mulQ16(\a, \b): (a * b) >> 16, 32 bits. \lo, \hi: scratch.
    .macro MUL_Q16 dst, a, b, lo, hi
    smull   \lo, \hi, \a, \b
    mov     \lo, \lo, lsr #16
    orr     \dst, \lo, \hi, lsl #16
    .endm

    // A node out at r3 (advanced): x in r4, z in r5, radius in r12, the step
    // in r1. The box: x >> 16, z >> 16, radius >> 15 (16-bit each), 8 bytes.
    .macro EMIT_BOX
    mov     r2, r4, asr #16
    strh    r2, [r3]
    mov     r2, r5, asr #16
    strh    r2, [r3, #2]
    mov     r2, r12, asr #15
    strh    r2, [r3, #4]
    add     r3, r3, #8
    .endm

    // The record: xq, yq, zq, radiusQ, then the 16-bit remaining
    // ((endStep - step) << s, positive), relBlockX, relBlockZ and
    // twiceRadius as two words (the high halves of x, z and radius << 1).
    .macro EMIT_RECORD shift
    ldr     r2, [sp, #F_Y]
    str     r4, [r3]
    str     r2, [r3, #4]
    str     r5, [r3, #8]
    str     r12, [r3, #12]
    ldr     r2, [sp, #F_END]
    sub     r2, r2, r1
    .if \shift == 2
    ldr     r0, [sp, #F_SHIFT]
    mov     r2, r2, lsl r0
    .elseif \shift == 1
    mov     r2, r2, lsl #1
    .endif
    mov     r0, r4, lsr #16
    orr     r2, r2, r0, lsl #16
    str     r2, [r3, #16]
    mov     r2, r5, lsr #16
    mov     r0, r12, lsr #15
    orr     r2, r2, r0, lsl #16
    str     r2, [r3, #20]
    add     r3, r3, #24
    .endm

    // rec: 0 boxes, 1 records, 2 either (walk->records).
    .macro CAVE_WALK name, tab, shift, rec
    .section .text.\name, "ax", %progbits
    .align 2
    .global \name
    .type \name, %function
\name:
    stmfd   sp!, {r4-r11, lr}
    sub     sp, sp, #FRAME
    str     r0, [sp, #F_W]
    // r4 x, r5 z, r6 yaw, r7 pitch, r8 yaw velocity, r9 pitch velocity,
    // r10/r11 the LCG state; r0-r3, r12, lr: scratch.
    ldr     r4, [r0, #W_X]
    ldr     r5, [r0, #W_Z]
    ldr     r6, [r0, #W_YAW]
    ldr     r7, [r0, #W_PITCH]
    ldr     r8, [r0, #W_YAWVEL]
    ldr     r9, [r0, #W_PITCHVEL]
    ldr     r10, [r0, #W_LCGLO]
    ldr     r11, [r0, #W_LCGHI]
    ldr     r1, [r0, #W_Y]
    str     r1, [sp, #F_Y]
    ldr     r1, [r0, #W_BRANCH]
    str     r1, [sp, #F_BRANCH]
    ldr     r1, [r0, #W_DECAY]
    str     r1, [sp, #F_DECAY]
    ldr     r1, [r0, #W_SCALE]
    str     r1, [sp, #F_SCALE]
    ldr     r1, [r0, #W_WIDTH]
    str     r1, [sp, #F_WIDTH]
    ldr     r1, [r0, #W_SKIP]
    str     r1, [sp, #F_SKIP]
    ldr     r1, [r0, #W_SINE]
    str     r1, [sp, #F_SINE]
    ldr     r1, [r0, #W_OUT]
    str     r1, [sp, #F_OUT]
    ldr     r1, [r0, #W_SHIFT]
    str     r1, [sp, #F_SHIFT]
    .if \rec == 2
    ldr     r1, [r0, #W_RECORDS]
    str     r1, [sp, #F_RECORDS]
    .endif
    ldr     r2, [r0, #W_END]
    str     r2, [sp, #F_END]
    ldr     r1, [r0, #W_STEP]
    str     r1, [sp, #F_STEP]
    mov     r0, #0
    cmp     r1, r2
    bge     .L\name\()_done

.L\name\()_step:
    // The sine indices: floatToInt(angle * 10430.378) as (angle * 683565253) >> 32.
    ldr     r3, .L\name\()_kIndex
    smull   r2, r1, r7, r3              // r1: the pitch's
    smull   r2, r12, r6, r3             // r12: the yaw's
    ldr     r0, [sp, #F_SINE]
    .if \tab == 0
    // Entry (index >> 6) & 1023, f = index & 63: 64 * sin = base + slope * f.
    mov     r2, r1, lsl #16
    mov     r2, r2, lsr #22
    add     r2, r0, r2, lsl #4
    and     r1, r1, #63
    ldmia   r2, {r0, r2, r3, lr}
    mla     r0, r2, r1, r0              // 64 * sin(pitch)
    mla     r3, lr, r1, r3              // 64 * cos(pitch)
    ldr     r2, [sp, #F_Y]
    .if \shift == 0
    add     r2, r2, r0, asr #6          // y += sin(pitch)
    .else
    mov     r0, r0, asr #6
    SHIFT_ADD r2, r0, lr, \shift
    .endif
    str     r2, [sp, #F_Y]
    mov     r1, r3, asr #6              // r1: cos(pitch)
    ldr     r0, [sp, #F_SINE]
    mov     r2, r12, lsl #16
    mov     r2, r2, lsr #22
    add     r2, r0, r2, lsl #4
    and     r12, r12, #63
    ldmia   r2, {r0, r2, r3, lr}
    mla     r0, r2, r12, r0             // 64 * sin(yaw)
    mla     r3, lr, r12, r3             // 64 * cos(yaw)
    mov     r0, r0, asr #6
    mov     r3, r3, asr #6
    MUL_Q16 r2, r3, r1, r2, lr          // x += mulQ16(cos(yaw), cos(pitch))
    SHIFT_ADD r4, r2, lr, \shift
    MUL_Q16 r2, r0, r1, r2, lr          // z += mulQ16(sin(yaw), cos(pitch))
    SHIFT_ADD r5, r2, lr, \shift
    .else
    SINE_QUARTER r1, r3                 // sin(pitch)
    ldr     r2, [sp, #F_Y]
    SHIFT_ADD r2, r3, lr, \shift        // y += it
    str     r2, [sp, #F_Y]
    add     r1, r1, #0x4000
    SINE_QUARTER r1, r1                 // r1: cos(pitch)
    SINE_QUARTER r12, r3                // sin(yaw)
    MUL_Q16 r2, r3, r1, r2, lr          // z += mulQ16(sin(yaw), cos(pitch))
    SHIFT_ADD r5, r2, lr, \shift
    add     r12, r12, #0x4000
    SINE_QUARTER r12, r3                // cos(yaw)
    MUL_Q16 r2, r3, r1, r2, lr          // x += mulQ16(cos(yaw), cos(pitch))
    SHIFT_ADD r4, r2, lr, \shift
    .endif

    // pitch = mulQ16(pitch, decay) + (mulQ16(pitch velocity, 6554) << s);
    // yaw += mulQ16(yaw velocity, 6554) << s.
    ldr     r0, [sp, #F_DECAY]
    MUL_Q16 r7, r7, r0, r2, r3
    ldr     r0, .L\name\()_kTenth
    .if \shift == 2
    ldr     r12, [sp, #F_SHIFT]
    MUL_Q16 r2, r9, r0, r2, r3
    add     r7, r7, r2, lsl r12
    MUL_Q16 r2, r8, r0, r2, r3
    add     r6, r6, r2, lsl r12
    .else
    MUL_Q16 r2, r9, r0, r2, r3
    SHIFT_ADD r7, r2, r3, \shift
    MUL_Q16 r2, r8, r0, r2, r3
    SHIFT_ADD r6, r2, r3, \shift
    .endif
    // pitch velocity = mulQ16(it, 58982); yaw velocity = 3 * it >> 2
    ldr     r0, .L\name\()_kNineTenths
    MUL_Q16 r9, r9, r0, r2, r3
    add     r8, r8, r8, lsl #1
    mov     r8, r8, asr #2

    // (nextFloat() - nextFloat()) * nextFloat() * 2 into the pitch velocity,
    // * 4 into the yaw's: 24-bit draws (the state's top 24 bits), the product
    // >> 31 and >> 30.
    ldr     r0, .L\name\()_kLcg
    LCG_STEP r10, r2
    mov     r3, r11, lsr #8
    LCG_STEP r2, r10
    sub     r3, r3, r11, lsr #8
    LCG_STEP r10, r2
    mov     r1, r11, lsr #8
    smull   lr, r12, r3, r1
    mov     r1, lr, lsr #31
    orr     r1, r1, r12, lsl #1
    add     r9, r9, r1
    LCG_STEP r2, r10
    mov     r3, r11, lsr #8
    LCG_STEP r10, r2
    sub     r3, r3, r11, lsr #8
    LCG_STEP r2, r10
    mov     r1, r11, lsr #8
    smull   lr, r12, r3, r1
    mov     r1, lr, lsr #30
    orr     r1, r1, r12, lsl #2
    add     r8, r8, r1

    ldr     r1, [sp, #F_STEP]
    ldr     r2, [sp, #F_BRANCH]
    cmp     r1, r2
    beq     .L\name\()_branched
    .if \shift != 1
    // (Two-block steps are Breeze's, which carves every node.)
    ldr     r2, [sp, #F_SKIP]
    cmp     r2, #0
    beq     .L\name\()_node
    // nextInt(4) == 0: no node this step.
    LCG_STEP r10, r2
    mov     r10, r2
    movs    r2, r11, lsr #30
    beq     .L\name\()_next
    .endif

.L\name\()_node:
    // radius = 1.5 + mulQ16(sin((step * scale) >> 16), width): the index is
    // under 0x8000 (the first half turn), into r12.
    ldr     r2, [sp, #F_SCALE]
    ldr     r0, [sp, #F_SINE]
    .if \tab == 0
    mul     r3, r1, r2
    mov     r3, r3, lsr #16
    mov     r2, r3, lsr #6
    add     r2, r0, r2, lsl #4
    ldmia   r2, {r2, r12}               // 64 * sin at the entry, slope
    and     r3, r3, #63
    mla     r2, r12, r3, r2
    mov     r2, r2, asr #6
    ldr     r3, [sp, #F_WIDTH]
    MUL_Q16 r12, r2, r3, r12, lr
    .else
    mul     r12, r1, r2
    mov     r12, r12, lsr #16
    SINE_QUARTER r12, r12
    ldr     r3, [sp, #F_WIDTH]
    MUL_Q16 r12, r12, r3, r2, lr
    .endif
    add     r12, r12, #0x18000
    ldr     r3, [sp, #F_OUT]
    .if \rec == 2
    ldr     r2, [sp, #F_RECORDS]
    cmp     r2, #0
    bne     .L\name\()_record
    EMIT_BOX
    b       .L\name\()_emitted
.L\name\()_record:
    EMIT_RECORD \shift
.L\name\()_emitted:
    .elseif \rec == 1
    EMIT_RECORD \shift
    .else
    EMIT_BOX
    .endif
    str     r3, [sp, #F_OUT]

.L\name\()_next:
    add     r1, r1, #1
    ldr     r2, [sp, #F_END]
    str     r1, [sp, #F_STEP]
    cmp     r1, r2
    blt     .L\name\()_step
    mov     r0, #0
    b       .L\name\()_done

.L\name\()_branched:
    mov     r0, #1

.L\name\()_done:
    ldr     r1, [sp, #F_W]
    str     r4, [r1, #W_X]
    str     r5, [r1, #W_Z]
    str     r6, [r1, #W_YAW]
    str     r7, [r1, #W_PITCH]
    str     r8, [r1, #W_YAWVEL]
    str     r9, [r1, #W_PITCHVEL]
    str     r10, [r1, #W_LCGLO]
    str     r11, [r1, #W_LCGHI]
    ldr     r2, [sp, #F_Y]
    str     r2, [r1, #W_Y]
    ldr     r2, [sp, #F_STEP]
    str     r2, [r1, #W_STEP]
    ldr     r2, [sp, #F_OUT]
    str     r2, [r1, #W_OUT]
    add     sp, sp, #FRAME
    ldmfd   sp!, {r4-r11, pc}

.L\name\()_kIndex:
    .word   683565253                   // 10430.378 * 2^16
.L\name\()_kTenth:
    .word   6554                        // 0.1
.L\name\()_kNineTenths:
    .word   58982                       // 0.9
.L\name\()_kLcg:
    .word   0xDEECE66D
    .size \name, . - \name
    .endm

    // DSi (g_caveSineTurn): one-block steps, two-block steps (Breeze).
    CAVE_WALK dsiCaveWalkBoxes0, 0, 0, 0
    CAVE_WALK dsiCaveWalkBoxes1, 0, 1, 0
    CAVE_WALK dsiCaveWalkNodes0, 0, 0, 1
    CAVE_WALK dsiCaveWalkNodes1, 0, 1, 1
    // Plain DS (g_caveSine): the walk's step shift, boxes or records (one
    // function: ~1 KB less resident code for a compare a node).
    CAVE_WALK dsiCaveWalkQ, 1, 2, 2
