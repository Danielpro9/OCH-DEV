// Adler-32 over 64-byte blocks: the bulk of zlib's adler32_z()
// (external/zlib/adler32.c), which deflate runs over every byte a chunk save
// compresses, and inflate over every byte a chunk load or a PNG decode
// inflates (both check the stream's Adler-32).
//
// zlib's loop goes a byte at a time: load, add, add -- ~4.3 ARM instructions
// a byte as compiled, and in the emulator profile 17% of a chunk save's
// compression. This reads a word at a time and keeps the four byte positions
// in 16-bit lanes of two registers (bytes 0 and 2 in one, 1 and 3 in the
// other), with a running total of each lane for the position weights: 6
// instructions a word (1.5 a byte), and a 14-instruction fold every 16 words.
//
// Same sums, exactly. For a block of n = 16 words, byte b(j,p) being byte p
// of word j (offset k = 4j + p, N = 64 bytes), the byte loop computes
//   a'    = a + sum(b)
//   sum2' = sum2 + N*a + sum(b(j,p) * (N - k)),   N - k = 4(n - j) - p.
// With A_p = sum_j b(j,p) and T_p = sum_j (n - j) b(j,p) -- the running total
// of the lane sums, added once a word --
//   sum(b(j,p) * (N - k)) = 4 (T_0 + T_1 + T_2 + T_3) - (A_1 + 2 A_2 + 3 A_3).
// Lane bounds: A_p <= 16 * 255 = 4080, T_p <= 255 * (16 * 17 / 2) = 34680 <
// 65536, so no lane ever carries into its neighbour. The caller reduces
// modulo 65521 at most every NMAX (5552) bytes, as zlib does, so the 32-bit
// sums cannot wrap between reductions; the fold's intermediate sum2 may run
// past 2^32 by at most the P term it then subtracts, which modular
// arithmetic undoes exactly.
//
// uint64_t dsiAdler32Blocks(uint32_t a, uint32_t sum2, const uint8_t *buf,
//                           uint32_t blocks)
//   buf word aligned, blocks >= 1. Returns a in r0 and sum2 in r1, both
//   unreduced.

    .syntax unified
    .arm

// Word \v (bytes 0..3) into the lanes: r5 = s0 (bytes 0 and 2), r6 = s1
// (bytes 1 and 3), r7/r8 their running totals. r4 = 0x00FF00FF.
.macro ADLER_WORD v
    and     lr, r4, \v, lsr #8
    and     \v, \v, r4
    add     r6, r6, lr
    add     r5, r5, \v
    add     r8, r8, r6
    add     r7, r7, r5
.endm

// The first word of a block starts the four sums instead of adding to them.
.macro ADLER_FIRST_WORD v
    and     r6, r4, \v, lsr #8
    and     r5, \v, r4
    mov     r8, r6
    mov     r7, r5
.endm

    .section .text.dsiAdler32Blocks, "ax", %progbits
    .align 2
    .global dsiAdler32Blocks
    .type dsiAdler32Blocks, %function
dsiAdler32Blocks:
    push    {r4-r11, lr}
    mov     r4, #0xFF
    orr     r4, r4, #0x00FF0000
.Lblock:
    ldmia   r2!, {r9-r12}
    ADLER_FIRST_WORD r9
    ADLER_WORD r10
    ADLER_WORD r11
    ADLER_WORD r12
    .rept 3
    ldmia   r2!, {r9-r12}
    ADLER_WORD r9
    ADLER_WORD r10
    ADLER_WORD r11
    ADLER_WORD r12
    .endr

    // sum2 += 64 * a (a as it was before this block)
    add     r1, r1, r0, lsl #6
    // sum2 += 4 * (T_0 + T_1 + T_2 + T_3), each lane <= 34680
    mov     r9, r7, lsr #16
    add     r9, r9, r8, lsr #16
    mov     r7, r7, lsl #16
    add     r9, r9, r7, lsr #16
    mov     r8, r8, lsl #16
    add     r9, r9, r8, lsr #16
    add     r1, r1, r9, lsl #2
    // r9 = (A_0 + A_1) | (A_2 + A_3) << 16, lanes <= 8160
    add     r9, r5, r6
    // sum2 -= 2 (A_2 + A_3): the low lane is < 2^15, so lsr #15 is exactly
    // twice the high lane
    sub     r1, r1, r9, lsr #15
    // a += A_0 + A_1 + A_2 + A_3 (the high lane of r9 + (r9 << 16))
    add     r9, r9, r9, lsl #16
    add     r0, r0, r9, lsr #16
    // sum2 -= A_1 + A_3 (the high lane of s1 + (s1 << 16))
    add     r6, r6, r6, lsl #16
    sub     r1, r1, r6, lsr #16

    subs    r3, r3, #1
    bne     .Lblock
    pop     {r4-r11, pc}
    .size dsiAdler32Blocks, . - dsiAdler32Blocks
