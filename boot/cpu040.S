/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The privileged instructions stage 2 needs on a 68040.
 * C calling convention: arguments on the stack, d0/d1/a0/a1 are scratch.
 *
 * The assembler takes one CPU type per file, hence one file per CPU:
 * this one is assembled with -m68040.
 */

	.text

/* void cpu040_read_mmu(u32 regs[7]): TC, URP, SRP, ITT0, ITT1, DTT0, DTT1 */
	.globl	cpu040_read_mmu
cpu040_read_mmu:
	movea.l	4(%sp),%a0
	movec	%tc,%d0
	move.l	%d0,(%a0)+
	movec	%urp,%d0
	move.l	%d0,(%a0)+
	movec	%srp,%d0
	move.l	%d0,(%a0)+
	movec	%itt0,%d0
	move.l	%d0,(%a0)+
	movec	%itt1,%d0
	move.l	%d0,(%a0)+
	movec	%dtt0,%d0
	move.l	%d0,(%a0)+
	movec	%dtt1,%d0
	move.l	%d0,(%a0)+
	rts

/* void cpu040_mmu_off(void): same contract as cpu030_mmu_off */
	.globl	cpu040_mmu_off
cpu040_mmu_off:
	moveq	#0,%d0
	movec	%d0,%tc
	movec	%d0,%itt0
	movec	%d0,%itt1
	movec	%d0,%dtt0
	movec	%d0,%dtt1
	rts

/*
 * void cpu040_caches_off(void)
 *
 * The data cache may hold lines that were never written to memory
 * (copyback), so push them before turning it off.
 */
	.globl	cpu040_caches_off
cpu040_caches_off:
	cpusha	%bc
	moveq	#0,%d0
	movec	%d0,%cacr
	cinva	%bc
	rts
