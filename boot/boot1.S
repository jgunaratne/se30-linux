/* SPDX-License-Identifier: GPL-2.0 */
/*
 * First stage of the boot loader for 68030 and 68040 Macintoshes: load
 * stage 2 through the ROM and jump to it.
 *
 * Built twice:
 *
 *   boot1.bin       Boot blocks for a floppy. The ROM reads the first two
 *                   sectors of the startup disk, finds the 'LK' signature
 *                   and calls the code at offset 2. Stage 2 is read with
 *                   the disk driver the ROM booted from.
 *
 *   boot1-scsi.bin  (-DSCSI_BOOT) A stand-in for a SCSI disk driver. The ROM
 *                   loads the driver named in block 0 of every SCSI disk and
 *                   calls it with the disk's ID in d5; a real driver would
 *                   install itself and return. This one never returns: it
 *                   reads stage 2 with the SCSI Manager and boots Linux.
 *
 * Where the ROM loaded us and where its stack is depend on the ROM and on
 * how much RAM is installed (half way up, on the ROMs looked at), so the
 * first thing we do is move both into the window stage 2 was laid out for
 * (layout.h). After that the ROM is only used to read the disk.
 *
 * mkdisk.py patches stage2_len (and payload_lba) with where stage 2 is.
 *
 * Position independent, and 68000 code up to the CPU check, so that a Mac
 * this cannot run on gets an error instead of a crash.
 */
#include "layout.h"

/* Mac OS low-memory globals */
#define MemTop		(0x108).w	/* end of RAM as the ROM laid it out */
#define CPUFlag		(0x12F).w	/* 0 = 68000 ... 3 = 68030, 4 = 68040 */
#define BootDrive	(0x210).w	/* drive number of the startup disk */
#define BtDskRfn	(0xB34).w	/* refnum of the startup disk driver */

/* IOParam fields */
#define ioVRefNum	22
#define ioRefNum	24
#define ioBuffer	32
#define ioReqCount	36
#define ioPosMode	44
#define ioPosOffset	46
#define IOPARAM_SIZE	50

.macro	pstr15	string
1:	.byte	3f - 2f
2:	.ascii	"\string"
3:	.space	16 - (3b - 1b)
.endm

.macro	check_offset	label, expected
	.if	(\label - _start) != \expected
	.error	"\label is not where layout.h says"
	.endif
.endm

	.text
	.globl	_start
_start:
#ifdef SCSI_BOOT
	bra.w	start
stage2_len:
	.long	0			/* patched: bytes of stage 2 */
payload_lba:
	.long	0			/* patched: its first block on the disk */
	check_offset	stage2_len, B1S_STAGE2_LEN
	check_offset	payload_lba, B1S_PAYLOAD_LBA
#else
	/* Boot block header: Inside Macintosh: Files, "Boot Blocks". */
	.short	0x4C4B			/* bbID: 'LK' */
	bra.w	start			/* bbEntry */
	.short	0x4418			/* bbVersion: 'D' = run the code below */
	.short	0			/* bbPageFlags */
	pstr15	"Linux"			/* bbSysName */
	pstr15	"stage 2"		/* bbShellName */
	pstr15	""			/* bbDbg1Name */
	pstr15	""			/* bbDbg2Name */
	pstr15	""			/* bbScreenName */
	pstr15	""			/* bbHelloName */
	pstr15	""			/* bbScrapName */
	.short	10			/* bbCntFCBs */
	.short	20			/* bbCntEvts */
	.long	0x00004300		/* bb128KSHeap */
	.long	0x00008000		/* bb256KSHeap */
	.long	0x00020000		/* bbSysHeapSize */
stage2_len:
	.long	0			/* patched: bytes of stage 2 */
	check_offset	stage2_len, B1_STAGE2_LEN
#endif

start:
	lea	_start(%pc),%a4		/* where the ROM loaded us */

	cmpi.b	#3,CPUFlag
	bcc.s	1f
	moveq	#ERR_CPU,%d0
	bra.w	die
1:	move.l	MemTop,%d0
	cmpi.l	#LAYOUT_TOP,%d0
	bcc.s	2f
	moveq	#ERR_RAM,%d0
	bra.w	die

	/* Move into our own window: first the code... */
2:	movea.l	%a4,%a0
	movea.l	#BOOT1_ADDR,%a1
	move.w	#(BOOT1_SIZE / 4) - 1,%d0
3:	move.l	(%a0)+,(%a1)+
	dbra	%d0,3b
	bsr.w	flush
	movea.l	#BOOT1_ADDR,%a1
	jmp	(moved - _start)(%a1)

	/* ...then the stack. */
moved:
	movea.l	%sp,%a3			/* the ROM's stack pointer, for the record */
	movea.l	#STACK_TOP,%sp
	moveq	#3,%d6			/* tries */

#ifdef SCSI_BOOT
retry:
	move.l	payload_lba(%pc),%d1
	move.l	stage2_len(%pc),%d2
	lsr.l	#8,%d2
	lsr.l	#1,%d2			/* bytes to blocks */
	movea.l	#STAGE2_ADDR,%a0
	bsr.w	scsi_read
	tst.w	%d0
	beq.s	loaded
	dbra	%d6,retry
	bra.s	read_failed

loaded:
	bsr.w	flush
	movea.l	#STAGE2_ADDR,%a1
	move.w	#S2_BOOT_SCSI,S2_BOOT_KIND(%a1)
	move.w	%d5,S2_SCSI_ID(%a1)
	move.l	payload_lba(%pc),%d0
	lsl.l	#8,%d0
	lsl.l	#1,%d0			/* blocks to bytes */
	move.l	%d0,S2_DISK_BASE(%a1)
#else
	/*
	 * Ask the driver the ROM booted from; if that does not work, the
	 * floppy driver (refnum -5).
	 */
	move.w	BtDskRfn,%d5
	bmi.s	retry
	moveq	#-5,%d5
retry:
	lea	pb(%pc),%a0
	move.w	BootDrive,ioVRefNum(%a0)
	move.w	%d5,ioRefNum(%a0)
	move.l	#STAGE2_ADDR,ioBuffer(%a0)
	move.l	stage2_len(%pc),ioReqCount(%a0)
	move.w	#1,ioPosMode(%a0)	/* fsFromStart */
	move.l	#STAGE2_OFFSET,ioPosOffset(%a0)
	.short	0xA002			/* _Read */
	tst.w	%d0
	beq.s	loaded
	moveq	#-5,%d5
	dbra	%d6,retry
	bra.s	read_failed

loaded:
	bsr.w	flush
	movea.l	#STAGE2_ADDR,%a1
	move.w	#S2_BOOT_FLOPPY,S2_BOOT_KIND(%a1)
	move.w	BootDrive,S2_DRIVE(%a1)
	move.w	%d5,S2_REFNUM(%a1)
	move.l	#STAGE2_OFFSET,S2_DISK_BASE(%a1)
#endif
	move.l	%a3,S2_ROM_SP(%a1)
	move.l	%a4,S2_ROM_PC(%a1)
	jmp	S2_ENTRY(%a1)

read_failed:
	moveq	#ERR_READ,%d0
die:
	.short	0xA9C9			/* _SysError */
	bra.s	die

/*
 * Make sure the CPU executes what was just written to memory. A 68040 may
 * still hold it in its data cache (copyback), which instruction fetches do
 * not see; a 68030 only needs stale instruction cache entries dropped.
 */
flush:
	cmpi.b	#4,CPUFlag
	bcs.s	1f
	.short	0xF4F8			/* cpusha %bc */
	rts
1:	movec	%cacr,%d0
	ori.w	#0x0008,%d0		/* CI: clear the instruction cache */
	movec	%d0,%cacr
	rts

#ifdef SCSI_BOOT
#include "scsi_read.inc"
#else
	.even
pb:	.space	IOPARAM_SIZE
#endif

	.space	BOOT1_SIZE - (. - _start)
