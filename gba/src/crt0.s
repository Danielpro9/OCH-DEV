@ GBA cartridge entry: the ROM header, then stacks, .iwram/.data copied out
@ of ROM, .bss and .ewram_bss cleared, main().

    .section .crt0, "ax", %progbits
    .arm
    .global _start
_start:
    b       start_vector
    .fill   156, 1, 0               @ 0x04-0x9F: logo (patched by gbafix if wanted)
    .ascii  "OPTICRAFT\0\0\0"       @ 0xA0: title (12)
    .ascii  "OPCE"                  @ 0xAC: game code
    .ascii  "00"                    @ 0xB0: maker code
    .byte   0x96                    @ 0xB2: fixed
    .byte   0                       @ 0xB3: unit code
    .byte   0                       @ 0xB4: device type
    .fill   7, 1, 0                 @ 0xB5-0xBB: reserved
    .byte   0                       @ 0xBC: version
    .byte   0                       @ 0xBD: header checksum (tools/gbafix.py)
    .fill   2, 1, 0                 @ 0xBE-0xBF: reserved

start_vector:
    mov     r0, #0x12               @ IRQ mode stack
    msr     cpsr_c, r0
    ldr     sp, =0x03007FA0
    mov     r0, #0x1F               @ System mode (the game runs here)
    msr     cpsr_c, r0
    ldr     sp, =0x03007F00

    ldr     r0, =__iwram_lma
    ldr     r1, =__iwram_start
    ldr     r2, =__iwram_end
1:  cmp     r1, r2
    ldrlo   r3, [r0], #4
    strlo   r3, [r1], #4
    blo     1b

    mov     r3, #0
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
2:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     2b

    ldr     r1, =__ewram_bss_start
    ldr     r2, =__ewram_bss_end
3:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     3b

    ldr     r0, =main
    mov     lr, pc
    bx      r0
4:  b       4b
    .pool
