// Crash handler (DsiCrashHandler.cpp): the exception handler runs in the
// exception's own mode, where the C library's streams, malloc and errno stop
// the console ("Using TLS outside of a thread", libnds aeabi_read_tp.s). This
// switches to System mode -- IRQs on, the DSi's SD card is reached through the
// ARM7 by FIFO interrupts; FIQs off -- moves to the stack it is given and calls
// fn, which does not return.
//
//     void dsiCrashRunInSystemMode(void (*fn)(), uint32_t stackTop)

    .syntax unified
    .arm
    .section .text.dsiCrashRunInSystemMode, "ax", %progbits
    .global dsiCrashRunInSystemMode
    .type dsiCrashRunInSystemMode, %function
    .align 2
dsiCrashRunInSystemMode:
    msr     cpsr_c, #0x5f           @ System mode, IRQs on, FIQs off, ARM state
    mov     sp, r1
    blx     r0
1:  b       1b
    .size dsiCrashRunInSystemMode, . - dsiCrashRunInSystemMode

#if defined(DSI_EMU_TEST)
// Emulator test builds: the emulator has no BIOS exception handler, so this
// enters the handler the way libnds's enterException does -- Abort mode, its
// exception stack -- to test it (g_emuCrashAt in DsiEmuAutopilot.cpp).
    .section .text.dsiEmuFakeException, "ax", %progbits
    .global dsiEmuFakeException
    .type dsiEmuFakeException, %function
    .align 2
dsiEmuFakeException:
    msr     cpsr_c, #0xd7           @ Abort mode, IRQs and FIQs off
    ldr     r1, =exceptionStack
    ldr     sp, [r1]
    ldr     r1, =exceptionC
    ldr     r1, [r1]
    blx     r1
2:  b       2b
    .ltorg
    .size dsiEmuFakeException, . - dsiEmuFakeException
#endif
