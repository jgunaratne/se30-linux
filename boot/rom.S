/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Mac ROM services stage 2 calls from C, for any CPU.
 */

	.text

/*
 * int scsi_read_blocks(u32 id, u32 block, u32 count, void *buf)
 *
 * Read count 512-byte blocks from SCSI disk id with the SCSI Manager.
 * Returns 0 or the failure code described in scsi_read.inc.
 */
	.globl	scsi_read_blocks
scsi_read_blocks:
	movem.l	%d2/%d5,-(%sp)
	move.l	12(%sp),%d5
	move.l	16(%sp),%d1
	move.l	20(%sp),%d2
	movea.l	24(%sp),%a0
	bsr.w	scsi_read
	andi.l	#0xFFFF,%d0
	movem.l	(%sp)+,%d2/%d5
	rts

/*
 * u32 swap_mmu_mode(u32 mode)
 *
 * _SwapMMUMode: switch between 24-bit (0) and 32-bit (1) addressing and
 * return the mode that was in force.
 */
	.globl	swap_mmu_mode
swap_mmu_mode:
	move.l	4(%sp),%d0
	.short	0xA05D
	andi.l	#0xFF,%d0
	rts

#include "scsi_read.inc"
