// Cave carving (MapGenCaves.cpp, carveCaveNodeQ16()): the columns of a
// node's ellipsoid, in ARM.
//
//   void dsiCaveCarve(DsiCaveCarve *carve)
//
// Each column of the box (x rows of z columns) inside the node's circle:
// its half height from the math unit's 64-bit square root (the parameter's
// two words written with one store multiple, the 64-bit mode set once a
// call), clamped like the C loop's, then its voxels from the top down:
// stone, dirt or grass (one tst against a mask of the three IDs) become air
// -- lava below y = 10 -- and, once grass went, dirt right under a carved
// voxel takes the biome's top block (carve->topBlock(carve, column), the
// one call out). Columns that stay above y = 10 and meet no grass, nearly
// all, take the short loop. The C loop spent ~65 instructions a column
// around its square root and ~12 a voxel; this ~30 and 5 (9 for a voxel
// carved).

    .syntax unified
    .arm

    // DsiCaveCarve (MapGenCaves.cpp)
    .equ C_BLOCKS, 0
    .equ C_ROWDX, 4         // (minX << 16) + 32768 - x: the first row's dx, Q16
    .equ C_ROWS, 8
    .equ C_FIRSTCOL, 12     // the first column's voxel 0 + 1
    .equ C_COLUMNS, 16
    .equ C_RSQ, 20          // (radius >> 8)^2
    .equ C_ZSQ, 24          // the first column's dz^2
    .equ C_YHALF, 28        // y - 32768
    .equ C_VSCALE, 32
    .equ C_TOPMAX, 36       // maxY - 1
    .equ C_BOTTOM1, 40      // the lowest bottom - 1
    .equ C_CARVABLE, 44     // 1 << stone | 1 << dirt | 1 << grass
    .equ C_GRASS, 48
    .equ C_DIRT, 52
    .equ C_LAVA, 56
    .equ C_TOPBLOCK, 60     // int topBlock(const DsiCaveCarve *, int column)

    // the frame
    .equ F_CARVE, 0
    .equ F_BOTTOM1, 4
    .equ F_ROWDX, 8
    .equ F_ROWS, 12
    .equ F_ROWCOL, 16
    .equ FRAME, 28          // with the nine registers: 64 bytes

    .section .text.dsiCaveCarve, "ax", %progbits
    .align 2
    .global dsiCaveCarve
    .type dsiCaveCarve, %function
dsiCaveCarve:
    push    {r4-r11, lr}
    sub     sp, sp, #FRAME
    str     r0, [sp, #F_CARVE]
    ldr     r5, =0x040002B8         // REG_SQRT_PARAM (REG_SQRTCNT - 8, result - 4)
    mov     r1, #1                  // SQRT_64
    strh    r1, [r5, #-8]
    ldr     r6, [r0, #C_YHALF]
    ldr     r7, [r0, #C_VSCALE]
    ldr     r8, [r0, #C_TOPMAX]
    ldr     r9, [r0, #C_GRASS]
    ldr     r10, [r0, #C_CARVABLE]
    mov     r11, #1
    ldr     r1, [r0, #C_BOTTOM1]
    ldr     r2, [r0, #C_ROWDX]
    ldr     r3, [r0, #C_ROWS]
    ldr     r4, [r0, #C_BLOCKS]
    ldr     r12, [r0, #C_FIRSTCOL]
    str     r1, [sp, #F_BOTTOM1]
    str     r2, [sp, #F_ROWDX]
    str     r3, [sp, #F_ROWS]
    add     r4, r4, r12
    str     r4, [sp, #F_ROWCOL]
.Lrow:
    // r0 columns left, r1 the row's r^2 - dx^2, r2 dz^2, r4 the column
    ldr     lr, [sp, #F_CARVE]
    ldr     r3, [sp, #F_ROWDX]
    ldr     r12, [lr, #C_RSQ]
    mov     r3, r3, asr #8
    mul     r1, r3, r3
    subs    r1, r12, r1
    ble     .Lrownext
    ldr     r0, [lr, #C_COLUMNS]
    ldr     r2, [lr, #C_ZSQ]
    ldr     r4, [sp, #F_ROWCOL]
.Lcolumn:
    ldr     r3, [r2], #4
    subs    r3, r1, r3              // r^2 - dx^2 - dz^2 (Q16 of blocks^2)
    ble     .Lnext
    mov     r12, r3, lsl #16
    mov     lr, r3, lsr #16
    stmia   r5, {r12, lr}           // sqrt(remaining << 16)
1:  ldrh    r12, [r5, #-8]
    tst     r12, #0x8000            // SQRT_BUSY
    bne     1b
    ldr     r12, [r5, #-4]
    smull   r3, lr, r12, r7
    mov     r3, r3, lsr #16
    orr     r3, r3, lr, lsl #16     // extent: mulQ16(root, verticalScale)
    add     r12, r6, r3
    mov     r12, r12, asr #16       // top: (y + extent - 32768) >> 16
    cmp     r12, r8
    movgt   r12, r8
    sub     r3, r6, r3
    mov     r3, r3, asr #16         // (y - extent - 32768) >> 16
    ldr     lr, [sp, #F_BOTTOM1]
    cmp     r3, lr
    movlt   r3, lr                  // bottom - 1
    subs    lr, r12, r3             // the voxels
    ble     .Lnext
    cmp     r3, #9                  // one below y = 10 (lava): in C
    add     r3, r4, r12             // the top voxel's byte (index top + 1)
    blt     .Lslow
.Lvoxel:
    ldrb    r12, [r3], #-1
    tst     r10, r11, lsl r12       // stone, dirt or grass
    bne     .Lhit
    subs    lr, lr, #1
    bne     .Lvoxel
.Lnext:
    add     r4, r4, #128
    subs    r0, r0, #1
    bne     .Lcolumn
.Lrownext:
    ldr     r3, [sp, #F_ROWDX]
    ldr     r12, [sp, #F_ROWCOL]
    ldr     lr, [sp, #F_ROWS]
    add     r3, r3, #0x10000
    add     r12, r12, #2048
    subs    lr, lr, #1
    str     r3, [sp, #F_ROWDX]
    str     r12, [sp, #F_ROWCOL]
    str     lr, [sp, #F_ROWS]
    bne     .Lrow
    add     sp, sp, #FRAME
    pop     {r4-r11, pc}

.Lhit:
    cmp     r12, r9                 // grass: the rest of the column below
    beq     .Lgrass
    mov     r12, #0
    strb    r12, [r3, #1]
    subs    lr, lr, #1
    bne     .Lvoxel
    b       .Lnext
.Lgrass:
    add     r3, r3, #1              // read it again below
.Lslow:
    // r3: the voxel (not read yet), lr voxels from it down. Lava below
    // y = 10: under r0 (one below the voxel just read, as r3 is then).
    push    {r0-r3}
    add     r0, r4, #9
    ldr     r2, [sp, #16 + F_CARVE]
    ldr     r1, [r2, #C_DIRT]
    ldr     r2, [r2, #C_LAVA]
.Lplain:                            // no grass removed yet
    ldrb    r12, [r3], #-1
    tst     r10, r11, lsl r12
    beq     .Lplainnext
    cmp     r3, r0
    strbcc  r2, [r3, #1]            // y < 10: lava
    bcc     .Lplainnext
    cmp     r12, r9
    mov     r12, #0
    strb    r12, [r3, #1]
    beq     .Lbelow                 // it was grass
.Lplainnext:
    subs    lr, lr, #1
    bne     .Lplain
    b       .Lslowdone
.Lbelow:
    // Carved with grass removed: dirt right under it takes the top block.
    ldrb    r12, [r3]
    cmp     r12, r1
    bne     .Lgrassnext
    push    {r0-r3, r12, lr}
    ldr     r0, [sp, #24 + 16 + F_CARVE]
    ldr     r1, [r0, #C_BLOCKS]
    ldr     r12, [r0, #C_TOPBLOCK]
    sub     r1, r3, r1
    mov     r1, r1, lsr #7          // its column, x * 16 + z
    blx     r12
    ldr     r3, [sp, #12]
    strb    r0, [r3]
    pop     {r0-r3, r12, lr}
.Lgrassnext:
    subs    lr, lr, #1
    beq     .Lslowdone
.Lgrassed:                          // grass removed above
    ldrb    r12, [r3], #-1
    tst     r10, r11, lsl r12
    beq     .Lgrassnext
    cmp     r3, r0
    strbcc  r2, [r3, #1]
    bcc     .Lgrassnext
    mov     r12, #0
    strb    r12, [r3, #1]
    b       .Lbelow
.Lslowdone:
    pop     {r0-r3}
    b       .Lnext
    .ltorg
    .size dsiCaveCarve, . - dsiCaveCarve
