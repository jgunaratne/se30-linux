/* SPDX-License-Identifier: GPL-2.0 */
/*
 * scsi_read: read blocks from a SCSI disk with the ROM's SCSI Manager.
 * Included by the SCSI boot stub (boot1.S) and by stage 2 (rom.S).
 *
 *   d5.w  SCSI ID of the disk
 *   d1.l  first block
 *   d2.w  number of 512-byte blocks
 *   a0    where to put them
 *
 * Returns d0.w = 0, or which call failed in the high byte (1 = SCSIGet,
 * 2 = SCSISelect, 3 = SCSICmd, 5 = SCSIRead, 4 = SCSIComplete) and its error
 * code in the low byte; 6 in the high byte means the disk reported a status
 * other than "good", in the low byte.
 *
 * Changes d0-d2/a0-a1, as the SCSI Manager's own calls do. Position
 * independent; everything it needs is on the stack. Needs a 68020 or better.
 *
 * The transfer is described to the SCSI Manager as "512 bytes, repeated d2
 * times", so each block is handshaked on its own.
 */

/* _SCSIDispatch selectors */
#define scsiGet		1
#define scsiSelect	2
#define scsiCmd		3
#define scsiComplete	4
#define scsiRead	5

/* transfer instruction opcodes */
#define scInc		1
#define scLoop		5
#define scStop		7

/* stack frame */
#define CDB		-10
#define TIB		-40
#define STAT		-42
#define MESSAGE		-44
#define FRAME		-44

.macro	SCSIDispatch selector
	move.w	#\selector,-(%sp)
	.short	0xA815
	move.w	(%sp)+,%d0
.endm

scsi_read:
	link	%a6,#FRAME
	move.l	%d3,-(%sp)

	/* READ(10): opcode, 0, block (4), 0, count (2), 0 */
	lea	CDB(%a6),%a1
	move.w	#0x2800,(%a1)+
	move.l	%d1,(%a1)+
	clr.b	(%a1)+
	move.w	%d2,(%a1)+
	clr.b	(%a1)

	lea	TIB(%a6),%a1
	move.w	#scInc,(%a1)+		/* 512 bytes to (a0), advancing */
	move.l	%a0,(%a1)+
	move.l	#512,(%a1)+
	move.w	#scLoop,(%a1)+		/* back one instruction, d2 times */
	move.l	#-10,(%a1)+
	clr.w	(%a1)+
	move.w	%d2,(%a1)+
	move.w	#scStop,(%a1)+
	clr.l	(%a1)+
	clr.l	(%a1)+

	clr.w	-(%sp)
	SCSIDispatch scsiGet
	move.w	#0x100,%d3
	tst.w	%d0
	bne.s	8f

	clr.w	-(%sp)
	move.w	%d5,-(%sp)
	SCSIDispatch scsiSelect
	move.w	#0x200,%d3
	tst.w	%d0
	bne.s	8f

	/* From here the bus is ours: always finish with SCSIComplete. */
	clr.w	-(%sp)
	pea	CDB(%a6)
	move.w	#10,-(%sp)
	SCSIDispatch scsiCmd
	move.w	#0x300,%d3
	tst.w	%d0
	bne.s	1f

	clr.w	-(%sp)
	pea	TIB(%a6)
	SCSIDispatch scsiRead
	move.w	#0x500,%d3
	tst.w	%d0
	bne.s	1f
	moveq	#0,%d3			/* command and data went through */

1:	andi.w	#0xFF,%d0
	or.w	%d0,%d3			/* first failure so far, or 0 */
	clr.w	-(%sp)
	pea	STAT(%a6)
	pea	MESSAGE(%a6)
	move.l	#300,-(%sp)		/* wait up to five seconds */
	SCSIDispatch scsiComplete
	tst.w	%d3
	bne.s	9f			/* report the earlier failure */
	move.w	#0x400,%d3
	tst.w	%d0
	bne.s	8f
	move.w	#0x600,%d3
	move.w	STAT(%a6),%d0
	bne.s	8f
	moveq	#0,%d3
	bra.s	9f

8:	andi.w	#0xFF,%d0
	or.w	%d0,%d3
9:	move.w	%d3,%d0
	move.l	(%sp)+,%d3
	unlk	%a6
	rts
