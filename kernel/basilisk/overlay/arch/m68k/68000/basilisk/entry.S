/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linux on Basilisk II: the emulator's own opcodes, the handlers it calls,
 * and the exceptions its 68030 raises differently from a 68000.
 */

#include <linux/linkage.h>
#include <asm/basilisk.h>
#include <asm/entry.h>

	.text

/*
 * void basilisk_idle_op(void)
 *
 * Has the emulator sleep until it next raises the interrupt, which is no
 * later than the next 60 Hz tick. (A "stop" instruction would wait just as
 * well, but Basilisk II then spins on a host CPU.) It only sleeps while
 * B2_EVENT_QUEUE holds zero, and loads %a0 for the ROM.
 */
ENTRY(basilisk_idle_op)
	.word	B2_OP_IDLE
	rts

/*
 * unsigned long basilisk_microseconds_op(void)
 *
 * The host's clock in microseconds: 64 bits of them, in %a0 and %d0. A
 * caller in C gets the lower half.
 */
ENTRY(basilisk_microseconds_op)
	.word	B2_OP_MICROSECONDS
	rts

/* void basilisk_shutdown_op(void): quits the emulator, so does not return. */
ENTRY(basilisk_shutdown_op)
	.word	B2_OP_SHUTDOWN
1:	jra	1b

/*
 * void basilisk_reset_op(void)
 *
 * What a Mac's ROM starts with after a reset. It has the emulator forget
 * what Mac OS had asked of it, in particular Time Manager tasks: when one
 * of those came due the emulator would look for it, and for the code to
 * call, in memory that now holds the kernel.
 *
 * It also clears the last 4 KB of RAM, and loads %d0-%d2, %a0, %a1, %a6 and
 * the stack pointer for the ROM's boot code.
 */
ENTRY(basilisk_reset_op)
	moveml	%d2-%d3/%a6,%sp@-
	movel	%sp,%d3
	.word	B2_OP_RESET
	movel	%d3,%sp
	moveml	%sp@+,%d2-%d3/%a6
	rts

/*
 * void basilisk_clear_vbr(void)
 *
 * The kernel is built for a 68000 and takes its vectors to be at address 0.
 * This CPU has a vector base register: make sure it agrees. ("movec
 * %d0,%vbr", which the assembler does not accept in 68000 code.)
 */
ENTRY(basilisk_clear_vbr)
	moveq	#0,%d0
	.word	0x4e7b, 0x0801
	rts

/* void basilisk_restart(unsigned long entry): reset, through the ROM. */
ENTRY(basilisk_restart)
	movew	#0x2700,%sr
	movel	%sp@(4),%a0
	jmp	%a0@

/*
 * The keyboard. The interrupt opcode calls this for each key that went down
 * or up, as it would call Mac OS's ADB handler for the keyboard: %a0 points
 * to a length (2) and the two bytes a keyboard sends. It is called on the
 * interrupt handler's stack, and every register is restored after it
 * returns, so there is nothing to save.
 */
ENTRY(basilisk_adb_key)
	movel	%a0,%sp@-
	jbsr	basilisk_key_event
	addql	#4,%sp
	rts

/* The mouse: called likewise, and nobody is interested. */
ENTRY(basilisk_adb_mouse)
	rts

/*
 * Ethernet. The two opcodes of the emulator's stand-in for Mac OS's Ethernet
 * driver, Open and Control, which take a Mac OS parameter block in %a0 and
 * the driver's "device control entry" in %a1, and return an error code:
 *
 *   long basilisk_ether_open(void *pb, void *dce)
 *   long basilisk_ether_control(void *pb, void *dce)
 */
ENTRY(basilisk_ether_open)
	movel	%sp@(4),%a0
	movel	%sp@(8),%a1
	.word	B2_OP_ETHER_OPEN
	rts

ENTRY(basilisk_ether_control)
	movel	%sp@(4),%a0
	movel	%sp@(8),%a1
	.word	B2_OP_ETHER_CONTROL
	rts

/*
 * A packet has come in. The interrupt opcode calls this the way it calls
 * basilisk_adb_key, as the "protocol handler" a Mac OS network stack would
 * have attached: %a3 points just past a copy of the packet's 14-byte
 * header, %a0 to what follows the header in the packet, %d1 is how much.
 */
ENTRY(basilisk_ether_packet)
	movel	%d1,%sp@-
	movel	%a0,%sp@-
	pea	%a3@(-14)
	jbsr	basilisk_ether_receive
	lea	%sp@(12),%sp
	rts

/*
 * Line A instructions. Mac OS's system calls are of this kind, and the
 * emulator has the CPU run one, from a word it puts on the stack, in
 * supervisor mode, when it wants something of Mac OS:
 *
 *   _DoVBLTask       at the end of each 60 Hz tick. There is nothing to
 *                    do: step over it, like any other.
 *   _NewPtrSysClear  for memory of the Mac's, which its Ethernet code keeps
 *                    its data and incoming packets in. basilisk_newptr()
 *                    hands some out.
 *
 * In a program, a line A instruction is the illegal instruction it would
 * be anywhere else.
 */
ENTRY(basilisk_linea)
	btst	#5,%sp@			/* the S bit of the stacked SR */
	jeq	3f
	movel	%a1,%sp@-
	movel	%sp@(6),%a1		/* the stacked PC: where the trap is */
	cmpiw	#B2_TRAP_NEWPTRSYSCLEAR,%a1@
	jne	2f
	movel	%d1,%sp@-
	movel	%d0,%sp@-
	jbsr	basilisk_newptr
	addql	#4,%sp
	movel	%sp@+,%d1
	movel	%d0,%a0			/* the memory, or 0 */
	tstl	%d0
	jne	1f
	moveq	#B2_ERR_MEMFULL,%d0
	jra	2f
1:	moveq	#0,%d0
2:	movel	%sp@+,%a1
	addql	#2,%sp@(2)
	rte
3:	movel	basilisk_user_linea,%sp@-
	rts

/*
 * Exceptions for which this CPU stacks more than the four words (SR, PC,
 * format and vector offset) that the kernel's entry code allows for:
 *
 *   bus and address error      16 words ("format $A"). Basilisk II fills
 *                              in the first four and leaves the rest zero,
 *                              so the address at fault is not known.
 *   division by zero, CHK,
 *   TRAPV, trace               6 words ("format $2")
 *
 * Each stub moves the first four words to the far end of its frame, as a
 * short frame ("format $0"), drops the rest, and carries on like the stubs
 * in mackerel_entry.S. Everything it touches is above the stack pointer.
 */
.macro shortframe vec, extra, fault=0
basilisk_trap\vec:
	.if \fault
	movel	%sp@(2),mackerel_fault_addr	/* the best there is: the PC */
	.endif
	movew	#\vec*4,%sp@(6+\extra)
	movel	%sp@(2),%sp@(2+\extra)
	movew	%sp@,%sp@(\extra)
	lea	%sp@(\extra),%sp
	SAVE_ALL_INT
	movel	%sp,%sp@-			/* pt_regs */
	movel	#\vec,%sp@-
	jbsr	mackerel_trap_c
	addql	#8,%sp
	jra	ret_from_exception
.endm

	shortframe 2, 24, 1
	shortframe 3, 24, 1
	shortframe 5, 4
	shortframe 6, 4
	shortframe 7, 4
	shortframe 9, 4

/* (vector, handler) pairs for basilisk_trap_init(), zero-terminated */
	.section .rodata
	.align	2
	.globl	basilisk_trap_table
basilisk_trap_table:
	.irp	vec, 2,3,5,6,7,9
	.long	\vec, basilisk_trap\vec
	.endr
	.long	10, basilisk_linea
	.long	0

/*
 * void basilisk_irq_op(void)
 *
 * The opcode the patched ROM has in its interrupt handler. It acknowledges
 * the interrupt and does what was pending: counts a tick in B2_TICKS, brings
 * the window up to date, calls basilisk_adb_key for each key event.
 *
 * It is here with the data because config.c overwrites the opcode with the
 * one it finds in the ROM.
 */
	.data
	.even
	.globl	basilisk_irq_op, basilisk_irq_opcode
basilisk_irq_op:
basilisk_irq_opcode:
	.word	B2_OP_IRQ
	rts
