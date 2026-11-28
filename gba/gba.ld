/* GBA prototype memory map: code and constants in the cartridge ROM, the
   rasterizer and its buffers in the 32 KB IWRAM (32-bit, no wait states),
   the world in the 256 KB EWRAM. */
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY
{
	rom   : ORIGIN = 0x08000000, LENGTH = 32M
	iwram : ORIGIN = 0x03000000, LENGTH = 0x7E00
	ewram : ORIGIN = 0x02000000, LENGTH = 256K
}

SECTIONS
{
	.text :
	{
		KEEP(*(.crt0))
		*(.text .text.*)
		*(.glue_7 .glue_7t .vfp11_veneer .v4_bx)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > rom

	.ARM.exidx : { *(.ARM.exidx* .gnu.linkonce.armexidx.*) } > rom

	.iwram :
	{
		__iwram_start = .;
		*(.iwram .iwram.*)
		*(.data .data.*)
		. = ALIGN(4);
		__iwram_end = .;
	} > iwram AT > rom
	__iwram_lma = LOADADDR(.iwram);

	.bss (NOLOAD) :
	{
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > iwram

	.ewram_bss (NOLOAD) :
	{
		__ewram_bss_start = .;
		*(.ewram_bss .ewram_bss.*)
		. = ALIGN(4);
		__ewram_bss_end = .;
	} > ewram

	/DISCARD/ : { *(.comment) *(.note*) }
}
