/*
 * The run-length deflate's inner loop (external/zlib/deflate.c, deflate_rle(),
 * every position with more than MAX_MATCH bytes of lookahead): a literal for
 * each byte that does not start a run of the byte before it, a distance-one
 * match for each run of three or more (up to MAX_MATCH, 258). The symbols, the
 * frequencies and the block ends are the C loop's; a run is counted four words
 * a load.
 *
 * void dsiRleKernel(struct { const Bytef *p; const Bytef *pend; uchf *sym;
 *     uchf *symend; ct_data *ltree; const uch *lcode; unsigned matches; } *st)
 * p (window + strstart, strstart > 0) moves on until p >= pend (lookahead
 * down to MAX_MATCH) or sym reaches symend (the block is full); p, sym and
 * matches (the distance-code-0 count) are written back.
 * ARMv4T-safe (no ARMv5 instructions); returns with bx.
 *
 * A naked ARM function in a C file rather than a .s file: on the plain DS the
 * code cache (scripts/ds_codecache.pl) only moves compiled code out of RAM, and
 * this runs only while a chunk is saved, next to deflate() in the same module.
 */

#if defined(ARM9) && defined(__NDS__)

void dsiRleKernel(void *st);

__attribute__((naked, noinline, noclone, target("arm")))
void dsiRleKernel(void *st)
{
    (void)st;
    __asm__ volatile(
        "    push    {r0, r4-r11, lr}\n"
        "    ldmia   r0, {r0-r6}\n"              /* p, pend, sym, symend, ltree, lcode, matches */
        "    cmp     r0, r1\n"
        "    bhs     .Lrle_done\n"
        ".Lrle_loop:\n"
        "    ldrb    r7, [r0]\n"                 /* c = p[0] */
        "    ldrb    r8, [r0, #-1]\n"            /* b = p[-1] */
        "    cmp     r7, r8\n"
        "    beq     .Lrle_maybe\n"
        ".Lrle_lit:\n"
        "    mov     r9, #0\n"
        "    strb    r9, [r2], #1\n"             /* dist 0 */
        "    add     r10, r4, r7, lsl #2\n"
        "    strb    r9, [r2], #1\n"
        "    ldrh    r9, [r10]\n"                /* dyn_ltree[c].Freq */
        "    strb    r7, [r2], #1\n"             /* c */
        "    add     r0, r0, #1\n"
        "    add     r9, r9, #1\n"
        "    strh    r9, [r10]\n"
        "    cmp     r2, r3\n"
        "    beq     .Lrle_done\n"
        "    cmp     r0, r1\n"
        "    blo     .Lrle_loop\n"
        "    b       .Lrle_done\n"
        ".Lrle_maybe:\n"
        "    ldrb    r9, [r0, #1]\n"
        "    ldrb    r10, [r0, #2]\n"
        "    cmp     r9, r8\n"
        "    cmpeq   r10, r8\n"
        "    bne     .Lrle_lit\n"
        /* a run of at least three bytes b at p */
        "    orr     r8, r8, r8, lsl #8\n"
        "    orr     r8, r8, r8, lsl #16\n"      /* b in every byte */
        "    add     r9, r0, #3\n"
        ".Lrle_align:\n"
        "    tst     r9, #3\n"
        "    beq     .Lrle_aligned\n"
        "    ldrb    r7, [r9]\n"
        "    cmp     r7, r8, lsr #24\n"
        "    bne     .Lrle_runend\n"
        "    add     r9, r9, #1\n"
        "    b       .Lrle_align\n"
        ".Lrle_aligned:\n"
        /* from here to p + MAX_MATCH is 252..255 bytes: fifteen blocks of 16 */
        "    mov     r10, #15\n"
        ".Lrle_quad:\n"
        "    ldmia   r9!, {r7, r11, r12, lr}\n"
        "    cmp     r7, r8\n"
        "    cmpeq   r11, r8\n"
        "    cmpeq   r12, r8\n"
        "    cmpeq   lr, r8\n"
        "    bne     .Lrle_quaddiff\n"
        "    subs    r10, r10, #1\n"
        "    bne     .Lrle_quad\n"
        "    add     r10, r0, #255\n"
        "    add     r10, r10, #3\n"             /* p + MAX_MATCH */
        ".Lrle_word:\n"
        "    sub     r7, r10, r9\n"
        "    cmp     r7, #4\n"
        "    blo     .Lrle_byte\n"
        "    ldr     r7, [r9]\n"
        "    cmp     r7, r8\n"
        "    bne     .Lrle_worddiff\n"
        "    add     r9, r9, #4\n"
        "    b       .Lrle_word\n"
        ".Lrle_byte:\n"
        "    cmp     r9, r10\n"
        "    bhs     .Lrle_runend\n"
        "    ldrb    r7, [r9]\n"
        "    cmp     r7, r8, lsr #24\n"
        "    bne     .Lrle_runend\n"
        "    add     r9, r9, #1\n"
        "    b       .Lrle_byte\n"
        ".Lrle_quaddiff:\n"
        "    sub     r9, r9, #16\n"
        "    cmp     r7, r8\n"
        "    bne     .Lrle_worddiff\n"
        "    add     r9, r9, #4\n"
        "    mov     r7, r11\n"
        "    cmp     r7, r8\n"
        "    bne     .Lrle_worddiff\n"
        "    add     r9, r9, #4\n"
        "    mov     r7, r12\n"
        "    cmp     r7, r8\n"
        "    bne     .Lrle_worddiff\n"
        "    add     r9, r9, #4\n"
        "    mov     r7, lr\n"
        ".Lrle_worddiff:\n"
        "    eor     r7, r7, r8\n"               /* its lowest non-zero byte is the first that differs */
        "    tst     r7, #0xff\n"
        "    bne     .Lrle_runend\n"
        "    add     r9, r9, #1\n"
        "    tst     r7, #0xff00\n"
        "    bne     .Lrle_runend\n"
        "    add     r9, r9, #1\n"
        "    tst     r7, #0xff0000\n"
        "    addeq   r9, r9, #1\n"
        ".Lrle_runend:\n"
        "    sub     r7, r9, r0\n"               /* run length, 3..258 */
        "    mov     r0, r9\n"
        "    sub     r7, r7, #3\n"               /* length - MIN_MATCH */
        "    mov     r11, #1\n"
        "    strb    r11, [r2], #1\n"            /* dist 1 */
        "    mov     r11, #0\n"
        "    strb    r11, [r2], #1\n"
        "    strb    r7, [r2], #1\n"
        "    ldrb    r11, [r5, r7]\n"            /* _length_code[length - MIN_MATCH] */
        "    add     r6, r6, #1\n"
        "    add     r11, r4, r11, lsl #2\n"
        "    add     r11, r11, #1024\n"
        "    ldrh    r12, [r11, #4]\n"           /* dyn_ltree[code + LITERALS + 1].Freq */
        "    add     r12, r12, #1\n"
        "    strh    r12, [r11, #4]\n"
        "    cmp     r2, r3\n"
        "    beq     .Lrle_done\n"
        "    cmp     r0, r1\n"
        "    blo     .Lrle_loop\n"
        ".Lrle_done:\n"
        "    pop     {r7}\n"
        "    str     r0, [r7]\n"
        "    str     r2, [r7, #8]\n"
        "    str     r6, [r7, #24]\n"
        "    pop     {r4-r11, lr}\n"
        "    bx      lr\n"
    );
}

#endif
