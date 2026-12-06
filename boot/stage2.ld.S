/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Stage 2 is loaded and linked at STAGE2_ADDR: the header first, the entry
 * point at S2_ENTRY. Run through the C preprocessor for layout.h.
 */
#include "layout.h"

OUTPUT_FORMAT("elf32-m68k")
ENTRY(s2_entry)

SECTIONS
{
	. = STAGE2_ADDR;
	.header : { KEEP(*(.header)) }
	. = STAGE2_ADDR + S2_ENTRY;
	.entry : { KEEP(*(.entry)) }
	.text : { *(.text*) }
	.rodata : { *(.rodata*) }
	.data : { *(.data*) }
	. = ALIGN(4);
	__bss_start = .;
	.bss : { *(.bss*) *(COMMON) }
	. = ALIGN(4);
	_end = .;
	ASSERT(_end <= STAGE2_ADDR + STAGE2_MAX, "stage 2 is too big")
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
