/* Linker script for the ARM7 RFU shim blob (fixed address in the FCRAM cave). */
ENTRY(shimSwiTrap)

MEMORY
{
	cave (rx) : ORIGIN = 0x09F00000, LENGTH = 0x00008000
}

SECTIONS
{
	.text : ALIGN(4)
	{
		KEEP(*(.shim_header))
		*(.text.shim_entry)
		*(.text*)
		*(.rodata*)
		. = ALIGN(4);
	} > cave

	.data : ALIGN(4) { *(.data*) *(.sdata*) } > cave
	.bss  : ALIGN(4) { *(.bss*) *(.sbss*) *(COMMON) } > cave

	/DISCARD/ : { *(.comment) *(.ARM.attributes) *(.debug*) *(.note*) *(.eh_frame*) }
}
