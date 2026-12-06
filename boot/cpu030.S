/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The privileged instructions stage 2 needs on a 68030, and the
 * helpers that are the same on every CPU.
 * C calling convention: arguments on the stack, d0/d1/a0/a1 are scratch.
 *
 * The assembler takes one CPU type per file, hence one file per CPU:
 * this one is assembled with -m68030.
 */

	.text

/*
 * void cpu030_read_mmu(struct mmu030_regs *regs)
 *
 * TC, CRP (two longs), SRP (two longs), TT0, TT1: the layout of
 * struct mmu030_regs in mmu030.h.
 */
	.globl	cpu030_read_mmu
cpu030_read_mmu:
	movea.l	4(%sp),%a0
	pmove	%tc,(%a0)
	pmove	%crp,4(%a0)
	pmove	%srp,12(%a0)
	pmove	%tt0,20(%a0)
	pmove	%tt1,24(%a0)
	rts

/*
 * void cpu030_mmu_off(void)
 *
 * Stop address translation. The caller, its stack and whatever it touches
 * next must be at addresses the ROM mapped onto themselves, which is the
 * case for RAM on the Macs this loader accepts.
 */
	.globl	cpu030_mmu_off
cpu030_mmu_off:
	subq.l	#4,%sp
	pmove	%tc,(%sp)
	bclr	#7,(%sp)		/* TC bit 31: enable */
	pmove	(%sp),%tc
	clr.l	(%sp)
	pmove	(%sp),%tt0
	pmove	(%sp),%tt1
	addq.l	#4,%sp
	rts

/* void cpu030_caches_off(void): clear and disable both caches */
	.globl	cpu030_caches_off
cpu030_caches_off:
	move.l	#0x0808,%d0
	movec	%d0,%cacr
	rts

/*
 * u32 fpu_frame_size(void)
 *
 * Size byte of the idle state frame of a 68881 (0x18) or 68882 (0x38). Only
 * call this when an FPU is fitted.
 */
	.globl	fpu_frame_size
fpu_frame_size:
	.short	0xF280, 0x0000		/* fnop: leave the null state */
	.short	0xF327			/* fsave -(%sp) */
	moveq	#0,%d0
	move.b	1(%sp),%d0
	.short	0xF35F			/* frestore (%sp)+ */
	rts

/*
 * int try_pmove(u32 *tc)
 * int try_fnop(void)
 * int try_read(const u32 *addr, u32 *value)
 * int try_write(u32 *addr, u32 value)
 *
 * Do one thing that may trap on this machine, and return 1 if it worked or
 * 0 if it trapped: read the MMU's TC register (an emulated 68030 may have
 * no MMU instructions), run an FPU instruction (not every Mac has an FPU),
 * read or write a long of memory (there may be nothing at that address).
 * This asks the hardware instead of trusting what the ROM recorded.
 *
 * For the duration, interrupts are off and the bus-error,
 * illegal-instruction and line-F vectors point at 9: below. On a trap that
 * handler does not return from the exception: it puts the stack pointer
 * back to what it was (d1) and carries on in try_done.
 *
 * try_begin leaves the status register and three vectors on the stack, so
 * the caller's first argument is at ARG1.
 */
#define ARG1	18
#define ARG2	22

	.globl	try_pmove
try_pmove:
	bsr.s	try_begin
	movea.l	ARG1(%sp),%a0
	move.l	%sp,%d1
	pmove	%tc,(%a0)
	moveq	#1,%d0
	bra.s	try_done

	.globl	try_fnop
try_fnop:
	bsr.s	try_begin
	move.l	%sp,%d1
	.short	0xF280, 0x0000		/* fnop */
	moveq	#1,%d0
	bra.s	try_done

/*
 * The nops make the CPU finish what it has under way: before the access, so
 * that a fault cannot take an earlier instruction's write down with it (a
 * 68040 hands unfinished writes to the handler, which here drops them);
 * after it, so that the fault arrives while the handler is still in place.
 */
	.globl	try_read
try_read:
	bsr.s	try_begin
	movea.l	ARG1(%sp),%a0
	move.l	%sp,%d1
	nop
	move.l	(%a0),%d0
	nop
	movea.l	ARG2(%sp),%a0
	move.l	%d0,(%a0)
	moveq	#1,%d0
	bra.s	try_done

	.globl	try_write
try_write:
	bsr.s	try_begin
	movea.l	ARG1(%sp),%a0
	move.l	%sp,%d1
	nop
	move.l	ARG2(%sp),(%a0)
	nop
	moveq	#1,%d0
	bra.s	try_done

/* Save the status register and the vectors on the caller's stack. */
try_begin:
	movea.l	(%sp)+,%a0		/* our return address */
	move.w	%sr,-(%sp)
	ori.w	#0x0700,%sr
	movec	%vbr,%a1
	move.l	0x08(%a1),-(%sp)	/* vector 2: bus error */
	move.l	0x10(%a1),-(%sp)	/* vector 4: illegal instruction */
	move.l	0x2C(%a1),-(%sp)	/* vector 11: line F */
	lea	9f(%pc),%a1
	move.l	%a1,%d0
	movec	%vbr,%a1
	move.l	%d0,0x08(%a1)
	move.l	%d0,0x10(%a1)
	move.l	%d0,0x2C(%a1)
	moveq	#0,%d0
	jmp	(%a0)

9:	movea.l	%d1,%sp			/* trapped: drop the exception frame */
	moveq	#0,%d0
try_done:
	movec	%vbr,%a1
	move.l	(%sp)+,0x2C(%a1)
	move.l	(%sp)+,0x10(%a1)
	move.l	(%sp)+,0x08(%a1)
	move.w	(%sp)+,%sr
	rts

/* u32 get_sr(void): the status register, for the diagnostics */
	.globl	get_sr
get_sr:
	moveq	#0,%d0
	move.w	%sr,%d0
	rts

/* void irq_off(void) */
	.globl	irq_off
irq_off:
	ori.w	#0x0700,%sr
	rts

/* void start_kernel(u32 entry): never returns */
	.globl	start_kernel
start_kernel:
	movea.l	4(%sp),%a0
	jmp	(%a0)
