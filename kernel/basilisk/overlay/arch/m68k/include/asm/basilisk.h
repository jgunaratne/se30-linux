/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linux on Basilisk II, the Macintosh emulator.
 *
 * Basilisk II emulates a 68030 and a frame buffer, and none of a Mac's other
 * hardware: no MMU, no VIA, no SCC, no ADB or SCSI chip. It gets Mac OS going
 * by patching the Mac's ROM, replacing what would touch hardware with
 * instructions of its own ("EMUL_OP": opcodes 0x71xx, which are illegal forms
 * of moveq) that call into the emulator.
 *
 * So there is nothing here for the kernel's Macintosh support to drive, and
 * no MMU for it to run with. This platform is for the kernel without an MMU
 * instead, and where a board would have a timer, a keyboard controller and
 * a network chip it uses those opcodes, as the patched ROM does. See
 * 68000/basilisk/config.c.
 */
#ifndef _M68K_BASILISK_H
#define _M68K_BASILISK_H

/* The one interrupt there is: level 1, by autovector. */
#define BASILISK_IRQ		1

/*
 * Mac OS "low memory" that the emulator itself reads and writes, whatever
 * runs on the CPU. All of it lies in the first page, which this kernel keeps
 * for its exception vectors: the vectors that share an address with one of
 * these are never used.
 */
#define B2_EVENT_QUEUE	0x14c	/* the idle opcode sleeps only while this is 0 */
#define B2_TICKS	0x16a	/* counted up by the interrupt opcode, at 60 Hz */
#define B2_TIME		0x20c	/* seconds since 1904, local time; kept current */
#define B2_ADB_BASE	0xcf8	/* -> table that names the keyboard's handler */
#define B2_WARM_START	0xcfc	/* holds the magic once "Mac OS has started" */

#define B2_WARM_START_MAGIC	0x574c5343	/* 'WLSC' */

/*
 * The table Basilisk II finds through B2_ADB_BASE: a piece of Mac OS's ADB
 * data, of which it reads the two handlers and uses a few bytes further up
 * as scratch space.
 */
#define B2_ADB_KEY_HANDLER	4
#define B2_ADB_MOUSE_HANDLER	16
#define B2_ADB_TABLE_SIZE	0x200

/* Opcodes, from Basilisk II's emul_op.h. */
#define B2_OP_SHUTDOWN	0x7102	/* quit the emulator */
#define B2_OP_RESET	0x7103	/* what the ROM's reset code starts with */
#define B2_OP_ETHER_OPEN	0x7120	/* Ethernet driver: Open... */
#define B2_OP_ETHER_CONTROL	0x7121	/* ...and Control */
#define B2_OP_MICROSECONDS 0x7127	/* the host's clock */
#define B2_OP_IRQ	0x7129	/* acknowledge and act on the interrupt */
#define B2_OP_IDLE	0x7137	/* sleep until the next interrupt */

/* Mac OS traps the emulator has the CPU run for memory, and gets here. */
#define B2_TRAP_NEWPTRSYSCLEAR	0xa71e	/* %d0 bytes, cleared: %a0, error %d0 */
#define B2_ERR_MEMFULL		(-108)

/*
 * Where Basilisk II patches a 32-bit clean Mac II-family ROM (version 0x067C)
 * with its interrupt handler: two NOPs, the interrupt opcode, and tst.l %d0.
 */
#define B2_ROM_IRQ_PATCH	0xa296
#define B2_ROM_RESET_ENTRY	0x2a	/* where a CPU reset starts */

#ifndef __ASSEMBLER__

#include <linux/compiler.h>
#include <linux/linkage.h>
#include <linux/types.h>

#define b2_lowmem(addr)	(*(volatile u32 *)absolute_pointer(addr))

struct basilisk_screen {
	unsigned long base;
	unsigned int width;
	unsigned int height;
	unsigned int rowbytes;
	unsigned int depth;
};

extern struct basilisk_screen basilisk_screen;
extern unsigned long basilisk_rombase;
extern bool basilisk_opcodes_known;
extern bool basilisk_quit;

void basilisk_trap_init(void);
void basilisk_sched_init(void);
void basilisk_idle(void);
void basilisk_power_off(void);
void basilisk_early_console_stop(void);
void basilisk_early_console_resume(void);

/* entry.S */
extern u16 basilisk_irq_opcode;
extern unsigned long basilisk_user_linea;
extern const unsigned long basilisk_trap_table[];
asmlinkage void basilisk_irq_op(void);
asmlinkage unsigned long basilisk_microseconds_op(void);
asmlinkage void basilisk_idle_op(void);
asmlinkage void basilisk_shutdown_op(void);
asmlinkage void basilisk_reset_op(void);
asmlinkage void basilisk_clear_vbr(void);
asmlinkage void basilisk_restart(unsigned long entry);
asmlinkage long basilisk_ether_open(void *pb, void *dce);
asmlinkage long basilisk_ether_control(void *pb, void *dce);
asmlinkage void basilisk_ether_packet(void);
asmlinkage void basilisk_adb_key(void);
asmlinkage void basilisk_adb_mouse(void);
asmlinkage void basilisk_linea(void);

/* Called from basilisk_adb_key, in the interrupt handler. */
asmlinkage void basilisk_key_event(const u8 *data);

/* Called from basilisk_ether_packet, likewise. */
asmlinkage void basilisk_ether_receive(const u8 *header, const u8 *data,
				       unsigned long len);

/* Called from basilisk_linea, for Mac OS's _NewPtrSysClear. */
asmlinkage unsigned long basilisk_newptr(unsigned long size);

#endif /* __ASSEMBLER__ */
#endif /* _M68K_BASILISK_H */
