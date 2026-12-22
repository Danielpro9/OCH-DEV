// Plain DS code cache (DsiCodeCache.cpp, scripts/ds_codecache.py): where a call
// to a cold function lands while its stub is not hooked up. Each stub is
//
//     mov  ip, pc          @ ip = stub + 8
//     b    __cc_miss
//
// so ip names the stub and lr still holds the caller's return address. The
// arguments (r0-r3) and lr are kept; dsiCodeCacheResolve() loads the function's
// module if it is not in RAM, hooks the stub up and returns the address to go
// to (bit 0 set for Thumb), which is entered as if the caller had called it.

#if defined(DSI_CODE_CACHE)

    .syntax unified
    .arm
    .section .text.__cc_miss, "ax", %progbits
    .global __cc_miss
    .type __cc_miss, %function
    .align 2
__cc_miss:
    push    {r0-r5, ip, lr}         @ 8 words: the stack stays 8-byte aligned
    sub     r0, ip, #8              @ the stub
    bl      dsiCodeCacheResolve
    str     r0, [sp, #24]           @ the target, popped into ip
    pop     {r0-r5, ip, lr}
    bx      ip
    .size __cc_miss, . - __cc_miss

#endif
